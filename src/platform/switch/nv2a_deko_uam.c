/* Synchronous single-owner stage resolution and append-only GPU installation. */
#include "nv2a_deko_uam.h"
#include "nv2a_deko_uam_disk.h"
#include "scrap_uam_cache_identity.h"
#include "../../runtime/nv2a_deko_glsl.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

enum { CACHE_SLOTS = 2048, MAX_RUNTIME_PROGRAMS = CACHE_SLOTS / 2 };
_Static_assert(DEKO_UAM_DIGEST == SHA256_HASH_SIZE, "shader digest length");

typedef struct {
    uint8_t digest[DEKO_UAM_DIGEST];
    uint32_t offset, size;
    DkShader shader;
} Stage;
typedef struct {
    Program program;
    Nv2aPshKey pixel;
    Stage *stages[2];
    uint8_t keys[2][DEKO_UAM_DIGEST];
    unsigned active, start;
    bool programmable, hit_logged;
    uint32_t vp[][4];
} Pair;
struct DekoUamCache {
    Pair *pairs[CACHE_SLOTS];
    Pair *state_index[2][CACHE_SLOTS];
    Stage *source_index[2][CACHE_SLOTS];
    unsigned count, nvpc_records;
    DekoUamStats stats;
};

DekoUamStats deko_uam_stats(const DekoUamCache *cache)
{
    return cache ? cache->stats : (DekoUamStats){0};
}

const char *deko_uam_cache_build(void) { return SCRAP_UAM_CACHE_BUILD; }

static unsigned active_slots(const uint32_t (*vp)[4], unsigned start, unsigned slots)
{
    for (unsigned i = start; i < slots; ++i)
        if (vp[i][3] & 1u) return i + 1 - start;
    return slots - start;
}

static unsigned pair_bucket(uint64_t id)
{
    return (unsigned)(id ^ (id >> 32)) & (CACHE_SLOTS - 1);
}

const Program *deko_uam_find(DekoUamCache *cache, uint64_t id, const Nv2aPshKey *pixel,
                            unsigned xform, const uint32_t (*vp)[4], unsigned start, unsigned slots)
{
    if (!cache) return NULL;
    for (unsigned i = pair_bucket(id); cache->pairs[i]; i = (i + 1) & (CACHE_SLOTS - 1)) {
        Pair *p = cache->pairs[i];
        if (p->program.id != id || memcmp(&p->pixel, pixel, sizeof *pixel)) continue;
        unsigned active = xform == 2 ? active_slots(vp, start, slots) : 0;
        if (p->programmable != (xform == 2) || active != p->active ||
            (xform == 2 && start != p->start) ||
            (active && memcmp(p->vp, vp + start, active * sizeof *vp)))
            continue;
        ++cache->stats.pair_ram;
        if (!p->hit_logged) {
            fprintf(stderr, "[DEKO-UAM] ram-hit id=%016" PRIx64 " stage_calls=%u\n",
                    id, cache->stats.stage_compiles);
            p->hit_logged = true;
        }
        return &p->program;
    }
    return NULL;
}

static unsigned stage_bucket(const uint8_t *digest)
{
    uint16_t start;
    memcpy(&start, digest, sizeof start);
    return start & (CACHE_SLOTS - 1);
}

static Stage **source_slot(DekoUamCache *cache, int stage, const uint8_t *digest)
{
    unsigned i = stage_bucket(digest);
    while (cache->source_index[stage][i] &&
           memcmp(cache->source_index[stage][i]->digest, digest, SHA256_HASH_SIZE))
        i = (i + 1) & (CACHE_SLOTS - 1);
    return &cache->source_index[stage][i];
}

static Pair **state_slot(DekoUamCache *cache, int stage, const uint8_t *digest)
{
    unsigned i = stage_bucket(digest);
    while (cache->state_index[stage][i] &&
           memcmp(cache->state_index[stage][i]->keys[stage], digest, DEKO_UAM_DIGEST))
        i = (i + 1) & (CACHE_SLOTS - 1);
    return &cache->state_index[stage][i];
}

static void key_word(uint8_t **end, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i) *(*end)++ = (uint8_t)(word >> (8 * i));
}

/* The disk namespace binds these per-stage semantic keys to the renderer
 * interface, both generators, the title and exact compiler artifact.
 * Fields are little endian, independent of struct padding and float uniforms. */
static void semantic_key(int stage, const ScrapNvpc *r, unsigned active, uint8_t *digest)
{
    uint8_t serialized[4 * (4 + 4 * SCRAP_VP_MAX)];
    uint8_t *end = serialized;
    key_word(&end, (uint32_t)stage);
    if (stage == SCRAP_UAM_VERTEX) {
        key_word(&end, r->xform == 2);
        if (r->xform == 2) {
            key_word(&end, r->start);  /* emitted GLSL includes the absolute PC */
            key_word(&end, active);
            for (unsigned i = r->start; i < r->start + active; ++i)
                for (unsigned j = 0; j < 4; ++j)
                    key_word(&end, r->vertex[i][j]);
        }
    } else {
        const Nv2aPshKey *p = &r->pixel;
        key_word(&end, 0); /* regular-alpha variant; legacy SDO1 is separate */
        key_word(&end, p->control);
        key_word(&end, p->final0);
        key_word(&end, p->final1);
        key_word(&end, p->shader_program);
        key_word(&end, p->other_input);
        for (unsigned i = 0; i < 8; ++i) {
            key_word(&end, p->color_icw[i]);
            key_word(&end, p->color_ocw[i]);
            key_word(&end, p->alpha_icw[i]);
            key_word(&end, p->alpha_ocw[i]);
        }
    }
    sha256CalculateHash(digest, serialized, (size_t)(end - serialized));
}

static bool save(const char *dir, const char *name, const void *data, size_t bytes, bool append)
{
    extern bool scrap_diag_reserve_bulk(size_t bytes) __attribute__((weak));
    if (!dir || (scrap_diag_reserve_bulk && !scrap_diag_reserve_bulk(bytes))) return true;
    char path[144];
    int n = snprintf(path, sizeof path, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= sizeof path) return false;
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) return false;
    bool written = fwrite(data, 1, bytes, f) == bytes;
    return fclose(f) == 0 && written;
}

static void save_source(const char *dir, uint64_t id, int stage, const char *text, size_t length)
{
    char name[32];
    snprintf(name, sizeof name, "%016" PRIx64 ".%s", id, stage == SCRAP_UAM_VERTEX ? "vert" : "frag");
    if (!save(dir, name, text, length, false))
        fprintf(stderr, "[DEKO-UAM] could not save %s\n", name);
}

/* The shared exporter preserves legacy approximate modes for parity. A new
 * live program must not silently take a 2D/zero fallback for another mode. */
static bool supported(const ScrapNvpc *r)
{
    if (!scrap_nv2a_nvpc_valid(r) || (r->pixel.control & 0xFF) > 8) return false;
    unsigned ps = r->pixel.shader_program, other = r->pixel.other_input;
    for (unsigned s = 0; s < 4; ++s) {
        unsigned mode = (ps >> (5 * s)) & 31;
        unsigned dot = s ? (other >> (4 * (s - 1))) & 7 : 0;
        switch (mode) {
        case 0: case 1: case 4: case 5: break;
        case 6: case 7: case 15: case 16:
            if (!s) return false;
            break;
        case 0x11:
            if (!s || s == 3 || dot > 1) return false;
            break;
        case 0x09:
            if (s < 2 || dot > 1 || ((ps >> (5 * (s - 1))) & 31) != 0x11)
                return false;
            break;
        default: return false;
        }
        if (s >= 2 && (mode == 6 || mode == 7 || mode == 0x09 || mode == 0x11 ||
                       mode == 15 || mode == 16)) {
            if (((other >> (s == 2 ? 16 : 20)) & 15) >= s) return false;
        }
    }
    if (r->xform == 2)
        for (unsigned i = r->start; i < r->slots; ++i) {
            if (((r->vertex[i][1] >> 21) & 15) > 13) return false;
            if (r->vertex[i][3] & 1) break;
        }
    return true;
}

typedef struct {
    Pair **state;
    Stage **source, *node, *ready;
    uint8_t key[DEKO_UAM_DIGEST];
    DekoUamDiskEntry entry;
    DekoUamDiskResult disk;
    uint64_t emit_ns, compile_ns;
    uint32_t at;
    bool attempted_read;
} Work;

const Program *deko_uam_resolve(DekoUamCache **owner, DkMemBlock code, uint32_t code_size,
                               uint32_t *cursor, uint64_t id, const ScrapNvpc *r,
                               const DekoUamMiss *miss, const char *dir, const char *disk_root)
{
    const char *error = NULL;
    int status = 0, stage = -1;
    char *text = NULL, *scratch = NULL;
    Pair *pair = NULL;
    Work job[2] = {0};
    DekoUamCache *cache = *owner;
    unsigned active = 0, compiled = 0, from_disk = 0;
    uint32_t at = *cursor;
    uint64_t began = armGetSystemTick(), install_ns = 0, read_ns = 0, write_ns = 0;
    bool captured = false, notice_attempted = false, notice_visible = false;
    fprintf(stderr, "[DEKO-UAM] miss id=%016" PRIx64 " forced=%u color=%08" PRIx32
                    " mode=%05" PRIx32 " xform=%" PRIu32 " start=%" PRIu32 " slots=%" PRIu32
                    " draw=%u flip=%u code=%" PRIu32 "\n",
            id, miss->forced, miss->color_va, r->pixel.shader_program,
            r->xform, r->start, r->slots, miss->draws, miss->flips, at);
    if (!supported(r)) { error = "unsupported NV2A state"; goto done; }
    if (!cache) {
        cache = calloc(1, sizeof *cache);
        if (!cache) { error = "cache allocation"; goto done; }
        *owner = cache;
    }
    if (cache->count == MAX_RUNTIME_PROGRAMS) { error = "program cache exhausted"; goto done; }
    active = r->xform == 2 ? active_slots(r->vertex, r->start, r->slots) : 0;
    pair = calloc(1, sizeof *pair + active * sizeof r->vertex[0]);
    if (!pair) { error = "pair allocation"; goto done; }
    uint32_t end = code_size - DK_SHADER_CODE_UNUSABLE_SIZE;
    if (code_size < DK_SHADER_CODE_UNUSABLE_SIZE || at > end ||
        (at & (DK_SHADER_CODE_ALIGNMENT - 1))) {
        error = "invalid code arena";
        goto done;
    }
    for (stage = 0; stage < 2; ++stage) {
        Work *w = &job[stage];
        semantic_key(stage, r, active, w->key);
        w->state = state_slot(cache, stage, w->key);
        if (*w->state) {
            w->ready = (*w->state)->stages[stage];
            ++cache->stats.stage_ram;
            continue;
        }

        uint64_t t;
        if (disk_root) {
            t = armGetSystemTick();
            w->attempted_read = true;
            ++cache->stats.stage_reads;
            w->disk = deko_uam_disk_read(disk_root, SCRAP_UAM_CACHE_BUILD, stage, w->key, &w->entry);
            read_ns += armTicksToNs(armGetSystemTick() - t);
            if (w->disk == DEKO_DISK_HIT) {
                ++cache->stats.stage_disk;
                ++from_disk;
            } else if (w->disk != DEKO_DISK_ABSENT) {
                cache->stats.stage_invalid += w->disk == DEKO_DISK_INVALID;
                cache->stats.stage_io += w->disk == DEKO_DISK_IO;
                fprintf(stderr, "[DEKO-UAM] disk-%s id=%016" PRIx64 " stage=%u\n",
                        w->disk == DEKO_DISK_INVALID ? "invalid" : "read-error", id, (unsigned)stage);
            }
        }

        int n = 0;
        if (w->disk != DEKO_DISK_HIT) {
            if (!text) {
                text = malloc(SCRAP_DEKO_GLSL_CAPACITY);
                scratch = malloc(SCRAP_DEKO_GLSL_CAPACITY);
                if (!text || !scratch) { error = "GLSL allocation"; goto done; }
            }
            t = armGetSystemTick();
            n = stage == SCRAP_UAM_VERTEX
                ? scrap_nv2a_deko_glsl_vs(r, text, SCRAP_DEKO_GLSL_CAPACITY,
                                         scratch, SCRAP_DEKO_GLSL_CAPACITY)
                : scrap_nv2a_deko_glsl_fs(r, 0, text, SCRAP_DEKO_GLSL_CAPACITY,
                                         scratch, SCRAP_DEKO_FS_SCRATCH);
            w->emit_ns = armTicksToNs(armGetSystemTick() - t);
            if (n <= 0) { error = "GLSL generation"; status = n; goto done; }
            if (miss->dump_sources) save_source(dir, id, stage, text, (size_t)n);
            sha256CalculateHash(w->entry.source, text, (size_t)n);
        }

        w->source = source_slot(cache, stage, w->entry.source);
        if (*w->source) {
            w->ready = *w->source;
            if (w->disk != DEKO_DISK_HIT) ++cache->stats.stage_ram;
            continue;
        }
        w->node = calloc(1, sizeof *w->node);
        if (!w->node) { error = "stage allocation"; goto done; }
        memcpy(w->node->digest, w->entry.source, sizeof w->node->digest);
        if (w->disk != DEKO_DISK_HIT) {
            if (miss->capture_misses && !captured) {
                captured = true;
                if (save(dir, "misses.nvpc", r, sizeof *r, cache->nvpc_records != 0))
                    ++cache->nvpc_records;
                else fprintf(stderr, "[DEKO-UAM] could not save NVPC id=%016" PRIx64 "\n", id);
            }
            if (!notice_attempted && miss->notice) {
                notice_attempted = true;
                notice_visible = miss->notice(true);
            }
            t = armGetSystemTick();
            ++compiled;
            ++cache->stats.stage_compiles;
            status = scrap_uam_compile(stage, text, (size_t)n, &w->entry.blob);
            w->compile_ns = armTicksToNs(armGetSystemTick() - t);
            cache->stats.compile_ns += w->compile_ns;
            if (status != SCRAP_UAM_OK) {
                error = "UAM or DKSH validation";
                if (!miss->dump_sources) save_source(dir, id, stage, text, (size_t)n);
                goto done;
            }
        }
        if (!w->entry.blob.size || w->entry.blob.size > end - at ||
            (w->entry.blob.size & (DK_SHADER_CODE_ALIGNMENT - 1))) {
            error = "GPU code arena exhausted or unaligned DKSH";
            if (n > 0 && !miss->dump_sources) save_source(dir, id, stage, text, (size_t)n);
            goto done;
        }
        w->at = at;
        at += (uint32_t)w->entry.blob.size;
    }

    if (notice_visible) {
        miss->notice(false);
        notice_visible = false;
    }

    /* Both stages and their combined fit are known before writing to the append
     * only code block. It is CPU-uncached and no earlier range is overwritten. */
    uint64_t t = armGetSystemTick();
    uint8_t *code_cpu = dkMemBlockGetCpuAddr(code);
    for (stage = 0; stage < 2; ++stage) {
        Work *w = &job[stage];
        if (!w->node) continue;
        memcpy(code_cpu + w->at, w->entry.blob.bytes, w->entry.blob.size);
        DkShaderMaker maker;
        dkShaderMakerDefaults(&maker, code, w->at);
        dkShaderInitialize(&w->node->shader, &maker);
        DkStage expected = stage == SCRAP_UAM_VERTEX ? DkStage_Vertex : DkStage_Fragment;
        if (!dkShaderIsValid(&w->node->shader) || dkShaderGetStage(&w->node->shader) != expected) {
            error = "GPU shader initialization";
            goto done;
        }
        w->node->offset = w->at;
        w->node->size = (uint32_t)w->entry.blob.size;
    }
    if (at != *cursor) __asm__ volatile ("dsb sy" ::: "memory");
    install_ns = armTicksToNs(armGetSystemTick() - t);
    stage = -1;
    for (unsigned j = 0; j < 2; ++j) {
        Work *w = &job[j];
        if (w->node) {
            *w->source = w->ready = w->node;
            w->node = NULL;
        }
        pair->stages[j] = w->ready;
        memcpy(pair->keys[j], w->key, sizeof w->key);
        if (!*w->state) *w->state = pair;
    }
    *cursor = at;
    pair->program = (Program){.id = id, .vertex = &job[0].ready->shader,
        .fragment = &job[1].ready->shader, .inputs = UINT16_MAX, .const_rows = 192};
    pair->pixel = r->pixel;
    pair->active = active;
    pair->start = r->start;
    pair->programmable = r->xform == 2;
    if (active) memcpy(pair->vp, r->vertex + r->start, active * sizeof r->vertex[0]);
    unsigned i = pair_bucket(id);
    while (cache->pairs[i]) i = (i + 1) & (CACHE_SLOTS - 1);
    cache->pairs[i] = pair;
    ++cache->count;
    cache->stats.pair_compile += compiled != 0;
    cache->stats.pair_disk += compiled == 0 && from_disk != 0;

    /* Only validated stages of a ready pair are published to SD. If a distinct
     * semantic key emitted identical GLSL, reuse that stage's resident bytes. */
    for (unsigned j = 0; j < 2; ++j) {
        Work *w = &job[j];
        if (!w->attempted_read || (w->disk != DEKO_DISK_INVALID && w->disk != DEKO_DISK_ABSENT))
            continue;
        DekoUamDiskEntry persisted = w->entry;
        if (!persisted.blob.bytes)
            persisted.blob = (ScrapUamDksh){code_cpu + w->ready->offset, w->ready->size};
        t = armGetSystemTick();
        int e = deko_uam_disk_write(disk_root, SCRAP_UAM_CACHE_BUILD, j, w->key, &persisted, w->disk);
        write_ns += armTicksToNs(armGetSystemTick() - t);
        if (!e) ++cache->stats.stage_writes;
        else {
            ++cache->stats.stage_write_errors;
            fprintf(stderr, "[DEKO-UAM] disk-write-error id=%016" PRIx64 " stage=%u errno=%d (RAM ready)\n",
                    id, j, e);
        }
    }
    fprintf(stderr, "[DEKO-UAM] ready id=%016" PRIx64 " calls=%u total_calls=%u"
                    " origin=%s disk_stages=%u vs_bytes=%u fs_bytes=%u emit_us=%" PRIu64 "/%" PRIu64
                    " compile_us=%" PRIu64 "/%" PRIu64 " install_us=%" PRIu64
                    " read_us=%" PRIu64 " write_us=%" PRIu64
                    " miss_us=%" PRIu64 " code=%" PRIu32 " programs=%u\n",
            id, compiled, cache->stats.stage_compiles,
            compiled ? "compiled" : from_disk ? "disk" : "stage-ram", from_disk,
            job[0].ready->size, job[1].ready->size, job[0].emit_ns / 1000, job[1].emit_ns / 1000,
            job[0].compile_ns / 1000, job[1].compile_ns / 1000, install_ns / 1000,
            read_ns / 1000, write_ns / 1000, armTicksToNs(armGetSystemTick() - began) / 1000, at, cache->count);

done:
    if (notice_visible) miss->notice(false);
    if (cache) {
        cache->stats.read_ns += read_ns;
        cache->stats.write_ns += write_ns;
    }
    for (unsigned j = 0; j < 2; ++j) {
        scrap_uam_free(&job[j].entry.blob);
        free(job[j].node);
    }
    free(scratch);
    free(text);
    if (error) {
        if (!captured && save(dir, "misses.nvpc", r, sizeof *r, cache && cache->nvpc_records != 0) && cache)
            ++cache->nvpc_records;
        fprintf(stderr, "[DEKO-UAM] failed id=%016" PRIx64 " stage=%s status=%d reason=%s\n",
                id, stage == SCRAP_UAM_VERTEX ? "vs" : stage == SCRAP_UAM_FRAGMENT ? "fs" : "pair",
                status, error);
        free(pair);
        return NULL;
    }
    return &pair->program;
}

void deko_uam_destroy(DekoUamCache *cache)
{
    if (!cache) return;
    const DekoUamStats *s = &cache->stats;
    fprintf(stderr, "[DEKO-UAM] closed programs=%u ram_hits=%u disk_hits=%u compile_misses=%u"
                    " stage_hits=%u stage_disk_hits=%u stage_reads=%u stage_invalid=%u stage_read_errors=%u"
                    " stage_writes=%u stage_write_errors=%u stage_calls=%u compile_us=%" PRIu64
                    " read_us=%" PRIu64 " write_us=%" PRIu64 "\n",
            cache->count, s->pair_ram, s->pair_disk, s->pair_compile, s->stage_ram, s->stage_disk,
            s->stage_reads, s->stage_invalid, s->stage_io, s->stage_writes, s->stage_write_errors,
            s->stage_compiles, s->compile_ns / 1000, s->read_ns / 1000, s->write_ns / 1000);
    for (unsigned i = 0; i < CACHE_SLOTS; ++i) {
        free(cache->pairs[i]);
        free(cache->source_index[0][i]);
        free(cache->source_index[1][i]);
    }
    free(cache);
}
