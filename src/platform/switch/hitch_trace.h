#ifndef SCRAP_SWITCH_HITCH_TRACE_H
#define SCRAP_SWITCH_HITCH_TRACE_H

#include <stdbool.h>
#include <stdint.h>

/* Off in ordinary play. Host diagnostics can enable a short RAM capture. */
extern volatile bool scrap_hitch_trace;
extern volatile bool scrap_hitch_chain;
extern volatile bool scrap_vb_trace;
void scrap_vb_read(uint64_t start, uint32_t guest, uint32_t bytes, uint32_t skin);
enum { HITCH_PRESENT = 6, HITCH_RETIRE, HITCH_FENCE, HITCH_SUBMIT, HITCH_ACQUIRE };
void scrap_chain_event(uint32_t kind, uint64_t start, uint64_t end, uint32_t flip,
                       uint32_t list);

enum { HITCH_LIST_CAPACITY = 1024, HITCH_READ_CAPACITY = 256, HITCH_FRAME_CAPACITY = 256 };
enum { HITCH_CPU_CAPACITY = 4096, HITCH_PFIFO = 1, HITCH_WAIT_SINGLE, HITCH_WAIT_MULTIPLE,
       HITCH_GUEST_SWAP, HITCH_GUEST_WAIT };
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
typedef struct {
    uint64_t wall_tick, game_ticks, pfifo_ticks, depth_draw_ticks;
    uint32_t sequence, flip;
} HitchThreadFrame;

void scrap_hitch_thread_frame(uint64_t tick, uint32_t flip, uint64_t depth_draw_ticks);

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
