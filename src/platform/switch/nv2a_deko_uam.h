#pragma once

#include "nv2a_deko_program.h"
#include "../../runtime/nv2a_deko_shader.h"
#include <stdbool.h>

typedef struct DekoUamCache DekoUamCache;
typedef struct {
    uint32_t color_va, draws, flips;
    bool forced, dump_sources, capture_misses;
    bool (*notice)(bool visible); /* optional, synchronous before first compiler call */
} DekoUamMiss;

typedef struct {
    unsigned pair_ram, pair_disk, pair_compile, stage_ram, stage_disk, stage_reads;
    unsigned stage_invalid, stage_io, stage_writes, stage_write_errors, stage_compiles;
    uint64_t compile_ns, read_ns, write_ns;
} DekoUamStats;

DekoUamStats deko_uam_stats(const DekoUamCache *);
const char *deko_uam_cache_build(void);

/* Single owner (the synchronous PFIFO callback). No lookup allocates or
 * generates GLSL. Exact shader state disambiguates the legacy ID in RAM. */
const Program *deko_uam_find(DekoUamCache *, uint64_t, const Nv2aPshKey *, unsigned xform,
                            const uint32_t (*vp)[4], unsigned start, unsigned slots);

/* On a genuine/library-bypassed miss only. Loads validated stages or compiles
 * missing ones. Appends both needed stages to the
 * CPU-uncached code block, updates the cursor transactionally, and publishes a
 * stable pair on success. A NULL return must stop the draw. Invalidate the GPU's
 * shader cache before binding a pair if the cursor advanced. */
const Program *deko_uam_resolve(DekoUamCache **, DkMemBlock code, uint32_t code_size,
                               uint32_t *cursor, uint64_t, const ScrapNvpc *,
                               const DekoUamMiss *, const char *diagnostics_dir,
                               const char *disk_root);

/* Requires the producer to be quiescent and every GPU reference retired. */
void deko_uam_destroy(DekoUamCache *);
