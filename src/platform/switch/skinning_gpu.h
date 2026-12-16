#ifndef SCRAP_SWITCH_SKINNING_GPU_H
#define SCRAP_SWITCH_SKINNING_GPU_H

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

typedef struct {
    uint32_t vertex[8];
    uint32_t influence[4];
} ScrapGpuSkinVertex;

typedef struct {
    float column[4][4];
} ScrapGpuSkinBone;

typedef struct {
    uint8_t *destination;
    uint32_t count, bone_count;
    ScrapGpuSkinVertex vertices[4096];
    ScrapGpuSkinBone bones[256];
} ScrapGpuSkinJob;

extern bool scrap_gpu_skinning;
extern struct ScrapGpuSkinProfile {
    atomic_uint_fast64_t snapshot_ticks, upload_ticks, commands_ticks, jobs;
    atomic_uint_fast64_t gpu_ns, gpu_samples, sampled_vertices;
} scrap_gpu_skin_profile;
uint32_t scrap_gpu_skin_prepare(uint8_t *ram, uint32_t destination, uint32_t source,
                                uint32_t remap, uint32_t groups, uint32_t matrices,
                                uint32_t count);
void scrap_gpu_skin_count_shadow(uint32_t count);
const ScrapGpuSkinJob *scrap_gpu_skin_get(uint32_t payload);
void scrap_gpu_skin_materialize(const ScrapGpuSkinJob *job);
void scrap_gpu_skin_retire(uint32_t payload);
void scrap_gpu_skin_dispatched(uint32_t count);

#endif
