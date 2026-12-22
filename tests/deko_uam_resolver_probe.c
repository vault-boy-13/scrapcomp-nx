/* Isolated on-device proof for the production RAM/SD resolver. It launches no game. */
#include "../src/platform/switch/nv2a_deko_uam.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>

#define DIR "sdmc:/switch/uam-nvpc-probe"
#define DISK DIR "/cache"
static enum { RAM_ONLY, COLD, WARM, REPAIR, VERSION, ENOSPC_MODE } mode;

bool scrap_uam_test_fail_payload_write(void) { return mode == ENOSPC_MODE; }

static bool read_mode(void)
{
    FILE *f = fopen(DIR "/disk-mode.txt", "rb");
    if (!f) return true;
    char line[16] = {0};
    bool ok = fgets(line, sizeof line, f) != NULL;
    if (fclose(f) != 0 || !ok) return false;
    line[strcspn(line, "\r\n")] = 0;
    const char *names[] = {"ram", "cold", "warm", "repair", "version", "enospc"};
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i)
        if (!strcmp(line, names[i])) { mode = i; return true; }
    return false;
}

static bool check_stats(DekoUamStats s)
{
    if (!mode) return s.stage_compiles == 3 && s.stage_reads == 0;
    if (s.stage_reads != 3 || s.stage_io || !s.stage_ram) return false;
    switch (mode) {
    case COLD: return s.stage_compiles == 3 && s.stage_disk == 0 &&
                      s.stage_writes == 3 && s.pair_compile == 2 && !s.stage_invalid;
    case WARM: return s.stage_compiles == 0 && s.stage_disk == 3 &&
                      !s.stage_writes && s.pair_disk == 2 && !s.stage_invalid;
    case REPAIR:
    case VERSION: return s.stage_compiles == 1 && s.stage_disk == 2 &&
                         s.stage_writes == 1 && s.pair_disk == 1 && s.stage_invalid == 1;
    case ENOSPC_MODE: return s.stage_compiles == 3 && s.stage_disk == 0 &&
                             !s.stage_writes && s.stage_write_errors == 3 && s.pair_compile == 2;
    default: return false;
    }
}
enum { W = 128, H = 128, FRAME = W * H * 4, COMMAND_BYTES = 16 * 1024, CODE = 1024 * 1024 };

static const char *check_error;
#define CHECK(b) do { if (!(b)) { check_error = #b; goto end; } } while (0)

static uint64_t id(const ScrapNvpc *r)
{
    return scrap_nv2a_shader_id(&r->pixel, r->xform, r->vertex, r->start, r->slots);
}

static const Program *hit(DekoUamCache *c, uint64_t key, const ScrapNvpc *r)
{
    return deko_uam_find(c, key, &r->pixel, r->xform, r->vertex, r->start, r->slots);
}

static DkMemBlock mem(DkDevice device, uint32_t size, uint32_t flags)
{
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, device, (size + DK_MEMBLOCK_ALIGNMENT - 1) & ~(DK_MEMBLOCK_ALIGNMENT - 1));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}

static bool frame(const uint8_t *p, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fprintf(f, "P6\n128 128\n255\n") > 0;
    unsigned pink = 0, blue = 0;
    for (unsigned y = 0; y < H && ok; ++y) {
        uint8_t row[W * 3];
        for (unsigned x = 0; x < W; ++x) {
            uint32_t color;
            memcpy(&color, p + 4*(y*W+x), 4);
            pink += color == 0xffff00ffu;
            blue += color == 0xffff0000u;
            memcpy(row + 3*x, p + 4*(y*W+x), 3);
        }
        ok = fwrite(row, 1, sizeof row, f) == sizeof row;
    }
    fprintf(stderr, "pixels pink=%u blue=%u\n", pink, blue);
    return fclose(f) == 0 && ok && pink == 3528u && blue == 12856u;
}

static void record_draw(DkCmdBuf cmd, DkMemBlock input, const Program *p,
                        const DkImageView *target, DkGpuAddr dst)
{
    const DkViewport vp = {0, 0, W, H, 0, 1};
    const DkScissor sc = {0, 0, W, H};
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    DkColorState color;
    dkColorStateDefaults(&color);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    const DkShader *stages[] = {p->vertex, p->fragment};
    dkCmdBufBarrier(cmd, DkBarrier_Primitives, DkInvalidateFlags_Shader);
    dkCmdBufBindRenderTarget(cmd, target, NULL);
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0, 0, 1, 1);
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, stages, 2);
    dkCmdBufBindRasterizerState(cmd, &rs);
    dkCmdBufBindColorState(cmd, &color);
    dkCmdBufBindColorWriteState(cmd, &cw);

    DkVtxAttribState attributes[16] = {0};
    for (unsigned i = 0; i < 16; ++i) {
        attributes[i].offset = 16 * i;
        attributes[i].size = DkVtxAttribSize_4x32;
        attributes[i].type = DkVtxAttribType_Float;
    }
    const DkVtxBufferState vtx = {16 * 16, 0};
    DkGpuAddr gpu = dkMemBlockGetGpuAddr(input);
    dkCmdBufBindVtxAttribState(cmd, attributes, 16);
    dkCmdBufBindVtxBufferState(cmd, &vtx, 1);
    dkCmdBufBindVtxBuffer(cmd, 0, gpu, 0x300);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, gpu + 0x300, 256);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 7, gpu + 0x600, 1536);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, gpu + 0x400, 512);
    dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
    dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
    const DkImageRect rect = {.width = W, .height = H, .depth = 1};
    const DkCopyBuf read = {.addr = dst};
    dkCmdBufCopyImageToBuffer(cmd, target, &rect, &read, 0);
}

static void make_inputs(DkMemBlock input)
{
    uint8_t *cpu = dkMemBlockGetCpuAddr(input);
    memset(cpu, 0, DK_MEMBLOCK_ALIGNMENT);
    float attrs[3][16][4] = {0};
    const float xy[3][2] = {{64, 22.375f}, {22.375f, 105.625f}, {105.625f, 105.625f}};
    for (unsigned i = 0; i < 3; ++i) {
        attrs[i][0][0] = xy[i][0];
        attrs[i][0][1] = xy[i][1];
        attrs[i][0][2] = 0.25f;
        attrs[i][0][3] = 1;
        attrs[i][3][0] = attrs[i][3][2] = attrs[i][3][3] = 1;
    }
    memcpy(cpu, attrs, sizeof attrs);
    const float surf[4] = {2.f/W, 2.f/H, 1, 0};
    const float aa[2] = {1, 1};
    const int32_t alpha_always = 0x207;
    memcpy(cpu + 0x300, surf, sizeof surf);
    memcpy(cpu + 0x300 + 96, aa, sizeof aa);
    memcpy(cpu + 0x400 + 368, &alpha_always, sizeof alpha_always);
}

static void gpu_message(void *user, const char *context, DkResult result, const char *message)
{
    (void)user;
    fprintf(stderr, "deko result=%d %s: %s\n", result, context, message);
}

static int run(void)
{
    DekoUamCache *cache = NULL;
    DkDevice device = NULL;
    DkQueue queue = NULL;
    DkCmdBuf cmd = NULL;
    DkMemBlock code = NULL, input = NULL, color = NULL, commands = NULL, read = NULL;
    uint32_t cursor = 0;
    bool pass = false, stable = false;
    ScrapNvpc raw = {.magic = SCRAP_NVPC_MAGIC};
    uint32_t regs[0x1e80 / 4] = {0};
    regs[0x288/4] = 4;
    regs[0x28c/4] = 0x1400;
    scrap_nv2a_pixel_key(regs, &raw.pixel);
    uint64_t key = id(&raw);

    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = gpu_message;
    CHECK((device = dkDeviceCreate(&dm)));
    code = mem(device, CODE, DkMemBlockFlags_CpuUncached |
                             DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
    commands = mem(device, 2*COMMAND_BYTES, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    read = mem(device, 2*FRAME, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
    input = mem(device, DK_MEMBLOCK_ALIGNMENT, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    CHECK(code && commands && read && input);
    make_inputs(input);

    const DekoUamMiss details = {0};
    const char *disk = mode ? DISK : NULL;
    fprintf(stderr, "disk mode=%u build=%s\n", mode, deko_uam_cache_build());
    CHECK(hit(cache, key, &raw) == NULL);
    const Program *p = deko_uam_resolve(&cache, code, CODE, &cursor, key, &raw, &details, DIR, disk);
    CHECK(p && cursor && p->const_rows == 192 && p->inputs == UINT16_MAX && !p->fragment_no_alpha);
    uint32_t first_size = cursor;
    uint8_t first_hash[SHA256_HASH_SIZE], saved_hash[SHA256_HASH_SIZE];
    const void *code_bytes = dkMemBlockGetCpuAddr(code);
    sha256CalculateHash(first_hash, code_bytes, first_size);
    CHECK(hit(cache, key, &raw) == p && cursor == first_size);

    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, device);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = W;
    lm.dimensions[1] = H;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    color = mem(device, dkImageLayoutGetSize(&layout), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    CHECK(color);
    DkImage image;
    dkImageInitialize(&image, &layout, color, 0);
    DkImageView view;
    dkImageViewDefaults(&view, &image);

    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, device);
    cmd = dkCmdBufCreate(&cm);
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, device);
    qm.flags = DkQueueFlags_Graphics;
    queue = dkQueueCreate(&qm);
    CHECK(cmd && queue);
    DkGpuAddr read_gpu = dkMemBlockGetGpuAddr(read);
    dkCmdBufAddMemory(cmd, commands, 0, COMMAND_BYTES);
    record_draw(cmd, input, p, &view, read_gpu);
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmd));
    DkFence first;
    dkQueueSignalFence(queue, &first, false);
    dkQueueFlush(queue);

    /* Append another fragment while the first list owns p and the first code
     * range. The same VS must be reused, even though the program ID changes. */
    ScrapNvpc second = raw;
    second.pixel.final0 = 5;
    const uint64_t second_key = id(&second);
    CHECK(second_key != key && hit(cache, second_key, &second) == NULL);
    const Program *q = deko_uam_resolve(&cache, code, CODE, &cursor, second_key, &second, &details, DIR, disk);
    CHECK(q && q != p && q->vertex == p->vertex && q->fragment != p->fragment && cursor > first_size);
    CHECK(hit(cache, key, &second) == NULL); /* deliberately colliding ID, different exact state */
    CHECK(hit(cache, key, &raw) == p && hit(cache, second_key, &second) == q);
    sha256CalculateHash(saved_hash, code_bytes, first_size);
    stable = !memcmp(first_hash, saved_hash, sizeof first_hash);
    CHECK(stable);
    CHECK(check_stats(deko_uam_stats(cache)));
    const DekoUamStats before = deko_uam_stats(cache);
    for (unsigned i = 0; i < 128; ++i) CHECK(hit(cache, key, &raw) == p);
    const DekoUamStats after = deko_uam_stats(cache);
    CHECK(after.pair_ram == before.pair_ram + 128 && after.stage_reads == before.stage_reads &&
          after.stage_writes == before.stage_writes && after.stage_compiles == before.stage_compiles);

    uint32_t committed = cursor;
    ScrapNvpc bad = raw;
    bad.pixel.shader_program = 3; /* cube shader must not use legacy zero fallback */
    CHECK(!deko_uam_resolve(&cache, code, CODE, &cursor, id(&bad), &bad, &details, DIR, disk));
    CHECK(!hit(cache, id(&bad), &bad) && cursor == committed);
    bad.pixel.shader_program = 1;
    CHECK(!deko_uam_resolve(&cache, code, cursor, &cursor, id(&bad), &bad, &details, DIR, disk));
    CHECK(!hit(cache, id(&bad), &bad) && cursor == committed);

    CHECK(dkFenceWait(&first, -1) == DkResult_Success);
    dkCmdBufClear(cmd);
    dkCmdBufAddMemory(cmd, commands, COMMAND_BYTES, COMMAND_BYTES);
    record_draw(cmd, input, hit(cache, key, &raw), &view, read_gpu + FRAME);
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmd));
    dkQueueWaitIdle(queue);
    CHECK(!dkQueueIsInErrorState(queue));
    const uint8_t *pixels = dkMemBlockGetCpuAddr(read);
    CHECK(!memcmp(pixels, pixels + FRAME, FRAME));
    CHECK(frame(pixels, DIR "/resolver-cold.ppm") && frame(pixels + FRAME, DIR "/resolver-warm.ppm"));
    pass = true;
end:
    if (queue) {
        dkQueueWaitIdle(queue);
        dkQueueDestroy(queue);
    }
    if (cmd) dkCmdBufDestroy(cmd);
    deko_uam_destroy(cache);
    if (input) dkMemBlockDestroy(input);
    if (read) dkMemBlockDestroy(read);
    if (color) dkMemBlockDestroy(color);
    if (commands) dkMemBlockDestroy(commands);
    if (code) dkMemBlockDestroy(code);
    if (device) dkDeviceDestroy(device);
    fprintf(stderr, "result pass=%u stable_code=%u failure=%s\n", pass, stable, check_error ? check_error : "none");
    return pass ? 0 : 4;
}

int main(void)
{
    if (!freopen(DIR "/report.log", "w", stderr)) return 3;
    setvbuf(stderr, NULL, _IONBF, 0);
    int status = read_mode() ? run() : 5;
    fprintf(stderr, "end status=%d\n", status);
    return status;
}
