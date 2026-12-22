#pragma once

#include "../../runtime/uam_bridge.h"
#include <stdbool.h>
#include <stdint.h>

enum { DEKO_UAM_DIGEST = 32, DEKO_UAM_BUILD_HEX = 64 };
typedef enum {
    DEKO_DISK_ABSENT, DEKO_DISK_HIT, DEKO_DISK_INVALID, DEKO_DISK_IO
} DekoUamDiskResult;

typedef struct {
    ScrapUamDksh blob;
    uint8_t source[DEKO_UAM_DIGEST];
} DekoUamDiskEntry;

/* Caller passes the cache root (whose parent already exists), a 64-digit
 * build fingerprint, stage, and full semantic digest. Only .dkshc is read.
 * Out owns blob on HIT only; release via scrap_uam_free. */
DekoUamDiskResult deko_uam_disk_read(const char *root, const char *build, int stage,
    const uint8_t key[DEKO_UAM_DIGEST], DekoUamDiskEntry *out);

/* Only use following an ABSENT or INVALID result for the same key. Returns
 * zero on success or an errno; a failed write cannot invalidate the RAM stage. */
int deko_uam_disk_write(const char *root, const char *build, int stage,
    const uint8_t key[DEKO_UAM_DIGEST], const DekoUamDiskEntry *entry, DekoUamDiskResult previous);
