#include "hitch_trace.h"
#include "kernel.h"
#include <stdatomic.h>
#include <switch.h>

volatile bool scrap_hitch_trace;
volatile bool scrap_hitch_chain;
static __thread uint32_t packet;
static _Atomic uint32_t swap_id;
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
static _Atomic unsigned game_tid;
volatile struct {
    uint32_t latest, errors;
    HitchThreadFrame records[HITCH_FRAME_CAPACITY];
} scrap_hitch_thread_frames;
static _Atomic bool stack_worker_finished;
static Thread stack_worker;
static bool stack_worker_open;
static uint32_t stack_request_seen;

void scrap_hitch_register_game_thread(void)
{
    atomic_store(&game_tid, GetCurrentThreadId());
    atomic_store_explicit(&game_thread_handle, threadGetCurHandle(), memory_order_release);
}

void scrap_hitch_thread_frame(uint64_t tick, uint32_t flip, uint64_t depth_draw_ticks)
{
    const Handle game = atomic_load_explicit(&game_thread_handle, memory_order_acquire);
    const InfoType type = hosversionAtLeast(13, 0, 0) ? InfoType_ThreadTickCount :
                                                   InfoType_ThreadTickCountDeprecated;
    HitchThreadFrame row = {.wall_tick = tick, .depth_draw_ticks = depth_draw_ticks, .flip = flip};
    if (!game || R_FAILED(svcGetInfo(&row.game_ticks, type, game, TickCountInfo_Total)) ||
        R_FAILED(svcGetInfo(&row.pfifo_ticks, type, CUR_THREAD_HANDLE, TickCountInfo_Total))) {
        ++scrap_hitch_thread_frames.errors;
        return;
    }
    row.sequence = scrap_hitch_thread_frames.latest + 1;
    scrap_hitch_thread_frames.records[(row.sequence - 1) % HITCH_FRAME_CAPACITY] = row;
    scrap_hitch_thread_frames.latest = row.sequence;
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

void scrap_chain_event(uint32_t kind, uint64_t start, uint64_t end, uint32_t flip,
                       uint32_t list)
{
    record_cpu(start, end, ((uint64_t)packet << 32) | list, kind, flip);
}

extern void __real_nv2a_pb_flip_retired(unsigned count);
void __wrap_nv2a_pb_flip_retired(unsigned count)
{
    uint64_t start = count && scrap_hitch_chain && scrap_hitch_trace ? armGetSystemTick() : 0;
    __real_nv2a_pb_flip_retired(count);
    if (start) record_cpu(start, armGetSystemTick(), 0, HITCH_RETIRE, count);
}

extern __thread uint32_t g_esp;
extern ptrdiff_t g_xbox_mem_offset;
volatile bool scrap_vb_trace;
typedef struct {
    uint64_t start, end;
    uint32_t seq, resource, source, first, count, wrap, target, before, after, result;
} VbLock;
typedef struct {
    uint64_t start, end;
    uint32_t seq, source, bytes, payload, scan, reserved;
} VbRead;
enum { VB_CAP = 16384 };
volatile struct { uint32_t latest, errors; VbLock rows[VB_CAP]; } scrap_vb_locks;
volatile struct { uint32_t latest, errors; VbRead rows[VB_CAP]; } scrap_vb_reads;
static __thread VbLock request;
static __thread uint32_t semaphore;
static _Atomic uint32_t vb_base[2];

static uint32_t vb_progress(void)
{
    return semaphore ? *(volatile uint32_t *)(g_xbox_mem_offset + semaphore) : 0;
}

void scrap_vb_begin(unsigned resource, unsigned source, unsigned first, unsigned count,
                    unsigned target, unsigned sem, unsigned wrap)
{
    uint32_t base = source & 0x0fffffffu;
    if (base != atomic_load(&vb_base[0])) {
        atomic_store(&vb_base[1], atomic_load(&vb_base[0]));
        atomic_store(&vb_base[0], base);
    }
    semaphore = sem;
    request = (VbLock){armGetSystemTick(), 0, 0, resource, source, first, count,
                       wrap, target, vb_progress(), 0, 0};
}

void scrap_vb_end(unsigned result)
{
    if (!request.start) return;
    request.end = armGetSystemTick();
    request.result = result;
    request.after = vb_progress();
    request.seq = scrap_vb_locks.latest + 1;
    scrap_vb_locks.rows[(request.seq-1) % VB_CAP] = request;
    scrap_vb_locks.latest = request.seq;
    request.start = 0;
}

void scrap_vb_read(uint64_t start, uint32_t guest, uint32_t bytes, uint32_t skin)
{
    uint32_t pos = guest & 0x0fffffffu;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t base = atomic_load_explicit(&vb_base[i], memory_order_relaxed);
        if (!base || pos >= base + 32768*32 || (uint64_t)pos + bytes <= base) continue;
        uint32_t seq = scrap_vb_reads.latest + 1;
        scrap_vb_reads.rows[(seq-1) % VB_CAP] = (VbRead){
            start, armGetSystemTick(), seq, guest, bytes, skin, packet, 0};
        scrap_vb_reads.latest = seq;
        return;
    }
}
static __thread uint32_t wait_caller;
static uint32_t stack_word(uint32_t address)
{
    uint32_t result = 0;
    if (address >= 0x10000 && address <= 0x03fffffc)
        __builtin_memcpy(&result, (void *)(g_xbox_mem_offset + address), sizeof result);
    return result;
}
extern void __real_sub_002AAFA0(void);
void __wrap_sub_002AAFA0(void)
{
    if (!scrap_hitch_trace) { __real_sub_002AAFA0(); return; }
    uint32_t previous = wait_caller;
    wait_caller = stack_word(g_esp);
    /* XDK 5849 BlockOnTime <- BlockUntilNotBusy <- VertexBuffer::Lock.
     * Both return addresses must match before reading the outer caller. */
    if ((wait_caller == 0x2ab374 || wait_caller == 0x2ab383) &&
        stack_word(g_esp + 12) == 0x2af2be)
        wait_caller = stack_word(g_esp + 28);
    __real_sub_002AAFA0();
    wait_caller = previous;
}
extern BOOL __real_SleepConditionVariableCS(PCONDITION_VARIABLE, PCRITICAL_SECTION, DWORD);
BOOL __wrap_SleepConditionVariableCS(PCONDITION_VARIABLE cv, PCRITICAL_SECTION cs, DWORD ms)
{
    if (!scrap_hitch_trace || ms != 4 || GetCurrentThreadId() != atomic_load(&game_tid))
        return __real_SleepConditionVariableCS(cv, cs, ms);
    uint64_t site = ((uint64_t)wait_caller << 32) | stack_word(g_esp - 4);
    uint64_t start = armGetSystemTick();
    BOOL result = __real_SleepConditionVariableCS(cv, cs, ms);
    record_cpu(start, armGetSystemTick(), site, HITCH_GUEST_WAIT, result);
    return result;
}

/* XDK Swap brackets production of NV097_FLIP_* in the guest. Keep the
 * guest boundary distinct from the PFIFO and host present timestamps. */
extern void __real_sub_002A6100(void);
void __wrap_sub_002A6100(void)
{
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    const uint32_t id = start && scrap_hitch_chain ? atomic_fetch_add(&swap_id, 1) + 1 : 0;
    __real_sub_002A6100();
    if (id) {
        uint32_t put = *(volatile uint32_t *)(g_xbox_mem_offset + 0xfd800040ull);
        record_cpu(start, armGetSystemTick(), id, HITCH_GUEST_SWAP, put);
        return;
    }
    if (start)
        record_cpu(start, armGetSystemTick(), (uintptr_t)__builtin_return_address(0),
                   HITCH_GUEST_SWAP, 0);
}

void __wrap_nv2a_pb_scan(uint32_t put)
{
    if (!atomic_load_explicit(&pfifo_thread_handle, memory_order_relaxed))
        atomic_store_explicit(&pfifo_thread_handle, threadGetCurHandle(), memory_order_release);
    const uint64_t start = scrap_hitch_trace ? armGetSystemTick() : 0;
    const bool chain = start && scrap_hitch_chain;
    if (chain) ++packet;
    __real_nv2a_pb_scan(put);
    if (chain) {
        record_cpu(start, armGetSystemTick(), packet, HITCH_PFIFO, put);
        return;
    }
    if (start)
        record_cpu(start, armGetSystemTick(), (uintptr_t)__builtin_return_address(0), HITCH_PFIFO, put);
}

extern DWORD __real_WaitForSingleObject(HANDLE handle, DWORD timeout);
extern DWORD __real_WaitForMultipleObjects(DWORD count, const HANDLE *handles, BOOL all, DWORD timeout);

DWORD __wrap_WaitForSingleObject(HANDLE handle, DWORD timeout)
{
    const uint64_t start = scrap_hitch_trace && timeout ? armGetSystemTick() : 0;
    const bool chain = start && scrap_hitch_chain;
    DWORD status = __real_WaitForSingleObject(handle, timeout);
    if (chain) {
        if (threadGetCurHandle() == atomic_load(&pfifo_thread_handle) ||
            GetCurrentThreadId() == atomic_load(&game_tid))
            record_cpu(start, armGetSystemTick(), ((uint64_t)packet << 32) | (uint32_t)timeout,
                       HITCH_WAIT_SINGLE, status);
        return status;
    }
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
