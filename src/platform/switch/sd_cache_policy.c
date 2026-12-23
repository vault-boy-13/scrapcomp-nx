/* Policy only: the DUC1 format, key, validation and atomic writer are unchanged. */
#include "nv2a_deko_uam_disk.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#define MiB UINT64_C(1048576)
#define CACHE_MAX (128 * MiB)
#define FREE_RESERVE (128 * MiB)
enum { PATH_CAP = 384, MAX_ENTRIES = 4096, MAX_SCAN = 8192, DUC1_HEADER = 156 };

static char scanned_root[PATH_CAP];
static uint64_t occupied;
static unsigned entries, scanned;
static bool scan_ok;

static bool hex(const char *s, size_t n)
{
    return strspn(s, "0123456789abcdef") >= n;
}

static uint64_t rounded(uint64_t bytes, uint64_t unit)
{
    return ((bytes + unit - 1) / unit) * unit;
}

/* Include prior compatible and incompatible namespaces, never remove them.
 * Run only on a real write, never startup or a warm read. Fail closed if the
 * bounded traversal or free-space measurement cannot be trusted. */
static bool scan_cache(const char *root, uint64_t unit)
{
    char format[PATH_CAP], version[PATH_CAP], path[PATH_CAP];
    int n = snprintf(format, sizeof format, "%s/deko-v1", root);
    if (n < 0 || (size_t)n >= sizeof format) return false;
    DIR *versions = opendir(format);
    if (!versions) return errno == ENOENT;
    bool ok = true;
    struct dirent *v;
    while ((errno = 0, (v = readdir(versions)))) {
        if (++scanned > MAX_SCAN) { ok = false; break; }
        if (strlen(v->d_name) != 64 || !hex(v->d_name, 64)) continue;
        n = snprintf(version, sizeof version, "%s/%s", format, v->d_name);
        if (n < 0 || (size_t)n >= sizeof version) { ok = false; break; }
        DIR *files = opendir(version);
        if (!files) { ok = false; break; }
        occupied += unit; /* directory allocation, in addition to file clusters */
        struct dirent *f;
        while ((errno = 0, (f = readdir(files)))) {
            if (++scanned > MAX_SCAN) { ok = false; break; }
            const char *name = f->d_name;
            size_t len = strlen(name);
            if ((len != 70 && len != 72) ||
                (name[0] != '0' && name[0] != '1') || name[1] != '-' ||
                !hex(name + 2, 64) || (strcmp(name + 66, ".tmp") && strcmp(name + 66, ".dkshc")))
                continue;
            n = snprintf(path, sizeof path, "%s/%s", version, name);
            struct stat s;
            if (n < 0 || (size_t)n >= sizeof path || stat(path, &s) ||
                !S_ISREG(s.st_mode) || s.st_size < 0 || (uint64_t)s.st_size > CACHE_MAX) {
                ok = false;
                break;
            }
            occupied += rounded((uint64_t)s.st_size, unit);
            if (++entries >= MAX_ENTRIES || occupied >= CACHE_MAX) { ok = false; break; }
        }
        if (errno) ok = false;
        if (closedir(files)) ok = false;
        if (!ok) break;
    }
    if (errno) ok = false;
    if (closedir(versions)) ok = false;
    return ok;
}

int __real_deko_uam_disk_write(const char *, const char *, int, const uint8_t *,
    const DekoUamDiskEntry *, DekoUamDiskResult);

int __wrap_deko_uam_disk_write(const char *root, const char *build, int stage,
    const uint8_t *key, const DekoUamDiskEntry *entry, DekoUamDiskResult previous)
{
    struct statvfs sd;
    if (statvfs("sdmc:/", &sd)) return errno ? errno : EIO;
    uint64_t unit = sd.f_frsize ? sd.f_frsize : sd.f_bsize;
    if (!unit || unit > MiB) return EIO;
    uint64_t bytes = rounded(entry->blob.size + DUC1_HEADER, unit) + unit;
    if (sd.f_bavail < (FREE_RESERVE + bytes + unit - 1) / unit) return ENOSPC;
    if (strcmp(scanned_root, root)) {
        if (strlen(root) >= sizeof scanned_root) return ENAMETOOLONG;
        strcpy(scanned_root, root);
        occupied = entries = scanned = 0;
        scan_ok = scan_cache(root, unit);
    }
    if (!scan_ok || entries >= MAX_ENTRIES || bytes > CACHE_MAX - occupied) return ENOSPC;
    /* Reserve pessimistically even after a failed write: an interrupted
     * temporary or replaced invalid file cannot bypass the session budget. */
    occupied += bytes;
    ++entries;
    return __real_deko_uam_disk_write(root, build, stage, key, entry, previous);
}
