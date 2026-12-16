#ifndef SCRAP_SWITCH_FPS_OVERLAY_H
#define SCRAP_SWITCH_FPS_OVERLAY_H

#include <stdbool.h>
#include <stdint.h>

void scrap_fps_overlay_init(void);
void scrap_fps_overlay_frame(uint32_t width, uint32_t height, bool deko);
void scrap_fps_overlay_close(void);

#endif
