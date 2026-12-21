#pragma once
#include <stdint.h>
#define PANEL_W 592
#define PANEL_H 608
void panel_tick(void);
void panel_size(unsigned*,unsigned*,unsigned*,unsigned*);
int panel_auto(void);
unsigned panel_hud(void);
uint64_t panel_limits(void);
int panel_draw(unsigned*,unsigned*);
void panel_pixels(uint32_t*,unsigned,unsigned);
unsigned panel_fog(void);
float panel_outside(void);
unsigned panel_cap(void);
unsigned panel_load(void);
void panel_wait(void);
void panel_scene(unsigned kind,unsigned zone,unsigned active,unsigned skipped);
void panel_actual(unsigned w,unsigned h);
unsigned panel_world(void);
unsigned panel_club(void);
void panel_features(unsigned);
