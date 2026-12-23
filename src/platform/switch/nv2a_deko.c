/* Live NV2A renderer. Shader binaries are compiled locally from NVPC records. */
#include "nv2a_deko.h"
#include "nv2a_deko_cache.h"
#include "nv2a_deko_program.h"
#ifdef SCRAP_SWITCH_RUNTIME_UAM
#include "nv2a_deko_uam.h"
#include "uam_compile_notice.h"
#include <sys/stat.h>
#endif
#include "hitch_trace.h"
#include "skinning_gpu.h"
#include "../../runtime/nv2a_deko_shader.h"
#include "gl_lighting.h"
#include "gl_vsh.h"
#include "nv2a_backend.h"
#include "xbox_memory_layout.h"
#include <arm_neon.h>
#include <deko3d.h>
#include <errno.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include "panel.h"
#include "sd_diagnostics.h"

#define SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-shaders.bin"
#define USAGE_SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-shaders-usage.bin"
#define NO_ALPHA_SHADER_FILE "sdmc:/switch/scrapcomp-nx/deko-fragments-no-alpha.bin"
#define MISSED_FILE "sdmc:/switch/scrapcomp-nx/diag/deko-missing.nvpc"
#ifdef SCRAP_UAM_ABC
#define ABC_DIR "sdmc:/switch/scrapcomp-uam-abc"
#define UAM_DIAG ABC_DIR
#define UAM_DISK ABC_DIR "/cache"
extern char scrap_uam_abc_mode[2];
#else
#define UAM_DIAG "sdmc:/switch/scrapcomp-nx/diag/deko-uam"
#define UAM_DISK "sdmc:/switch/scrapcomp-nx/cache"
#endif
enum {
    SCREEN_W = 1280, SCREEN_H = 720, ARENA_BYTES = 32 * 1024 * 1024,
    COMMAND_BYTES = 512 * 1024, CODE_BYTES = 8 * 1024 * 1024, IN_FLIGHT = 3,
    MAX_SURFACES = 192, MAX_PROGRAMS = 4096, MAX_TEXTURES = 512,
    TEXTURE_BUDGET = 80 * 1024 * 1024,
    LIST_RECORD_LIMIT = 256,
    DESCRIPTOR_SLOTS = 1 + 4 * LIST_RECORD_LIMIT,
    DESCRIPTOR_BUCKETS = 2048,
};
enum {
    DESCRIPTOR_RESERVE = DESCRIPTOR_SLOTS * (sizeof(DkImageDescriptor) + sizeof(DkSamplerDescriptor)) +
                         DK_IMAGE_DESCRIPTOR_ALIGNMENT + DK_SAMPLER_DESCRIPTOR_ALIGNMENT,
};

typedef struct {
    DkImage image;
    DkMemBlock memory;
    DkImageFormat format;
    uint32_t width, height, size;
    bool main_view;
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
    Program program;
    DkShader vertex, fragment;
} SeedProgram;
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
static DkMemBlock arena, command_memory, code, readback;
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
static DkMemBlock hitch_timestamp_memory;
static DkGpuAddr hitch_timestamp_gpu;
static uint32_t hitch_skin_vertices[IN_FLIGHT];
static const volatile uint64_t *hitch_timestamp_cpu;
static HitchGpuList hitch_pending[IN_FLIGHT];
static HitchFrame hitch_frame;
typedef struct {
    uint64_t ticks, bytes, upload_bytes, last_tick;
    uint32_t sequence, flip, draws, streams;
} RepackFrame;
static RepackFrame repack_frame;
static uint32_t repack_last_draw;
static volatile struct {
    uint32_t latest, reserved;
    RepackFrame records[HITCH_FRAME_CAPACITY];
} scrap_repack_frames;
enum { REPACK_FORMATS = 64 };
typedef struct {
    uint64_t ticks, bytes, draws, streams, vertices;
    uint32_t source_stride, stride, attributes, last_draw;
    uint8_t format[NV2A_RAW_ATTRS];
} RepackFormat;
static volatile RepackFormat scrap_repack_formats[REPACK_FORMATS];
/* Adds a controlled amount of PFIFO work during timing experiments only. */
static volatile uint32_t scrap_repack_probe_scale __attribute__((used));
static uint64_t hitch_trace_deadline;
static unsigned hitch_first_draw, hitch_uploads, hitch_builds, hitch_hits;
static bool hitch_list_started;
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
static volatile bool use_texture_tables;
static unsigned texture_descriptor_builds, texture_descriptor_hits;
static struct {
    DkImageDescriptor *images;
    DkSamplerDescriptor *samplers;
    DkGpuAddr images_gpu, samplers_gpu;
    struct {
        DkGpuAddr image;
        uint32_t sampler;
    } keys[DESCRIPTOR_SLOTS];
    uint16_t slots[DESCRIPTOR_BUCKETS];
    DkResHandle last_handles[4];
    unsigned count;
    bool bound, handles_valid;
} texture_table;
static Image *last_color;
static uint32_t last_aa_x = 1, last_aa_y = 1;
static struct {
    uint32_t format, horizontal, vertical;
} last_clear;
static SeedProgram programs[MAX_PROGRAMS];
static DkShader *no_alpha_shaders;
static unsigned primary_program_count, program_count, drawn, flips, seen_video;
static bool programs_ready;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
static DekoUamCache *runtime_cache;
static bool runtime_uam, force_ram_miss, dump_uam_sources, code_upload_pending, logged_seed_hit;
static uint64_t forced_uam_id;
static uint32_t shader_code_at;
static bool uam_compile_notice;
#endif
static unsigned submissions, texture_uploads, no_alpha_draws, depth_only_draws;
static unsigned shadow_pairs, shadow_queued;
static bool shadow_pairing, fixed_depth_only;
static void flush_shadows(void);
static const Nv2aRawBatch *position_vertices(const Nv2aRawBatch *b, Nv2aRawBatch *view);
static unsigned unchanged_state_skips;
static uint64_t hitch_depth_ticks;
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
    uint32_t latest, no_alpha_draws, depth_only_draws, unchanged_state_skips;
    uint32_t shadow_pairs, shadow_queued;
    FrameTiming records[FRAME_TIMING_CAPACITY];
} deko_frame_timings;
#ifdef SCRAP_UAM_ABC
enum { ABC_ID_CAP = 8192 };
static uint64_t abc_ids[ABC_ID_CAP];
static unsigned char abc_occupied[ABC_ID_CAP];
static unsigned abc_unique, abc_overflow, abc_seed_hits;
static struct {
    uint64_t sampled_memory, peak_sampled_memory;
    uint32_t sequence, unique, lost, seed_hits, code, seed_loaded;
    uint32_t pair_ram, pair_disk, pair_compile, stage_ram, stage_disk, stage_reads;
    uint32_t stage_invalid, stage_io, stage_writes, stage_write_errors, stage_compiles;
} volatile scrap_uam_abc_stats;
_Static_assert(sizeof(scrap_uam_abc_stats) == 88, "ABC snapshot layout");

static void abc_observe(uint64_t id)
{
    size_t i = (id ^ (id >> 32)) & (ABC_ID_CAP - 1);
    for (size_t n = 0; n < ABC_ID_CAP; ++n, i = (i + 1) & (ABC_ID_CAP - 1)) {
        if (!abc_occupied[i]) {
            abc_occupied[i] = 1;
            abc_ids[i] = id;
            ++abc_unique;
            return;
        }
        if (abc_ids[i] == id) return;
    }
    ++abc_overflow;
}

static void abc_snapshot(unsigned sequence)
{
    uint64_t bytes;
    if (R_SUCCEEDED(svcGetInfo(&bytes, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) {
        scrap_uam_abc_stats.sampled_memory = bytes;
        if (bytes > scrap_uam_abc_stats.peak_sampled_memory)
            scrap_uam_abc_stats.peak_sampled_memory = bytes;
    }
    DekoUamStats s = deko_uam_stats(runtime_cache);
    scrap_uam_abc_stats.unique = abc_unique;
    scrap_uam_abc_stats.lost = abc_overflow;
    scrap_uam_abc_stats.seed_hits = abc_seed_hits;
    scrap_uam_abc_stats.code = shader_code_at;
    scrap_uam_abc_stats.seed_loaded = program_count;
#define ABC_FIELD(f) scrap_uam_abc_stats.f = s.f
    ABC_FIELD(pair_ram); ABC_FIELD(pair_disk); ABC_FIELD(pair_compile);
    ABC_FIELD(stage_ram); ABC_FIELD(stage_disk); ABC_FIELD(stage_reads);
    ABC_FIELD(stage_invalid); ABC_FIELD(stage_io); ABC_FIELD(stage_writes);
    ABC_FIELD(stage_write_errors); ABC_FIELD(stage_compiles);
#undef ABC_FIELD
    scrap_uam_abc_stats.sequence = sequence;
}
#endif
static unsigned dump_interval;
static bool trace_transfers;
static unsigned sync_io_after;
static bool decode_bc;
static bool profile_render, reuse_state, compact_vertices;
#include "profile_shaders.inc"
static DkShader depth_vertex, skinning_compute, world_vertex, zonly_vertex;
static const DkShader *bound_vertex, *bound_fragment;
static DkGpuAddr bound_color, bound_depth;
static bool bound_layout;
typedef struct {
    uint32_t write_mask, blend_enable, blend_op, blend_src, blend_dst, blend_color;
} DrawColorState;
static DrawColorState bound_draw_color;
static bool bound_draw_color_valid;
typedef struct {
    uint32_t depth_test, depth_write, depth_compare, stencil_test;
    uint32_t stencil_compare, stencil_fail, stencil_depth_fail, stencil_front_pass, stencil_back_pass;
    uint32_t stencil_write_mask, stencil_ref, stencil_read_mask;
} DrawDepthStencilState;
static DrawDepthStencilState bound_depth_stencil;
static DkScissor bound_scissor;
static DkFace bound_cull;
static DkFrontFace bound_front;
static bool bound_depth_stencil_valid, bound_scissor_valid, bound_raster_valid;
enum { DRAW_INPUT_USAGE = 1, DRAW_REUSE_BINDINGS = 2, DRAW_UINT16 = 4,
       DRAW_FUSED_INDICES = 8, DRAW_REPACK_NATIVE = 16, DRAW_SHORT3_BOUNDS = 32,
       DRAW_GPU_CLIP_SHORT3 = 128, DRAW_CACHE_BOUNDS = 256,
       DRAW_RESIDENT_VERTICES = 512, DRAW_GPU_GEOMETRY = 1024 };
static volatile struct {
    uint32_t short3_draws, rebased_indices;
} deko_gpu_geometry;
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
    uint64_t waited = armGetSystemTick() - before;
    if (scrap_hitch_chain && hitch_pending[i].submit_tick)
        scrap_chain_event(HITCH_FENCE, before, before + waited, hitch_pending[i].frame,
                          (uint32_t)hitch_pending[i].submit_tick);
    wait_ticks += waited;
    if (hitch_pending[i].submit_tick) {
        HitchGpuList row = hitch_pending[i];
        hitch_pending[i].submit_tick = 0;
        row.gpu_start_ns = dkTimestampToNs(hitch_timestamp_cpu[i * 4 + 1]);
        row.gpu_end_ns = dkTimestampToNs(hitch_timestamp_cpu[i * 4 + 3]);
        row.fence_ticks = waited;
        if (!row.gpu_start_ns || row.gpu_end_ns <= row.gpu_start_ns) {
            ++scrap_hitch_gpu.invalid;
        } else {
            row.sequence = scrap_hitch_gpu.latest + 1;
            scrap_hitch_gpu.records[(row.sequence - 1) % HITCH_LIST_CAPACITY] = row;
            scrap_hitch_gpu.latest = row.sequence;
        }
    }
    if (hitch_skin_vertices[i]) {
        const uint64_t *timestamps = &hitch_timestamp_cpu[(IN_FLIGHT + i) * 4];
        const uint64_t begin = dkTimestampToNs(timestamps[1]);
        const uint64_t end = dkTimestampToNs(timestamps[3]);
        if (begin && end > begin) {
            atomic_fetch_add_explicit(&scrap_gpu_skin_profile.gpu_ns, end - begin, memory_order_relaxed);
            atomic_fetch_add_explicit(&scrap_gpu_skin_profile.gpu_samples, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&scrap_gpu_skin_profile.sampled_vertices,
                                      hitch_skin_vertices[i], memory_order_relaxed);
        }
        hitch_skin_vertices[i] = 0;
    }
    in_flight[i] = false;
    geometry_used[i] = 0;
}

static void invalidate_fixed_draw_state(void)
{
    bound_draw_color_valid = false;
    bound_depth_stencil_valid = false;
    bound_scissor_valid = false;
    bound_raster_valid = false;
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
    if (hitch_list_started) {
        dkCmdBufReportCounter(commands, DkCounter_Timestamp, hitch_timestamp_gpu + slice * 32 + 16);
        hitch_pending[slice] = (HitchGpuList){
            .submit_tick = armGetSystemTick(), .frame = flips + 1,
            .draws = drawn - hitch_first_draw, .arena_bytes = cursor,
        };
        hitch_list_started = false;
    }
    uint64_t issue = scrap_hitch_chain && hitch_pending[slice].submit_tick ? armGetSystemTick() : 0;
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(commands));
    dkQueueSignalFence(queue, &pending[slice], false);
    dkQueueFlush(queue);
    if (issue) scrap_chain_event(HITCH_SUBMIT, issue, armGetSystemTick(), flips + 1,
                                (uint32_t)hitch_pending[slice].submit_tick);
    in_flight[slice] = true;
    ++submissions;
    slice = (slice + 1) % IN_FLIGHT;
    wait_slice(slice);
    dkCmdBufClear(commands);
    dkCmdBufAddMemory(commands, command_memory, slice * COMMAND_BYTES, COMMAND_BYTES);
    cursor = recorded = 0;
    bound_vertex = NULL;
    bound_fragment = NULL;
    bound_color = bound_depth = 0;
    bound_layout = false;
    invalidate_fixed_draw_state();
    compact_binding.valid = current_attributes.valid = texture_binding.valid = false;
    vertex_constants.valid = false;
    texture_table.images = NULL;
    texture_table.bound = texture_table.handles_valid = false;
}

static void drain(void)
{
    submit();
    for (unsigned i = 0; i < IN_FLIGHT; ++i) wait_slice(i);
}

static void reserve(uint64_t bytes)
{
    if (bytes > ARENA_BYTES) fail("draw exceeds upload arena", (uint32_t)bytes);
    if (cursor + bytes > ARENA_BYTES || recorded >= LIST_RECORD_LIMIT) submit();
    if (!recorded && scrap_hitch_trace) {
        if (!hitch_timestamp_memory) {
            hitch_timestamp_memory = memory(DK_MEMBLOCK_ALIGNMENT, DkMemBlockFlags_CpuUncached |
                                             DkMemBlockFlags_GpuUncached | DkMemBlockFlags_ZeroFillInit);
            hitch_timestamp_gpu = dkMemBlockGetGpuAddr(hitch_timestamp_memory);
            hitch_timestamp_cpu = dkMemBlockGetCpuAddr(hitch_timestamp_memory);
        }
        hitch_first_draw = drawn;
        hitch_list_started = true;
        dkCmdBufReportCounter(commands, DkCounter_Timestamp, hitch_timestamp_gpu + slice * 32);
    }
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
    if (!w || !h || w > 2560 || h > 2048) fail("invalid surface extent", va);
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

static void place_shader(const void *data, DkShader *shader, uint32_t size, uint32_t *at)
{
    const uint32_t end = CODE_BYTES - DK_SHADER_CODE_UNUSABLE_SIZE;
    if (*at > end || size < 32 || size > end - *at ||
        align_up(size, DK_SHADER_CODE_ALIGNMENT) > end - *at)
        fail("invalid shader size or code arena exhausted", size);
    if (memcmp(data, "DKSH", 4)) fail("invalid DKSH payload", size);
    memcpy((uint8_t *)dkMemBlockGetCpuAddr(code) + *at, data, size);
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, code, *at);
    dkShaderInitialize(shader, &maker);
    if (!dkShaderIsValid(shader)) fail("shader validation failed", *at);
    *at += align_up(size, DK_SHADER_CODE_ALIGNMENT);
}

static void load_shader(FILE *file, DkShader *shader, uint32_t size, uint32_t *at)
{
    if (size > CODE_BYTES) fail("invalid shader size", size);
    void *data = malloc(size);
    if (!data || fread(data, 1, size, file) != size) fail("invalid DKSH payload", size);
    place_shader(data, shader, size, at);
    free(data);
}

static FILE *open_library(bool usage, bool optional, uint32_t *count)
{
    const char *path = usage ? USAGE_SHADER_FILE : SHADER_FILE;
    FILE *file = fopen(path, "rb");
    if (!file) {
        if (optional && errno == ENOENT) {
            *count = 0;
            return NULL;
        }
        fail("cannot open deko3d shader library", 0);
    }
    uint32_t header[2];
    const uint32_t magic = usage ? 0x31554453 : 0x324b4453;
    if (fread(header, sizeof header, 1, file) != 1 || header[0] != magic ||
        !header[1] || header[1] > MAX_PROGRAMS) fail("invalid deko3d shader library", 0);
    *count = header[1];
    return file;
}

void scrap_deko_check_library(void)
{
    bool optional = false;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    const char *enabled = getenv("RECOMP_DEKO_UAM");
    runtime_uam = !enabled || !strcmp(enabled, "1");
    const char *force = getenv("RECOMP_DEKO_UAM_FORCE_MISS");
    const char *dump = getenv("RECOMP_DEKO_UAM_DUMP");
    const char *notice = getenv("RECOMP_DEKO_UAM_NOTICE");
    if ((enabled && strcmp(enabled, "0") && !runtime_uam) ||
        ((force || dump || notice) && !runtime_uam) || (dump && strcmp(dump, "1")) ||
        (notice && strcmp(notice, "0") && strcmp(notice, "1")))
        fail("invalid runtime UAM diagnostics configuration", 0);
    if (force) {
        if (strlen(force) != 16 || strspn(force, "0123456789abcdefABCDEF") != 16)
            fail("UAM forced-miss key must be 16 hex digits", 0);
        forced_uam_id = strtoull(force, NULL, 16);
        force_ram_miss = true;
    }
    dump_uam_sources = dump != NULL;
    uam_compile_notice = notice && !strcmp(notice, "1");
    optional = runtime_uam;
    if (runtime_uam) {
        fprintf(stderr, "[DEKO-UAM] enabled sync optLevel=3, RAM+SD build=%s forced=%s\n",
                deko_uam_cache_build(), force ? force : "none");
    }
#else
    const char *enabled = getenv("RECOMP_DEKO_UAM");
    if ((enabled && strcmp(enabled, "0")) || getenv("RECOMP_DEKO_UAM_FORCE_MISS") ||
        getenv("RECOMP_DEKO_UAM_DUMP") || getenv("RECOMP_DEKO_UAM_NOTICE"))
        fail("this game build has no runtime UAM", 0);
#endif
#ifdef SCRAP_UAM_ABC
    if (runtime_uam) {
        fprintf(stderr, "[UAM-ABC] legacy SDK2/SDU1/SDO1 deliberately not opened\n");
        return;
    }
    uint32_t abc_count;
    FILE *abc_seed = open_library(false, false, &abc_count);
    fclose(abc_seed);
    fprintf(stderr, "[UAM-ABC] SDK2 control: %u entries; SDU1/SDO1 not opened\n", abc_count);
    return;
#endif
    FILE *usage = fopen(USAGE_SHADER_FILE, "rb");
    if (usage) {
        uint32_t header[2];
        usage_shader_library = fread(header, sizeof header, 1, usage) == 1
                            && header[0] == 0x31554453 && header[1] && header[1] <= MAX_PROGRAMS;
        fclose(usage);
    }
    uint32_t count;
    FILE *file = open_library(usage_shader_library, optional, &count);
    if (file) fclose(file);
}

static Program *find_seed_range(uint64_t id, unsigned lo, unsigned hi)
{
    unsigned end = hi;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (programs[mid].program.id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo < end && programs[lo].program.id == id ? &programs[lo].program : NULL;
}

static Program *find_program(uint64_t id)
{
    Program *p = find_seed_range(id, 0, primary_program_count);
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (!p && program_count > primary_program_count)
        p = find_seed_range(id, primary_program_count, program_count);
#endif
    return p;
}

static void load_no_alpha_fragments(uint32_t *at)
{
    FILE *file = fopen(NO_ALPHA_SHADER_FILE, "rb");
    if (!file) return;
    uint32_t header[2];
    if (fread(header, sizeof header, 1, file) != 1 || header[0] != 0x314f4453 ||
        !header[1] || header[1] > MAX_PROGRAMS)
        fail("invalid no-alpha shader directory", 0);
    no_alpha_shaders = calloc(header[1], sizeof *no_alpha_shaders);
    if (!no_alpha_shaders) fail("no-alpha shader allocation failed", header[1]);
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
                program->fragment_no_alpha = &no_alpha_shaders[i];
                ++matched;
            }
        }
        load_shader(file, &no_alpha_shaders[i], group[1], at);
    }
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) fail("invalid no-alpha shader tail", 0);
    fprintf(stderr, "[DEKO3D] no-alpha fragments for %u/%u programs\n", matched, program_count);
}

#ifdef SCRAP_SWITCH_RUNTIME_UAM
static void skip_seed_stage(FILE *file, uint32_t size)
{
    uint8_t scratch[1024];
    if (size < 32 || size > CODE_BYTES) fail("invalid duplicate SDK2 stage size", size);
    for (uint32_t remaining = size; remaining;) {
        unsigned bytes = remaining < sizeof scratch ? remaining : sizeof scratch;
        if (fread(scratch, 1, bytes, file) != bytes) fail("truncated duplicate SDK2 stage", size);
        remaining -= bytes;
    }
}
#endif

static void load_seed(bool usage, bool optional, uint32_t *at)
{
    unsigned count;
    FILE *file = open_library(usage, optional, &count);
    if (!file) return;
    uint64_t previous = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint64_t id;
        uint32_t sizes[2];
        if (fread(&id, sizeof id, 1, file) != 1 ||
            fread(sizes, sizeof sizes, 1, file) != 1 ||
            (i && id <= previous)) fail("invalid shader directory", i);
        previous = id;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
        /* SDU1 wins for overlapping legacy IDs. SDK2 still covers all other IDs. */
        if (!usage && primary_program_count && find_seed_range(id, 0, primary_program_count)) {
            skip_seed_stage(file, sizes[0]);
            skip_seed_stage(file, sizes[1]);
            continue;
        }
#endif
        if (program_count == MAX_PROGRAMS) fail("legacy shader table exhausted", i);
        SeedProgram *entry = &programs[program_count++];
        Program *p = &entry->program;
        *p = (Program){.id = id, .vertex = &entry->vertex, .fragment = &entry->fragment,
                       .inputs = UINT16_MAX, .const_rows = VP_CONSTANTS};
        if (usage) {
            uint16_t layout[2];
            if (fread(layout, sizeof layout, 1, file) != 1 || !layout[1] || layout[1] > VP_CONSTANTS)
                fail("invalid vertex shader usage", i);
            p->inputs = layout[0];
            p->const_rows = layout[1];
        }
        load_shader(file, &entry->vertex, sizes[0], at);
        load_shader(file, &entry->fragment, sizes[1], at);
    }
    if (fgetc(file) != EOF || ferror(file) || fclose(file)) fail("invalid shader library tail", 0);
}

static void load_programs(void)
{
    uint32_t at = 0;
    bool optional = false;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    optional = runtime_uam;
#endif
#ifdef SCRAP_UAM_ABC
    if (!runtime_uam)
#endif
    load_seed(usage_shader_library, optional, &at);
    primary_program_count = program_count;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (runtime_uam && usage_shader_library) load_seed(false, true, &at);
    if (force_ram_miss && !find_program(forced_uam_id))
        fail("UAM forced-miss key is not in the legacy library", 0);
#endif
#ifndef SCRAP_UAM_ABC
    if (program_count) load_no_alpha_fragments(&at);
#endif
    extern const uint8_t _binary_nv2a_depth_vert_dksh_start[], _binary_nv2a_depth_vert_dksh_end[];
    place_shader(world_bin,&world_vertex,sizeof world_bin,&at);
    place_shader(zonly_bin,&zonly_vertex,sizeof zonly_bin,&at);
    place_shader(_binary_nv2a_depth_vert_dksh_start, &depth_vertex,
                 _binary_nv2a_depth_vert_dksh_end - _binary_nv2a_depth_vert_dksh_start, &at);
    if (scrap_gpu_skinning) {
        extern const uint8_t _binary_skinning_comp_dksh_start[], _binary_skinning_comp_dksh_end[];
        place_shader(_binary_skinning_comp_dksh_start, &skinning_compute,
                     _binary_skinning_comp_dksh_end - _binary_skinning_comp_dksh_start, &at);
    }
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    shader_code_at = at;
    if (runtime_uam && CODE_BYTES - DK_SHADER_CODE_UNUSABLE_SIZE - at < 512 * 1024)
        fail("legacy library leaves less than 512 KiB for runtime UAM", at);
#endif
    programs_ready = true;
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
    /* Each submission publishes the CPU writes and flushes the queue. deko3d
     * invalidates GPU caches before the next batch; the fence guards reuse
     * of the entire upload slice. */
    arena = memory(IN_FLIGHT * ARENA_BYTES, cpu_access | DkMemBlockFlags_GpuCached);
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
    qm.flags = DkQueueFlags_Graphics | (scrap_gpu_skinning ? DkQueueFlags_Compute : 0);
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
    profile_render = scrap_diag_active();
    reuse_state = getenv("RECOMP_DEKO_REUSE_STATE") != NULL;
    fprintf(stderr, "[DEKO3D] device and swapchain ready\n");
}

static const Program *shader_for(const Nv2aRawBatch *b, const Nv2aPshKey *key)
{
    if (!programs_ready) load_programs();
    if (b->xform == 2 && (!b->vp_program || b->vp_slots > SCRAP_VP_MAX || b->vp_start >= b->vp_slots))
        fail("invalid vertex program", b->vp_start);
    uint64_t id = scrap_nv2a_shader_id(key, b->xform, b->vp_program, b->vp_start, b->vp_slots);
    const Program *program;
#ifdef SCRAP_UAM_ABC
    abc_observe(id);
#endif
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (runtime_uam) {
        program = deko_uam_find(runtime_cache, id, key, b->xform, b->vp_program, b->vp_start, b->vp_slots);
        if (program) return program;
    }
#endif
    program = find_program(id);
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    const bool forced = runtime_uam && force_ram_miss && id == forced_uam_id;
    if (program && !forced) {
#ifdef SCRAP_UAM_ABC
        ++abc_seed_hits;
#endif
        if (runtime_uam && !logged_seed_hit) {
            fprintf(stderr, "[DEKO-UAM] seed-hit id=%016" PRIx64 "\n", id);
            logged_seed_hit = true;
        }
        return program;
    }
#else
    if (program) return program;
#endif
    ScrapNvpc missing = {.magic = SCRAP_NVPC_MAGIC, .xform = b->xform == 2 ? 2 : 1, .pixel = *key};
    if (b->xform == 2) {
        missing.start = b->vp_start;
        missing.slots = b->vp_slots;
        memcpy(missing.vertex, b->vp_program, (size_t)b->vp_slots * sizeof missing.vertex[0]);
    }
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (runtime_uam) {
        uint32_t old_at = shader_code_at;
#ifdef SCRAP_UAM_ABC
        const char *diag_dir = UAM_DIAG;
#else
        const char *diag_dir = NULL;
        if (scrap_diag_active() || forced || dump_uam_sources) {
            static bool have_dir;
            if (!have_dir && (mkdir("sdmc:/switch/scrapcomp-nx/diag", 0777) == 0 || errno == EEXIST))
                have_dir = mkdir(UAM_DIAG, 0777) == 0 || errno == EEXIST;
            if (have_dir) diag_dir = UAM_DIAG;
        }
#endif
        const DekoUamMiss details = {
            .color_va = b->surface.color_va, .draws = drawn, .flips = flips,
            .forced = forced, .dump_sources = dump_uam_sources,
            .capture_misses =
#ifdef SCRAP_UAM_ABC
                true,
#else
                diag_dir != NULL,
#endif
            .notice = uam_compile_notice ? scrap_uam_notice_set : NULL,
        };
        program = deko_uam_resolve(&runtime_cache, code, CODE_BYTES, &shader_code_at,
                                   id, &missing, &details, diag_dir, UAM_DISK);
        if (!program) fail("runtime UAM failed; see shader ID in diagnostics", 0);
        code_upload_pending |= shader_code_at != old_at;
        return program;
    }
#endif
#ifdef SCRAP_UAM_ABC
    FILE *file = fopen(ABC_DIR "/legacy-missing.nvpc", "ab");
#else
    FILE *file = NULL;
    if (scrap_diag_active() && scrap_diag_reserve_bulk(sizeof missing) &&
        (mkdir("sdmc:/switch/scrapcomp-nx/diag", 0777) == 0 || errno == EEXIST))
        file = fopen(MISSED_FILE ".latest", "wb");
#endif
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
    if (!programs_ready) ready();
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
        ++unchanged_state_skips;
        return;
    }
    invalidate_fixed_draw_state();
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

static void bind_scissor(const DkScissor *clip)
{
    if (bound_scissor_valid && bound_scissor.x == clip->x && bound_scissor.y == clip->y &&
        bound_scissor.width == clip->width && bound_scissor.height == clip->height) {
        ++unchanged_state_skips;
        return;
    }
    dkCmdBufSetScissors(commands, 0, clip, 1);
    bound_scissor = *clip;
    bound_scissor_valid = true;
}

static void distance_begin(void);
#include "scale.h"
static void present(Image *image, uint32_t w, uint32_t h)
{
    extern unsigned hud_log[128][8],hud_pending[128][8];
    if(panel_hud()!=100)memcpy(hud_log,hud_pending,sizeof hud_log);
    distance_begin();
    if(image&&image->main_view)panel_actual(image->width,image->height);
    panel_tick();
    reserve(0);
    extern unsigned surface_frame[1025][8],surface_pending[1025][8];
    static unsigned seq_surface;
    if((++seq_surface%30)==0){
        unsigned n=surface_pending[0][1];
        memcpy(surface_frame+1,surface_pending+1,n*sizeof(surface_frame[0]));
        surface_frame[0][1]=n;surface_frame[0][0]=seq_surface;
    }
    surface_pending[0][1]=0;
    bool game_frame=image&&image->main_view;
    image=panel_resolve(image);
    const bool hitch = scrap_hitch_trace;
    uint64_t t0 = profile_render || hitch ? armGetSystemTick() : 0;
    int slot = dkQueueAcquireImage(queue, swapchain);
    if (t0) {
        uint64_t elapsed = armGetSystemTick() - t0;
        if (profile_render) acquire_ticks += elapsed;
        if (hitch) hitch_frame.acquire_ticks += elapsed;
        if (hitch && scrap_hitch_chain)
            scrap_chain_event(HITCH_ACQUIRE, t0, t0 + elapsed, flips + 1, 0);
    }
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
        bind_scissor(&screen);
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
    // Replicate an interior column over the unstable half-texel seam.
    if(game_frame && to.width==SCREEN_W && image->width>=640){
        DkImageView src,dst;
        dkImageViewDefaults(&src,&image->image);
        dkImageViewDefaults(&dst,&out->image);
        unsigned x=(image->width*8u+SCREEN_W-1)/SCREEN_W;
        DkImageRect column={x,0,0,1,image->height,1},edge=to;
        edge.width=6;
        dkCmdBufBlitImage(commands,&src,&column,&dst,&edge,DkBlitFlag_FilterLinear,0);
    }
    panel_composite(out);
    submit();
    uint64_t enter = hitch && scrap_hitch_chain ? armGetSystemTick() : 0;
    panel_wait();
    dkQueuePresentImage(queue, swapchain, slot);
    if (enter) scrap_chain_event(HITCH_PRESENT, enter, armGetSystemTick(), flips + 1, 0);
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
    flush_shadows();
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
    flush_shadows();
    if (!video.memory || video.width != w || video.height != h || !logical_w || !logical_h)
        fail("invalid PVIDEO repeat", w);
    present(&video, logical_w, logical_h);
    return 1;
}

static void dump_surface(const Image *image)
{
    static uint32_t capacity;
    uint32_t size = image->width * image->height * 4;
    if (!scrap_diag_reserve_bulk(size)) { dump_interval = 0; return; }
    if (mkdir("sdmc:/switch/scrapcomp-nx/diag", 0777) && errno != EEXIST) return;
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

unsigned slow_frames[129][8];
static void flip(void)
{
    flush_shadows();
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
    deko_frame_timings.depth_only_draws = depth_only_draws;
    deko_frame_timings.unchanged_state_skips = unchanged_state_skips;
    deko_frame_timings.shadow_pairs = shadow_pairs;
    deko_frame_timings.shadow_queued = shadow_queued;
    const volatile FrameTiming *current=&deko_frame_timings.records[(sequence-1)%FRAME_TIMING_CAPACITY];
    const volatile FrameTiming *previous=&deko_frame_timings.records[(sequence-2)%FRAME_TIMING_CAPACITY];
    unsigned scene=panel_world();
    unsigned cap=panel_cap();
    uint64_t frame_interval_ticks=current->ticks-previous->ticks;
    if(scene && sequence>1 && frame_interval_ticks>24000000ull/(cap?cap:30) && frame_interval_ticks<19200000ull){
        unsigned index=slow_frames[0][0];
        unsigned *row=slow_frames[1+index%128];
        row[0]=sequence;
        row[1]=scene;
        row[2]=frame_interval_ticks;
        row[3]=current->fence_ticks-previous->fence_ticks;
        row[4]=current->draws-previous->draws;
        row[5]=current->submits-previous->submits;
        row[6]=cap;
        row[7]=current->width<<16|current->height;
        slow_frames[0][0]=index+1;
    }
    deko_frame_timings.latest = sequence;
#ifdef SCRAP_UAM_ABC
    if (sequence == 1 || sequence % 30 == 0) abc_snapshot(sequence);
#endif
    if (scrap_hitch_trace) {
        scrap_hitch_poll_stacks();
        hitch_frame.end_tick = armGetSystemTick();
        if (!hitch_trace_deadline)
            hitch_trace_deadline = hitch_frame.end_tick + armNsToTicks(10000000000ull);
        hitch_frame.flip = flips;
        hitch_frame.sequence = scrap_hitch_frames.latest + 1;
        hitch_frame.uploads = texture_uploads - hitch_uploads;
        hitch_frame.descriptor_builds = texture_descriptor_builds - hitch_builds;
        hitch_frame.descriptor_hits = texture_descriptor_hits - hitch_hits;
        scrap_hitch_frames.records[(hitch_frame.sequence - 1) % HITCH_FRAME_CAPACITY] = hitch_frame;
        scrap_hitch_frames.latest = hitch_frame.sequence;
        scrap_hitch_thread_frame(hitch_frame.end_tick, flips, hitch_depth_ticks);
        repack_frame.sequence = scrap_repack_frames.latest + 1;
        repack_frame.flip = flips;
        scrap_repack_frames.records[(repack_frame.sequence - 1) % HITCH_FRAME_CAPACITY] = repack_frame;
        scrap_repack_frames.latest = repack_frame.sequence;
        repack_frame = (RepackFrame){0};
        hitch_depth_ticks = 0;
        hitch_frame = (HitchFrame){.begin_tick = hitch_frame.end_tick};
        if (hitch_frame.begin_tick >= hitch_trace_deadline) scrap_hitch_trace = false;
    } else if (hitch_frame.begin_tick) {
        hitch_frame = (HitchFrame){0};
        hitch_trace_deadline = 0;
        hitch_depth_ticks = 0;
        repack_frame = (RepackFrame){0};
    }
    hitch_uploads = texture_uploads;
    hitch_builds = texture_descriptor_builds;
    hitch_hits = texture_descriptor_hits;
    orbit_trace_flip();
    if (last_color && drawn && dump_interval && flips % dump_interval == 0)
        dump_surface(last_color);
    panel_resize();
    static uint64_t last;
    static unsigned last_drawn, last_flips, last_submissions, last_textures;
    static uint64_t last_wait, last_bytes;
    const bool profiling = scrap_diag_active();
    if (profiling != profile_render) { last = 0; profile_render = profiling; }
    if (!profile_render) return;
    uint64_t now = armGetSystemTick();
    if (!last) {
        native_vertex_draws = 0;
        draw_ticks = acquire_ticks = recording_ticks = 0;
        program_binds = target_binds = 0;
        memset(&geometry_stats, 0, sizeof geometry_stats);
        memset(&optimization_stats, 0, sizeof optimization_stats);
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
            char profile[256];
            snprintf(profile, sizeof profile, "%" PRIu64 ",%.3f,%u,%u,%u,%.3f,%.3f,%.3f,%.3f,%u,%u,%.3f,%u,%u,%u\n",
                     now, elapsed / 1e6, flips - last_flips, drawn - last_drawn,
                     submissions - last_submissions, armTicksToNs(wait_ticks - last_wait) / 1e6,
                     armTicksToNs(acquire_ticks) / 1e6, armTicksToNs(draw_ticks) / 1e6,
                     armTicksToNs(recording_ticks) / 1e6, p95_interval(), texture_uploads - last_textures,
                     texture_bytes / 1048576.0, program_binds, target_binds, (unsigned)reuse_state);
            scrap_diag_profile(profile);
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
    bool game=w==640&&h<=480;
    if(game){w=sample_w;h=sample_h;}
    Image *color = target_get(&colors, surface->color_va, w, h, DkImageFormat_BGRA8_Unorm);
    Image *known = zeta && !zmax ? find(&depths, zeta) : NULL;
    DkImageFormat zformat = zmax == 65535 ? DkImageFormat_Z16 : DkImageFormat_Z24S8;
    *depth = zeta ? target_get(&depths, zeta, color->width, color->height,
                     zmax ? zformat : known ? known->format : DkImageFormat_Z24S8) : NULL;
    if(game){color->main_view=true;if(*depth)(*depth)->main_view=true;}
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
    flush_shadows();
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
        left=panel_x(color,left);top=panel_y(color,top);
        right=panel_x(color,right);bottom=panel_y(color,bottom);
        if(color->main_view&&xbox_video_widescreen()&&panel_hud()!=100&&top>color->height/2&&right>left&&right-left<color->width/3){
            unsigned p=panel_hud(),offset=color->width*(100-p)*(left<color->width/2?48:592)/640;
            left=(offset+left*p+50)/100;right=(offset+right*p+50)/100;
        }
        if (right > color->width) right = color->width;
        if (bottom > color->height) bottom = color->height;
        if (right > left && bottom > top)
            scissor = (DkScissor){left, top, right - left, bottom - top};
    }
    bind_scissor(&scissor);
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
    invalidate_fixed_draw_state();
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

static unsigned color_write_mask(uint32_t mask)
{
    return ((mask >> 16) & 1) | ((mask >> 7) & 2) | ((mask << 2) & 4) | ((mask >> 21) & 8);
}

static void bind_draw_color_state(const uint32_t *r)
{
    DrawColorState state = {
        .write_mask = color_write_mask(r[0x358 / 4]),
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

static void bind_rasterizer(const uint32_t *r, bool two_sided)
{
    uint32_t face = r[0x39c / 4];
    DkFace cull = two_sided || !r[0x308 / 4] ? DkFace_None : face == 0x404 ? DkFace_Front :
                  face == 0x408 ? DkFace_FrontAndBack : DkFace_Back;
    DkFrontFace front = r[0x3a0 / 4] == 0x901 ? DkFrontFace_CCW : DkFrontFace_CW;
    if (bound_raster_valid && bound_cull == cull && bound_front == front) {
        ++unchanged_state_skips;
        return;
    }
    DkRasterizerState raster;
    dkRasterizerStateDefaults(&raster);
    raster.depthClampEnable = true;
    raster.cullMode = cull;
    raster.frontFace = front;
    dkCmdBufBindRasterizerState(commands, &raster);
    bound_cull = cull;
    bound_front = front;
    bound_raster_valid = true;
}

static void bind_depth_stencil(const uint32_t *r, const Image *depth, bool two_sided)
{
    DrawDepthStencilState state = {
        .depth_test = depth && r[0x30c / 4],
        .depth_compare = r[0x354 / 4],
        .stencil_test = depth && r[0x32c / 4],
    };
    state.depth_write = state.depth_test && r[0x35c / 4];
    if (state.stencil_test) {
        state.stencil_compare = r[0x364 / 4];
        state.stencil_fail = r[0x370 / 4];
        state.stencil_depth_fail = r[0x374 / 4];
        state.stencil_front_pass = two_sided ? 0x8507 : r[0x378 / 4];
        state.stencil_back_pass = two_sided ? 0x8508 : r[0x378 / 4];
        state.stencil_write_mask = (uint8_t)r[0x360 / 4];
        state.stencil_ref = (uint8_t)r[0x368 / 4];
        state.stencil_read_mask = (uint8_t)r[0x36c / 4];
    }
    if (bound_depth_stencil_valid && !memcmp(&bound_depth_stencil, &state, sizeof state)) {
        unchanged_state_skips += 1 + state.stencil_test;
        return;
    }
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = state.depth_test;
    ds.depthWriteEnable = state.depth_write;
    ds.depthCompareOp = compare(state.depth_compare, DkCompareOp_Lequal);
    ds.stencilTestEnable = state.stencil_test;
    if (ds.stencilTestEnable) {
        ds.stencilFrontFailOp = ds.stencilBackFailOp = stencil_op(state.stencil_fail);
        ds.stencilFrontDepthFailOp = ds.stencilBackDepthFailOp = stencil_op(state.stencil_depth_fail);
        ds.stencilFrontPassOp = stencil_op(state.stencil_front_pass);
        ds.stencilBackPassOp = stencil_op(state.stencil_back_pass);
        ds.stencilFrontCompareOp = ds.stencilBackCompareOp = compare(state.stencil_compare, DkCompareOp_Always);
        dkCmdBufSetStencil(commands, DkFace_FrontAndBack, state.stencil_write_mask,
                           state.stencil_ref, state.stencil_read_mask);
    }
    dkCmdBufBindDepthStencilState(commands, &ds);
    bound_depth_stencil = state;
    bound_depth_stencil_valid = true;
}

static void draw_state(const Nv2aRawBatch *b, const Image *color, const Image *depth, bool two_sided)
{
    bind_rasterizer(b->regs, two_sided);
    bind_draw_color_state(b->regs);
    bind_depth_stencil(b->regs, depth, two_sided);
    DkScissor clip = full(color);
    uint32_t x = b->surface.clip_x, y = b->surface.clip_y;
    unsigned x2=panel_x(color,x+b->surface.width),y2=panel_y(color,y+b->surface.height);
    x=panel_x(color,x);y=panel_y(color,y);
    if(x2<=color->width&&y2<=color->height&&x2>x&&y2>y)
        clip=(DkScissor){x,y,x2-x,y2-y};
    bind_scissor(&clip);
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
    if (scrap_hitch_trace) ++hitch_frame.evictions;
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

static void texture_descriptors(const TextureStage *t, const DkImageView *view,
                                DkImageDescriptor *image, DkSamplerDescriptor *sampling)
{
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.wrapMode[0] = wrap(t->source.addr_u);
    sampler.wrapMode[1] = wrap(t->source.addr_v);
    sampler.minFilter = ((t->filter >> 16) & 255) == 1 ? DkFilter_Nearest : DkFilter_Linear;
    sampler.magFilter = ((t->filter >> 24) & 15) == 1 ? DkFilter_Nearest : DkFilter_Linear;
    dkImageDescriptorInitialize(image, view, false, false);
    dkSamplerDescriptorInitialize(sampling, &sampler);
    ++texture_descriptor_builds;
}

static void bind_textures(TextureStage *stages, const Image *target, FragmentUniforms *uniforms)
{
    texture_table.bound = false;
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
            bound_color = bound_depth = 0;
            invalidate_fixed_draw_state();
        }
        if (t->source.pitch) {
            uniforms->scale[i][0] = 1.0f / t->source.width;
            uniforms->scale[i][1] = 1.0f / t->source.height;
        }
        if (t->render_target) {
            bool scaled=t->feedback?target->main_view:t->image->main_view;
            uniforms->scale[i][0]*=(float)t->source.width/(scaled?640:t->image->width);
            uniforms->scale[i][1]*=(float)t->source.height/(scaled?480:t->image->height);
        }
        texture_descriptors(t, &view, (DkImageDescriptor *)images_cpu + i,
                            (DkSamplerDescriptor *)samplers_cpu + i);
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

static unsigned table_descriptor(const TextureStage *t)
{
    DkGpuAddr image = dkImageGetGpuAddr(&t->image->image);
    unsigned sampler = t->source.addr_u | (t->source.addr_v << 4) |
                       ((((t->filter >> 16) & 255) == 1) << 8) |
                       ((((t->filter >> 24) & 15) == 1) << 9);
    uint32_t key = (uint32_t)(image >> 12) ^ (sampler * 0x9e3779b1u);
    unsigned bucket = (key ^ (key >> 16)) & (DESCRIPTOR_BUCKETS - 1);
    while (texture_table.slots[bucket]) {
        unsigned slot = texture_table.slots[bucket];
        if (texture_table.keys[slot].image == image && texture_table.keys[slot].sampler == sampler) {
            ++texture_descriptor_hits;
            return slot;
        }
        bucket = (bucket + 1) & (DESCRIPTOR_BUCKETS - 1);
    }
    if (texture_table.count == DESCRIPTOR_SLOTS)
        fail("list descriptor table exhausted", recorded);
    unsigned slot = texture_table.count++;
    texture_table.keys[slot].image = image;
    texture_table.keys[slot].sampler = sampler;
    texture_table.slots[bucket] = slot;
    DkImageView view;
    dkImageViewDefaults(&view, &t->image->image);
    texture_descriptors(t, &view, &texture_table.images[slot], &texture_table.samplers[slot]);
    return slot;
}

static void bind_texture_table(TextureStage *stages, FragmentUniforms *uniforms)
{
    if (!texture_table.images) {
        void *images, *samplers;
        texture_table.images_gpu = upload(DESCRIPTOR_SLOTS * sizeof(DkImageDescriptor),
                                          DK_IMAGE_DESCRIPTOR_ALIGNMENT, &images);
        texture_table.samplers_gpu = upload(DESCRIPTOR_SLOTS * sizeof(DkSamplerDescriptor),
                                            DK_SAMPLER_DESCRIPTOR_ALIGNMENT, &samplers);
        texture_table.images = images;
        texture_table.samplers = samplers;
        memset(images, 0, sizeof(DkImageDescriptor));
        memset(samplers, 0, sizeof(DkSamplerDescriptor));
        memset(texture_table.slots, 0, sizeof texture_table.slots);
        texture_table.count = 1;
    }
    if (!texture_table.bound) {
        dkCmdBufBindImageDescriptorSet(commands, texture_table.images_gpu, DESCRIPTOR_SLOTS);
        dkCmdBufBindSamplerDescriptorSet(commands, texture_table.samplers_gpu, DESCRIPTOR_SLOTS);
        /* Entries are written only before publishing this fenced upload slice. */
        dkCmdBufBarrier(commands, DkBarrier_None, DkInvalidateFlags_Descriptors);
        texture_table.bound = true;
        texture_table.handles_valid = false;
        texture_binding.valid = false;
    }
    DkResHandle handles[4];
    for (unsigned i = 0; i < 4; ++i) {
        const TextureStage *t = &stages[i];
        unsigned slot = t->image ? table_descriptor(t) : 0;
        handles[i] = dkMakeTextureHandle(slot, slot);
        uniforms->scale[i][0] = t->source.pitch ? 1.0f / t->source.width : 1.0f;
        uniforms->scale[i][1] = t->source.pitch ? 1.0f / t->source.height : 1.0f;
    }
    if (!texture_table.handles_valid ||
        memcmp(handles, texture_table.last_handles, sizeof handles)) {
        dkCmdBufBindTextures(commands, DkStage_Fragment, 2, handles, 4);
        memcpy(texture_table.last_handles, handles, sizeof handles);
        texture_table.handles_valid = true;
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

static __attribute__((noinline)) void record_repack(const Nv2aRawBatch *batch, const Nv2aNativeVertexStream *stream,
                          uint64_t start)
{
    const uint64_t end = armGetSystemTick();
    const uint64_t elapsed = end - start;
    unsigned row_bytes = 0;
    uint8_t format[NV2A_RAW_ATTRS] = {0};
    for (unsigned remaining = stream->attributes; remaining; remaining &= remaining - 1) {
        const unsigned a = __builtin_ctz(remaining);
        row_bytes += stream->widths[a];
        format[a] = batch->direct[a].type * 4 + batch->direct[a].size;
    }
    const uint64_t bytes = (uint64_t)row_bytes * batch->vertex_count;
    repack_frame.ticks += elapsed;
    repack_frame.bytes += bytes;
    repack_frame.upload_bytes += stream->bytes;
    repack_frame.last_tick = end;
    ++repack_frame.streams;
    const uint32_t draw = drawn + 1;
    if (repack_last_draw != draw) {
        repack_last_draw = draw;
        ++repack_frame.draws;
    }
    for (unsigned i = 0; i < REPACK_FORMATS; ++i) {
        volatile RepackFormat *entry = &scrap_repack_formats[i];
        if (!entry->streams) {
            entry->source_stride = stream->source_stride;
            entry->stride = stream->stride;
            entry->attributes = stream->attributes;
            memcpy((void *)entry->format, format, sizeof format);
        } else if (entry->source_stride != stream->source_stride || entry->stride != stream->stride ||
                   entry->attributes != stream->attributes ||
                   memcmp((const void *)entry->format, format, sizeof format)) {
            continue;
        }
        entry->ticks += elapsed;
        entry->bytes += bytes;
        entry->vertices += batch->vertex_count;
        ++entry->streams;
        if (entry->last_draw != draw) {
            entry->last_draw = draw;
            ++entry->draws;
        }
        break;
    }
    const uint32_t scale = scrap_repack_probe_scale;
    if (scale) {
        const uint64_t target = armGetSystemTick() + elapsed * scale;
        while (armGetSystemTick() < target) {}
    }
}

static void copy_repacked_vertices(uint8_t *dst, const Nv2aRawBatch *batch,
                                   const Nv2aNativeVertexStream *stream, const uint8_t *row)
{
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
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
    } else {
        for (uint32_t v = 0; v < batch->vertex_count; ++v) {
            for (unsigned i = 0; i < count; ++i)
                memcpy(dst + spans[i].dest, row + spans[i].source, spans[i].length);
            row += stream->source_stride;
            dst += stream->stride;
        }
    }
    if (start) record_repack(batch, stream, start);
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

static uint32_t skinned_vertex_offset(const ScrapGpuSkinJob *job, const uint8_t *vertices)
{
    const uintptr_t base = xbox_GetMemoryOffset();
    const uint32_t start = ((uintptr_t)job->destination - base) & 0x7fffffffu;
    const uint32_t address = ((uintptr_t)vertices - base) & 0x7fffffffu;
    const uint32_t bytes = address - start;
    return bytes % 32 ? UINT32_MAX : bytes / 32;
}

static void prepare_skinned_draw(Nv2aRawBatch *batch)
{
    const ScrapGpuSkinJob *job = scrap_gpu_skin_get(batch->draw_payload);
    if (!job) fail("missing skinned draw inputs", batch->draw_payload);
    if (!nv2a_raw_batch_hook && batch->attr_packed &&
        batch->attr_present == batch->attr_native && (batch->attr_native & 1) &&
        batch->native_stream_count == 1) {
        const Nv2aNativeVertexStream *stream = &batch->native_streams[0];
        const uint32_t first = skinned_vertex_offset(job, stream->data);
        if (stream->stride == 32 && !stream->source_stride &&
            stream->data == batch->direct[0].ptr && batch->direct[0].type == 2 &&
            batch->direct[0].size == 3 && first < job->count &&
            batch->vertex_count <= job->count - first)
            return;
    }
    scrap_gpu_skin_materialize(job);
    batch->draw_payload = 0;
}

static DkGpuAddr compute_skinned_vertices(const ScrapGpuSkinJob *job, uint32_t first, uint32_t count)
{
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    const uint32_t vertex_bytes = count * sizeof job->vertices[0];
    const uint32_t bone_bytes = job->bone_count * sizeof job->bones[0];
    void *vertices, *bones, *output;
    const DkBufExtents buffers[] = {
        {upload(vertex_bytes, 256, &vertices), vertex_bytes},
        {upload(bone_bytes ? bone_bytes : 64, 256, &bones), bone_bytes ? bone_bytes : 64},
        {upload(count * 32, 256, &output), count * 32},
    };
    memcpy(vertices, job->vertices + first, vertex_bytes);
    if (bone_bytes) memcpy(bones, job->bones, bone_bytes);
    else memset(bones, 0, 64);
    const uint64_t uploaded = start ? armGetSystemTick() : 0;
    const bool sample_gpu = start && hitch_list_started && !hitch_skin_vertices[slice];
    const DkGpuAddr timestamps = hitch_timestamp_gpu + (IN_FLIGHT + slice) * 32;
    const DkShader *shader = &skinning_compute;
    dkCmdBufBindShaders(commands, DkStageFlag_Compute, &shader, 1);
    uniform(DkStage_Compute, 0, &count, sizeof count);
    dkCmdBufBindStorageBuffers(commands, DkStage_Compute, 0, buffers, 3);
    if (sample_gpu)
        dkCmdBufReportCounter(commands, DkCounter_TimestampPipelineTop, timestamps);
    dkCmdBufDispatchCompute(commands, (count + 63) / 64, 1, 1);
    dkCmdBufBarrier(commands, DkBarrier_Primitives, DkInvalidateFlags_Shader);
    if (sample_gpu) {
        dkCmdBufReportCounter(commands, DkCounter_Timestamp, timestamps + 16);
        hitch_skin_vertices[slice] = count;
    }
    if (uploaded) {
        atomic_fetch_add_explicit(&scrap_gpu_skin_profile.commands_ticks,
                                  armGetSystemTick() - uploaded, memory_order_relaxed);
        atomic_fetch_add_explicit(&scrap_gpu_skin_profile.upload_ticks, uploaded - start,
                                  memory_order_relaxed);
        atomic_fetch_add_explicit(&scrap_gpu_skin_profile.jobs, 1, memory_order_relaxed);
    }
    scrap_gpu_skin_dispatched(count);
    return buffers[2].addr;
}

static DkGpuAddr upload_native_vertices(const Nv2aRawBatch *batch, const Nv2aNativeVertexStream *stream)
{
    if (batch->draw_payload) {
        const ScrapGpuSkinJob *job = scrap_gpu_skin_get(batch->draw_payload);
        return compute_skinned_vertices(job, skinned_vertex_offset(job, stream->data),
                                        batch->vertex_count);
    }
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
        const uint64_t vb_begin = scrap_vb_trace ? armGetSystemTick() : 0;
        DkGpuAddr address = upload_native_vertices(b, stream);
        if (vb_begin) scrap_vb_read(vb_begin, (uint32_t)((uintptr_t)stream->data - xbox_GetMemoryOffset()),
            stream->source_stride ? b->vertex_count * stream->source_stride : stream->bytes,
            b->draw_payload);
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

static bool uses_texture_clip(uint32_t shader_program)
{
    for (unsigned i = 0; i < 4; ++i, shader_program >>= 5) {
        if ((shader_program & 31) == 5) return true;  /* NV2A CLIP_PLANE */
    }
    return false;
}

static void prepare_fragment_inputs(FragmentUniforms *fragment, const uint32_t *r,
                                    int32_t alpha_func, TextureStage stages[4], const Image *color,
                                    bool table)
{
    *fragment = (FragmentUniforms){
        .alpha_func = alpha_func,
        .alpha_ref = (float)(r[0x340 / 4] & 255),
    };
    if (table) bind_texture_table(stages, fragment);
    else bind_textures(stages, color, fragment);
    for (unsigned i = 1; i < 4; ++i) {
        unsigned base = (0x1b00 + i * 0x40) / 4;
        memcpy(fragment->bump[i], r + base + 10, sizeof fragment->bump[i]);
        memcpy(fragment->bump_lum[i], r + base + 14, 2 * sizeof(float));
    }
    for (unsigned i = 0; i < 8; ++i) {
        argb(r[0xa60 / 4 + i], fragment->c0[i]);
        argb(r[0xa80 / 4 + i], fragment->c1[i]);
    }
    argb(r[0x1e20 / 4], fragment->fc0);
    argb(r[0x1e24 / 4], fragment->fc1);
    for (unsigned i = 0; i < 4; ++i)
        fragment->fog[i] = ((r[0x2a8 / 4] >> (i * 8)) & 255) / 255.0f;
}

#include "hud.h"
#include "distance_gpu.h"
static void draw_immediate(const Nv2aRawBatch *b, bool two_sided)
{
    if (!b->vertex_count || !b->index_count) return;
    if(club_skip(b))return;
    const bool trace = deko_backend.flags & NV2A_BACKEND_RAW_TRACE;
    const bool hitch = scrap_hitch_trace;
    uint64_t start = (profile_render || trace || hitch) ? armGetSystemTick() : 0;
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
    const int32_t alpha_func = r[0x300 / 4] ? (int32_t)r[0x33c / 4] : 0x207;
    const bool no_alpha = alpha_func == 0x207 && program->fragment_no_alpha;
    const bool depth_only = depth && no_alpha && !color_write_mask(r[0x358 / 4]) &&
                            !uses_texture_clip(shader_program);
    const bool position_only = fixed_depth_only && depth_only && b->xform != 2;
    Nv2aRawBatch position;
    if (position_only) b = position_vertices(b, &position);
    bool compact = compact_vertices && b->attr_present != UINT16_MAX;
    unsigned packed_mask = b->attr_present & (uint16_t)~b->attr_native;
    unsigned stride = compact ? __builtin_popcount(packed_mask) * 16 : VERTEX_STRIDE;
    uint64_t vertices = (uint64_t)b->vertex_count * stride;
    uint64_t vertex_uploads = vertices + b->native_vertex_bytes;
    if (b->draw_payload) {
        const ScrapGpuSkinJob *job = scrap_gpu_skin_get(b->draw_payload);
        vertex_uploads += (uint64_t)b->vertex_count * (sizeof job->vertices[0] + 32) +
                          (uint64_t)job->bone_count * sizeof job->bones[0];
    }
    if (profile_render) optimization_stats.vertex_bytes += vertex_uploads;
    /* The executor has already proven the index span. Leave 0xffff unused. */
    const bool narrow = (draw_optimizations & DRAW_UINT16) && !nv2a_raw_batch_hook &&
                        b->vertex_count <= UINT16_MAX;
    /* Maxwell can add the base during index fetch. Keep restart sentinels
     * out of the uploaded buffer and amortize the nonzero-base draw setup. */
    const uint64_t index_end = (uint64_t)b->index_base + b->vertex_count;
    const bool gpu_rebase = (draw_optimizations & DRAW_GPU_GEOMETRY) && !nv2a_raw_batch_hook &&
                            b->index_base && b->index_base <= INT32_MAX && b->index_count >= 96 &&
                            index_end <= (narrow ? UINT16_MAX : UINT32_MAX);
    uint64_t indices = (uint64_t)b->index_count * (narrow ? 2 : 4);
    TextureStage stages[4];
    bool table = use_texture_tables && !depth_only;
    uint64_t texture_ticks = 0;
    if (!depth_only) {
        uint64_t texture_start = trace || hitch ? armGetSystemTick() : 0;
        for (unsigned i = 0; i < 4; ++i) {
            stages[i] = prepare_texture(b, i, (shader_program >> (5 * i)) & 31, color);
            table &= !stages[i].render_target;
            if (stages[i].upload) upload_texture(&stages[i]);
        }
        if (texture_start) texture_ticks = armGetSystemTick() - texture_start;
    }
    reserve(vertex_uploads + indices + 8192 + (table ? DESCRIPTOR_RESERVE : 0));
    uint64_t recording_start = profile_render ? armGetSystemTick() : 0;
    const DkShader *fragment_shader = no_alpha ? program->fragment_no_alpha : program->fragment;
    if (depth_only) fragment_shader = NULL;
    const DkShader *vertex_shader = position_only ? &depth_vertex : program->vertex;
    if (color->main_view && depth && b->xform==1)
        vertex_shader = position_only ? &zonly_vertex : &world_vertex;
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (code_upload_pending) {
        dkCmdBufBarrier(commands, DkBarrier_Primitives, DkInvalidateFlags_Shader);
        code_upload_pending = false;
    }
#endif
    if (bound_vertex != vertex_shader || bound_fragment != fragment_shader) {
        texture_binding.valid = false;
        texture_table.handles_valid = false;
        const DkShader *shaders[] = {vertex_shader, fragment_shader};
        dkCmdBufBindShaders(commands, DkStageFlag_GraphicsMask, shaders, depth_only ? 1 : 2);
        bound_vertex = vertex_shader;
        bound_fragment = fragment_shader;
        ++program_binds;
    } else {
        ++unchanged_state_skips;
    }
    FragmentUniforms fragment;
    if (!depth_only) prepare_fragment_inputs(&fragment, r, alpha_func, stages, color, table);
    VertexUniforms vertex = {
        .surf = {2.0f / (color->main_view?640:color->width), 2.0f / (color->main_view?480:color->height), 1.0f / zmax_of(r[0x208 / 4]), 0},
        .aa = {last_aa_x, last_aa_y}, .transform = b->xform == 1,
    };
    memcpy(vertex.matrix, b->composite, sizeof vertex.matrix);
    memcpy(vertex.offset, b->vp_offset, sizeof vertex.offset);
    if (position_only) {
        uniform(DkStage_Vertex, 0, &vertex, offsetof(VertexUniforms, fixed_fog));
    } else {
        if (b->xform != 2) nv2a_gl_fixed_fog_uniforms(r, vertex.fixed_fog);
        uniform(DkStage_Vertex, 0, &vertex, sizeof vertex);
    }
    if (!depth_only) uniform(DkStage_Fragment, 1, &fragment, sizeof fragment);
    if (b->xform == 2) {
        bind_vertex_constants(b, program);
    } else if (!position_only) {
        float lighting[NV2A_FFP_ROWS][4];
        nv2a_gl_ffp_uniforms(r, b->xform == 1 && r[0x314 / 4] && (b->attr_present & 4), lighting);
        uniform(DkStage_Vertex, 7, lighting, sizeof lighting);
    }
    void *dst;
    uint64_t vertex_start = trace || hitch ? armGetSystemTick() : 0;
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
    uint64_t index_start = trace || hitch ? armGetSystemTick() : 0;
    DkGpuAddr index_address = upload((uint32_t)indices, 16, &dst);
    if (narrow) {
        if (gpu_rebase)
            copy_indices_u16(dst, b->indices, b->index_count, 0);
        else
            copy_indices_u16(dst, b->indices, b->index_count, b->index_base);
        if (profile_render) optimization_stats.saved_index_bytes += indices;
    } else if (b->index_base && !gpu_rebase)
        nv2a_copy_rebased_indices(dst, b->indices, b->index_count, b->index_base,
                                  deko_backend.flags & NV2A_BACKEND_RAW_SIMD);
    else
        memcpy(dst, b->indices, (size_t)indices);
    dkCmdBufBindIdxBuffer(commands, narrow ? DkIdxFormat_Uint16 : DkIdxFormat_Uint32, index_address);
    uint64_t index_ticks = index_start ? armGetSystemTick() - index_start : 0;
    bind_target(color, depth);
    draw_state(b, color, depth, two_sided);
    static const DkPrimitive topology[] = {
        DkPrimitive_Points, DkPrimitive_Points, DkPrimitive_Lines, DkPrimitive_LineLoop,
        DkPrimitive_LineStrip, DkPrimitive_Triangles, DkPrimitive_TriangleStrip,
        DkPrimitive_TriangleFan, DkPrimitive_Quads, DkPrimitive_QuadStrip, DkPrimitive_Polygon,
    };
    if (!b->prim || b->prim >= sizeof topology / sizeof topology[0])
        fail("unsupported primitive", b->prim);
    unsigned corrected=hud_begin(b,color,stages,depth_only);
    if(corrected)hud_part(color,corrected);
    bool fading=distance_fade(b,color);
    dkCmdBufDrawIndexed(commands, topology[b->prim], b->index_count, 1, 0,
                        gpu_rebase ? -(int32_t)b->index_base : 0, 0);
    if(fading)dkCmdBufSetPolygonStipple(commands,NULL);
    if(corrected)hud_end(color);
    if (gpu_rebase) deko_gpu_geometry.rebased_indices += b->index_count;
    if (hitch) {
        const uint64_t elapsed = armGetSystemTick() - start;
        hitch_frame.draw_ticks += elapsed;
        if (depth_only) hitch_depth_ticks += elapsed;
        hitch_frame.texture_ticks += texture_ticks;
        hitch_frame.vertex_ticks += index_start - vertex_start;
        hitch_frame.index_ticks += index_ticks;
    }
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
    no_alpha_draws += no_alpha && !depth_only;
    depth_only_draws += depth_only;
    if (!drawn++) fprintf(stderr, "[DEKO3D] first live NV2A draw, surface=%08x mode=%05x indices=%u\n",
                         b->surface.color_va, shader_program, b->index_count);
}

/* Keep the first pass only. When the incoming inputs match, issue the merged
 * draw from the immutable snapshot. */
enum { MAX_PENDING_SHADOWS = 512, SHADOW_BUCKETS = 512, SHADOW_BYTES = 12 * 1024 * 1024 };
static Nv2aRawBatch pending_shadows[MAX_PENDING_SHADOWS];
static unsigned shadow_heads[SHADOW_BUCKETS], shadow_next[MAX_PENDING_SHADOWS];
static unsigned pending_shadow_count, live_shadows;
static size_t shadow_used;
static uint8_t *shadow_arena;

static const Nv2aRawBatch *position_vertices(const Nv2aRawBatch *b, Nv2aRawBatch *view)
{
    /* A prepacked float4 array may interleave other inputs with position.
     * The deferred gather instead packs exactly the requested mask. */
    if (!compact_vertices || b->attr_present == UINT16_MAX ||
        (!b->gather_packed && (b->attr_present & 1) && !(b->attr_native & 1)))
        return b;
    bool native_short3 = (draw_optimizations & DRAW_GPU_GEOMETRY) && !nv2a_raw_batch_hook &&
                         (b->attr_native & 1) && b->direct[0].type == 5 &&
                         b->direct[0].size == 3 &&
                         (b->direct[0].stride == 22 || b->direct[0].stride == 26);
    if (!(b->attr_present & ~1u) && !native_short3) return b;
    *view = *b;
    view->attr_present &= 1;
    view->attr_native &= 1;
    view->native_stream_count = 0;
    view->native_vertex_bytes = 0;
    if (view->attr_native) {
        for (unsigned i = 0; i < b->native_stream_count; ++i) {
            if (!(b->native_streams[i].attributes & 1)) continue;
            view->native_streams[0] = b->native_streams[i];
            Nv2aNativeVertexStream *stream = &view->native_streams[0];
            stream->attributes = 1;
            /* The depth shader reads only a short3. Its 16-bit components
             * stay aligned in a raw even-stride row copied to the upload arena. */
            if (native_short3 && stream->source_stride) {
                stream->data = b->direct[0].ptr;
                stream->stride = stream->source_stride;
                stream->source_stride = 0;
                stream->bytes = (b->vertex_count - 1) * stream->stride + 6;
                ++deko_gpu_geometry.short3_draws;
            }
            view->native_stream_count = 1;
            view->native_vertex_bytes = stream->bytes;
            break;
        }
    }
    return view;
}

static void flush_shadows(void)
{
    if (!pending_shadow_count) return;
    for (unsigned i = 0; i < pending_shadow_count; ++i) {
        const Nv2aRawBatch *batch = &pending_shadows[i];
        if (batch->index_count) draw_immediate(batch, false);
    }
    pending_shadow_count = live_shadows = 0;
    shadow_used = 0;
    memset(shadow_heads, 0, sizeof shadow_heads);
}

static bool same_shadow_target(const Nv2aRawBatch *a, const Nv2aRawBatch *b)
{
    return a->zeta_va == b->zeta_va &&
           !memcmp(&a->surface, &b->surface, sizeof a->surface) &&
           a->regs[0x208 / 4] == b->regs[0x208 / 4] &&
           a->regs[0x1d98 / 4] == b->regs[0x1d98 / 4] &&
           a->regs[0x1d9c / 4] == b->regs[0x1d9c / 4];
}

static size_t native_source_bytes(const Nv2aRawBatch *b, const Nv2aNativeVertexStream *stream)
{
    if (!stream->source_stride) return stream->bytes;
    size_t end = 0;
    for (unsigned remaining = stream->attributes; remaining; remaining &= remaining - 1) {
        unsigned a = __builtin_ctz(remaining);
        size_t limit = (size_t)(b->direct[a].ptr - stream->data) + stream->widths[a];
        if (limit > end) end = limit;
    }
    return (size_t)(b->vertex_count - 1) * stream->source_stride + end;
}

static size_t shadow_attribute_bytes(const Nv2aRawBatch *b)
{
    const unsigned packed = b->attr_present & (uint16_t)~b->attr_native;
    const unsigned rows = b->gather_packed || b->attr_packed ? __builtin_popcount(packed) : NV2A_RAW_ATTRS;
    return (size_t)b->vertex_count * rows * 16;
}

static void *shadow_copy(const void *src, size_t bytes)
{
    void *dst = shadow_arena + shadow_used;
    shadow_used += (bytes + 15) & ~(size_t)15;
    if (src) memcpy(dst, src, bytes);
    return dst;
}

static unsigned shadow_bucket(const Nv2aRawBatch *b)
{
    uint32_t key = b->first_vertex ^ (b->indices[0] * 0x9e3779b1u);
    key ^= b->indices[b->index_count - 1] + b->index_count * 0x85ebca6bu;
    key ^= key >> 16;
    return key & (SHADOW_BUCKETS - 1);
}

static const uint32_t *shared_shadow_registers(const Nv2aRawBatch *b)
{
    if (!pending_shadow_count || (!fixed_depth_only && b->xform != 2)) return NULL;
    const uint32_t *last = pending_shadows[pending_shadow_count - 1].regs;
    /* A depth-only draw uses no fragment registers or fixed-function
     * lighting/fog uniforms when it shares this register snapshot. */
    static const uint16_t methods[] = {
        0x208, 0x300, 0x304, 0x308, 0x30c, 0x32c, 0x33c, 0x344, 0x348,
        0x34c, 0x350, 0x354, 0x358, 0x35c, 0x360, 0x364, 0x368, 0x36c,
        0x370, 0x374, 0x378, 0x39c, 0x3a0, 0x1d98, 0x1d9c, 0x1e70,
    };
    for (unsigned i = 0; i < sizeof methods / sizeof methods[0]; ++i) {
        const unsigned reg = methods[i] / 4;
        if (b->regs[reg] != last[reg]) return NULL;
    }
    return last;
}

static bool save_shadow(const Nv2aRawBatch *b)
{
    const size_t attrs = shadow_attribute_bytes(b);
    const size_t indices = (size_t)b->index_count * sizeof b->indices[0];
    const size_t constants = b->xform == 2 ? (size_t)b->vp_const_count * sizeof b->vp_consts[0] : 0;
    const size_t regs = 0x2000; /* Nv2aRawBatch method shadow */
    size_t native_bytes[NV2A_RAW_NATIVE_STREAMS];
    size_t bytes = attrs + indices + constants + regs;
    for (unsigned i = 0; i < b->native_stream_count; ++i) {
        native_bytes[i] = native_source_bytes(b, &b->native_streams[i]);
        bytes += native_bytes[i];
    }
    /* Each of the copies can advance to the next 16-byte boundary. */
    bytes += 15 * (4 + b->native_stream_count);
    if (bytes > SHADOW_BYTES) return false;
    if (!shadow_arena) shadow_arena = malloc(SHADOW_BYTES);
    if (!shadow_arena) return false;
    if (pending_shadow_count == MAX_PENDING_SHADOWS || bytes > SHADOW_BYTES - shadow_used)
        flush_shadows();

    const uint32_t *shared = shared_shadow_registers(b);
    const unsigned slot = pending_shadow_count++;
    Nv2aRawBatch *saved = &pending_shadows[slot];
    *saved = *b;
    saved->regs = shared ? shared : shadow_copy(b->regs, regs);
    saved->indices = shadow_copy(b->indices, indices);
    if (constants) saved->vp_consts = shadow_copy(b->vp_consts, constants);
    saved->vp_program = NULL; /* The resolved Program owns the compiled shader. */
    if (attrs) {
        float *data = shadow_copy(b->attrs, attrs);
        if (b->gather_packed) {
            b->gather_packed(b->first_vertex, b->vertex_count, b->attr_present & ~b->attr_native, data);
            saved->attr_packed = true;
        }
        saved->attrs = data;
    }
    saved->gather_packed = NULL;
    for (unsigned i = 0; i < b->native_stream_count; ++i) {
        const Nv2aNativeVertexStream *source = &b->native_streams[i];
        const uint8_t *data = shadow_copy(source->data, native_bytes[i]);
        saved->native_streams[i].data = data;
        for (unsigned remaining = source->attributes; remaining; remaining &= remaining - 1) {
            unsigned a = __builtin_ctz(remaining);
            saved->direct[a].ptr = data + (b->direct[a].ptr - source->data);
        }
    }
    const unsigned bucket = shadow_bucket(b);
    shadow_next[slot] = shadow_heads[bucket];
    shadow_heads[bucket] = slot + 1;
    ++live_shadows;
    ++shadow_queued;
    return true;
}

static bool same_shadow_geometry(const Nv2aRawBatch *a, const Nv2aRawBatch *b)
{
    for (unsigned i = 0; i < a->native_stream_count; ++i) {
        const Nv2aNativeVertexStream *s = &a->native_streams[i], *t = &b->native_streams[i];
        if (s->attributes != t->attributes || s->stride != t->stride || s->bytes != t->bytes ||
            s->source_stride != t->source_stride)
            return false;
        for (unsigned remaining = s->attributes; remaining; remaining &= remaining - 1) {
            unsigned attr = __builtin_ctz(remaining);
            if (a->direct[attr].type != b->direct[attr].type ||
                a->direct[attr].size != b->direct[attr].size ||
                a->direct[attr].ptr - s->data != b->direct[attr].ptr - t->data ||
                (s->source_stride && (s->offsets[attr] != t->offsets[attr] ||
                                      s->widths[attr] != t->widths[attr])))
                return false;
        }
        if (memcmp(s->data, t->data, native_source_bytes(b, t))) return false;
    }
    return true;
}

static bool same_shadow_transform(const Nv2aRawBatch *a, const Nv2aRawBatch *b)
{
    if (a->xform != b->xform) return false;
    if (b->xform == 2) {
        return a->backend_program == b->backend_program &&
               !memcmp(a->vp_offset, b->vp_offset, sizeof b->vp_offset) &&
               a->vp_const_count == b->vp_const_count &&
               (!b->vp_const_count ||
                !memcmp(a->vp_consts, b->vp_consts, (size_t)b->vp_const_count * sizeof b->vp_consts[0]));
    }
    /* Fixed-function variants share gl_Position. Lighting, fog and the
     * fragment program only affect varyings that this draw never uses. */
    return b->xform == 0 || (!memcmp(a->composite, b->composite, sizeof b->composite) &&
                            !memcmp(a->vp_offset, b->vp_offset, sizeof b->vp_offset));
}

static bool merge_shadow(Nv2aRawBatch *b, const Program *program)
{
    const size_t attrs = shadow_attribute_bytes(b);
    for (unsigned *link = &shadow_heads[shadow_bucket(b)]; *link;
         link = &shadow_next[*link - 1]) {
        const unsigned slot = *link - 1;
        Nv2aRawBatch *a = &pending_shadows[slot];
        if (a->index_count != b->index_count || a->vertex_count != b->vertex_count ||
            a->first_vertex != b->first_vertex || a->index_base != b->index_base ||
            a->prim != b->prim ||
            a->attr_present != b->attr_present || a->attr_native != b->attr_native ||
            a->attr_packed != (bool)(b->attr_packed || (b->gather_packed && attrs)) ||
            a->native_stream_count != b->native_stream_count ||
            a->regs[0x354 / 4] != b->regs[0x354 / 4] ||
            a->regs[0x3a0 / 4] != b->regs[0x3a0 / 4] ||
            !same_shadow_transform(a, b) ||
            memcmp(a->indices, b->indices, (size_t)b->index_count * sizeof b->indices[0]) ||
            !same_shadow_geometry(a, b))
            continue;
        bool same_current = true;
        const unsigned inputs = b->xform == 2 ? program->inputs : 1;
        for (unsigned mask = inputs & (uint16_t)~b->attr_present; mask; mask &= mask - 1) {
            unsigned attr = __builtin_ctz(mask);
            if (memcmp(a->attr_const[attr], b->attr_const[attr], sizeof b->attr_const[attr])) {
                same_current = false;
                break;
            }
        }
        if (!same_current) continue;
        if (attrs && b->gather_packed) {
            if (attrs > SHADOW_BYTES - shadow_used) return false;
            float *data = (float *)(shadow_arena + shadow_used);
            b->gather_packed(b->first_vertex, b->vertex_count, b->attr_present & ~b->attr_native, data);
            b->attrs = data;
            b->attr_packed = true;
            b->gather_packed = NULL;
        }
        if (attrs && memcmp(a->attrs, b->attrs, attrs)) continue;
        ++shadow_pairs;
        /* Preserve the guest draw count used to compare benchmark workloads. */
        draw_immediate(a, true);
        a->index_count = 0;
        *link = shadow_next[slot];
        ++drawn;
        ++depth_only_draws;
        if (!--live_shadows) flush_shadows();
        return true;
    }
    return false;
}

static void draw(const Nv2aRawBatch *b)
{
    const uint32_t *r = b->regs;
    const uint32_t face = r[0x39c / 4], op = r[0x378 / 4];
    const bool front = face == 0x405 && op == 0x8507;
    const bool back = face == 0x404 && op == 0x8508;
    /* Modulo-256 additions commute within this group. It has read-only depth,
     * no color writes and no stencil reads affecting fragment acceptance. */
    if (shadow_pairing && compact_vertices && b->attr_present != UINT16_MAX &&
        !nv2a_raw_batch_hook && !(deko_backend.flags & NV2A_BACKEND_RAW_TRACE) &&
        b->vertex_count && b->index_count && b->prim >= 5 && b->prim <= 10 &&
        (front || (back && live_shadows)) && r[0x308 / 4] &&
        b->zeta_va && zmax_of(r[0x208 / 4]) == 16777215 &&
        r[0x30c / 4] && !r[0x35c / 4] && !color_write_mask(r[0x358 / 4]) &&
        r[0x32c / 4] && (uint8_t)r[0x360 / 4] == 255 && r[0x364 / 4] == 0x207 &&
        r[0x370 / 4] == 0x1e00 && r[0x374 / 4] == 0x1e00 &&
        (!r[0x300 / 4] || r[0x33c / 4] == 0x207) && !uses_texture_clip(r[0x1e70 / 4])) {
        if (live_shadows && !same_shadow_target(&pending_shadows[0], b))
            flush_shadows();
        ready();
        const Program *program = b->backend_program;
        if (!program) {
            Nv2aPshKey key;
            scrap_nv2a_pixel_key(r, &key);
            program = shader_for(b, &key);
        }
        Nv2aRawBatch batch = *b;
        batch.backend_program = program;
        if (program->fragment_no_alpha) {
            Nv2aRawBatch position;
            if (fixed_depth_only && b->xform != 2) batch = *position_vertices(&batch, &position);
            if (front) {
                if (save_shadow(&batch)) return;
            } else {
                /* An unmatched back-face draw still commutes with the queued front faces. */
                if (!merge_shadow(&batch, program)) draw_immediate(&batch, false);
                return;
            }
        }
        flush_shadows();
        draw_immediate(&batch, false);
        return;
    }
    flush_shadows();
    draw_immediate(b, false);
}

static void set_draw_optimizations(unsigned mode)
{
    draw_optimizations = mode & (DRAW_INPUT_USAGE | DRAW_REUSE_BINDINGS |
                                 DRAW_UINT16 | DRAW_FUSED_INDICES | DRAW_REPACK_NATIVE |
                                 DRAW_SHORT3_BOUNDS | DRAW_GPU_CLIP_SHORT3 |
                                 DRAW_CACHE_BOUNDS | DRAW_RESIDENT_VERTICES | DRAW_GPU_GEOMETRY);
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
    const char *hitches = getenv("RECOMP_HITCH_TRACE");
    scrap_hitch_trace = hitches && strcmp(hitches, "1") == 0;
    const char *table = getenv("RECOMP_DEKO_TEXTURE_TABLE");
    use_texture_tables = !table || strcmp(table, "0") != 0;
    const char *depth_vertex_option = getenv("RECOMP_DEKO_FIXED_DEPTH");
    fixed_depth_only = !depth_vertex_option || strcmp(depth_vertex_option, "0") != 0;
    const char *shadows = getenv("RECOMP_DEKO_SHADOW_PAIRS");
    shadow_pairing = shadows && strcmp(shadows, "1") == 0;
    const char *compact = getenv("RECOMP_DEKO_COMPACT_VERTICES");
    compact_vertices = !compact || strcmp(compact, "0") != 0;
    const char *simd = getenv("RECOMP_DEKO_VERTEX_SIMD");
    bool vertex_simd = !simd || strcmp(simd, "0") != 0;
    const char *cmp = getenv("RECOMP_DEKO_PACKED_CMP");
    bool packed_cmp = compact_vertices && (!cmp || strcmp(cmp, "0") != 0);
    const char *native = getenv("RECOMP_DEKO_NATIVE_VERTICES");
    bool native_vertices = compact_vertices && (!native || strcmp(native, "0") != 0);
    const char *skin = getenv("RECOMP_DEKO_GPU_SKINNING");
    scrap_gpu_skinning = native_vertices && !shadow_pairing && (!skin || strcmp(skin, "0") != 0);
    const char *indices = getenv("RECOMP_DEKO_DIRECT_INDICES");
    bool direct_indices = !indices || strcmp(indices, "0") != 0;
    const char *gather = getenv("RECOMP_DEKO_GATHER_IN_UPLOAD");
    bool gather_in_upload = compact_vertices && (!gather || strcmp(gather, "0") != 0);
    deko_backend = (Nv2aBackend){
        .clear = clear, .flip = flip, .draw_raw = draw,
        .select_raw_inputs = select_raw_inputs,
        .trace_culled = orbit_trace_culled,
        .prepare_deferred_draw = prepare_skinned_draw,
        .retire_deferred_draw = scrap_gpu_skin_retire,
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
                           DRAW_FUSED_INDICES | DRAW_REPACK_NATIVE | DRAW_GPU_GEOMETRY |
                           (usage_shader_library ? DRAW_INPUT_USAGE | DRAW_REUSE_BINDINGS | DRAW_UINT16 : 0));
    nv2a_backend_register(&deko_backend);
    fprintf(stderr, "[BOOT] live NV2A deko3d backend installed\n");
}

void scrap_deko_finish(void)
{
    flush_shadows();
    if (!device) return;
    /* game_main already waited for PFIFO/PVIDEO and its companion producers.
     * Deferred batches and all submitted command lists still own shader refs. */
    drain();
    dkQueueWaitIdle(queue);
#ifdef SCRAP_SWITCH_RUNTIME_UAM
    if (runtime_uam) {
        if (uam_compile_notice) scrap_uam_notice_close();
        deko_uam_destroy(runtime_cache);
        runtime_cache = NULL;
        fprintf(stderr, "[DEKO-UAM] queue idle; releasing shader code (%" PRIu32 " bytes)\n", shader_code_at);
    }
#endif
    free(no_alpha_shaders);
    no_alpha_shaders = NULL;
    dkCmdBufDestroy(commands);
    dkSwapchainDestroy(swapchain);
    dkQueueDestroy(queue);
    for (unsigned i = 0; i < 2; ++i) dkMemBlockDestroy(scanout[i].memory);
    for (unsigned i = 0; i < colors.count; ++i) dkMemBlockDestroy(colors.items[i].image.memory);
    for (unsigned i = 0; i < depths.count; ++i) dkMemBlockDestroy(depths.items[i].image.memory);
    for (unsigned i = 0; i < MAX_TEXTURES; ++i)
        if (textures[i].image.memory) dkMemBlockDestroy(textures[i].image.memory);
    for (unsigned i = 0; i < 4; ++i)
        if (feedback_images[i].memory) dkMemBlockDestroy(feedback_images[i].memory);
    if (video.memory) dkMemBlockDestroy(video.memory);
    if (readback) dkMemBlockDestroy(readback);
    if (geometry_memory) dkMemBlockDestroy(geometry_memory);
    if (hitch_timestamp_memory) dkMemBlockDestroy(hitch_timestamp_memory);
    dkMemBlockDestroy(command_memory);
    dkMemBlockDestroy(arena);
    dkMemBlockDestroy(code);
    dkDeviceDestroy(device);
    device = NULL;
}
