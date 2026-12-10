#include "nv2a_deko_shader.h"
#include <string.h>

void scrap_nv2a_pixel_key(const uint32_t *r, Nv2aPshKey *key)
{
    *key = (Nv2aPshKey){
        .control = r[0x1e60 / 4], .final0 = r[0x288 / 4], .final1 = r[0x28c / 4],
        .shader_program = r[0x1e70 / 4], .other_input = nv2a_gl_psh_stage_inputs(r),
    };
    memcpy(key->color_icw, r + 0xac0 / 4, sizeof key->color_icw);
    memcpy(key->color_ocw, r + 0x1e40 / 4, sizeof key->color_ocw);
    memcpy(key->alpha_icw, r + 0x260 / 4, sizeof key->alpha_icw);
    memcpy(key->alpha_ocw, r + 0xaa0 / 4, sizeof key->alpha_ocw);
}

uint64_t scrap_nv2a_shader_id(const Nv2aPshKey *pixel, unsigned xform,
                            const uint32_t (*vp)[4], unsigned start, unsigned slots)
{
    uint64_t hash = 14695981039346656037ull ^ (xform == 2);
    const unsigned char *data = (const unsigned char *)pixel;
    for (size_t i = 0; i < sizeof *pixel; ++i)
        hash = (hash ^ data[i]) * 1099511628211ull;
    if (xform == 2) {
        for (unsigned i = start; i < slots; ++i) {
            for (unsigned j = 0; j < 4; ++j)
                hash = (hash ^ vp[i][j]) * 1099511628211ull;
            if (vp[i][3] & 1) break;
        }
    }
    return hash;
}
