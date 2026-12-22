/* Export deko3d GLSL for observed NVPC records without launching the game. */
#include "nv2a_deko_glsl.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static int write_stage(const char *path, const ScrapNvpc *entry, const char *stage, int no_alpha)
{
    static char source[SCRAP_DEKO_GLSL_CAPACITY], scratch[SCRAP_DEKO_GLSL_CAPACITY];
    int length = stage[0] == 'v'
        ? scrap_nv2a_deko_glsl_vs(entry, source, sizeof source, scratch, sizeof scratch)
        : scrap_nv2a_deko_glsl_fs(entry, no_alpha, source, sizeof source,
                                 scratch, SCRAP_DEKO_FS_SCRATCH);
    if (length < 0) {
        fprintf(stderr, "GLSL generation failed (%d): %s\n", length, path);
        return 0;
    }
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    int written = fwrite(source, 1, (size_t)length, file) == (size_t)length;
    return fclose(file) == 0 && written;
}

static int export_records(FILE *cache, const char *directory, int no_alpha)
{
    ScrapNvpc entry;
    size_t bytes;
    while ((bytes = fread(&entry, 1, sizeof entry, cache)) != 0) {
        if (bytes != sizeof entry || !scrap_nv2a_nvpc_valid(&entry))
            return 2;
        uint64_t id = scrap_nv2a_shader_id(&entry.pixel, entry.xform, entry.vertex,
                                         entry.start, entry.slots);
        char name[1024];
        int n = snprintf(name, sizeof name, "%s/%016" PRIx64 ".frag", directory, id);
        if (n < 0 || (size_t)n >= sizeof name)
            return 3;
        FILE *existing = fopen(name, "rb");
        if (existing) {
            fclose(existing);
            continue;
        }
        if (!no_alpha) {
            memcpy(name + n - 4, "vert", 4);
            if (!write_stage(name, &entry, "vert", 0))
                return 3;
            memcpy(name + n - 4, "frag", 4);
        }
        if (!write_stage(name, &entry, "frag", no_alpha))
            return 3;
    }
    return ferror(cache) ? 2 : 0;
}

int main(int argc, char **argv)
{
    int no_alpha = argc == 4 && !strcmp(argv[3], "--no-alpha");
    if (argc != 3 && !no_alpha)
        return 1;
    FILE *cache = fopen(argv[1], "rb");
    if (!cache)
        return 1;
    int status = export_records(cache, argv[2], no_alpha);
    return fclose(cache) != 0 && !status ? 2 : status;
}
