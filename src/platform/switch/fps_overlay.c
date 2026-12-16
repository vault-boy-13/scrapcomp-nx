#include "fps_overlay.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

/* FPS ABI used by SaltyNX and Status Monitor Overlay. See
 * https://github.com/masagrator/Status-Monitor-Overlay/blob/master/source/Utils.hpp */
enum { PAGE_BYTES = 0x1000, FPS_MAGIC = 0x465053, INTERVALS = 10 };
/* Leave room for the extended 2.1.x ABI and SaltyNX's reserved first word. */
enum { RESERVATION_BYTES = 314, SESSION_LIMIT_REACHED = 0x10801 };
typedef struct __attribute__((packed)) {
    uint16_t width, height, calls;
} FpsResolution;
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t frames_per_second;
    float average;
    uint8_t active, controls[4], api;
    uint32_t intervals[INTERVALS];
    uint8_t buffer_controls[5];
    FpsResolution render[8], viewport[8];
    uint8_t display_controls[9];
    uint64_t frame;
    int8_t expected_buffers;
} FpsBlock;
_Static_assert(offsetof(FpsBlock, intervals) == 15, "SaltyNX interval offset");
_Static_assert(offsetof(FpsBlock, frame) == 165 && sizeof(FpsBlock) == 174, "SaltyNX FPS layout");

static SharedMemory fps_memory;
static volatile FpsBlock *fps_block;
static volatile struct {
    Result port, handle, map, reserve, restore_sm;
} fps_overlay_status;
static uint64_t tick_frequency, previous_tick, interval_sum, frames;
static uint32_t intervals[INTERVALS];
static unsigned interval_slot;

/* The forwarder can have one session, already used by SM. Borrow one slot
 * from our own resource limit during startup when hbloader permits it. */
static Handle reserve_session(s64 *original)
{
    u64 raw_limit;
    if (!envIsSyscallHinted(0x7e) || !envIsSyscallHinted(0x30) || !envIsSyscallHinted(0x31) ||
        R_FAILED(svcGetInfo(&raw_limit, InfoType_ResourceLimit, CUR_PROCESS_HANDLE, 0)))
        return INVALID_HANDLE;
    Handle limit = (Handle)raw_limit;
    s64 used;
    if (R_SUCCEEDED(svcGetResourceLimitCurrentValue(&used, limit, LimitableResource_Sessions)) &&
        R_SUCCEEDED(svcGetResourceLimitLimitValue(original, limit, LimitableResource_Sessions)) &&
        used == *original &&
        R_SUCCEEDED(svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions, used + 1)))
        return limit;
    svcCloseHandle(limit);
    return INVALID_HANDLE;
}

static FpsBlock *map_fps(Service *service)
{
    Handle memory = INVALID_HANDLE;
    Result result = serviceDispatch(service, 7, .in_send_pid = true,
                                    .out_handle_attrs = {SfOutHandleAttr_HipcCopy}, .out_handles = &memory);
    fps_overlay_status.handle = result;
    if (R_FAILED(result) || memory == INVALID_HANDLE) {
        fprintf(stderr, "[FPS-OVERLAY] SaltyNX shared handle result=%08x\n", result);
        return NULL;
    }
    shmemLoadRemote(&fps_memory, memory, PAGE_BYTES, Perm_Rw);
    result = shmemMap(&fps_memory);
    fps_overlay_status.map = result;
    if (R_FAILED(result)) {
        fprintf(stderr, "[FPS-OVERLAY] SaltyNX map result=%08x\n", result);
        shmemClose(&fps_memory);
        return NULL;
    }

    uint8_t *page = shmemGetAddr(&fps_memory);
    for (size_t offset = 4; offset <= PAGE_BYTES - sizeof(FpsBlock); offset += 4) {
        uint32_t magic;
        memcpy(&magic, page + offset, sizeof magic);
        if (magic == FPS_MAGIC)
            return (FpsBlock *)(page + offset);
    }

    const uint64_t bytes = RESERVATION_BYTES;
    uint64_t offset = 0;
    result = serviceDispatchInOut(service, 6, bytes, offset, .in_send_pid = true);
    fps_overlay_status.reserve = result;
    if (R_FAILED(result) || (offset & 3) || offset > PAGE_BYTES - bytes) {
        fprintf(stderr, "[FPS-OVERLAY] SaltyNX reserve result=%08x offset=%llu\n",
                result, (unsigned long long)offset);
        shmemClose(&fps_memory);
        return NULL;
    }
    const uint64_t start = offset ? offset : sizeof(uint32_t);
    FpsBlock *block = (FpsBlock *)(page + start);
    memset(block, 0, (size_t)(offset + bytes - start));
    block->magic = FPS_MAGIC;
    return block;
}

void scrap_fps_overlay_init(void)
{
    Handle session = INVALID_HANDLE, limit = INVALID_HANDLE;
    s64 original_limit = 0;
    bool restore_sm = false;
    fps_overlay_status.handle = fps_overlay_status.map = fps_overlay_status.reserve = UINT32_MAX;
    Result result = svcConnectToNamedPort(&session, "SaltySD");
    if (result == SESSION_LIMIT_REACHED) {
        limit = reserve_session(&original_limit);
        /* Startup still owns the only caller of SM. Lend its slot when the
         * loader does not grant resource-limit operations. */
        if (limit == INVALID_HANDLE) {
            smExit();
            restore_sm = true;
        }
        result = svcConnectToNamedPort(&session, "SaltySD");
    }
    if (R_FAILED(result)) {
        /* Older installations can expose the service under this name. */
        result = svcConnectToNamedPort(&session, "InjectServ");
    }
    fps_overlay_status.port = result;
    if (R_SUCCEEDED(result)) {
        Service service = {.session = session};
        fps_block = map_fps(&service);
        const uint64_t end = 0;
        serviceDispatchIn(&service, 0, end, .in_send_pid = true);
        svcCloseHandle(session);
    }
    if (restore_sm) fps_overlay_status.restore_sm = smInitialize();
    if (limit != INVALID_HANDLE) {
        svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions, original_limit);
        svcCloseHandle(limit);
    }
    if (fps_block) {
        tick_frequency = armGetSystemTickFreq();
        fps_block->active = false;
        fps_block->frame = 0;
        fprintf(stderr, "[FPS-OVERLAY] SaltyNX page mapped at offset 0x%zx\n",
                (size_t)((const volatile uint8_t *)fps_block - (const uint8_t *)shmemGetAddr(&fps_memory)));
    } else if (R_FAILED(result)) {
        fprintf(stderr, "[FPS-OVERLAY] SaltyNX port unavailable (%08x)\n", result);
    }
}

void scrap_fps_overlay_frame(uint32_t width, uint32_t height, bool deko)
{
    volatile FpsBlock *block = fps_block;
    if (!block || block->magic != FPS_MAGIC || !width || !height) return;
    const uint64_t now = armGetSystemTick(), delta = now - previous_tick;
    previous_tick = now;
    if (!delta || delta > 2 * tick_frequency) {
        interval_sum = 0;
        block->active = false;
        return;
    }

    const uint32_t ticks = (uint32_t)delta;
    if (!interval_sum) {
        for (unsigned i = 0; i < INTERVALS; ++i)
            block->intervals[i] = intervals[i] = ticks;
        interval_sum = delta * INTERVALS;
    } else {
        interval_sum = interval_sum - intervals[interval_slot] + ticks;
        block->intervals[interval_slot] = intervals[interval_slot] = ticks;
        interval_slot = (interval_slot + 1) % INTERVALS;
    }
    const float fps = (float)(tick_frequency * INTERVALS) / (float)interval_sum;
    block->average = fps;
    block->frames_per_second = fps < 253.0f ? (uint8_t)(fps + 0.5f) : 253;
    block->api = deko ? 1 : 2;
    block->render[0] = (FpsResolution){(uint16_t)width, (uint16_t)height, block->frames_per_second};
    block->viewport[0] = block->render[0];
    block->frame = ++frames;
    block->active = true;
}

void scrap_fps_overlay_close(void)
{
    if (!fps_block) return;
    if (fps_block->magic == FPS_MAGIC) fps_block->active = false;
    fps_block = NULL;
    shmemClose(&fps_memory);
}
