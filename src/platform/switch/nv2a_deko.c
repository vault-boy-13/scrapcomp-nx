/* Live NV2A renderer. Shader binaries are compiled locally from NVPC records. */
#include "nv2a_deko.h"
#include "nv2a_deko_cache.h"
#include "../../runtime/nv2a_deko_shader.h"
#include "gl_lighting.h"
#include "gl_vsh.h"
#include "nv2a_backend.h"
#include "xbox_memory_layout.h"
#include <arm_neon.h>
#include <deko3d.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#define SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-shaders.bin"
#define USAGE_SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-shaders-usage.bin"
#define NO_ALPHA_SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-fragments-no-alpha.bin"
#define MISSED_FILE "sdmc:/switch/scrapcomp-nx/diag/deko-missing.nvpc"
enum {
    SCREEN_W = 1280, SCREEN_H = 720, ARENA_BYTES = 32 * 1024 * 1024,
    COMMAND_BYTES = 512 * 1024, CODE_BYTES = 8 * 1024 * 1024, IN_FLIGHT = 3,
    MAX_SURFACES = 192, MAX_PROGRAMS = 4096, MAX_TEXTURES = 512,
    TEXTURE_BUDGET = 80 * 1024 * 1024,
};

typedef struct {
    DkImage image;
    DkMemBlock memory;
    DkImageFormat format;
    uint32_t width, height, size;
} Image;
typedef struct {
    Image image;
    uint32_t va;
} Target;
typedef struct {
    Target items[MAX_SURFACES];
    unsigned count;
} TargetList;
typedef struct {
    uint64_t id;
    DkShader vertex, fragment;
    const DkShader *fragment_no_alpha;
    uint16_t inputs, const_rows;
} Program;
typedef struct {
    float surf[4], matrix[16], offset[4], aa[2];
    int32_t transform;
    float snap_y;
    float fixed_fog[NV2A_FIXED_FOG_ROWS][4];
} VertexUniforms;
typedef struct {
    float scale[4][4], c0[8][4], c1[8][4], fc0[4], fc1[4], fog[4];
    int32_t alpha_func;
    float alpha_ref, padding[2];
    float bump[4][4], bump_lum[4][4];
} FragmentUniforms;
typedef struct {
    Image image;
    Nv2aTexture source;
    uint32_t last_draw, checked_frame, hash;
} CachedTexture;
typedef struct {
    Image *image;
    Nv2aTexture source;
    uint32_t bytes, filter;
    bool upload, render_target, feedback, compressed;
} TextureStage;

static Nv2aBackend deko_backend;
static DkDevice device;
static DkQueue queue;
static DkCmdBuf commands;
static DkSwapchain swapchain;
static DkMemBlock arena, command_memory, code;
static uint8_t *arena_cpu;
static DkGpuAddr arena_gpu;
static DkVtxAttribState vertex_attributes[NV2A_RAW_ATTRS];
enum { VERTEX_STRIDE = NV2A_RAW_ATTRS * 16, VP_CONSTANTS = 192 };
enum { VP_CONSTANT_BYTES = VP_CONSTANTS * 4 * sizeof(float) };
static struct {
    uint8_t data[VP_CONSTANT_BYTES];
    uint32_t size, padded;
    DkGpuAddr address;
    bool valid;
} vertex_constants;
static const DkVtxBufferState vertex_buffer = {VERTEX_STRIDE, 0};
static DkFence pending[IN_FLIGHT];
static bool in_flight[IN_FLIGHT];
static unsigned geometry_used[IN_FLIGHT];
static DkMemBlock geometry_memory;
static DkGpuAddr geometry_gpu;
static GeometryCache geometry;
static struct {
    uint64_t bound_hits, vertex_hits, vertex_bytes;
} geometry_stats;
static unsigned slice;
static uint32_t cursor, recorded;
static Image scanout[2], video;
static TargetList colors, depths;
static Image feedback_images[4];
static CachedTexture textures[MAX_TEXTURES];
enum { TEXTURE_HINT_BITS = 8 };
static CachedTexture *texture_hints[1u << TEXTURE_HINT_BITS];
static uint32_t texture_bytes;
static Image *last_color;
static uint32_t last_aa_x = 1, last_aa_y = 1;
static struct {
    uint32_t format, horizontal, vertical;
} last_clear;
static Program programs[MAX_PROGRAMS];
static unsigned program_count, drawn, flips, seen_video;
static unsigned submissions, texture_uploads, no_alpha_draws;
static uint64_t wait_ticks, uploaded_bytes;
enum { FRAME_TIMING_CAPACITY = 1024 };
typedef struct {
    uint64_t ticks, fence_ticks;
    uint32_t sequence, draws, submits;
    uint16_t width, height;
} FrameTiming;
_Static_assert(sizeof(FrameTiming) == 32, "Frame timing record layout");
/* Kept in RAM for the host runner. Publish only after writing the entry. */
static volatile struct {
    uint32_t latest, no_alpha_draws;
    FrameTiming records[FRAME_TIMING_CAPACITY];
} deko_frame_timings;
static unsigned dump_interval;
static bool trace_transfers;
static unsigned sync_io_after;
static bool decode_bc;
static bool profile_render, reuse_state, compact_vertices;
static const Program *bound_program;
static const DkShader *bound_fragment;
static DkGpuAddr bound_color, bound_depth;
static bool bound_layout;
typedef struct {
    uint32_t write_mask, blend_enable, blend_op, blend_src, blend_dst, blend_color;
} DrawColorState;
static DrawColorState bound_draw_color;
static bool bound_draw_color_valid;
enum { DRAW_INPUT_USAGE = 1, DRAW_REUSE_BINDINGS = 2, DRAW_UINT16 = 4,
       DRAW_FUSED_INDICES = 8, DRAW_REPACK_NATIVE = 16, DRAW_SHORT3_BOUNDS = 32,
       DRAW_GPU_CLIP_SHORT3 = 128, DRAW_CACHE_BOUNDS = 256,
       DRAW_RESIDENT_VERTICES = 512 };
static unsigned draw_optimizations;
static bool usage_shader_library;
static struct {
    DkVtxAttribState attributes[NV2A_RAW_ATTRS];
    DkVtxBufferState buffers[2 + NV2A_RAW_NATIVE_STREAMS];
    unsigned buffer_count;
    bool valid;
} compact_binding;
static struct {
    float values[NV2A_RAW_ATTRS][4];
    DkGpuAddr gpu;
    bool valid;
} current_attributes;
typedef struct {
    const Image *image;
    uint32_t addr_u, addr_v, filter, pitch, width, height;
} TextureBindingKey;
static struct {
    TextureBindingKey keys[4];
    float scale[4][4];
    bool valid;
} texture_binding;
static struct {
    uint64_t omitted_attributes, saved_uniform_bytes, saved_descriptor_bytes;
    uint64_t saved_index_bytes, layout_reuse, saved_current_bytes, vertex_bytes;
} optimization_stats;
static uint64_t draw_ticks, acquire_ticks, recording_ticks;
static unsigned program_binds, target_binds, native_vertex_draws;
static uint64_t last_presentation;
static unsigned frame_intervals[1001], interval_count;

/* One request ID per capture. The hot path writes only to a bounded
 * in-memory array; SD output starts after the last captured frame. */
#define ORBIT_TRACE_DIR "sdmc:/switch/scrapcomp-nx/diag/"
enum { ORBIT_TRACE_FRAMES = 5, ORBIT_TRACE_ROWS = 8192 };
typedef struct {
    uint64_t end_tick, index_ticks, cull_ticks, raw_ticks, texture_ticks;
    uint64_t vertex_ticks, index_upload_ticks, draw_ticks, index_hash;
    uint32_t frame, culled, primitive, first_vertex, vertices, indices, prefetched;
    uint32_t color, depth, blend, depth_test, stencil, program, xform;
    uint32_t attr_mask, native_mask, native_bytes, packed_bytes, index_bytes, vp_start;
    uint32_t offsets[16], formats[16];
} OrbitTraceRow;
_Static_assert(sizeof(OrbitTraceRow) == 280, "Orbit trace record layout");
static struct {
    OrbitTraceRow *rows;
    unsigned request, first_frame, count, mode;
    bool enabled;
} orbit_trace;

static void orbit_trace_draw(const Nv2aRawBatch *batch, bool culled,
                             uint64_t end, uint64_t texture, uint64_t vertex,
                             uint64_t index_upload, uint64_t draw,
                             uint32_t packed_bytes, uint32_t index_bytes)
{
    if (orbit_trace.count == ORBIT_TRACE_ROWS)
        return;

    const uint32_t *r = batch->regs;
    OrbitTraceRow *row = &orbit_trace.rows[orbit_trace.count++];
    *row = (OrbitTraceRow) {
        .end_tick = end, .index_ticks = batch->trace_index_ticks,
        .cull_ticks = batch->trace_cull_ticks, .raw_ticks = batch->trace_raw_ticks,
        .texture_ticks = texture, .vertex_ticks = vertex,
        .index_upload_ticks = index_upload, .draw_ticks = draw,
        .frame = flips, .culled = culled, .primitive = batch->prim,
        .first_vertex = batch->first_vertex, .vertices = batch->vertex_count,
        .indices = batch->index_count, .prefetched = batch->trace_prefetched_indices,
        .color = r[0x0210 / 4], .depth = r[0x0214 / 4],
        .blend = r[0x0304 / 4], .depth_test = r[0x030c / 4],
        .stencil = r[0x032c / 4], .program = r[0x1e70 / 4], .xform = batch->xform,
        .attr_mask = batch->attr_present, .native_mask = batch->attr_native,
        .native_bytes = batch->native_vertex_bytes, .packed_bytes = packed_bytes,
        .index_bytes = index_bytes, .vp_start = batch->vp_start,
    };
    memcpy(row->offsets, r + 0x1720 / 4, sizeof row->offsets);
    memcpy(row->formats, r + 0x1760 / 4, sizeof row->formats);
    if (!culled) {
        uint64_t hash = UINT64_C(14695981039346656037);
        for (uint32_t i = 0; i < batch->index_count; ++i)
            hash = (hash ^ (batch->indices[i] - batch->index_base)) * UINT64_C(1099511628211);
        row->index_hash = hash;
    }
}

static void orbit_trace_culled(const Nv2aRawBatch *batch)
{
    orbit_trace_draw(batch, true, armGetSystemTick(), 0, 0, 0, 0, 0, 0);
}

static void orbit_trace_flip(void)
{
    if (!orbit_trace.enabled) return;
    if (deko_backend.flags & NV2A_BACKEND_RAW_TRACE) {
        if (flips - orbit_trace.first_frame < ORBIT_TRACE_FRAMES &&
            orbit_trace.count < ORBIT_TRACE_ROWS)
            return;
        deko_backend.flags &= ~NV2A_BACKEND_RAW_TRACE;
        char path[128];
        snprintf(path, sizeof path, ORBIT_TRACE_DIR "orbit-draw-%u.bin", orbit_trace.request);
        FILE *file = fopen(path, "wb");
        if (file) {
            uint32_t header[] = {0x3154524fu, sizeof *orbit_trace.rows, orbit_trace.count,
                                 orbit_trace.mode, flips - orbit_trace.first_frame};
            int written = fwrite(header, sizeof header, 1, file) == 1 &&
                          fwrite(orbit_trace.rows, sizeof *orbit_trace.rows,
                                 orbit_trace.count, file) == orbit_trace.count;
            if (fclose(file) || !written)
                fprintf(stderr, "[ORBIT-TRACE] incomplete capture %u\n", orbit_trace.request);
        } else {
            perror(path);
        }
        free(orbit_trace.rows);
        orbit_trace.rows = NULL;
        return;
    }
    if (flips % 8) return;
    FILE *file = fopen(ORBIT_TRACE_DIR "orbit-draw.request", "r");
    if (!file) return;
    unsigned request;
    int count = fscanf(file, "%u", &request);
    fclose(file);
    if (count != 1 || !request || request == orbit_trace.request) return;
    orbit_trace.rows = malloc(sizeof *orbit_trace.rows * ORBIT_TRACE_ROWS);
    if (!orbit_trace.rows) {
        fprintf(stderr, "[ORBIT-TRACE] unable to allocate trace buffer\n");
        orbit_trace.request = request;
        return;
    }
    orbit_trace.request = request;
    orbit_trace.first_frame = flips;
    orbit_trace.count = 0;
    orbit_trace.mode = draw_optimizations;
    deko_backend.flags |= NV2A_BACKEND_RAW_TRACE;
}

extern void nv2a_host_frame_presented(uint32_t width, uint32_t height);

static _Noreturn void fail(const char *reason, uint32_t value)
{
    fprintf(stderr, "[DEKO3D] %s (0x%08" PRIx32 ", draws=%u flips=%u)\n", reason, value, drawn, flips);
    exit(83);
}

static void gpu_error(void *unused, const char *operation, DkResult result, const char *message)
{
    (void)unused;
    fprintf(stderr, "[DEKO3D] %s (%d): %s\n", operation, result, message);
    if (result != DkResult_Success) exit(83);
}

static uint32_t align_up(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1) & ~(alignment - 1);
}

static DkMemBlock memory(uint32_t size, uint32_t flags)
{
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, align_up(size, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = flags;
    DkMemBlock mem = dkMemBlockCreate(&maker);
    if (!mem) fail("allocation failed", size);
    return mem;
}

static Image make_image(uint32_t w, uint32_t h, DkImageFormat format, uint32_t flags)
{
    DkImageLayoutMaker maker;
    dkImageLayoutMakerDefaults(&maker, device);
    maker.format = format;
    maker.flags = flags;
    maker.dimensions[0] = w;
    maker.dimensions[1] = h;
    /* In deko3d 0.5.0 the level-0 allocation can shrink the height
     * selected from 1.5 times the block rows. The copy engine still uses
     * the unshrunk height. Give both paths the same tile height. */
    bool bc = format == DkImageFormat_RGBA_BC1 || format == DkImageFormat_RGBA_BC2 ||
              format == DkImageFormat_RGBA_BC3;
    uint32_t rows = bc ? (h + 3) / 4 : h;
    uint32_t gobs = (rows + rows / 2 + 7) / 8;
    unsigned tile = DkTileSize_OneGob;
    while (tile < DkTileSize_SixteenGobs && (2u << tile) <= gobs) ++tile;
    unsigned preferred = tile;
    while (tile && (4u << tile) >= rows) --tile;
    if (tile != preferred) {
        maker.flags |= DkImageFlags_CustomTileSize;
        maker.tileSize = (DkTileSize)tile;
    }
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &maker);
    Image image = {.format = format, .width = w, .height = h};
    image.size = align_up(dkImageLayoutGetSize(&layout), DK_MEMBLOCK_ALIGNMENT);
    image.memory = memory(image.size, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    dkImageInitialize(&image.image, &layout, image.memory, 0);
    return image;
}

static void wait_slice(unsigned i)
{
    if (!in_flight[i]) return;
    uint64_t before = armGetSystemTick();
    if (dkFenceWait(&pending[i], -1) != DkResult_Success)
        fail("queue fence failed", i);
    wait_ticks += armGetSystemTick() - before;
    in_flight[i] = false;
    geometry_used[i] = 0;
}

static void submit(void)
{
    if (!recorded) return;
    if (compact_vertices && cursor &&
        dkMemBlockFlushCpuCache(arena, slice * ARENA_BYTES, cursor) != DkResult_Success)
        fail("upload cache flush failed", cursor);
    for (unsigned remaining = geometry_used[slice]; remaining; remaining &= remaining - 1) {
        unsigned i = __builtin_ctz(remaining);
        GeometryBank *bank = &geometry.banks[i];
        uint32_t size = bank->used - bank->flushed;
        if (size && dkMemBlockFlushCpuCache(geometry_memory, i * GEOMETRY_BANK_BYTES +
                                          bank->flushed, size) != DkResult_Success)
            fail("geometry cache flush failed", i);
        bank->flushed = bank->used;
    }
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(commands));
    dkQueueSignalFence(queue, &pending[slice], false);
    dkQueueFlush(queue);
    in_flight[slice] = true;
    ++submissions;
    slice = (slice + 1) % IN_FLIGHT;
    wait_slice(slice);
    dkCmdBufClear(commands);
    dkCmdBufAddMemory(commands, command_memory, slice * COMMAND_BYTES, COMMAND_BYTES);
    cursor = recorded = 0;
    bound_program = NULL;
    bound_fragment = NULL;
    bound_color = bound_depth = 0;
    bound_layout = false;
    bound_draw_color_valid = false;
    compact_binding.valid = current_attributes.valid = texture_binding.valid = false;
    vertex_constants.valid = false;
}

static void drain(void)
{
    submit();
    for (unsigned i = 0; i < IN_FLIGHT; ++i) wait_slice(i);
}

static void reserve(uint64_t bytes)
{
    if (bytes > ARENA_BYTES) fail("draw exceeds upload arena", (uint32_t)bytes);
    if (cursor + bytes > ARENA_BYTES || recorded >= 256) submit();
    ++recorded;
}

static DkGpuAddr upload(uint32_t bytes, uint32_t alignment, void **out)
{
    cursor = align_up(cursor, alignment);
    if (bytes > ARENA_BYTES - cursor) fail("upload arena overflow", bytes);
    uint32_t offset = slice * ARENA_BYTES + cursor;
    *out = arena_cpu + offset;
    cursor += bytes;
    return arena_gpu + offset;
}

static DkGpuAddr upload_uniform(const void *data, uint32_t data_size, uint32_t padded)
{
    void *dst;
    DkGpuAddr address = upload(padded, DK_UNIFORM_BUF_ALIGNMENT, &dst);
    if (data_size) memcpy(dst, data, data_size);
    if (data_size < padded) memset((uint8_t *)dst + data_size, 0, padded - data_size);
    return address;
}

static void uniform(DkStage stage, uint32_t binding, const void *data, uint32_t size)
{
    uint32_t padded = align_up(size, DK_UNIFORM_BUF_ALIGNMENT);
    DkGpuAddr address = upload_uniform(data, size, padded);
    dkCmdBufBindUniformBuffer(commands, stage, binding, address, padded);
}

static void bind_vertex_constants(const Nv2aRawBatch *batch, const Program *program)
{
    if (batch->vp_const_count > VP_CONSTANTS)
        fail("invalid vertex constant count", batch->vp_const_count);
    uint32_t rows = batch->vp_const_count;
    uint32_t buffer_rows = VP_CONSTANTS;
    if ((draw_optimizations & DRAW_INPUT_USAGE) && !nv2a_raw_batch_hook) {
        buffer_rows = program->const_rows;
        if (rows > buffer_rows) rows = buffer_rows;
    }
    uint32_t size = rows * 4 * sizeof(float);
    uint32_t padded = align_up(buffer_rows * 4 * sizeof(float), DK_UNIFORM_BUF_ALIGNMENT);
    const void *data = batch->vp_consts;
    /* A command list may share earlier immutable uploads in the same arena slice. */
    if (!vertex_constants.valid || vertex_constants.size != size ||
        vertex_constants.padded != padded ||
        (size && memcmp(vertex_constants.data, data, size))) {
        vertex_constants.address = upload_uniform(data, size, padded);
        if (profile_render) optimization_stats.saved_uniform_bytes += VP_CONSTANT_BYTES - padded;
        vertex_constants.padded = padded;
        if (size) memcpy(vertex_constants.data, data, size);
        vertex_constants.size = size;
        vertex_constants.valid = true;
    }
    dkCmdBufBindUniformBuffer(commands, DkStage_Vertex, 6, vertex_constants.address, padded);
}

static Image *find(TargetList *list, uint32_t va)
{
    for (unsigned i = 0; i < list->count; ++i)
        if (list->items[i].va == va) return &list->items[i].image;
    return NULL;
}

static void copy_pixels(Image *image, DkGpuAddr src)
{
    DkImageView view;
    dkImageViewDefaults(&view, &image->image);
    DkImageRect rect = {0, 0, 0, image->width, image->height, 1};
    DkCopyBuf buffer = {.addr = src};
    bool inspect = sync_io_after && flips >= sync_io_after;
    if (inspect)
        fprintf(stderr, "[DEKO3D DMA] upload flip=%u draw=%u src=%" PRIx64 " dst=%" PRIx64
                        " extent=%ux%u fmt=%u size=%u\n", flips, drawn, (uint64_t)src,
                (uint64_t)dkImageGetGpuAddr(&image->image), image->width, image->height,
                image->format, image->size);
    dkCmdBufBarrier(commands, DkBarrier_Full, 0);
    dkCmdBufCopyBufferToImage(commands, &buffer, &view, &rect, 0);
    dkCmdBufBarrier(commands, DkBarrier_Full, DkInvalidateFlags_Image);
    if (inspect) {
        drain();
        fprintf(stderr, "[DEKO3D DMA] upload complete\n");
    }
}

static Image *target_get(TargetList *list, uint32_t va, uint32_t w, uint32_t h, DkImageFormat format)
{
    Image *existing = find(list, va);
    if (existing && existing->format != format)
        fail("guest surface format changed at the same address", va);
    if (existing && existing->width >= w && existing->height >= h) return existing;
    if (!w || !h || w > 2048 || h > 2048) fail("invalid surface extent", va);
    bool color = list == &colors;
    Image replacement = make_image(w, h, format, DkImageFlags_UsageRender |
                                    (color ? DkImageFlags_Usage2DEngine : 0));
    if (existing) {
        if (!color) fail("depth surface expanded", va);
        reserve(0);
        DkImageView source, dest;
        dkImageViewDefaults(&source, &existing->image);
        dkImageViewDefaults(&dest, &replacement.image);
        DkImageRect overlap = {0, 0, 0, existing->width < w ? existing->width : w,
                                existing->height < h ? existing->height : h, 1};
        dkCmdBufBarrier(commands, DkBarrier_Full, 0);
        if (trace_transfers)
            fprintf(stderr, "[DEKO3D] grow color %08x %ux%u -> %ux%u\n",
                    va, existing->width, existing->height, w, h);
        dkCmdBufBlitImage(commands, &source, &overlap, &dest, &overlap, 0, 0);
        drain();
        dkMemBlockDestroy(existing->memory);
        *existing = replacement;
        return existing;
    }
    if (list->count == MAX_SURFACES) fail("surface table exhausted", va);
    Target *target = &list->items[list->count++];
    *target = (Target){replacement, va};
    return &target->image;
}

static void load_shader(FILE *file, DkShader *shader, uint32_t size, uint32_t *at)
{
    const uint32_t end = CODE_BYTES - DK_SHADER_CODE_UNUSABLE_SIZE;
    if (*at > end || size < 32 || size > end - *at ||
        align_up(size, DK_SHADER_CODE_ALIGNMENT) > end - *at)
        fail("invalid shader size or code arena exhausted", size);
    void *data = malloc(size);
    if (!data || fread(data, 1, size, file) != size || memcmp(data, "DKSH", 4))
        fail("invalid DKSH payload", size);
    memcpy((uint8_t *)dkMemBlockGetCpuAddr(code) + *at, data, size);
    free(data);
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, code, *at);
    dkShaderInitialize(shader, &maker);
    if (!dkShaderIsValid(shader)) fail("shader validation failed", *at);
    *at += align_up(size, DK_SHADER_CODE_ALIGNMENT);
}

static FILE *open_library(uint32_t *count)
{
    const char *path = usage_shader_library ? USAGE_SHADER_FILE : SHADER_FILE;
    FILE *file = fopen(path, "rb");
    if (!file) fail("cannot open deko3d shader library", 0);
    uint32_t header[2];
    const uint32_t magic = usage_shader_library ? 0x31554453 : 0x324b4453;
    if (fread(header, sizeof header, 1, file) != 1 || header[0] != magic ||
        !header[1] || header[1] > MAX_PROGRAMS) fail("invalid deko3d shader library", 0);
    *count = header[1];
    return file;
}

void scrap_deko_check_library(void)
{
    FILE *usage = fopen(USAGE_SHADER_FILE, "rb");
    if (usage) {
        uint32_t header[2];
        usage_shader_library = fread(header, sizeof header, 1, usage) == 1
                            && header[0] == 0x31554453 && header[1] && header[1] <= MAX_PROGRAMS;
        fclose(usage);
    }
    uint32_t count;
    fclose(open_library(&count));
}

static Program *find_program(uint64_t id)
{
    unsigned lo = 0, hi = program_count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (programs[mid].id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < program_count && programs[lo].id == id ? &programs[lo] : NULL;
}

static void load_no_alpha_fragments(uint32_t *at)
{
    FILE *file = fopen(NO_ALPHA_SHADER_FILE, "rb");
    if (!file) return;
    uint32_t header[2];
    if (fread(header, sizeof header, 1, file) != 1 || header[0] != 0x314f4453 ||
        !header[1] || header[1] > MAX_PROGRAMS)
        fail("invalid no-alpha shader directory", 0);
    DkShader *shaders = calloc(header[1], sizeof *shaders);
    if (!shaders) fail("no-alpha shader allocation failed", header[1]);
    unsigned remaining = MAX_PROGRAMS, matched = 0;
    for (unsigned i = 0; i < header[1]; ++i) {
        uint32_t group[2];
        if (fread(group, sizeof group, 1, file) != 1 || !group[0] || group[0] > remaining)
            fail("invalid no-alpha shader group", i);
        remaining -= group[0];
        for (unsigned j = 0; j < group[0]; ++j) {
            uint64_t id;
            if (fread(&id, sizeof id, 1, file) != 1) fail("truncated no-alpha shader group", i);
            Program *program = find_program(id);
            if (program) {
                if (program->fragment_no_alpha) fail("duplicate no-alpha shader", i);
                program->fragment_no_alpha = &shaders[i];
                ++matched;
            }
        }
        load_shader(file, &shaders[i], group[1], at);
    }
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) fail("invalid no-alpha shader tail", 0);
    fprintf(stderr, "[DEKO3D] no-alpha fragments for %u/%u programs\n", matched, program_count);
}

static void load_programs(void)
{
    uint32_t count;
    FILE *file = open_library(&count);
    uint32_t at = 0;
    program_count = count;
    for (unsigned i = 0; i < program_count; ++i) {
        Program *p = &programs[i];
        uint32_t sizes[2];
        if (fread(&p->id, sizeof p->id, 1, file) != 1 ||
            fread(sizes, sizeof sizes, 1, file) != 1 ||
            (i && p->id <= programs[i - 1].id)) fail("invalid shader directory", i);
        p->inputs = UINT16_MAX;
        p->const_rows = VP_CONSTANTS;
        if (usage_shader_library) {
            uint16_t usage[2];
            if (fread(usage, sizeof usage, 1, file) != 1 || !usage[1] || usage[1] > VP_CONSTANTS)
                fail("invalid vertex shader usage", i);
            p->inputs = usage[0];
            p->const_rows = usage[1];
        }
        load_shader(file, &p->vertex, sizes[0], &at);
        load_shader(file, &p->fragment, sizes[1], &at);
    }
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) fail("invalid shader library tail", 0);
    load_no_alpha_fragments(&at);
    fprintf(stderr, "[DEKO3D] %u programs, %u bytes of code\n", program_count, at);
}

static void ready(void)
{
    if (device) return;
    DkDeviceMaker maker;
    dkDeviceMakerDefaults(&maker);
    maker.cbDebug = gpu_error;
    device = dkDeviceCreate(&maker);
    if (!device) fail("device creation failed", 0);
    uint32_t cpu_access = compact_vertices ? DkMemBlockFlags_CpuCached : DkMemBlockFlags_CpuUncached;
    arena = memory(IN_FLIGHT * ARENA_BYTES, cpu_access | DkMemBlockFlags_GpuUncached);
    arena_cpu = dkMemBlockGetCpuAddr(arena);
    arena_gpu = dkMemBlockGetGpuAddr(arena);
    for (unsigned i = 0; i < NV2A_RAW_ATTRS; ++i) {
        vertex_attributes[i].offset = i * 16;
        vertex_attributes[i].size = DkVtxAttribSize_4x32;
        vertex_attributes[i].type = DkVtxAttribType_Float;
    }
    code = memory(CODE_BYTES, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
    command_memory = memory(IN_FLIGHT * COMMAND_BYTES, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, device);
    qm.flags = DkQueueFlags_Graphics;
    queue = dkQueueCreate(&qm);
    DkCmdBufMaker cm;
    dkCmdBufMakerDefaults(&cm, device);
    commands = dkCmdBufCreate(&cm);
    if (!commands || !queue) fail("graphics queue creation failed", 0);
    dkCmdBufAddMemory(commands, command_memory, 0, COMMAND_BYTES);
    for (unsigned i = 0; i < 2; ++i)
        scanout[i] = make_image(SCREEN_W, SCREEN_H, DkImageFormat_RGBA8_Unorm,
            DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine);
    const DkImage *images[] = {&scanout[0].image, &scanout[1].image};
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, device, nwindowGetDefault(), images, 2);
    swapchain = dkSwapchainCreate(&sm);
    if (!swapchain) fail("swapchain creation failed", 0);
    dkSwapchainSetCrop(swapchain, 0, 0, SCREEN_W, SCREEN_H);
    const char *dump = getenv("RECOMP_DEKO_DUMP");
    dump_interval = dump ? strtoul(dump, NULL, 10) : 0;
    const char *sync = getenv("RECOMP_DEKO_SYNC_IO");
    sync_io_after = sync ? strtoul(sync, NULL, 10) : 0;
    trace_transfers = getenv("RECOMP_DEKO_TRACE") != NULL;
    decode_bc = getenv("RECOMP_DEKO_DECODE_BC") != NULL;
    profile_render = getenv("RECOMP_DEKO_PROFILE") != NULL;
    reuse_state = getenv("RECOMP_DEKO_REUSE_STATE") != NULL;
    fprintf(stderr, "[DEKO3D] device and swapchain ready\n");
}

static Program *shader_for(const Nv2aRawBatch *b, const Nv2aPshKey *key)
{
    if (!program_count) load_programs();
    if (b->xform == 2 && (!b->vp_program || b->vp_slots > SCRAP_VP_MAX || b->vp_start >= b->vp_slots))
        fail("invalid vertex program", b->vp_start);
    uint64_t id = scrap_nv2a_shader_id(key, b->xform, b->vp_program, b->vp_start, b->vp_slots);
    Program *program = find_program(id);
    if (program) return program;
    ScrapNvpc missing = {.magic = SCRAP_NVPC_MAGIC, .xform = b->xform == 2 ? 2 : 1, .pixel = *key};
    if (b->xform == 2) {
        missing.start = b->vp_start;
        missing.slots = b->vp_slots;
        memcpy(missing.vertex, b->vp_program, (size_t)b->vp_slots * sizeof missing.vertex[0]);
    }
    FILE *file = fopen(MISSED_FILE, "ab");
    if (file) {
        size_t written = fwrite(&missing, sizeof missing, 1, file);
        if (fclose(file) || written != 1) fprintf(stderr, "[DEKO3D] failed writing missing program\n");
    }
    fprintf(stderr, "[DEKO3D] missing shader %016" PRIx64 ", surface=%08x mode=%05x\n",
            id, b->surface.color_va, key->shader_program);
    fail("shader is absent from the local library", 0);
}

static void select_raw_inputs(Nv2aRawBatch *batch)
{
    if (!program_count) ready();
    Nv2aPshKey key;
    scrap_nv2a_pixel_key(batch->regs, &key);
    const Program *program = shader_for(batch, &key);
    batch->backend_program = program;
    /* Attribute 2 also controls the fixed-function lighting enable. */
    const uint16_t mask = program->inputs | (batch->xform == 1 ? 4u : 0u);
    if (profile_render)
        optimization_stats.omitted_attributes += (uint64_t)batch->vertex_count *
            __builtin_popcount(batch->attr_present & (uint16_t)~mask);
    batch->attr_present &= mask;
}

static void bind_target(const Image *color, const Image *depth)
{
    DkGpuAddr color_addr = dkImageGetGpuAddr(&color->image);
    DkGpuAddr depth_addr = depth ? dkImageGetGpuAddr(&depth->image) : 0;
    if (bound_color == color_addr && bound_depth == depth_addr) {
        if (reuse_state) return;
    } else {
        bound_draw_color_valid = false;
    }
    bound_color = color_addr;
    bound_depth = depth_addr;
    ++target_binds;
    DkImageView c, z;
    dkImageViewDefaults(&c, &color->image);
    if (depth) dkImageViewDefaults(&z, &depth->image);
    dkCmdBufBindRenderTarget(commands, &c, depth ? &z : NULL);
    DkViewport viewport = {0, 0, color->width, color->height, 0, 1};
    dkCmdBufSetViewports(commands, 0, &viewport, 1);
}

static DkScissor full(const Image *image)
{
    return (DkScissor){0, 0, image->width, image->height};
}

static void present(Image *image, uint32_t w, uint32_t h)
{
    reserve(0);
    uint64_t t0 = profile_render ? armGetSystemTick() : 0;
    int slot = dkQueueAcquireImage(queue, swapchain);
    if (profile_render) acquire_ticks += armGetSystemTick() - t0;
    if (slot < 0 || slot >= 2) fail("failed acquiring swapchain image", slot);
    Image *out = &scanout[slot];
    DkImageRect to = {.width = SCREEN_W, .height = SCREEN_H, .depth = 1};
    if (image) {
        if (xbox_video_widescreen() && (uint64_t)w * 2 < (uint64_t)h * 3)
            w = h * 16 / 9;
        uint32_t dw = SCREEN_W, dh = SCREEN_W * h / w;
        if (dh > SCREEN_H) { dh = SCREEN_H; dw = SCREEN_H * w / h; }
        to = (DkImageRect){(SCREEN_W - dw) / 2, (SCREEN_H - dh) / 2, 0, dw, dh, 1};
    }
    /* A full-screen 2D copy overwrites every pixel. Clear only when the
     * frame leaves a border or has no source image. */
    if (!image || to.width != SCREEN_W || to.height != SCREEN_H) {
        bind_target(out, NULL);
        DkScissor screen = full(out);
        dkCmdBufSetScissors(commands, 0, &screen, 1);
        dkCmdBufClearColorFloat(commands, 0, DkColorMask_RGBA, 0, 0, 0, 1);
    }
    if (image) {
        DkImageRect from = {0, 0, 0, image->width, image->height, 1};
        DkImageView src, dst;
        dkImageViewDefaults(&src, &image->image);
        dkImageViewDefaults(&dst, &out->image);
        dkCmdBufBarrier(commands, DkBarrier_Full, 0);
        dkCmdBufBlitImage(commands, &src, &from, &dst, &to, DkBlitFlag_FilterLinear, 0);
    }
    submit();
    dkQueuePresentImage(queue, swapchain, slot);
    if (profile_render) {
        uint64_t now = armGetSystemTick();
        if (last_presentation) {
            uint64_t ms = armTicksToNs(now - last_presentation) / 1000000;
            ++frame_intervals[ms > 1000 ? 1000 : ms];
            ++interval_count;
        }
        last_presentation = now;
    }
    ++flips;
    nv2a_host_frame_presented(image ? image->width : SCREEN_W, image ? image->height : SCREEN_H);
}

int scrap_deko_video(const uint32_t *pixels, uint32_t w, uint32_t h, uint32_t logical_w, uint32_t logical_h)
{
    ready();
    if (!pixels || !w || !h || w > 2048 || h > 2048 || !logical_w || !logical_h)
        fail("invalid PVIDEO scanout", w);
    if (!video.memory || video.width != w || video.height != h) {
        drain();
        if (video.memory) dkMemBlockDestroy(video.memory);
        video = make_image(w, h, DkImageFormat_BGRA8_Unorm, DkImageFlags_Usage2DEngine);
    }
    reserve((uint64_t)w * h * 4 + 256);
    void *dest;
    DkGpuAddr address = upload(w * h * 4, 256, &dest);
    memcpy(dest, pixels, (size_t)w * h * 4);
    copy_pixels(&video, address);
    present(&video, logical_w, logical_h);
    if (!seen_video++) fprintf(stderr, "[DEKO3D] first PVIDEO frame presented\n");
    return 1;
}

int scrap_deko_video_repeat(uint32_t w, uint32_t h, uint32_t logical_w, uint32_t logical_h)
{
    if (!video.memory || video.width != w || video.height != h || !logical_w || !logical_h)
        fail("invalid PVIDEO repeat", w);
    present(&video, logical_w, logical_h);
    return 1;
}

static void dump_surface(const Image *image)
{
    static DkMemBlock readback;
    static uint32_t capacity;
    uint32_t size = image->width * image->height * 4;
    if (capacity < size) {
        if (readback) dkMemBlockDestroy(readback);
        readback = memory(size, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
        capacity = size;
    }
    reserve(0);
    DkImageView view;
    dkImageViewDefaults(&view, &image->image);
    DkImageRect rect = {0, 0, 0, image->width, image->height, 1};
    DkCopyBuf destination = {.addr = dkMemBlockGetGpuAddr(readback)};
    dkCmdBufBarrier(commands, DkBarrier_Full, 0);
    dkCmdBufCopyImageToBuffer(commands, &view, &rect, &destination, 0);
    drain();
    char path[128];
    snprintf(path, sizeof path, "sdmc:/switch/scrapcomp-nx/diag/deko-%06u-%ux%u.argb",
             flips, image->width, image->height);
    FILE *file = fopen(path, "wb");
    if (!file) {
        perror(path);
        return;
    }
    bool written = fwrite(dkMemBlockGetCpuAddr(readback), 1, size, file) == size;
    if (fclose(file) || !written) fprintf(stderr, "[DEKO3D] incomplete readback: %s\n", path);
}

static unsigned p95_interval(void)
{
    unsigned threshold = interval_count - interval_count / 20, n = 0;
    for (unsigned i = 0; i <= 1000; ++i) {
        n += frame_intervals[i];
        if (n >= threshold) return i;
    }
    return 1000;
}

static void flip(void)
{
    ready();
    if (!last_color && seen_video) return;
    present(last_color, last_color ? last_color->width / last_aa_x : SCREEN_W,
            last_color ? last_color->height / last_aa_y : SCREEN_H);
    uint32_t sequence = deko_frame_timings.latest + 1;
    deko_frame_timings.records[(sequence - 1) % FRAME_TIMING_CAPACITY] = (FrameTiming){
        .ticks = armGetSystemTick(), .fence_ticks = wait_ticks, .sequence = sequence,
        .draws = drawn, .submits = submissions,
        .width = last_color ? last_color->width : SCREEN_W,
        .height = last_color ? last_color->height : SCREEN_H,
    };
    deko_frame_timings.no_alpha_draws = no_alpha_draws;
    deko_frame_timings.latest = sequence;
    orbit_trace_flip();
    if (last_color && drawn && dump_interval && flips % dump_interval == 0)
        dump_surface(last_color);
    static uint64_t last;
    static unsigned last_drawn, last_flips, last_submissions, last_textures;
    static uint64_t last_wait, last_bytes;
    uint64_t now = armGetSystemTick();
    if (!last) {
        last = now;
        last_drawn = drawn;
        last_flips = flips;
        last_submissions = submissions;
        last_wait = wait_ticks;
        last_textures = texture_uploads;
        last_bytes = uploaded_bytes;
        memset(frame_intervals, 0, sizeof frame_intervals);
        interval_count = 0;
    }
    uint64_t elapsed = armTicksToNs(now - last);
    if (elapsed >= 10000000000ull) {
        fprintf(stderr, "[DEKO3D] %.2fs: %u flips, %u draws, %u submits, %.2fs queue wait, "
                        "%u texture uploads (%.1f MiB), %.1f MiB cached\n",
                elapsed / 1e9, flips - last_flips, drawn - last_drawn,
                submissions - last_submissions, armTicksToNs(wait_ticks - last_wait) / 1e9,
                texture_uploads - last_textures, (uploaded_bytes - last_bytes) / 1048576.0,
                texture_bytes / 1048576.0);
        if (profile_render) {
            FILE *profile = fopen("sdmc:/switch/scrapcomp-nx/diag/deko-profile.csv", "a");
            if (profile) {
                if (ftell(profile) == 0)
                    fputs("tick,window_ms,flips,draws,submits,fence_ms,acquire_ms,draw_ms,record_ms,"
                          "p95_ms,texture_uploads,texture_mib,program_binds,target_binds,reuse_state\n", profile);
                fprintf(profile, "%" PRIu64 ",%.3f,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%u,%u,%.3f,%u,%u,%u\n",
                        now, elapsed / 1e6, flips - last_flips, drawn - last_drawn,
                        submissions - last_submissions, armTicksToNs(wait_ticks - last_wait) / 1e6,
                        armTicksToNs(acquire_ticks) / 1e6, armTicksToNs(draw_ticks) / 1e6,
                        armTicksToNs(recording_ticks) / 1e6, p95_interval(), texture_uploads - last_textures,
                        texture_bytes / 1048576.0, program_binds, target_binds, (unsigned)reuse_state);
                fclose(profile);
            }
            fprintf(stderr, "[DEKO-NATIVE] %u/%u interleaved draws\n",
                    native_vertex_draws, drawn - last_drawn);
            if (draw_optimizations & (DRAW_CACHE_BOUNDS | DRAW_RESIDENT_VERTICES))
                fprintf(stderr, "[DEKO-GEOMETRY] bounds=%" PRIu64 " vertices=%" PRIu64
                                " retained_bytes=%" PRIu64 "\n",
                        geometry_stats.bound_hits, geometry_stats.vertex_hits,
                        geometry_stats.vertex_bytes);
            memset(&geometry_stats, 0, sizeof geometry_stats);
            native_vertex_draws = 0;
            memset(&optimization_stats, 0, sizeof optimization_stats);
            draw_ticks = acquire_ticks = recording_ticks = 0;
            program_binds = target_binds = interval_count = 0;
            memset(frame_intervals, 0, sizeof frame_intervals);
        }
        last = now;
        last_drawn = drawn;
        last_flips = flips;
        last_submissions = submissions;
        last_wait = wait_ticks;
        last_textures = texture_uploads;
        last_bytes = uploaded_bytes;
    }
}

static uint32_t zmax_of(uint32_t format)
{
    return ((format >> 4) & 15) == 1 ? 65535u : 16777215u;
}

static Image *render_target(const Nv2aSurface *surface, uint32_t zeta, uint32_t zmax,
                            Image **depth)
{
    if (surface->bytes_per_pixel != 4)
        fail("unsupported render-target pixel size", surface->bytes_per_pixel);
    uint32_t w = surface->pitch / 4, h = surface->clip_y + surface->height;
    if (w < surface->clip_x + surface->width) w = surface->clip_x + surface->width;
    Image *color = target_get(&colors, surface->color_va, w, h, DkImageFormat_BGRA8_Unorm);
    Image *known = zeta && !zmax ? find(&depths, zeta) : NULL;
    DkImageFormat zformat = zmax == 65535 ? DkImageFormat_Z16 : DkImageFormat_Z24S8;
    *depth = zeta ? target_get(&depths, zeta, color->width, color->height,
                     zmax ? zformat : known ? known->format : DkImageFormat_Z24S8) : NULL;
    last_color = color;
    last_aa_x = surface->aa_sx ? surface->aa_sx : 1;
    last_aa_y = surface->aa_sy ? surface->aa_sy : 1;
    return color;
}

static void argb(uint32_t color, float out[4])
{
    static const unsigned shift[] = {16, 8, 0, 24};
    for (unsigned i = 0; i < 4; ++i) out[i] = ((color >> shift[i]) & 255) / 255.0f;
}

static void clear(const Nv2aSurface *surface, const Nv2aRenderState *rs,
                  uint32_t flags, uint32_t color_value, uint32_t zstencil)
{
    ready();
    uint32_t max_z = last_clear.format ? zmax_of(last_clear.format) : 0;
    Image *depth;
    Image *color = render_target(surface, rs ? rs->zeta_va : 0, max_z, &depth);
    reserve(0);
    bind_target(color, depth);
    DkScissor scissor = full(color);
    uint32_t hz = last_clear.horizontal, vt = last_clear.vertical;
    if (hz || vt) {
        uint32_t left = (hz & 65535) * last_aa_x, top = (vt & 65535) * last_aa_y;
        uint32_t right = ((hz >> 16) + 1) * last_aa_x, bottom = ((vt >> 16) + 1) * last_aa_y;
        if (right > color->width) right = color->width;
        if (bottom > color->height) bottom = color->height;
        if (right > left && bottom > top)
            scissor = (DkScissor){left, top, right - left, bottom - top};
    }
    dkCmdBufSetScissors(commands, 0, &scissor, 1);
    bound_draw_color_valid = false;
    if (flags & 0xf0) {
        float value[4];
        argb(color_value, value);
        dkCmdBufClearColor(commands, 0, (flags >> 4) & 15, value);
    }
    if (depth && (flags & 3)) {
        bool z16 = depth->format == DkImageFormat_Z16;
        float z = z16 ? (zstencil & 65535) / 65535.0f : (zstencil >> 8) / 16777215.0f;
        dkCmdBufClearDepthStencil(commands, flags & 1, z, !z16 && (flags & 2) ? 255 : 0, zstencil & 255);
    }
}

static DkWrapMode wrap(uint32_t value)
{
    switch (value) {
    case 2: return DkWrapMode_MirroredRepeat;
    case 3: case 5: return DkWrapMode_ClampToEdge;
    case 4: return DkWrapMode_ClampToBorder;
    default: return DkWrapMode_Repeat;
    }
}

static DkBlendFactor blend_factor(uint32_t value)
{
    if (value <= 1) return (DkBlendFactor)(value + DkBlendFactor_Zero);
    if (value >= 0x300 && value <= 0x308)
        return (DkBlendFactor)(value - 0x300 + DkBlendFactor_SrcColor);
    if (value >= 0x8001 && value <= 0x8004)
        return (DkBlendFactor)(value - 0x8001 + DkBlendFactor_ConstColor);
    fail("unsupported blend factor", value);
}

static DkBlendOp blend_op(uint32_t value)
{
    switch (value) {
    case 0x8006: return DkBlendOp_Add;
    case 0x8007: return DkBlendOp_Min;
    case 0x8008: return DkBlendOp_Max;
    case 0x800a: return DkBlendOp_Sub;
    case 0x800b: return DkBlendOp_RevSub;
    default: fail("unsupported blend equation", value);
    }
}

static DkStencilOp stencil_op(uint32_t value)
{
    switch (value) {
    case 0: return DkStencilOp_Zero;
    case 0x1e00: return DkStencilOp_Keep;
    case 0x1e01: return DkStencilOp_Replace;
    case 0x1e02: return DkStencilOp_Incr;
    case 0x1e03: return DkStencilOp_Decr;
    case 0x150a: return DkStencilOp_Invert;
    case 0x8507: return DkStencilOp_IncrWrap;
    case 0x8508: return DkStencilOp_DecrWrap;
    default: fail("unsupported stencil operation", value);
    }
}

static DkCompareOp compare(uint32_t value, DkCompareOp default_op)
{
    if (!value) return default_op;
    if (value >= 0x200 && value <= 0x207) return (DkCompareOp)(value - 0x200 + 1);
    fail("unsupported depth/stencil comparison", value);
}

static void bind_draw_color_state(const uint32_t *r)
{
    uint32_t mask = r[0x358 / 4];
    DrawColorState state = {
        .write_mask = ((mask >> 16) & 1) | ((mask >> 7) & 2) |
                      ((mask << 2) & 4) | ((mask >> 21) & 8),
        .blend_enable = r[0x304 / 4] != 0,
    };
    if (state.blend_enable) {
        state.blend_op = r[0x350 / 4];
        state.blend_src = r[0x344 / 4];
        state.blend_dst = r[0x348 / 4];
        state.blend_color = r[0x34c / 4];
    }
    if (bound_draw_color_valid && !memcmp(&bound_draw_color, &state, sizeof state))
        return;

    DkColorState color;
    dkColorStateDefaults(&color);
    color.blendEnableMask = state.blend_enable;
    dkCmdBufBindColorState(commands, &color);
    if (state.blend_enable) {
        DkBlendState blend;
        dkBlendStateDefaults(&blend);
        DkBlendOp op = blend_op(state.blend_op);
        DkBlendFactor src = blend_factor(state.blend_src);
        DkBlendFactor dst = blend_factor(state.blend_dst);
        dkBlendStateSetOps(&blend, op, op);
        dkBlendStateSetFactors(&blend, src, dst, src, dst);
        dkCmdBufBindBlendState(commands, 0, &blend);
        float value[4];
        argb(state.blend_color, value);
        dkCmdBufSetBlendConst(commands, value[0], value[1], value[2], value[3]);
    }
    DkColorWriteState write;
    dkColorWriteStateDefaults(&write);
    dkColorWriteStateSetMask(&write, 0, state.write_mask);
    dkCmdBufBindColorWriteState(commands, &write);
    bound_draw_color = state;
    bound_draw_color_valid = true;
}

static void draw_state(const Nv2aRawBatch *b, const Image *color, const Image *depth)
{
    const uint32_t *r = b->regs;
    DkRasterizerState raster;
    dkRasterizerStateDefaults(&raster);
    raster.depthClampEnable = true;
    uint32_t face = r[0x39c / 4];
    raster.cullMode = !r[0x308 / 4] ? DkFace_None : face == 0x404 ? DkFace_Front :
                      face == 0x408 ? DkFace_FrontAndBack : DkFace_Back;
    raster.frontFace = r[0x3a0 / 4] == 0x901 ? DkFrontFace_CCW : DkFrontFace_CW;
    dkCmdBufBindRasterizerState(commands, &raster);
    bind_draw_color_state(r);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = depth && r[0x30c / 4];
    ds.depthWriteEnable = ds.depthTestEnable && r[0x35c / 4];
    ds.depthCompareOp = compare(r[0x354 / 4], DkCompareOp_Lequal);
    ds.stencilTestEnable = depth && r[0x32c / 4];
    if (ds.stencilTestEnable) {
        ds.stencilFrontFailOp = ds.stencilBackFailOp = stencil_op(r[0x370 / 4]);
        ds.stencilFrontDepthFailOp = ds.stencilBackDepthFailOp = stencil_op(r[0x374 / 4]);
        ds.stencilFrontPassOp = ds.stencilBackPassOp = stencil_op(r[0x378 / 4]);
        ds.stencilFrontCompareOp = ds.stencilBackCompareOp = compare(r[0x364 / 4], DkCompareOp_Always);
        dkCmdBufSetStencil(commands, DkFace_FrontAndBack, r[0x360 / 4], r[0x368 / 4], r[0x36c / 4]);
    }
    dkCmdBufBindDepthStencilState(commands, &ds);
    DkScissor clip = full(color);
    uint32_t x = b->surface.clip_x, y = b->surface.clip_y;
    if (x + b->surface.width <= color->width && y + b->surface.height <= color->height)
        clip = (DkScissor){x, y, b->surface.width, b->surface.height};
    dkCmdBufSetScissors(commands, 0, &clip, 1);
}

static bool linear_texture(uint32_t format)
{
    switch (format) {
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x16: case 0x17:
    case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x20: case 0x35: return true;
    default: return false;
    }
}

static Image *feedback_image(unsigned i, const Image *source)
{
    Image *image = &feedback_images[i];
    if (image->memory && image->width == source->width &&
        image->height == source->height && image->format == source->format)
        return image;
    drain();
    if (image->memory) dkMemBlockDestroy(image->memory);
    *image = make_image(source->width, source->height, source->format, DkImageFlags_Usage2DEngine);
    return image;
}

static uint32_t texture_source_size(const TextureStage *stage)
{
    const Nv2aTexture *t = &stage->source;
    if (t->color == 0x0c || t->color == 0x0e || t->color == 0x0f)
        return ((t->width + 3) / 4) * ((t->height + 3) / 4) * (t->color == 0x0c ? 8 : 16);
    if (t->pitch) return t->pitch * t->height;
    switch (t->color) {
    case 0x00: case 0x19: return t->width * t->height;
    case 0x02: case 0x03: case 0x04: case 0x05: case 0x28:
        return t->width * t->height * 2;
    default: return t->width * t->height * 4;
    }
}

static uint32_t texture_hash(uint32_t va, uint32_t size)
{
    // Same sampling as the OpenGL cache. Recheck on the next presentation.
    const uint8_t *bytes = (const uint8_t *)xbox_GetMemoryOffset() + va;
    uint32_t hash = 2166136261u ^ size;
    uint32_t step = (size / 256) & ~3u;
    if (step < 4) step = 4;
    for (uint32_t i = 0; i < size; i += step) {
        uint32_t word = 0, remaining = size - i;
        memcpy(&word, bytes + i, remaining < 4 ? remaining : 4);
        hash = (hash ^ word) * 16777619u;
    }
    if (size >= 4) {
        uint32_t tail;
        memcpy(&tail, bytes + size - 4, 4);
        hash = (hash ^ tail) * 16777619u;
    }
    return hash;
}

static CachedTexture *texture_victim(void)
{
    CachedTexture *victim = NULL;
    for (unsigned i = 0; i < MAX_TEXTURES; ++i) {
        CachedTexture *t = &textures[i];
        if (t->image.memory && t->last_draw != drawn + 1 &&
            (!victim || t->last_draw < victim->last_draw))
            victim = t;
    }
    if (!victim) fail("texture working set exceeds the cache budget", texture_bytes);
    drain();
    texture_bytes -= victim->image.size;
    dkMemBlockDestroy(victim->image.memory);
    victim->image.memory = NULL;
    return victim;
}

static bool texture_matches(const CachedTexture *texture, const Nv2aTexture *source)
{
    const Nv2aTexture *key = &texture->source;
    return texture->image.memory && key->offset == source->offset && key->color == source->color &&
           key->pitch == source->pitch && key->width == source->width && key->height == source->height;
}

static void cache_texture(TextureStage *stage, DkImageFormat format)
{
    const Nv2aTexture *s = &stage->source;
    /* A hint can outlive an eviction. Always check the full image key and
     * run the existing per-frame content check on a hit. */
    const uint32_t bucket = ((s->offset >> 2) * 0x9e3779b1u) >> (32 - TEXTURE_HINT_BITS);
    CachedTexture **hint = &texture_hints[bucket];
    CachedTexture *match = *hint;
    CachedTexture *slot = NULL;
    if (!match || !texture_matches(match, s)) {
        match = NULL;
        for (unsigned i = 0; i < MAX_TEXTURES; ++i) {
            CachedTexture *t = &textures[i];
            if (texture_matches(t, s)) {
                match = t;
                break;
            }
            if (!t->image.memory && !slot) slot = t;
        }
    }
    if (match) {
        *hint = match;
        stage->image = &match->image;
        match->last_draw = drawn + 1;
        if (match->checked_frame != flips) {
            uint32_t hash = texture_hash(s->offset, texture_source_size(stage));
            stage->upload = match->hash != hash;
            match->hash = hash;
            match->checked_frame = flips;
        }
        return;
    }
    Image image = make_image(s->width, s->height, format, 0);
    if (!slot) slot = texture_victim();
    while (texture_bytes + image.size > TEXTURE_BUDGET) texture_victim();
    texture_bytes += image.size;
    *slot = (CachedTexture){image, *s, drawn + 1, flips,
                           texture_hash(s->offset, texture_source_size(stage))};
    *hint = slot;
    stage->image = &slot->image;
    stage->upload = true;
}

static TextureStage prepare_texture(const Nv2aRawBatch *b, unsigned i, uint32_t mode, const Image *target)
{
    TextureStage stage = {0};
    if (!mode) return stage;
    const uint32_t *r = b->regs + (0x1b00 + 0x40 * i) / 4;
    if (mode == 3 || (r[1] & 4)) fail("cube texture not implemented", r[1]);
    if (!(r[3] & 0x40000000u) || !r[0] || !b->tex_va[i]) return stage;
    uint32_t format = (r[1] >> 8) & 255, w, h, pitch = 0;
    bool linear = linear_texture(format);
    if (linear) { w = r[7] >> 16; h = r[7] & 65535; pitch = r[4] >> 16; }
    else { w = 1u << ((r[1] >> 20) & 15); h = 1u << ((r[1] >> 24) & 15); }
    if (!w || !h || w > 2048 || h > 2048) fail("invalid texture extent", r[1]);
    stage.source = (Nv2aTexture){.offset = b->tex_va[i], .width = w, .height = h,
         .pitch = pitch, .color = format, .addr_u = r[2] & 15, .addr_v = (r[2] >> 8) & 15};
    stage.filter = r[5];
    Image *rt = find(&colors, b->tex_va[i]);
    if (rt) {
        stage.render_target = true;
        stage.feedback = rt == target;
        stage.image = stage.feedback ? feedback_image(i, rt) : rt;
        return stage;
    }
    DkImageFormat dkformat = DkImageFormat_BGRA8_Unorm;
    if (!decode_bc) {
        if (format == 0x0c) dkformat = DkImageFormat_RGBA_BC1;
        if (format == 0x0e) dkformat = DkImageFormat_RGBA_BC2;
        if (format == 0x0f) dkformat = DkImageFormat_RGBA_BC3;
    }
    stage.compressed = dkformat != DkImageFormat_BGRA8_Unorm;
    stage.bytes = stage.compressed ? ((w + 3) / 4) * ((h + 3) / 4) * (format == 0x0c ? 8 : 16) : w * h * 4;
    cache_texture(&stage, dkformat);
    if (stage.upload && trace_transfers)
        fprintf(stderr, "[DEKO3D] texture upload #%u stage %u VA=%08x fmt=%02x %ux%u pitch=%u\n",
                drawn, i, b->tex_va[i], format, w, h, pitch);
    return stage;
}

static void bind_textures(TextureStage *stages, const Image *target, FragmentUniforms *uniforms)
{
    bool cacheable = draw_optimizations & DRAW_REUSE_BINDINGS;
    TextureBindingKey keys[4] = {0};
    if (cacheable) {
        for (unsigned i = 0; i < 4; ++i) {
            const TextureStage *t = &stages[i];
            if (t->render_target || t->feedback) {
                cacheable = false;
                break;
            }
            if (t->image)
                keys[i] = (TextureBindingKey){t->image, t->source.addr_u, t->source.addr_v,
                                              t->filter, t->source.pitch, t->source.width,
                                              t->source.height};
        }
        if (cacheable && texture_binding.valid && !memcmp(keys, texture_binding.keys, sizeof keys)) {
            memcpy(uniforms->scale, texture_binding.scale, sizeof uniforms->scale);
            if (profile_render)
                optimization_stats.saved_descriptor_bytes += 4 * (sizeof(DkImageDescriptor) + sizeof(DkSamplerDescriptor));
            return;
        }
    }
    texture_binding.valid = false;
    bool samples_target = false;
    void *images_cpu, *samplers_cpu;
    DkGpuAddr images = upload(4 * sizeof(DkImageDescriptor), DK_IMAGE_DESCRIPTOR_ALIGNMENT, &images_cpu);
    DkGpuAddr samplers = upload(4 * sizeof(DkSamplerDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT, &samplers_cpu);
    memset(images_cpu, 0, 4 * sizeof(DkImageDescriptor));
    memset(samplers_cpu, 0, 4 * sizeof(DkSamplerDescriptor));
    for (unsigned i = 0; i < 4; ++i) {
        const TextureStage *t = &stages[i];
        uniforms->scale[i][0] = uniforms->scale[i][1] = 1.0f;
        if (!t->image) continue;
        samples_target |= t->render_target;
        DkImageView view;
        dkImageViewDefaults(&view, &t->image->image);
        if (t->feedback) {
            DkImageView source;
            dkImageViewDefaults(&source, &target->image);
            DkImageRect rect = {0, 0, 0, target->width, target->height, 1};
            dkCmdBufBarrier(commands, DkBarrier_Full, 0);
            dkCmdBufBlitImage(commands, &source, &rect, &view, &rect, 0, 0);
            bound_draw_color_valid = false;
        }
        if (t->source.pitch) {
            uniforms->scale[i][0] = 1.0f / t->source.width;
            uniforms->scale[i][1] = 1.0f / t->source.height;
        }
        if (t->render_target) {
            uniforms->scale[i][0] *= (float)t->source.width / t->image->width;
            uniforms->scale[i][1] *= (float)t->source.height / t->image->height;
        }
        DkSampler sampler;
        dkSamplerDefaults(&sampler);
        sampler.wrapMode[0] = wrap(t->source.addr_u);
        sampler.wrapMode[1] = wrap(t->source.addr_v);
        sampler.minFilter = ((t->filter >> 16) & 255) == 1 ? DkFilter_Nearest : DkFilter_Linear;
        sampler.magFilter = ((t->filter >> 24) & 15) == 1 ? DkFilter_Nearest : DkFilter_Linear;
        dkImageDescriptorInitialize((DkImageDescriptor *)images_cpu + i, &view, false, false);
        dkSamplerDescriptorInitialize((DkSamplerDescriptor *)samplers_cpu + i, &sampler);
    }
    dkCmdBufBindImageDescriptorSet(commands, images, 4);
    dkCmdBufBindSamplerDescriptorSet(commands, samplers, 4);
    /* Cached guest textures have no pending render writes. Only render
     * target sampling needs to order the render/copy engines here. */
    dkCmdBufBarrier(commands, samples_target ? DkBarrier_Full : DkBarrier_None,
                    DkInvalidateFlags_Descriptors | (samples_target ? DkInvalidateFlags_Image : 0));
    for (unsigned i = 0; i < 4; ++i)
        if (stages[i].image) dkCmdBufBindTexture(commands, DkStage_Fragment, i + 2, dkMakeTextureHandle(i, i));
    if (cacheable) {
        memcpy(texture_binding.keys, keys, sizeof keys);
        memcpy(texture_binding.scale, uniforms->scale, sizeof texture_binding.scale);
        texture_binding.valid = true;
    }
}

static void upload_texture(const TextureStage *t)
{
    reserve((uint64_t)t->bytes + 256);
    void *data;
    DkGpuAddr address = upload(t->bytes, 256, &data);
    if (t->compressed) {
        const uint8_t *memory_base = (const uint8_t *)xbox_GetMemoryOffset();
        memcpy(data, memory_base + t->source.offset, t->bytes);
    } else if (!nv2a_backend_decode_texture(&t->source, data)) {
        fail("texture decoder rejected guest format", t->source.color);
    }
    copy_pixels(t->image, address);
    ++texture_uploads;
    uploaded_bytes += t->bytes;
}

static void copy_repacked_vertices(uint8_t *dst, const Nv2aRawBatch *batch,
                                   const Nv2aNativeVertexStream *stream, const uint8_t *row)
{
    struct CopySpan { unsigned source, dest, length; } spans[NV2A_RAW_ATTRS];
    unsigned count = 0;
    for (unsigned remaining = stream->attributes; remaining; remaining &= remaining - 1) {
        unsigned a = __builtin_ctz(remaining);
        unsigned source = batch->direct[a].ptr - stream->data;
        unsigned dest = stream->offsets[a];
        unsigned length = stream->widths[a];
        if (count && spans[count - 1].source + spans[count - 1].length == source &&
                     spans[count - 1].dest + spans[count - 1].length == dest) {
            spans[count - 1].length += length;
        } else {
            spans[count++] = (struct CopySpan){source, dest, length};
        }
    }

    /* Scrapland's short3/BGRA/float2/short2 rows need one two-byte gap.
     * Constant widths leave the per-row copies inline on ARM64. */
    if (count == 2 && stream->source_stride == 22 && stream->stride == 24 &&
        spans[0].source == 0 && spans[0].dest == 0 && spans[0].length == 6 &&
        spans[1].source == 6 && spans[1].dest == 8 && spans[1].length == 16) {
        for (uint32_t v = 0; v < batch->vertex_count; ++v, row += 22, dst += 24) {
            memcpy(dst, row, 6);
            memcpy(dst + 8, row + 6, 16);
        }
        return;
    }
    for (uint32_t v = 0; v < batch->vertex_count; ++v) {
        for (unsigned i = 0; i < count; ++i)
            memcpy(dst + spans[i].dest, row + spans[i].source, spans[i].length);
        row += stream->source_stride;
        dst += stream->stride;
    }
}

static GeometryEntry *snapshot_geometry(const GeometryKey *key, unsigned *bank, bool *hit)
{
    if (!geometry_memory) {
        if (!device) return NULL;
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device, GEOMETRY_BANKS * GEOMETRY_BANK_BYTES);
        maker.flags = DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuUncached;
        geometry_memory = dkMemBlockCreate(&maker);
        if (!geometry_memory) return NULL;
        geometry.bytes = dkMemBlockGetCpuAddr(geometry_memory);
        geometry_gpu = dkMemBlockGetGpuAddr(geometry_memory);
    }
    unsigned live = 0;
    for (unsigned i = 0; i < IN_FLIGHT; ++i)
        live |= geometry_used[i];
    return geometry_snapshot(&geometry, key, live, bank, hit);
}

static void cached_short3_bounds(const uint8_t *source, uint32_t vertices, uint32_t stride,
                                 float minimum[3], float maximum[3],
                                 void (*compute)(const uint8_t *, uint32_t, uint32_t, float *, float *))
{
    size_t bytes = (size_t)(vertices - 1) * stride + 6;
    if (bytes <= GEOMETRY_MAX_SOURCE && !nv2a_raw_batch_hook) {
        GeometryKey key = {.source = source, .bytes = bytes, .vertices = vertices, .stride = stride};
        unsigned bank;
        bool hit;
        GeometryEntry *entry = snapshot_geometry(&key, &bank, &hit);
        if (entry) {
            if (!hit)
                compute(geometry.bytes + entry->snapshot, vertices, stride,
                        entry->minimum, entry->maximum);
            else if (profile_render)
                ++geometry_stats.bound_hits;
            memcpy(minimum, entry->minimum, sizeof entry->minimum);
            memcpy(maximum, entry->maximum, sizeof entry->maximum);
            return;
        }
    }
    compute(source, vertices, stride, minimum, maximum);
}

static DkGpuAddr upload_native_vertices(const Nv2aRawBatch *batch, const Nv2aNativeVertexStream *stream)
{
    if ((draw_optimizations & DRAW_RESIDENT_VERTICES) && !nv2a_raw_batch_hook &&
        stream->bytes >= GEOMETRY_MIN_UPLOAD && stream->bytes <= GEOMETRY_MAX_SOURCE) {
        GeometryKey key = {.source = stream->data, .bytes = stream->bytes, .upload_bytes = stream->bytes};
        if (stream->source_stride) {
            key.vertices = batch->vertex_count;
            key.stride = stream->source_stride;
            unsigned end = 0;
            for (unsigned remaining = stream->attributes; remaining; remaining &= remaining - 1) {
                unsigned a = __builtin_ctz(remaining);
                unsigned src = batch->direct[a].ptr - stream->data;
                unsigned width = stream->widths[a];
                key.spans[a][0] = src;
                key.spans[a][1] = stream->offsets[a];
                key.spans[a][2] = width;
                if (src + width > end) end = src + width;
            }
            key.bytes = (key.vertices - 1) * key.stride + end;
        }
        if (key.bytes <= GEOMETRY_MAX_SOURCE) {
            unsigned bank;
            bool hit;
            GeometryEntry *entry = snapshot_geometry(&key, &bank, &hit);
            if (entry) {
                if (!hit && stream->source_stride)
                    copy_repacked_vertices(geometry.bytes + entry->upload, batch, stream,
                                           geometry.bytes + entry->snapshot);
                if (hit && profile_render) {
                    ++geometry_stats.vertex_hits;
                    geometry_stats.vertex_bytes += stream->bytes;
                }
                geometry_used[slice] |= 1u << bank;
                return geometry_gpu + entry->upload;
            }
        }
    }
    void *dst;
    DkGpuAddr address = upload(stream->bytes, 256, &dst);
    if (stream->source_stride)
        copy_repacked_vertices(dst, batch, stream, stream->data);
    else
        memcpy(dst, stream->data, stream->bytes);
    return address;
}

static void bind_compact_vertices(const Nv2aRawBatch *b, uint32_t packed_bytes)
{
    DkVtxAttribState attributes[NV2A_RAW_ATTRS];
    unsigned varying[NV2A_RAW_ATTRS];
    unsigned count = 0;
    for (unsigned a = 0; a < NV2A_RAW_ATTRS; ++a) {
        attributes[a] = vertex_attributes[a];
        if (!(b->attr_present & (1u << a))) {
            attributes[a].bufferId = 1;
        } else if (!(b->attr_native & (1u << a))) {
            attributes[a].offset = count * 16;
            varying[count++] = a;
        }
    }
    /* A stride of zero supplies the same NV2A current attribute for every vertex. */
    DkVtxBufferState buffers[2 + NV2A_RAW_NATIVE_STREAMS] = {{count * 16, 0}, {0, 0}};
    if (packed_bytes) {
        void *dst;
        DkGpuAddr packed = upload(packed_bytes, 256, &dst);
        if (b->gather_packed) {
            b->gather_packed(b->first_vertex, b->vertex_count,
                             b->attr_present & (uint16_t)~b->attr_native, dst);
        } else if (b->attr_packed) {
            memcpy(dst, b->attrs, packed_bytes);
        } else {
            uint8_t *out = dst;
            for (uint32_t v = 0; v < b->vertex_count; ++v) {
                const float *source = b->attrs + (size_t)v * NV2A_RAW_ATTRS * 4;
                for (unsigned i = 0; i < count; ++i, out += 16)
                    memcpy(out, source + varying[i] * 4, 16);
            }
        }
        dkCmdBufBindVtxBuffer(commands, 0, packed, packed_bytes);
    }
    const bool reuse = draw_optimizations & DRAW_REUSE_BINDINGS;
    if (!reuse || !current_attributes.valid ||
        memcmp(current_attributes.values, b->attr_const, sizeof b->attr_const)) {
        void *constants;
        current_attributes.gpu = upload(sizeof b->attr_const, 256, &constants);
        memcpy(constants, b->attr_const, sizeof b->attr_const);
        if (reuse) memcpy(current_attributes.values, b->attr_const, sizeof b->attr_const);
        current_attributes.valid = reuse;
    } else if (profile_render) {
        optimization_stats.saved_current_bytes += sizeof b->attr_const;
    }
    dkCmdBufBindVtxBuffer(commands, 1, current_attributes.gpu, sizeof b->attr_const);

    static const DkVtxAttribSize float_sizes[] = {
        0, DkVtxAttribSize_1x32, DkVtxAttribSize_2x32,
        DkVtxAttribSize_3x32, DkVtxAttribSize_4x32,
    };
    static const DkVtxAttribSize short_sizes[] = {
        0, DkVtxAttribSize_1x16, DkVtxAttribSize_2x16,
        DkVtxAttribSize_3x16, DkVtxAttribSize_4x16,
    };
    static const DkVtxAttribSize byte_sizes[] = {
        0, DkVtxAttribSize_1x8, DkVtxAttribSize_2x8,
        DkVtxAttribSize_3x8, DkVtxAttribSize_4x8,
    };
    for (unsigned i = 0; i < b->native_stream_count; ++i) {
        const Nv2aNativeVertexStream *stream = &b->native_streams[i];
        const unsigned slot = i + 2;
        buffers[slot].stride = stream->stride;
        for (unsigned remaining = stream->attributes; remaining; remaining &= remaining - 1) {
            unsigned a = __builtin_ctz(remaining);
            unsigned size = b->direct[a].size;
            DkVtxAttribState *attr = &attributes[a];
            attr->bufferId = slot;
            attr->offset = stream->source_stride ? stream->offsets[a]
                                                : b->direct[a].ptr - stream->data;
            switch (b->direct[a].type) {
            case 0:
            case 4:
                attr->size = byte_sizes[size];
                attr->type = DkVtxAttribType_Unorm;
                attr->isBgra = b->direct[a].type == 0;
                break;
            case 1:
            case 5:
                attr->size = short_sizes[size];
                attr->type = b->direct[a].type == 1 ? DkVtxAttribType_Snorm : DkVtxAttribType_Sscaled;
                break;
            case 2:
                attr->size = float_sizes[size];
                break;
            }
        }
        DkGpuAddr address = upload_native_vertices(b, stream);
        dkCmdBufBindVtxBuffer(commands, slot, address, stream->bytes);
    }
    if (profile_render && b->native_stream_count) ++native_vertex_draws;
    const unsigned buffer_count = 2 + b->native_stream_count;
    const size_t size = buffer_count * sizeof buffers[0];
    if (!reuse || !compact_binding.valid || compact_binding.buffer_count != buffer_count ||
        memcmp(compact_binding.attributes, attributes, sizeof attributes) ||
        memcmp(compact_binding.buffers, buffers, size)) {
        dkCmdBufBindVtxAttribState(commands, attributes, NV2A_RAW_ATTRS);
        dkCmdBufBindVtxBufferState(commands, buffers, buffer_count);
        if (reuse) {
            memcpy(compact_binding.attributes, attributes, sizeof attributes);
            memcpy(compact_binding.buffers, buffers, size);
            compact_binding.buffer_count = buffer_count;
        }
        compact_binding.valid = reuse;
    } else if (profile_render) {
        ++optimization_stats.layout_reuse;
    }
    bound_layout = false;
}

static void copy_indices_u16(uint16_t *out, const uint32_t *in, uint32_t count, uint32_t base)
{
    const uint32x4_t offset = vdupq_n_u32(base);
    uint32_t i = 0;
    for (; count - i >= 8; i += 8) {
        const uint16x4_t lo = vmovn_u32(vsubq_u32(vld1q_u32(in + i), offset));
        const uint16x4_t hi = vmovn_u32(vsubq_u32(vld1q_u32(in + i + 4), offset));
        vst1q_u16(out + i, vcombine_u16(lo, hi));
    }
    for (; i < count; ++i)
        out[i] = (uint16_t)(in[i] - base);
}

static void draw(const Nv2aRawBatch *b)
{
    if (!b->vertex_count || !b->index_count) return;
    const bool trace = deko_backend.flags & NV2A_BACKEND_RAW_TRACE;
    uint64_t start = (profile_render || trace) ? armGetSystemTick() : 0;
    ready();
    const uint32_t *r = b->regs;
    last_clear.format = r[0x208 / 4];
    last_clear.horizontal = r[0x1d98 / 4];
    last_clear.vertical = r[0x1d9c / 4];
    const uint32_t shader_program = r[0x1e70 / 4];
    const Program *program = b->backend_program;
    if (!program) {
        Nv2aPshKey key;
        scrap_nv2a_pixel_key(r, &key);
        program = shader_for(b, &key);
    }
    Image *depth;
    Image *color = render_target(&b->surface, b->zeta_va, zmax_of(r[0x208 / 4]), &depth);
    bool compact = compact_vertices && b->attr_present != UINT16_MAX;
    unsigned packed_mask = b->attr_present & (uint16_t)~b->attr_native;
    unsigned stride = compact ? __builtin_popcount(packed_mask) * 16 : VERTEX_STRIDE;
    uint64_t vertices = (uint64_t)b->vertex_count * stride;
    uint64_t vertex_uploads = vertices + b->native_vertex_bytes;
    if (profile_render) optimization_stats.vertex_bytes += vertex_uploads;
    /* The executor has already proven the index span. Leave 0xffff unused. */
    const bool narrow = (draw_optimizations & DRAW_UINT16) && !nv2a_raw_batch_hook &&
                        b->vertex_count <= UINT16_MAX;
    uint64_t indices = (uint64_t)b->index_count * (narrow ? 2 : 4);
    TextureStage stages[4];
    uint64_t texture_start = trace ? armGetSystemTick() : 0;
    for (unsigned i = 0; i < 4; ++i) {
        stages[i] = prepare_texture(b, i, (shader_program >> (5 * i)) & 31, color);
        if (stages[i].upload) upload_texture(&stages[i]);
    }
    uint64_t texture_ticks = trace ? armGetSystemTick() - texture_start : 0;
    reserve(vertex_uploads + indices + 8192);
    uint64_t recording_start = profile_render ? armGetSystemTick() : 0;
    const int32_t alpha_func = r[0x300 / 4] ? (int32_t)r[0x33c / 4] : 0x207;
    const bool no_alpha = alpha_func == 0x207 && program->fragment_no_alpha;
    const DkShader *fragment_shader = no_alpha ? program->fragment_no_alpha : &program->fragment;
    if (bound_program != program || bound_fragment != fragment_shader ||
        (!reuse_state && !(draw_optimizations & DRAW_REUSE_BINDINGS))) {
        texture_binding.valid = false;
        const DkShader *shaders[] = {&program->vertex, fragment_shader};
        dkCmdBufBindShaders(commands, DkStageFlag_GraphicsMask, shaders, 2);
        bound_program = program;
        bound_fragment = fragment_shader;
        ++program_binds;
    }
    FragmentUniforms fragment = {
        .alpha_func = alpha_func,
        .alpha_ref = (float)(r[0x340 / 4] & 255),
    };
    bind_textures(stages, color, &fragment);
    for (unsigned i = 1; i < 4; ++i) {
        unsigned base = (0x1b00 + i * 0x40) / 4;
        memcpy(fragment.bump[i], r + base + 10, sizeof fragment.bump[i]);
        memcpy(fragment.bump_lum[i], r + base + 14, 2 * sizeof(float));
    }
    for (unsigned i = 0; i < 8; ++i) {
        argb(r[0xa60 / 4 + i], fragment.c0[i]);
        argb(r[0xa80 / 4 + i], fragment.c1[i]);
    }
    argb(r[0x1e20 / 4], fragment.fc0);
    argb(r[0x1e24 / 4], fragment.fc1);
    for (unsigned i = 0; i < 4; ++i)
        fragment.fog[i] = ((r[0x2a8 / 4] >> (i * 8)) & 255) / 255.0f;
    VertexUniforms vertex = {
        .surf = {2.0f / color->width, 2.0f / color->height, 1.0f / zmax_of(r[0x208 / 4]), 0},
        .aa = {last_aa_x, last_aa_y}, .transform = b->xform == 1,
    };
    memcpy(vertex.matrix, b->composite, sizeof vertex.matrix);
    memcpy(vertex.offset, b->vp_offset, sizeof vertex.offset);
    if (b->xform != 2)
        nv2a_gl_fixed_fog_uniforms(r, vertex.fixed_fog);
    uniform(DkStage_Vertex, 0, &vertex, sizeof vertex);
    uniform(DkStage_Fragment, 1, &fragment, sizeof fragment);
    if (b->xform == 2) {
        bind_vertex_constants(b, program);
    } else {
        float lighting[NV2A_FFP_ROWS][4];
        nv2a_gl_ffp_uniforms(r, b->xform == 1 && r[0x314 / 4] && (b->attr_present & 4), lighting);
        uniform(DkStage_Vertex, 7, lighting, sizeof lighting);
    }
    void *dst;
    uint64_t vertex_start = trace ? armGetSystemTick() : 0;
    if (compact) {
        bind_compact_vertices(b, (uint32_t)vertices);
    } else {
        compact_binding.valid = false;
        DkGpuAddr address = upload((uint32_t)vertices, 256, &dst);
        memcpy(dst, b->attrs, (size_t)vertices);
        if (!reuse_state || !bound_layout) {
            dkCmdBufBindVtxAttribState(commands, vertex_attributes, NV2A_RAW_ATTRS);
            dkCmdBufBindVtxBufferState(commands, &vertex_buffer, 1);
            bound_layout = true;
        }
        dkCmdBufBindVtxBuffer(commands, 0, address, (uint32_t)vertices);
    }
    uint64_t index_start = trace ? armGetSystemTick() : 0;
    DkGpuAddr index_address = upload((uint32_t)indices, 16, &dst);
    if (narrow) {
        copy_indices_u16(dst, b->indices, b->index_count, b->index_base);
        if (profile_render) optimization_stats.saved_index_bytes += indices;
    } else if (b->index_base)
        nv2a_copy_rebased_indices(dst, b->indices, b->index_count, b->index_base,
                                  deko_backend.flags & NV2A_BACKEND_RAW_SIMD);
    else
        memcpy(dst, b->indices, (size_t)indices);
    dkCmdBufBindIdxBuffer(commands, narrow ? DkIdxFormat_Uint16 : DkIdxFormat_Uint32, index_address);
    uint64_t index_ticks = trace ? armGetSystemTick() - index_start : 0;
    bind_target(color, depth);
    draw_state(b, color, depth);
    static const DkPrimitive topology[] = {
        DkPrimitive_Points, DkPrimitive_Points, DkPrimitive_Lines, DkPrimitive_LineLoop,
        DkPrimitive_LineStrip, DkPrimitive_Triangles, DkPrimitive_TriangleStrip,
        DkPrimitive_TriangleFan, DkPrimitive_Quads, DkPrimitive_QuadStrip, DkPrimitive_Polygon,
    };
    if (!b->prim || b->prim >= sizeof topology / sizeof topology[0])
        fail("unsupported primitive", b->prim);
    dkCmdBufDrawIndexed(commands, topology[b->prim], b->index_count, 1, 0, 0, 0);
    if (profile_render) {
        uint64_t end = armGetSystemTick();
        draw_ticks += end - start;
        recording_ticks += end - recording_start;
    }
    if (trace) {
        uint64_t end = armGetSystemTick();
        orbit_trace_draw(b, false, end, texture_ticks, index_start - vertex_start,
                         index_ticks, end - start, (uint32_t)vertices, (uint32_t)indices);
    }
    no_alpha_draws += no_alpha;
    if (!drawn++) fprintf(stderr, "[DEKO3D] first live NV2A draw, surface=%08x mode=%05x indices=%u\n",
                         b->surface.color_va, shader_program, b->index_count);
}

static void set_draw_optimizations(unsigned mode)
{
    draw_optimizations = mode & (DRAW_INPUT_USAGE | DRAW_REUSE_BINDINGS |
                                 DRAW_UINT16 | DRAW_FUSED_INDICES | DRAW_REPACK_NATIVE |
                                 DRAW_SHORT3_BOUNDS | DRAW_GPU_CLIP_SHORT3 |
                                 DRAW_CACHE_BOUNDS | DRAW_RESIDENT_VERTICES);
    deko_backend.short3_bounds = draw_optimizations & DRAW_CACHE_BOUNDS ? cached_short3_bounds : NULL;
    deko_backend.flags &= ~(NV2A_BACKEND_RAW_SELECT_INPUTS | NV2A_BACKEND_RAW_FUSED_INDICES |
                            NV2A_BACKEND_RAW_REPACK_NATIVE | NV2A_BACKEND_SHORT3_BOUNDS |
                            NV2A_BACKEND_GPU_CLIP_SHORT3);
    if (draw_optimizations & DRAW_GPU_CLIP_SHORT3)
        deko_backend.flags |= NV2A_BACKEND_GPU_CLIP_SHORT3;
    if (draw_optimizations & DRAW_SHORT3_BOUNDS)
        deko_backend.flags |= NV2A_BACKEND_SHORT3_BOUNDS;
    if (draw_optimizations & DRAW_REPACK_NATIVE)
        deko_backend.flags |= NV2A_BACKEND_RAW_REPACK_NATIVE;
    if ((draw_optimizations & DRAW_FUSED_INDICES) && (deko_backend.flags & NV2A_BACKEND_RAW_SIMD))
        deko_backend.flags |= NV2A_BACKEND_RAW_FUSED_INDICES;
    if (usage_shader_library && (draw_optimizations & DRAW_INPUT_USAGE))
        deko_backend.flags |= NV2A_BACKEND_RAW_SELECT_INPUTS;
}

void scrap_deko_install(void)
{
    const char *compact = getenv("RECOMP_DEKO_COMPACT_VERTICES");
    compact_vertices = !compact || strcmp(compact, "0") != 0;
    const char *simd = getenv("RECOMP_DEKO_VERTEX_SIMD");
    bool vertex_simd = !simd || strcmp(simd, "0") != 0;
    const char *cmp = getenv("RECOMP_DEKO_PACKED_CMP");
    bool packed_cmp = compact_vertices && (!cmp || strcmp(cmp, "0") != 0);
    const char *native = getenv("RECOMP_DEKO_NATIVE_VERTICES");
    bool native_vertices = compact_vertices && (!native || strcmp(native, "0") != 0);
    const char *indices = getenv("RECOMP_DEKO_DIRECT_INDICES");
    bool direct_indices = !indices || strcmp(indices, "0") != 0;
    const char *gather = getenv("RECOMP_DEKO_GATHER_IN_UPLOAD");
    bool gather_in_upload = compact_vertices && (!gather || strcmp(gather, "0") != 0);
    deko_backend = (Nv2aBackend){
        .clear = clear, .flip = flip, .draw_raw = draw,
        .select_raw_inputs = select_raw_inputs,
        .trace_culled = orbit_trace_culled,
        .flags = NV2A_BACKEND_RAW_CULL_EARLY
               | (compact_vertices ? NV2A_BACKEND_RAW_PACKED : 0)
               | (native_vertices ? NV2A_BACKEND_RAW_NATIVE : 0)
               | (vertex_simd ? NV2A_BACKEND_RAW_SIMD : 0)
               | (direct_indices ? NV2A_BACKEND_RAW_ABS_INDICES : 0)
               | (packed_cmp ? NV2A_BACKEND_RAW_CMP : 0)
               | (gather_in_upload ? NV2A_BACKEND_RAW_GATHER_IN_UPLOAD : 0),
    };
    const char *trace = getenv("RECOMP_DEKO_ORBIT_TRACE");
    orbit_trace.enabled = trace && strcmp(trace, "0") != 0;
    const char *opts = getenv("RECOMP_DEKO_DRAW_OPTIMIZATIONS");
    set_draw_optimizations(opts ? strtoul(opts, NULL, 0) :
                           DRAW_FUSED_INDICES | DRAW_REPACK_NATIVE |
                           (usage_shader_library ? DRAW_INPUT_USAGE | DRAW_REUSE_BINDINGS | DRAW_UINT16 : 0));
    nv2a_backend_register(&deko_backend);
    fprintf(stderr, "[BOOT] live NV2A deko3d backend installed\n");
}

void scrap_deko_finish(void)
{
    if (!device) return;
    drain();
    dkQueueWaitIdle(queue);
}
