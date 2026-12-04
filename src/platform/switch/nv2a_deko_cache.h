/* Exact input snapshots and immutable vertex uploads shared across lists. */
#ifndef SCRAP_NV2A_DEKO_CACHE_H
#define SCRAP_NV2A_DEKO_CACHE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    GEOMETRY_BANKS = 3,
    GEOMETRY_BANK_BYTES = 8 * 1024 * 1024,
    GEOMETRY_BUCKETS = 1024,
    GEOMETRY_MAX_SOURCE = 256 * 1024,
    GEOMETRY_MIN_UPLOAD = 2048,
    GEOMETRY_ALIGNMENT = 256,
};

typedef struct {
    const uint8_t *source;
    uint32_t bytes, vertices, stride, upload_bytes;
    /* Used only when the interleaved rows need deko3d padding. */
    uint8_t spans[16][3];
} GeometryKey;

typedef struct {
    GeometryKey key;
    uint32_t snapshot, upload;
    float minimum[3], maximum[3];
} GeometryEntry;

typedef struct {
    GeometryEntry entries[GEOMETRY_BUCKETS];
    uint32_t used, flushed;
    uint64_t recent;
} GeometryBank;

typedef struct {
    GeometryBank banks[GEOMETRY_BANKS];
    uint8_t *bytes;
    uint64_t access;
    unsigned active;
} GeometryCache;

static inline bool geometry_key_equal(const GeometryKey *a, const GeometryKey *b)
{
    return a->source == b->source && a->bytes == b->bytes &&
           a->vertices == b->vertices && a->stride == b->stride &&
           a->upload_bytes == b->upload_bytes &&
           (!a->upload_bytes || !a->stride || !memcmp(a->spans, b->spans, sizeof a->spans));
}

/* The bank can be reset only after every referencing list has completed. */
static inline GeometryEntry *geometry_snapshot(GeometryCache *cache, const GeometryKey *key,
                                               unsigned live_banks, unsigned *which, bool *hit)
{
    const uintptr_t address = (uintptr_t)key->source;
    const unsigned bucket = ((address >> 4) ^ (address >> 14) ^ key->bytes ^
                             key->vertices) % GEOMETRY_BUCKETS;
    for (unsigned i = 0; i < GEOMETRY_BANKS; ++i) {
        GeometryBank *bank = &cache->banks[i];
        GeometryEntry *entry = &bank->entries[bucket];
        if (geometry_key_equal(&entry->key, key) &&
            !memcmp(cache->bytes + entry->snapshot, key->source, key->bytes)) {
            bank->recent = ++cache->access;
            *which = i;
            *hit = true;
            return entry;
        }
    }

    /* Direct vertex streams can bind the snapshot itself. Padded streams
     * need a second region. Position-only records need just the snapshot. */
    const uint32_t padding = GEOMETRY_ALIGNMENT - 1;
    const uint32_t upload = key->stride && key->upload_bytes ?
        (key->bytes + padding) & ~padding : 0;
    const uint32_t span = upload ? upload + key->upload_bytes : key->bytes;
    unsigned i = cache->active;
    GeometryBank *bank = &cache->banks[i];
    uint32_t start = (bank->used + padding) & ~padding;
    if (span > GEOMETRY_BANK_BYTES - start) {
        i = GEOMETRY_BANKS;
        for (unsigned candidate = 0; candidate < GEOMETRY_BANKS; ++candidate) {
            if (!(live_banks & (1u << candidate)) &&
                (i == GEOMETRY_BANKS || cache->banks[candidate].recent < cache->banks[i].recent))
                i = candidate;
        }
        if (i == GEOMETRY_BANKS) return NULL;
        bank = &cache->banks[i];
        memset(bank->entries, 0, sizeof bank->entries);
        bank->used = bank->flushed = start = 0;
        cache->active = i;
    }
    GeometryEntry *entry = &bank->entries[bucket];
    const uint32_t offset = i * GEOMETRY_BANK_BYTES + start;
    *entry = (GeometryEntry){.key = *key, .snapshot = offset, .upload = offset + upload};
    memcpy(cache->bytes + offset, key->source, key->bytes);
    bank->used = start + span;
    bank->recent = ++cache->access;
    *which = i;
    *hit = false;
    return entry;
}

#endif
