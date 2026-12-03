#ifndef SCRAP_GP_JIT_BACKEND_H
#define SCRAP_GP_JIT_BACKEND_H

#include "scrap_dsp_state.h"

typedef struct GpJit GpJit;

GpJit *gp_jit_create(DSPState *dsp);
bool gp_jit_run_frame(GpJit *jit, bool realtime);
void gp_jit_destroy(GpJit *jit);

#endif
