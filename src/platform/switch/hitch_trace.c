#include "hitch_trace.h"
#include "kernel.h"
#include <stdatomic.h>
#include <switch.h>

volatile bool scrap_hitch_trace;
volatile struct HitchGpuTiming scrap_hitch_gpu;
volatile struct HitchFrameTiming scrap_hitch_frames;
volatile struct {
    uint32_t latest;
    _Atomic uint32_t dropped;
    HitchRead records[HITCH_READ_CAPACITY];
} scrap_hitch_reads;
static atomic_flag read_trace_lock = ATOMIC_FLAG_INIT;
volatile struct {
    uint32_t latest;
    _Atomic uint32_t dropped;
    HitchCpuEvent records[HITCH_CPU_CAPACITY];
} scrap_hitch_cpu;
static atomic_flag cpu_trace_lock = ATOMIC_FLAG_INIT;
typedef struct {
    uint64_t tick, pc, lr, paused_ticks, callers[3];
    uint32_t sequence, target;
} HitchStack;
_Static_assert(sizeof(HitchStack) == 64, "stack sample layout");
volatile struct {
    uint32_t latest, errors;
    HitchStack records[HITCH_STACK_CAPACITY];
} scrap_hitch_stacks;
volatile uint32_t scrap_hitch_stack_request;
static _Atomic unsigned game_thread_handle, pfifo_thread_handle;
static _Atomic bool stack_worker_finished;
static Thread stack_worker;
static bool stack_worker_open;
static uint32_t stack_request_seen;

void scrap_hitch_register_game_thread(void)
{
    atomic_store_explicit(&game_thread_handle, threadGetCurHandle(), memory_order_release);
}

static void record_stack(Handle handle, uint32_t target)
{
    if (!handle) return;
    HitchStack row = {.tick = armGetSystemTick(), .target = target};
    if (R_FAILED(svcSetThreadActivity(handle, ThreadActivity_Paused))) {
        ++scrap_hitch_stacks.errors;
        return;
    }
    ThreadContext context;
    const Result result = svcGetThreadContext3(&context, handle);
    if (R_SUCCEEDED(result)) {
        row.pc = context.pc.x;
        row.lr = context.lr;
        MemoryInfo region;
        uint32_t page;
        uint64_t fp = context.fp;
        if (!(fp & 7) && R_SUCCEEDED(svcQueryMemory(&region, &page, fp)) && (region.perm & Perm_R)) {
            for (unsigned i = 0; i < 3 && fp >= region.addr && !(fp & 7) &&
                                 fp - region.addr <= region.size - 16; ++i) {
                const uint64_t *frame = (const uint64_t *)(uintptr_t)fp;
                row.callers[i] = frame[1];
                if (frame[0] <= fp) break;
                fp = frame[0];
            }
        }
    }
    if (R_FAILED(svcSetThreadActivity(handle, ThreadActivity_Runnable)) &&
        R_FAILED(svcSetThreadActivity(handle, ThreadActivity_Runnable)))
        ++scrap_hitch_stacks.errors;
    row.paused_ticks = armGetSystemTick() - row.tick;
    if (R_FAILED(result)) {
        ++scrap_hitch_stacks.errors;
        return;
    }
    row.sequence = scrap_hitch_stacks.latest + 1;
    scrap_hitch_stacks.records[(row.sequence - 1) % HITCH_STACK_CAPACITY] = row;
    scrap_hitch_stacks.latest = row.sequence;
}

static void sample_stacks(void *unused)
{
    (void)unused;
    const uint64_t end = armGetSystemTick() + armNsToTicks(7500000000ull);
    unsigned sample = 0;
    while (scrap_hitch_trace && armGetSystemTick() < end) {
        if (sample & 1)
            record_stack(atomic_load_explicit(&pfifo_thread_handle, memory_order_acquire), HITCH_PFIFO_STACK);
        else
            record_stack(atomic_load_explicit(&game_thread_handle, memory_order_acquire), HITCH_GAME_STACK);
        svcSleepThread(1100000 + (sample++ % 5) * 170000);
    }
    atomic_store_explicit(&stack_worker_finished, true, memory_order_release);
}

void scrap_hitch_poll_stacks(void)
{
    const uint32_t request = scrap_hitch_stack_request;
    if (!request || request == stack_request_seen) return;
    if (stack_worker_open) {
        if (!atomic_load_explicit(&stack_worker_finished, memory_order_acquire)) return;
        threadWaitForExit(&stack_worker);
        threadClose(&stack_worker);
        stack_worker_open = false;
    }
    stack_request_seen = request;
    atomic_store_explicit(&stack_worker_finished, false, memory_order_release);
    if (R_FAILED(threadCreate(&stack_worker, sample_stacks, NULL, NULL, 0x4000, 0x2A, -2))) {
        ++scrap_hitch_stacks.errors;
    } else if (R_FAILED(threadStart(&stack_worker))) {
        threadClose(&stack_worker);
        ++scrap_hitch_stacks.errors;
    } else {
        stack_worker_open = true;
    }
}

static void record_cpu(uint64_t start, uint64_t end, uintptr_t caller, uint32_t kind, uint32_t value)
{
    uint32_t thread = GetCurrentThreadId();
    if (atomic_flag_test_and_set_explicit(&cpu_trace_lock, memory_order_acquire)) {
        atomic_fetch_add_explicit(&scrap_hitch_cpu.dropped, 1, memory_order_relaxed);
        return;
    }
    const uint32_t sequence = scrap_hitch_cpu.latest + 1;
    scrap_hitch_cpu.records[(sequence - 1) % HITCH_CPU_CAPACITY] = (HitchCpuEvent){
        start, end, caller, sequence, kind, value, thread,
    };
    scrap_hitch_cpu.latest = sequence;
    atomic_flag_clear_explicit(&cpu_trace_lock, memory_order_release);
}

extern void __real_nv2a_pb_scan(uint32_t put);

void __wrap_nv2a_pb_scan(uint32_t put)
{
    if (!atomic_load_explicit(&pfifo_thread_handle, memory_order_relaxed))
        atomic_store_explicit(&pfifo_thread_handle, threadGetCurHandle(), memory_order_release);
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    __real_nv2a_pb_scan(put);
    if (start)
        record_cpu(start, armGetSystemTick(), (uintptr_t)__builtin_return_address(0), HITCH_PFIFO, put);
}

extern DWORD __real_WaitForSingleObject(HANDLE handle, DWORD timeout);
extern DWORD __real_WaitForMultipleObjects(DWORD count, const HANDLE *handles, BOOL all, DWORD timeout);

DWORD __wrap_WaitForSingleObject(HANDLE handle, DWORD timeout)
{
    const uint64_t start = scrap_hitch_trace && timeout ? armGetSystemTick() : 0;
    DWORD status = __real_WaitForSingleObject(handle, timeout);
    if (start) {
        const uint64_t end = armGetSystemTick();
        if (armTicksToNs(end - start) >= 1000000)
            record_cpu(start, end, (uintptr_t)__builtin_return_address(0), HITCH_WAIT_SINGLE, status);
    }
    return status;
}

DWORD __wrap_WaitForMultipleObjects(DWORD count, const HANDLE *handles, BOOL all, DWORD timeout)
{
    const uint64_t start = scrap_hitch_trace && timeout ? armGetSystemTick() : 0;
    DWORD status = __real_WaitForMultipleObjects(count, handles, all, timeout);
    if (start) {
        const uint64_t end = armGetSystemTick();
        if (armTicksToNs(end - start) >= 1000000)
            record_cpu(start, end, (uintptr_t)__builtin_return_address(0), HITCH_WAIT_MULTIPLE, status);
    }
    return status;
}

extern NTSTATUS __stdcall __real_xbox_NtReadFile(
    HANDLE, HANDLE, PIO_APC_ROUTINE, PVOID, PXBOX_IO_STATUS_BLOCK, PVOID, ULONG, PLARGE_INTEGER);

NTSTATUS __stdcall __wrap_xbox_NtReadFile(
    HANDLE file, HANDLE event, PIO_APC_ROUTINE apc, PVOID context,
    PXBOX_IO_STATUS_BLOCK ios, PVOID buffer, ULONG length, PLARGE_INTEGER offset)
{
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    NTSTATUS status = __real_xbox_NtReadFile(file, event, apc, context, ios, buffer, length, offset);
    if (!start) return status;
    const uint64_t end = armGetSystemTick();
    if (atomic_flag_test_and_set_explicit(&read_trace_lock, memory_order_acquire)) {
        atomic_fetch_add_explicit(&scrap_hitch_reads.dropped, 1, memory_order_relaxed);
        return status;
    }
    const uint32_t sequence = scrap_hitch_reads.latest + 1;
    scrap_hitch_reads.records[(sequence - 1) % HITCH_READ_CAPACITY] = (HitchRead){
        start, end, sequence, length, ios && status == STATUS_SUCCESS ? ios->Information : 0, status,
    };
    scrap_hitch_reads.latest = sequence;
    atomic_flag_clear_explicit(&read_trace_lock, memory_order_release);
    return status;
}
