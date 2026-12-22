/* Single-writer, bounded, lazy stage storage. See uam-runtime-disk-cache.md. */
#include "nv2a_deko_uam_disk.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_BINARY
#define O_BINARY 0
#endif

enum {
    SCHEMA = 1, HEADER = 156, OFF_BUILD = 24, OFF_KEY = 88,
    OFF_SOURCE = 120, OFF_CRC = 152, PATH_CAP = 384,
};
#define FORMAT_DIR "deko-v1"

typedef struct {
    char format[PATH_CAP], version[PATH_CAP], final[PATH_CAP], temp[PATH_CAP];
} Paths;

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t word)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(word >> (8 * i));
}

static uint32_t crc32(uint32_t crc, const void *bytes, size_t size)
{
    const uint8_t *p = bytes;
    for (size_t i = 0; i < size; ++i) {
        crc ^= p[i];
        for (unsigned n = 0; n < 8; ++n)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t checksum(const uint8_t *header, const ScrapUamDksh *blob)
{
    return ~crc32(crc32(UINT32_MAX, header, OFF_CRC), blob->bytes, blob->size);
}

static bool paths(Paths *p, const char *root, const char *build, int stage,
                  const uint8_t *key)
{
    if (!root || !*root || !build || strlen(build) != DEKO_UAM_BUILD_HEX ||
        strspn(build, "0123456789abcdef") != DEKO_UAM_BUILD_HEX ||
        (stage != SCRAP_UAM_VERTEX && stage != SCRAP_UAM_FRAGMENT))
        return false;
    static const char digits[] = "0123456789abcdef";
    char hex[2 * DEKO_UAM_DIGEST + 1];
    for (unsigned i = 0; i < DEKO_UAM_DIGEST; ++i) {
        hex[2*i] = digits[key[i] >> 4];
        hex[2*i+1] = digits[key[i] & 15];
    }
    hex[sizeof hex - 1] = 0;
    int a = snprintf(p->format, sizeof p->format, "%s/" FORMAT_DIR, root);
    int b = snprintf(p->version, sizeof p->version, "%s/" FORMAT_DIR "/%s", root, build);
    int c = snprintf(p->final, sizeof p->final, "%s/%u-%s.dkshc", p->version, (unsigned)stage, hex);
    int d = snprintf(p->temp, sizeof p->temp, "%s/%u-%s.tmp", p->version, (unsigned)stage, hex);
    return a > 0 && b > 0 && c > 0 && d > 0 &&
           a < PATH_CAP && b < PATH_CAP && c < PATH_CAP && d < PATH_CAP;
}

DekoUamDiskResult deko_uam_disk_read(const char *root, const char *build, int stage,
                                    const uint8_t key[DEKO_UAM_DIGEST], DekoUamDiskEntry *out)
{
    Paths p;
    if (!paths(&p, root, build, stage, key)) return DEKO_DISK_IO;
    FILE *f = fopen(p.final, "rb");
    if (!f) return errno == ENOENT ? DEKO_DISK_ABSENT : DEKO_DISK_IO;
    uint8_t h[HEADER];
    DekoUamDiskEntry entry = {0};
    DekoUamDiskResult result = DEKO_DISK_INVALID;
    if (fread(h, 1, sizeof h, f) != sizeof h) goto done;
    uint32_t bytes = get32(h + 16);
    if (memcmp(h, "DUC1", 4) || get32(h + 4) != SCHEMA || get32(h + 8) != HEADER ||
        get32(h + 12) != (uint32_t)stage || get32(h + 20) != 0 ||
        bytes < 512 || bytes > SCRAP_UAM_DKSH_LIMIT || (bytes & 255) ||
        memcmp(h + OFF_BUILD, build, DEKO_UAM_BUILD_HEX) ||
        memcmp(h + OFF_KEY, key, DEKO_UAM_DIGEST)) goto done;
    entry.blob.size = bytes;
    if (!(entry.blob.bytes = malloc(bytes))) { result = DEKO_DISK_IO; goto done; }
    if (fread(entry.blob.bytes, 1, bytes, f) != bytes || fgetc(f) != EOF ||
        get32(h + OFF_CRC) != checksum(h, &entry.blob) ||
        !scrap_uam_validate(stage, &entry.blob)) goto done;
    memcpy(entry.source, h + OFF_SOURCE, sizeof entry.source);
    result = DEKO_DISK_HIT;

done:
    if (ferror(f)) result = DEKO_DISK_IO;
    if (fclose(f) != 0) result = DEKO_DISK_IO;
    if (result == DEKO_DISK_HIT) *out = entry;
    else scrap_uam_free(&entry.blob);
    return result;
}

static int ensure_dir(const char *path)
{
    if (mkdir(path, 0777) == 0) return 0;
    if (errno != EEXIST) return errno;
    struct stat s;
    if (stat(path, &s) != 0) return errno;
    return S_ISDIR(s.st_mode) ? 0 : ENOTDIR;
}

static int error_code(void) { return errno ? errno : EIO; }

static int write_all(int fd, const void *data, size_t size)
{
    const uint8_t *p = data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? EIO : error_code();
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

int deko_uam_disk_write(const char *root, const char *build, int stage,
                       const uint8_t key[DEKO_UAM_DIGEST], const DekoUamDiskEntry *entry,
                       DekoUamDiskResult previous)
{
    Paths p;
    if (!paths(&p, root, build, stage, key) ||
        (previous != DEKO_DISK_ABSENT && previous != DEKO_DISK_INVALID) ||
        !scrap_uam_validate(stage, &entry->blob)) return EINVAL;
    int rc;
    if ((rc = ensure_dir(root)) || (rc = ensure_dir(p.format)) ||
        (rc = ensure_dir(p.version))) return rc;

    /* Only the render owner writes. Clean a prior interrupted temp for this
     * exact key; no directory traversal or startup preload. */
    if (unlink(p.temp) != 0 && errno != ENOENT) return error_code();
    int fd = open(p.temp, O_CREAT | O_EXCL | O_WRONLY | O_BINARY, 0666);
    if (fd < 0) return error_code();

    uint8_t h[HEADER] = {0};
    memcpy(h, "DUC1", 4);
    put32(h + 4, SCHEMA);
    put32(h + 8, HEADER);
    put32(h + 12, (uint32_t)stage);
    put32(h + 16, (uint32_t)entry->blob.size);
    memcpy(h + OFF_BUILD, build, DEKO_UAM_BUILD_HEX);
    memcpy(h + OFF_KEY, key, DEKO_UAM_DIGEST);
    memcpy(h + OFF_SOURCE, entry->source, sizeof entry->source);
    put32(h + OFF_CRC, checksum(h, &entry->blob));
    rc = write_all(fd, h, sizeof h);
#ifdef SCRAP_UAM_DISK_FAULT_TEST
    extern bool scrap_uam_test_fail_payload_write(void);
    if (!rc && scrap_uam_test_fail_payload_write()) rc = ENOSPC;
#endif
    if (!rc) rc = write_all(fd, entry->blob.bytes, entry->blob.size);
    if (!rc && fsync(fd) != 0) rc = error_code();
    if (close(fd) != 0 && !rc) rc = error_code();
    if (!rc && previous == DEKO_DISK_INVALID) {
        // Only remove a final we already rejected, and only after syncing its replacement.
        if (unlink(p.final) != 0 && errno != ENOENT) rc = error_code();
    }
    if (!rc) {
        // FAT does not need rename-over-existing semantics.
        struct stat s;
        if (stat(p.final, &s) == 0) rc = EEXIST;
        else if (errno != ENOENT || rename(p.temp, p.final) != 0) rc = error_code();
    }
    if (rc) (void)unlink(p.temp);
    return rc;
}
