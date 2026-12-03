#ifndef SCRAP_GP_REPLAY_H
#define SCRAP_GP_REPLAY_H

#include "scrap_dsp_state.h"

/* Diagnostic only. Called with the APU lock held on the native host. */
void gp_replay_begin(DSPState *dsp, bool realtime);
void gp_replay_transfer(bool fifo, bool write, uint32_t address,
                        const uint8_t *bytes, size_t size);
void gp_replay_end(DSPState *dsp);
int gp_replay_verify(const char *path, bool sequential);

#endif
