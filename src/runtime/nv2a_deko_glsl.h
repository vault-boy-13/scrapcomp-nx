#ifndef SCRAP_NV2A_DEKO_GLSL_H
#define SCRAP_NV2A_DEKO_GLSL_H

#include "nv2a_deko_shader.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SCRAP_DEKO_GLSL_CAPACITY = 256 * 1024,
    SCRAP_DEKO_FS_SCRATCH = 64 * 1024,
    SCRAP_DEKO_GLSL_INVALID = -1,
    SCRAP_DEKO_GLSL_TRUNCATED = -2,
    SCRAP_DEKO_GLSL_INTERFACE = -3
};

/* Structural validation for an NVPC snapshot. It does not claim that every
 * NV2A instruction/texture mode is supported by the existing emitters. */
int scrap_nv2a_nvpc_valid(const ScrapNvpc *entry);

/* Translate a captured NV2A state as used by the legacy SDK2 compiler.
 * Return bytes excluding NUL, or a negative status. Output and scratch must
 * be caller-owned, non-overlapping buffers. No heap, I/O or global dialect.
 * 256 KiB output and scratch suffice for the known corpus; FS scratch 64 KiB.
 * xform 0 and 1 share the fixed VS; VertexUniforms.u_xform selects the path. */
int scrap_nv2a_deko_glsl_vs(const ScrapNvpc *entry, char *out, size_t capacity,
                           char *scratch, size_t scratch_capacity);
int scrap_nv2a_deko_glsl_fs(const ScrapNvpc *entry, int no_alpha, char *out, size_t capacity,
                           char *scratch, size_t scratch_capacity);

#ifdef __cplusplus
}
#endif

#endif
