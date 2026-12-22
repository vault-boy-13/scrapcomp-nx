#pragma once

#include <stdbool.h>

/* Diagnostic opt-in until tested on physical hardware. Called only by the
 * synchronous PFIFO owner, after RAM/SD/dedup misses, never from a warm draw. */
bool scrap_uam_notice_set(bool visible);
void scrap_uam_notice_close(void);
