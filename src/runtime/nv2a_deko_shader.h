#ifndef SCRAP_NV2A_DEKO_SHADER_H
#define SCRAP_NV2A_DEKO_SHADER_H

#include "gl_psh.h"
#include <stdint.h>

/* Wire format of xboxrecomp's NVPC program cache. */
enum { SCRAP_NVPC_MAGIC = 0x4350564e, SCRAP_VP_MAX = 136 };
typedef struct {
    uint32_t magic, xform, start, slots;
    Nv2aPshKey pixel;
    uint32_t vertex[SCRAP_VP_MAX][4];
} ScrapNvpc;

#ifdef __cplusplus
extern "C" {
#endif

void scrap_nv2a_pixel_key(const uint32_t *regs, Nv2aPshKey *key);
uint64_t scrap_nv2a_shader_id(const Nv2aPshKey *pixel, unsigned xform,
                            const uint32_t (*vp)[4], unsigned start, unsigned slots);

#ifdef __cplusplus
}
#endif

#endif
