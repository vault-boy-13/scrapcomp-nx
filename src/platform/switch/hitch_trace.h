#ifndef SCRAP_SWITCH_HITCH_TRACE_H
#define SCRAP_SWITCH_HITCH_TRACE_H

#include <stdbool.h>
#include <stdint.h>

/* Off in ordinary play. Host diagnostics can enable a short RAM capture. */
extern volatile bool scrap_hitch_trace;

enum { HITCH_LIST_CAPACITY = 1024, HITCH_READ_CAPACITY = 256, HITCH_FRAME_CAPACITY = 256 };
enum { HITCH_CPU_CAPACITY = 4096, HITCH_PFIFO = 1, HITCH_WAIT_SINGLE, HITCH_WAIT_MULTIPLE };
enum { HITCH_STACK_CAPACITY = 4096, HITCH_GAME_STACK = 1, HITCH_PFIFO_STACK };
typedef struct {
    uint64_t gpu_start_ns, gpu_end_ns, submit_tick, fence_ticks;
    uint32_t sequence, frame, draws, arena_bytes;
} HitchGpuList;
typedef struct {
    uint64_t start_tick, end_tick;
    uint32_t sequence, requested, read, status;
} HitchRead;
typedef struct {
    uint64_t start_tick, end_tick, caller;
    uint32_t sequence, kind, value, thread;
} HitchCpuEvent;
typedef struct {
    uint64_t begin_tick, end_tick, draw_ticks, texture_ticks, vertex_ticks, index_ticks, acquire_ticks;
    uint32_t sequence, flip, uploads, evictions, descriptor_builds, descriptor_hits;
} HitchFrame;

extern volatile struct HitchGpuTiming {
    uint32_t latest, invalid;
    HitchGpuList records[HITCH_LIST_CAPACITY];
} scrap_hitch_gpu;
extern volatile struct HitchFrameTiming {
    uint32_t latest, reserved;
    HitchFrame records[HITCH_FRAME_CAPACITY];
} scrap_hitch_frames;
void scrap_hitch_register_game_thread(void);
void scrap_hitch_poll_stacks(void);

#endif
