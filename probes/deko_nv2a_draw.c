/* Replay one indexed NV2A draw through deko3d into an offscreen target. */
#include "../src/runtime/nv2a_draw_capture.h"
#include <deko3d.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define DIR "sdmc:/switch/scrapland-workspace/"
enum { CODE_BYTES = 65536, CMD_BYTES = 16384, VERTEX_STRIDE = SCRAP_DRAW_ATTRS * 16 };
static const uint32_t background = 0xff302010;

/* A single bounded draw needs a small heap; libnx's default requests the
 * full remaining app memory, which Ryubing commits on the host. */
size_t __nx_heap_size = 128 * 1024 * 1024;

static void debug_report(void *context, const char *operation, DkResult result, const char *message)
{
    fprintf(context, "deko3d %s (%d): %s\n", operation, result, message);
    if (result != DkResult_Success) exit(5);
}

static uint32_t align_to(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static DkMemBlock allocate(DkDevice device, uint32_t size, uint32_t flags)
{
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, align_to(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    return dkMemBlockCreate(&maker);
}

static DkMemBlock image_create(DkDevice device, DkImage *image, DkImageFormat format,
                              uint32_t width, uint32_t height, uint32_t flags)
{
    DkImageLayoutMaker maker;
    dkImageLayoutMakerDefaults(&maker, device);
    maker.flags = flags;
    maker.format = format;
    maker.dimensions[0] = width;
    maker.dimensions[1] = height;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &maker);
    DkMemBlock memory = allocate(device, dkImageLayoutGetSize(&layout),
                                   DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (memory) dkImageInitialize(image, &layout, memory, 0);
    return memory;
}

/* SD service buffers use ordinary heap pages. Copy between those pages and
 * the uncached GPU allocation explicitly. */
static int read_to_gpu_memory(FILE *source, void *destination, size_t size)
{
    if (!size) return 1;
    void *buffer = malloc(size);
    int ok = buffer && fread(buffer, 1, size, source) == size;
    if (ok) memcpy(destination, buffer, size);
    free(buffer);
    return ok;
}

static int load_shader(DkShader *shader, DkMemBlock code, uint32_t offset, const char *path)
{
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    if (fseek(file, 0, SEEK_END)) { fclose(file); return 0; }
    long size = ftell(file);
    rewind(file);
    int ok = size >= 32 && size <= CODE_BYTES / 2 - DK_SHADER_CODE_UNUSABLE_SIZE &&
        read_to_gpu_memory(file, (char *)dkMemBlockGetCpuAddr(code) + offset, (size_t)size);
    fclose(file);
    if (!ok) return 0;
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, code, offset);
    dkShaderInitialize(shader, &maker);
    return dkShaderIsValid(shader);
}

static DkBlendFactor blend_factor(uint32_t value)
{
    if (value <= 1) return (DkBlendFactor)(value + DkBlendFactor_Zero);
    if (value >= 0x300 && value <= 0x308)
        return (DkBlendFactor)(value - 0x300 + DkBlendFactor_SrcColor);
    if (value >= 0x8001 && value <= 0x8004)
        return (DkBlendFactor)(value - 0x8001 + DkBlendFactor_ConstColor);
    return 0;
}

static DkBlendOp blend_op(uint32_t value)
{
    switch (value) {
    case 0x8006: return DkBlendOp_Add;
    case 0x8007: return DkBlendOp_Min;
    case 0x8008: return DkBlendOp_Max;
    case 0x800a: return DkBlendOp_Sub;
    case 0x800b: return DkBlendOp_RevSub;
    default: return 0;
    }
}

static DkWrapMode wrap_mode(uint32_t value)
{
    switch (value) {
    case 1: return DkWrapMode_Repeat;
    case 2: return DkWrapMode_MirroredRepeat;
    case 3: case 5: return DkWrapMode_ClampToEdge;
    case 4: return DkWrapMode_ClampToBorder;
    default: return DkWrapMode_Repeat;
    }
}

static DkImageFormat texture_format(uint32_t value)
{
    if (!(value & SCRAP_DRAW_TEXTURE_COMPRESSED)) return DkImageFormat_BGRA8_Unorm;
    switch (value & 0xff) {
    case 0x0c: return DkImageFormat_RGBA_BC1;
    case 0x0e: return DkImageFormat_RGBA_BC2;
    case 0x0f: return DkImageFormat_RGBA_BC3;
    default: return DkImageFormat_None;
    }
}

static void apply_state(DkCmdBuf commands, const ScrapNv2aDraw *draw)
{
    DkRasterizerState raster;
    dkRasterizerStateDefaults(&raster);
    raster.cullMode = draw->cull == 0x404 ? DkFace_Front :
        draw->cull == 0x405 ? DkFace_Back :
        draw->cull == 0x408 ? DkFace_FrontAndBack : DkFace_None;
    raster.frontFace = draw->front_face == 0x901 ? DkFrontFace_CCW : DkFrontFace_CW;
    dkCmdBufBindRasterizerState(commands, &raster);

    DkColorState color;
    dkColorStateDefaults(&color);
    color.blendEnableMask = draw->blend_enable != 0;
    dkCmdBufBindColorState(commands, &color);
    if (draw->blend_enable) {
        DkBlendState blend;
        dkBlendStateDefaults(&blend);
        DkBlendOp op = blend_op(draw->blend_equation);
        DkBlendFactor src = blend_factor(draw->blend_src), dst = blend_factor(draw->blend_dst);
        dkBlendStateSetOps(&blend, op, op);
        dkBlendStateSetFactors(&blend, src, dst, src, dst);
        dkCmdBufBindBlendState(commands, 0, &blend);
        uint32_t v = draw->blend_color;
        dkCmdBufSetBlendConst(commands, ((v >> 16) & 255) / 255.0f,
            ((v >> 8) & 255) / 255.0f, (v & 255) / 255.0f, (v >> 24) / 255.0f);
    }
    DkColorWriteState write;
    dkColorWriteStateDefaults(&write);
    uint32_t mask = draw->color_mask;
    dkColorWriteStateSetMask(&write, 0, ((mask >> 16) & 1) | ((mask >> 7) & 2) |
                            ((mask << 2) & 4) | ((mask >> 21) & 8));
    dkCmdBufBindColorWriteState(commands, &write);
    DkDepthStencilState depth;
    dkDepthStencilStateDefaults(&depth);
    depth.depthTestEnable = draw->depth_func != 0;
    depth.depthWriteEnable = depth.depthTestEnable && draw->depth_write != 0;
    depth.depthCompareOp = depth.depthTestEnable ? draw->depth_func - 0x200 + 1 : DkCompareOp_Always;
    dkCmdBufBindDepthStencilState(commands, &depth);
}

static int validate(const ScrapNv2aDraw *d)
{
    return (d->magic == SCRAP_DRAW_MAGIC || d->magic == SCRAP_DRAW_LIT_MAGIC) &&
        d->width && d->height &&
        d->width <= SCRAP_DRAW_MAX_EXTENT && d->height <= SCRAP_DRAW_MAX_EXTENT &&
        d->vertex_count && d->vertex_count <= SCRAP_DRAW_MAX_VERTICES &&
        d->index_count >= 3 && d->index_count <= SCRAP_DRAW_MAX_INDICES &&
        d->primitive >= 5 && d->primitive <= 7 &&
        d->texture_width <= SCRAP_DRAW_MAX_EXTENT && d->texture_height <= SCRAP_DRAW_MAX_EXTENT &&
        !!d->texture_width == !!d->texture_height &&
        (!d->texture_width || scrap_draw_texture_bytes(d) != 0) &&
        (!d->depth_func || (d->depth_func >= 0x200 && d->depth_func <= 0x207)) &&
        (!d->blend_enable || (blend_factor(d->blend_src) && blend_factor(d->blend_dst) &&
                              blend_op(d->blend_equation)));
}

static int replay(FILE *log, FILE *source)
{
    ScrapNv2aDraw draw;
    if (fread(&draw, sizeof draw, 1, source) != 1 || !validate(&draw)) {
        fputs("Invalid draw header or unsupported state\n", log);
        return 2;
    }
    fprintf(log, "%ux%u, %u vertices, %u indices, xform=%u, texture=%ux%u fmt=%02x, "
            "depth=%x write=%u alpha=%x blend=%u (%x,%x,%x) cull=%x\n",
        draw.width, draw.height, draw.vertex_count, draw.index_count, draw.xform,
        draw.texture_width, draw.texture_height, draw.texture_format, draw.depth_func,
        draw.depth_write, (unsigned)draw.alpha_func, draw.blend_enable, draw.blend_src,
        draw.blend_dst, draw.blend_equation, draw.cull);

    DkDeviceMaker maker;
    dkDeviceMakerDefaults(&maker);
    maker.userData = log;
    maker.cbDebug = debug_report;
    fputs("Creating device\n", log);
    DkDevice device = dkDeviceCreate(&maker);
    if (!device) return 3;
    DkMemBlock data = NULL, code = NULL, cmd_mem = NULL;
    DkMemBlock color_mem = NULL, depth_mem = NULL, tex_mem = NULL;
    DkCmdBuf commands = NULL;
    DkQueue queue = NULL;
    int result = 3;
    const uint32_t vbytes = draw.vertex_count * VERTEX_STRIDE;
    const uint32_t ibytes = draw.index_count * 4;
    const uint32_t tbytes = scrap_draw_texture_bytes(&draw);
    const uint32_t lbytes = draw.magic == SCRAP_DRAW_LIT_MAGIC ? SCRAP_DRAW_LIGHT_ROWS * 16 : 0;
    const uint32_t vertices_at = align_to(4096 + lbytes, 256);
    const uint32_t tex_at = align_to(vertices_at + vbytes + ibytes, 256);
    const uint32_t out_at = align_to(tex_at + tbytes, 256);
    const uint32_t pixels = draw.width * draw.height;
    const uint32_t uncached = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
    fputs("Allocating staging, shaders and commands\n", log);
    data = allocate(device, out_at + pixels * 4, uncached);
    code = allocate(device, CODE_BYTES, DkMemBlockFlags_CpuUncached |
                    DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
    cmd_mem = allocate(device, CMD_BYTES, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    if (!data || !code || !cmd_mem) goto cleanup;
    fputs("Reading geometry and texture\n", log);
    uint8_t *cpu = dkMemBlockGetCpuAddr(data);
    DkGpuAddr gpu = dkMemBlockGetGpuAddr(data);
    if (!read_to_gpu_memory(source, cpu + vertices_at, vbytes + ibytes) ||
        !read_to_gpu_memory(source, cpu + tex_at, tbytes) ||
        !read_to_gpu_memory(source, cpu + 4096, lbytes)) goto cleanup;
    float fog[SCRAP_DRAW_FOG_ROWS][4] = {0};
    size_t fog_bytes = fread(fog, 1, sizeof fog, source);
    if ((fog_bytes && fog_bytes != sizeof fog) || fgetc(source) != EOF || ferror(source))
        goto cleanup;
    const uint32_t *indices = (const uint32_t *)(cpu + vertices_at + vbytes);
    for (uint32_t i = 0; i < draw.index_count; ++i)
        if (indices[i] >= draw.vertex_count) goto cleanup;
    const size_t vertex_bytes = offsetof(ScrapNv2aDraw, tex_scale) - offsetof(ScrapNv2aDraw, surf);
    memcpy(cpu, draw.surf, vertex_bytes);
    memcpy(cpu + vertex_bytes, fog, sizeof fog);
    memcpy(cpu + 256, draw.tex_scale, offsetof(ScrapNv2aDraw, vp_constants) - offsetof(ScrapNv2aDraw, tex_scale));
    memcpy(cpu + 768, draw.vp_constants, sizeof draw.vp_constants);
    fputs("Loading shaders\n", log);
    DkShader vertex, fragment;
    if (!load_shader(&vertex, code, 0, DIR "nv2a-replay.vert.dksh") ||
        !load_shader(&fragment, code, CODE_BYTES / 2, DIR "nv2a-replay.frag.dksh")) {
        fputs("Shader load failed\n", log);
        goto cleanup;
    }
    DkImage color, depth, texture;
    fputs("Allocating render targets and texture\n", log);
    color_mem = image_create(device, &color, DkImageFormat_BGRA8_Unorm, draw.width,
                            draw.height, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
    DkImageFormat zformat = ((draw.surface_format >> 4) & 15) == 1 ?
        DkImageFormat_Z16 : DkImageFormat_Z24S8;
    depth_mem = image_create(device, &depth, zformat, draw.width, draw.height, DkImageFlags_UsageRender);
    if (tbytes)
        tex_mem = image_create(device, &texture, texture_format(draw.texture_format),
                               draw.texture_width, draw.texture_height, 0);
    if (!color_mem || !depth_mem || (tbytes && !tex_mem)) goto cleanup;
    fputs("Creating graphics queue\n", log);
    DkQueueMaker queue_maker;
    dkQueueMakerDefaults(&queue_maker, device);
    queue_maker.flags = DkQueueFlags_Graphics;
    queue = dkQueueCreate(&queue_maker);
    DkCmdBufMaker commands_maker;
    dkCmdBufMakerDefaults(&commands_maker, device);
    commands = dkCmdBufCreate(&commands_maker);
    if (!commands || !queue) goto cleanup;
    fputs("Recording commands\n", log);

    dkCmdBufAddMemory(commands, cmd_mem, 0, CMD_BYTES);
    if (tbytes) {
        DkImageView view;
        dkImageViewDefaults(&view, &texture);
        DkCopyBuf source_texture = {.addr = gpu + tex_at};
        DkImageRect rect = {0, 0, 0, draw.texture_width, draw.texture_height, 1};
        dkCmdBufCopyBufferToImage(commands, &source_texture, &view, &rect, 0);
        dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_Image);
        DkSampler sampler;
        dkSamplerDefaults(&sampler);
        sampler.wrapMode[0] = wrap_mode(draw.texture_address & 15);
        sampler.wrapMode[1] = wrap_mode((draw.texture_address >> 8) & 15);
        sampler.minFilter = ((draw.texture_filter >> 16) & 255) == 1 ? DkFilter_Nearest : DkFilter_Linear;
        sampler.magFilter = ((draw.texture_filter >> 24) & 15) == 1 ? DkFilter_Nearest : DkFilter_Linear;
        dkImageDescriptorInitialize((DkImageDescriptor *)(cpu + 3840), &view, false, false);
        dkSamplerDescriptorInitialize((DkSamplerDescriptor *)(cpu + 3872), &sampler);
        dkCmdBufBindImageDescriptorSet(commands, gpu + 3840, 1);
        dkCmdBufBindSamplerDescriptorSet(commands, gpu + 3872, 1);
        dkCmdBufBindTexture(commands, DkStage_Fragment, 2, dkMakeTextureHandle(0, 0));
    }
    DkImageView target, ztarget;
    dkImageViewDefaults(&target, &color);
    dkImageViewDefaults(&ztarget, &depth);
    dkCmdBufBindRenderTarget(commands, &target, &ztarget);
    const DkViewport viewport = {0, 0, draw.width, draw.height, 0, 1};
    const DkScissor full = {0, 0, draw.width, draw.height};
    dkCmdBufSetViewports(commands, 0, &viewport, 1);
    dkCmdBufSetScissors(commands, 0, &full, 1);
    dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 48.0f/255, 32.0f/255, 16.0f/255, 1);
    dkCmdBufClearDepthStencil(commands, true, 1.0f, 0, 0);
    DkScissor scissor = {draw.scissor[0], draw.scissor[1], draw.scissor[2], draw.scissor[3]};
    dkCmdBufSetScissors(commands, 0, &scissor, 1);
    const DkShader *shaders[] = {&vertex, &fragment};
    dkCmdBufBindShaders(commands, DkStageFlag_GraphicsMask, shaders, 2);
    dkCmdBufBindUniformBuffer(commands, DkStage_Vertex, 0, gpu, 256);
    dkCmdBufBindUniformBuffer(commands, DkStage_Vertex, 6, gpu + 768, sizeof draw.vp_constants);
    if (lbytes)
        dkCmdBufBindUniformBuffer(commands, DkStage_Vertex, 7, gpu + 4096, lbytes);
    dkCmdBufBindUniformBuffer(commands, DkStage_Fragment, 1, gpu + 256, 512);
    DkVtxAttribState attrs[SCRAP_DRAW_ATTRS] = {0};
    for (unsigned i = 0; i < SCRAP_DRAW_ATTRS; ++i) {
        attrs[i].offset = i * 16;
        attrs[i].size = DkVtxAttribSize_4x32;
        attrs[i].type = DkVtxAttribType_Float;
    }
    const DkVtxBufferState vstate = {VERTEX_STRIDE, 0};
    dkCmdBufBindVtxAttribState(commands, attrs, SCRAP_DRAW_ATTRS);
    dkCmdBufBindVtxBufferState(commands, &vstate, 1);
    dkCmdBufBindVtxBuffer(commands, 0, gpu + vertices_at, vbytes);
    dkCmdBufBindIdxBuffer(commands, DkIdxFormat_Uint32, gpu + vertices_at + vbytes);
    apply_state(commands, &draw);
    DkPrimitive primitive = draw.primitive == 5 ? DkPrimitive_Triangles :
        draw.primitive == 6 ? DkPrimitive_TriangleStrip : DkPrimitive_TriangleFan;
    dkCmdBufDrawIndexed(commands, primitive, draw.index_count, 1, 0, 0, 0);
    dkCmdBufBarrier(commands, DkBarrier_Full, 0);
    const DkCopyBuf download = {.addr = gpu + out_at};
    const DkImageRect rect = {0, 0, 0, draw.width, draw.height, 1};
    dkCmdBufCopyImageToBuffer(commands, &target, &rect, &download, 0);
    fputs("Submitting indexed draw\n", log);
    uint64_t start = armGetSystemTick();
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(commands));
    dkQueueWaitIdle(queue);
    fprintf(log, "submit + wait + readback: %llu us, %u bytes in GPU blocks\n",
        (unsigned long long)(armTicksToNs(armGetSystemTick() - start) / 1000),
        dkMemBlockGetSize(data) + dkMemBlockGetSize(code) + dkMemBlockGetSize(cmd_mem) +
        dkMemBlockGetSize(color_mem) + dkMemBlockGetSize(depth_mem) +
        (tex_mem ? dkMemBlockGetSize(tex_mem) : 0));
    unsigned changed = 0;
    const uint32_t *output = (const uint32_t *)(cpu + out_at);
    for (uint32_t i = 0; i < pixels; ++i) changed += output[i] != background;
    fprintf(log, "%u/%u pixels differ from the clear color\n", changed, pixels);
    FILE *image = fopen(DIR "nv2a-replay.argb", "wb");
    if (image) {
        uint32_t *copy = malloc(pixels * 4);
        if (copy) memcpy(copy, output, pixels * 4);
        int wrote = copy && fwrite(copy, 4, pixels, image) == pixels;
        free(copy);
        if (fclose(image) == 0 && wrote) result = changed ? 0 : 4;
    }

cleanup:
    if (queue) dkQueueDestroy(queue);
    if (commands) dkCmdBufDestroy(commands);
    if (tex_mem) dkMemBlockDestroy(tex_mem);
    if (depth_mem) dkMemBlockDestroy(depth_mem);
    if (color_mem) dkMemBlockDestroy(color_mem);
    if (cmd_mem) dkMemBlockDestroy(cmd_mem);
    if (code) dkMemBlockDestroy(code);
    if (data) dkMemBlockDestroy(data);
    dkDeviceDestroy(device);
    return result;
}

int main(void)
{
    FILE *log = fopen(DIR "nv2a-replay.log", "w");
    if (!log) return 1;
    setvbuf(log, NULL, _IONBF, 0);
    FILE *source = fopen(DIR "nv2a-replay.bin", "rb");
    int result = 1;
    if (source) {
        result = replay(log, source);
        fclose(source);
    }
    fprintf(log, "Replay exit=%d\n", result);
    fclose(log);
    return result;
}
