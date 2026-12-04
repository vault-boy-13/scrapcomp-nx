#ifndef SCRAP_NV2A_DEKO_H
#define SCRAP_NV2A_DEKO_H

#include <stdint.h>

void scrap_deko_check_library(void);
void scrap_deko_install(void);
int scrap_deko_video(const uint32_t *pixels, uint32_t width, uint32_t height,
                    uint32_t logical_width, uint32_t logical_height);
int scrap_deko_video_repeat(uint32_t width, uint32_t height,
                            uint32_t logical_width, uint32_t logical_height);
void scrap_deko_finish(void);

#endif
