#include "skinning_gpu.h"
#include "skinning.h"
#include "nv2a_backend.h"
#include "hitch_trace.h"

#include <stdatomic.h>
#include <string.h>
#include <switch.h>

enum { SKIN_QUEUE_SIZE = 16, SKIN_MIN_VERTICES = 64 };
_Static_assert(sizeof(ScrapGpuSkinVertex) == 48, "Compute input layout");
_Static_assert(sizeof(ScrapGpuSkinBone) == 64, "Compute bone layout");

bool scrap_gpu_skinning;
volatile bool scrap_skin_batch_bounds = false;
static atomic_uint scrap_skin_batch_bounds_vertices;
struct ScrapGpuSkinProfile scrap_gpu_skin_profile;
static atomic_uint sequence;
static struct {
    atomic_uint payload;
    ScrapGpuSkinJob job;
} pending[SKIN_QUEUE_SIZE];

/* The console benchmark reads these cumulative counters from the matching ELF. */
static struct {
    atomic_uint render_vertices, shadow_vertices, prepared_vertices, gpu_vertices, cpu_vertices;
} scrap_gpu_skin_stats;

static bool guest_range(uint32_t address, uint32_t bytes)
{
    const uint32_t base = address & ~0x80000000u;
    return base >= SKIN_RAM_START && bytes <= SKIN_RAM_END - SKIN_RAM_START &&
           base <= SKIN_RAM_END - bytes;
}

static bool overlap(uint32_t a, uint32_t a_bytes, uint32_t b, uint32_t b_bytes)
{
    a &= ~0x80000000u;
    b &= ~0x80000000u;
    return a < b + b_bytes && b < a + a_bytes;
}

static bool copy_bone(ScrapGpuSkinBone *bone, const uint8_t *ram, uint32_t matrices,
                      uint32_t index, uint32_t destination, uint32_t size)
{
    uint64_t start = (uint64_t)matrices + index * 0xa8u + 0x50u;
    if (start > UINT32_MAX || !guest_range((uint32_t)start, 60) ||
        overlap(destination, size, (uint32_t)start, 60))
        return false;
    for (unsigned column = 0; column < 4; ++column) {
        ScrapSkinVec values = skin_load3(ram + start + column * 16);
        if (skin_any(skin_unbounded(values))) return false;
        memcpy(bone->column[column], &values, sizeof values);
    }
    return true;
}

static inline __attribute__((always_inline))
bool snapshot_vertices(ScrapGpuSkinJob *job, uint8_t *ram, uint32_t destination,
                       uint32_t source, uint32_t remap, uint32_t groups, uint32_t matrices,
                       uint32_t count, bool checked_groups)
{
    const uint32_t size = count * 32;
    uint16_t bones[256];
    memset(bones, 0xff, sizeof bones);
    job->destination = ram + destination;
    job->count = count;
    job->bone_count = 0;
    for (uint32_t vertex = 0; vertex < count; ++vertex) {
        uint16_t remapped;
        memcpy(&remapped, ram + remap + vertex * 2, sizeof remapped);
        const uint64_t group = (uint64_t)groups + remapped * 16u;
        if (!checked_groups &&
            (group > UINT32_MAX || !guest_range((uint32_t)group, 16) ||
             overlap(destination, size, (uint32_t)group, 16)))
            return false;

        ScrapGpuSkinVertex *input = &job->vertices[vertex];
        memcpy(input->vertex, ram + source + vertex * 32, sizeof input->vertex);
        memcpy(input->influence, ram + group, sizeof input->influence);
        const unsigned influences = input->influence[0] & 0xffu;
        if (influences > 3) return false;
        if (skin_any(skin_unbounded(skin_load3((const uint8_t *)input->vertex)) |
                     skin_unbounded(skin_load3((const uint8_t *)(input->vertex + 3)))))
            return false;

        uint32_t packed = influences;
        for (unsigned i = 0; i < influences; ++i) {
            const unsigned shift = 8 * (i + 1);
            const unsigned bone = (input->influence[0] >> shift) & 0xffu;
            if ((input->influence[i + 1] & 0x7fffffffu) > 0x4f000000u)
                return false;
            if (bones[bone] == UINT16_MAX) {
                if (!copy_bone(&job->bones[job->bone_count], ram, matrices, bone,
                               destination, size))
                    return false;
                bones[bone] = job->bone_count++;
            }
            packed |= (uint32_t)bones[bone] << shift;
        }
        input->influence[0] = packed;
    }
    return true;
}

static bool snapshot(ScrapGpuSkinJob *job, uint8_t *ram, uint32_t destination,
                     uint32_t source, uint32_t remap, uint32_t groups, uint32_t matrices,
                     uint32_t count)
{
    const uint32_t size = count * 32;
    if (!guest_range(destination, size) || !guest_range(source, size) ||
        !guest_range(remap, count * 2) ||
        overlap(destination, size, source, size) ||
        overlap(destination, size, remap, count * 2))
        return false;
    /* A remap entry is a uint16_t. Prove the entire address domain before
     * eliding the checks from the per-vertex loop. */
    const uint32_t group_domain = 16u * (UINT16_MAX + 1u);
    if (scrap_skin_batch_bounds && guest_range(groups, group_domain) &&
        !overlap(destination, size, groups, group_domain)) {
        const bool ok = snapshot_vertices(job, ram, destination, source, remap, groups,
                                          matrices, count, true);
        if (ok && scrap_hitch_trace)
            atomic_fetch_add_explicit(&scrap_skin_batch_bounds_vertices, count, memory_order_relaxed);
        return ok;
    }
    return snapshot_vertices(job, ram, destination, source, remap, groups, matrices, count, false);
}

uint32_t scrap_gpu_skin_prepare(uint8_t *ram, uint32_t destination, uint32_t source,
                                uint32_t remap, uint32_t groups, uint32_t matrices,
                                uint32_t count)
{
    atomic_fetch_add_explicit(&scrap_gpu_skin_stats.render_vertices, count, memory_order_relaxed);
    if (!scrap_gpu_skinning || count < SKIN_MIN_VERTICES || count > 4096) return 0;
    const uint32_t payload = (atomic_fetch_add_explicit(&sequence, 1, memory_order_relaxed) + 1) &
                             NV2A_BACKEND_DRAW_PAYLOAD_MASK;
    if (!payload) return 0;
    const unsigned slot = payload % SKIN_QUEUE_SIZE;
    unsigned empty = 0;
    if (!atomic_compare_exchange_strong_explicit(&pending[slot].payload, &empty, UINT32_MAX,
                                                 memory_order_acquire, memory_order_relaxed))
        return 0;
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    const bool ready = snapshot(&pending[slot].job, ram, destination, source, remap, groups,
                                matrices, count);
    if (start)
        atomic_fetch_add_explicit(&scrap_gpu_skin_profile.snapshot_ticks,
                                  armGetSystemTick() - start, memory_order_relaxed);
    atomic_store_explicit(&pending[slot].payload, ready ? payload : 0, memory_order_release);
    if (!ready) return 0;
    atomic_fetch_add_explicit(&scrap_gpu_skin_stats.prepared_vertices, count, memory_order_relaxed);
    return NV2A_BACKEND_DRAW_PAYLOAD_TAG | (payload << 4);
}

void scrap_gpu_skin_count_shadow(uint32_t count)
{
    atomic_fetch_add_explicit(&scrap_gpu_skin_stats.shadow_vertices, count, memory_order_relaxed);
}

const ScrapGpuSkinJob *scrap_gpu_skin_get(uint32_t payload)
{
    const unsigned slot = payload % SKIN_QUEUE_SIZE;
    return atomic_load_explicit(&pending[slot].payload, memory_order_acquire) == payload
        ? &pending[slot].job : NULL;
}

/* The original FVF uses XYZ, normal and two unchanged texture coordinates. */
void scrap_gpu_skin_materialize(const ScrapGpuSkinJob *job)
{
    atomic_fetch_add_explicit(&scrap_gpu_skin_stats.cpu_vertices, job->count, memory_order_relaxed);
    for (uint32_t i = 0; i < job->count; ++i) {
        const ScrapGpuSkinVertex *input = &job->vertices[i];
        const ScrapSkinVec vertex = skin_load3((const uint8_t *)input->vertex);
        const ScrapSkinVec direction = skin_load3((const uint8_t *)(input->vertex + 3));
        ScrapSkinVec position = {0}, normal = {0};
        const uint32_t packed = input->influence[0];
        for (unsigned influence = 0; influence < (packed & 0xffu); ++influence) {
            const unsigned bone = (packed >> (8 * (influence + 1))) & 0xffu;
            ScrapSkinVec a, b, c, translation;
            float weight;
            memcpy(&weight, &input->influence[influence + 1], sizeof weight);
            memcpy(&a, job->bones[bone].column[0], sizeof a);
            memcpy(&b, job->bones[bone].column[1], sizeof b);
            memcpy(&c, job->bones[bone].column[2], sizeof c);
            memcpy(&translation, job->bones[bone].column[3], sizeof translation);
            float scratch6, scratch7;
            position = skin_position(a, b, c, translation, vertex, weight, position, &scratch7);
            normal = skin_normal(a, b, c, direction, weight, normal, &scratch6, &scratch7);
        }
        uint8_t *output = job->destination + i * 32;
        memcpy(output, &position, 12);
        memcpy(output + 12, &normal, 12);
        memcpy(output + 24, input->vertex + 6, 8);
    }
}

void scrap_gpu_skin_retire(uint32_t payload)
{
    unsigned expected = payload;
    atomic_compare_exchange_strong_explicit(&pending[payload % SKIN_QUEUE_SIZE].payload,
                                            &expected, 0, memory_order_release,
                                            memory_order_relaxed);
}

void scrap_gpu_skin_dispatched(uint32_t count)
{
    atomic_fetch_add_explicit(&scrap_gpu_skin_stats.gpu_vertices, count, memory_order_relaxed);
}
