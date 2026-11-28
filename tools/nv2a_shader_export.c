/* Export GLSL for the NVPC entries observed while running the local game. */
#include "nv2a_deko_shader.h"
#include "gl_vsh.h"
#include <inttypes.h>
#include <stdio.h>

static int vertex_shader(FILE *file, const ScrapNvpc *entry)
{
    if (fputs(nv2a_gl_vsh_prelude(), file) == EOF) return 0;
    if (entry->xform == 2) {
        static char body[256 * 1024];
        if (nv2a_gl_vsh_program(entry->vertex, entry->slots, entry->start,
                               body, sizeof body) < 0) return 0;
        return fputs(body, file) != EOF && fputs(nv2a_gl_vsh_main_program(), file) != EOF;
    }
    return fputs(nv2a_gl_vsh_lighting(), file) != EOF && fputs(nv2a_gl_vsh_fixed(), file) != EOF;
}

int main(int argc, char **argv)
{
    if (argc != 3) return 1;
    FILE *cache = fopen(argv[1], "rb");
    if (!cache) return 1;
    ScrapNvpc entry;
    size_t bytes;
    while ((bytes = fread(&entry, 1, sizeof entry, cache)) != 0) {
        if (bytes != sizeof entry || entry.magic != SCRAP_NVPC_MAGIC ||
            (entry.xform != 1 && entry.xform != 2) || entry.slots > SCRAP_VP_MAX ||
            (entry.xform == 2 && entry.start >= entry.slots)) return 2;
        uint64_t id = scrap_nv2a_shader_id(&entry.pixel, entry.xform, entry.vertex,
                                           entry.start, entry.slots);
        char name[1024];
        if (snprintf(name, sizeof name, "%s/%016" PRIx64 ".vert", argv[2], id) >= sizeof name)
            return 3;
        FILE *existing = fopen(name, "rb");
        if (existing) {
            fclose(existing);
            continue;
        }
        FILE *vert = fopen(name, "wb");
        if (!vert) return 3;
        nv2a_shader_vk = 1;
        int valid = vertex_shader(vert, &entry);
        if (fclose(vert) || !valid) return 3;
        static char fragment[64 * 1024];
        nv2a_shader_vk = 0;
        if (nv2a_gl_psh(&entry.pixel, fragment, sizeof fragment) < 0) return 3;
        snprintf(name, sizeof name, "%s/%016" PRIx64 ".frag", argv[2], id);
        FILE *frag = fopen(name, "wb");
        if (!frag) return 3;
        valid = fputs(fragment, frag) != EOF;
        if (fclose(frag) || !valid) return 3;
    }
    return fclose(cache) != 0;
}
