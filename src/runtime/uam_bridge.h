#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum ScrapUamStage { SCRAP_UAM_VERTEX = 0, SCRAP_UAM_FRAGMENT = 1 };
enum ScrapUamStatus { SCRAP_UAM_OK, SCRAP_UAM_BAD_ARGUMENT, SCRAP_UAM_BUSY, SCRAP_UAM_COMPILE_ERROR,
                   SCRAP_UAM_SERIALIZE_ERROR, SCRAP_UAM_EXCEPTION };
typedef struct ScrapUamDksh { void* bytes; size_t size; } ScrapUamDksh;

enum { SCRAP_UAM_GLSL_LIMIT = 256 * 1024, SCRAP_UAM_DKSH_LIMIT = 256 * 1024 };

/* Size excludes the terminator; embedded NUL is rejected. Out must be empty.
 * On success ownership is transferred. Only the matching free routine releases it. */
int scrap_uam_compile(int stage, const char* source, size_t size, ScrapUamDksh* out);
void scrap_uam_free(ScrapUamDksh* out);

/* Validates the pinned graphics DKSH format prior to GPU upload. */
int scrap_uam_validate(int stage, const ScrapUamDksh* blob);

#ifdef __cplusplus
}
#endif
