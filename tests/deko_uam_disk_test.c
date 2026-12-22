/* Host-only envelope tests; the ARM64 probe uses the real DKSH validator. */
#include "../src/platform/switch/nv2a_deko_uam_disk.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool fail_write;
bool scrap_uam_test_fail_payload_write(void) { return fail_write; }

int scrap_uam_validate(int stage, const ScrapUamDksh *blob)
{
    return blob && blob->bytes && blob->size == 512 &&
           ((const uint8_t *)blob->bytes)[0] == 0xd4 + stage;
}

void scrap_uam_free(ScrapUamDksh *blob)
{
    free(blob->bytes);
    *blob = (ScrapUamDksh){0};
}

static const char build[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char other[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
static const char key_hex[] = "a500000000000000000000000000000000000000000000000000000000000000";
static const uint8_t key[DEKO_UAM_DIGEST] = {0xa5};

static void put(const char *file, const uint8_t *bytes, size_t count)
{
    FILE *f = fopen(file, "wb");
    assert(f && fwrite(bytes, 1, count, f) == count && fclose(f) == 0);
}

static DekoUamDiskResult read_stage(const char *root, const char *stamp, int stage,
                                   const uint8_t *semantic, const DekoUamDiskEntry *expect)
{
    DekoUamDiskEntry out = {0};
    DekoUamDiskResult result = deko_uam_disk_read(root, stamp, stage, semantic, &out);
    if (result == DEKO_DISK_HIT) {
        assert(expect && expect->blob.size == out.blob.size);
        assert(!memcmp(expect->source, out.source, sizeof out.source));
        assert(!memcmp(expect->blob.bytes, out.blob.bytes, out.blob.size));
        scrap_uam_free(&out.blob);
    } else assert(!out.blob.bytes && !out.blob.size);
    return result;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *root = argv[1];
    char path[512], temp[512];
    snprintf(path, sizeof path, "%s/deko-v1/%s/0-%s.dkshc", root, build, key_hex);
    snprintf(temp, sizeof temp, "%s/deko-v1/%s/0-%s.tmp", root, build, key_hex);

    uint8_t payload[512] = {0xd4, 17};
    DekoUamDiskEntry entry = {.blob = {payload, sizeof payload}, .source = {0xf0, 3}};
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_ABSENT);
    assert(deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == 0);
    assert(read_stage(root, build, 0, key, &entry) == DEKO_DISK_HIT);
    assert(read_stage(root, other, 0, key, NULL) == DEKO_DISK_ABSENT);
    assert(read_stage(root, build, 1, key, NULL) == DEKO_DISK_ABSENT);
    uint8_t unrelated[DEKO_UAM_DIGEST] = {0xb6};
    assert(read_stage(root, build, 0, unrelated, NULL) == DEKO_DISK_ABSENT);
    assert(read_stage(root, "bad/path", 0, key, NULL) == DEKO_DISK_IO);
    assert(deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == EEXIST);

    uint8_t original[156 + 512], mutated[sizeof original + 1];
    FILE *f = fopen(path, "rb");
    assert(f && fread(original, 1, sizeof original, f) == sizeof original &&
           fgetc(f) == EOF && fclose(f) == 0);
    const unsigned offsets[] = {0, 4, 8, 12, 16, 20, 24, 88, 120, 152, 158};
    for (unsigned i = 0; i < sizeof offsets / sizeof offsets[0]; ++i) {
        memcpy(mutated, original, sizeof original);
        mutated[offsets[i]] ^= 0x80;
        put(path, mutated, sizeof original);
        assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_INVALID);
    }
    put(path, original, 40);
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_INVALID);
    put(path, original, sizeof original - 1);
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_INVALID);
    memcpy(mutated, original, sizeof original);
    mutated[sizeof original] = 0;
    put(path, mutated, sizeof mutated);
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_INVALID);

    assert(remove(path) == 0);
    put(temp, original, sizeof original);
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_ABSENT);
    assert(deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_ABSENT) == 0);
    put(path, original, 156);
    fail_write = true;
    assert(deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_INVALID) == ENOSPC);
    assert(read_stage(root, build, 0, key, NULL) == DEKO_DISK_INVALID);
    assert(fopen(temp, "rb") == NULL);
    fail_write = false;
    assert(deko_uam_disk_write(root, build, 0, key, &entry, DEKO_DISK_INVALID) == 0);
    assert(read_stage(root, build, 0, key, &entry) == DEKO_DISK_HIT);
    puts("PASS: cold/warm, key/stage/build, size/CRC/trailing/truncation, orphan, replace, ENOSPC");
    return 0;
}
