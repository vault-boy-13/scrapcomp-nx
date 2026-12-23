/* Host-only test: mock free space and the real DUC1 writer, use temporary
 * names inside an existing test directory. No real SD device or GPU needed. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#define statvfs(path, out) test_statvfs(path, out)
#include "../src/platform/switch/sd_cache_policy.c"
#undef statvfs

static unsigned real_calls;
static uint64_t avail;
static bool stat_fail;
int test_statvfs(const char *path, struct statvfs *out)
{
    assert(!strcmp(path, "sdmc:/"));
    if (stat_fail) { errno = EIO; return -1; }
    *out = (struct statvfs){.f_frsize = 32768, .f_bavail = avail};
    return 0;
}
int __real_deko_uam_disk_write(const char *r, const char *b, int s, const uint8_t *k,
    const DekoUamDiskEntry *e, DekoUamDiskResult p)
{
    (void)r; (void)b; (void)s; (void)k; (void)e; (void)p;
    ++real_calls;
    return 0;
}
static void join(char *out, const char *parent, const char *leaf)
{
    int n = snprintf(out, PATH_CAP, "%s/%s", parent, leaf);
    assert(n > 0 && n < PATH_CAP);
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    char root[PATH_CAP], old[PATH_CAP], format[PATH_CAP], version[PATH_CAP], payload[PATH_CAP];
    char build[65] = {0}, name[73];
    memset(build, 'a', 64);
    uint8_t key[DEKO_UAM_DIGEST] = {0};
    DekoUamDiskEntry entry = {.blob.size = 1536};
    join(root, argv[1], "empty-XXXXXX");
    join(old, argv[1], "old-XXXXXX");
    assert(mkdtemp(root) && mkdtemp(old));
    avail = FREE_RESERVE / 32768;
    assert(__wrap_deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == ENOSPC);
    assert(real_calls == 0);
    avail += 1024;
    stat_fail = true;
    assert(__wrap_deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == EIO);
    stat_fail = false;
    assert(__wrap_deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == 0);
    assert(real_calls == 1 && entries == 1);

    join(format, old, "deko-v1"); assert(mkdir(format, 0700) == 0);
    join(version, format, build); assert(mkdir(version, 0700) == 0);
    assert(snprintf(name, sizeof name, "1-%s.dkshc", build) == 72);
    join(payload, version, name);
    int fd = open(payload, O_RDWR | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    assert(ftruncate(fd, CACHE_MAX) == 0 && close(fd) == 0);
    assert(__wrap_deko_uam_disk_write(old, build, 0, key, &entry, DEKO_DISK_ABSENT) == ENOSPC);
    assert(real_calls == 1);
    struct stat s;
    assert(stat(payload, &s) == 0 && s.st_size == CACHE_MAX); /* never evict */
    assert(unlink(payload) == 0 && rmdir(version) == 0 && rmdir(format) == 0);
    assert(rmdir(old) == 0 && rmdir(root) == 0);
    puts("PASS: free-space floor, query failure, cold write, old-namespace cap, no eviction");
    return 0;
}
