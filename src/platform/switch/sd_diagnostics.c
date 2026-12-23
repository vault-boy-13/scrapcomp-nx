/* stdout/stderr are RAM devices. Only the diagnostic worker writes the
 * opt-in report stream; the guest never waits on periodic SD log writes. */
#include "sd_diagnostics.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#define DIR "sdmc:/switch/scrapcomp-nx/diag"
#define REPORT DIR "/recording.log"
#define PROFILE DIR "/deko-profile.csv"
#define NS UINT64_C(1000000000)
enum { TAIL_BYTES = 16 * 1024, CHUNK_BYTES = 64 * 1024,
       LOG_LIMIT = 512 * 1024,
       PROFILE_ROWS = 16, PROFILE_ROW_BYTES = 256,
       BULK_LIMIT = 32 * 1024 * 1024, BULK_FILES = 32 };

static Mutex state_lock, io_lock;
static _Atomic uint64_t deadline;
static _Atomic bool exiting;
static pthread_t worker;
static bool initialized, have_worker, log_opened, report_requested;
static ScrapDiagState state;
static const char *requested_stop;
static uint64_t started;
static unsigned tail_at, tail_len, pending_len, row_count, row_index;
static uint64_t dropped;
static size_t accepted, bulk_bytes;
static unsigned bulk_files;
static char tail[TAIL_BYTES], pending[CHUNK_BYTES], output[CHUNK_BYTES];
static char rows[PROFILE_ROWS][PROFILE_ROW_BYTES], write_rows[PROFILE_ROWS][PROFILE_ROW_BYTES];

static uint64_t now_tick(void) { return armGetSystemTick(); }

static bool noisy(const char *s, size_t n)
{
    while (n && *s == ' ') { ++s; --n; }
    static const char *const prefixes[] = {"[PATH]", "[FILE]", "[FRAME]", "[PB] NOP trap handled"};
    for (unsigned i = 0; i < sizeof prefixes / sizeof *prefixes; ++i) {
        size_t k = strlen(prefixes[i]);
        if (n >= k && !memcmp(s, prefixes[i], k)) return true;
    }
    return false;
}

static void write_tail(const char *s, size_t n)
{
    if (n > TAIL_BYTES) { s += n - TAIL_BYTES; n = TAIL_BYTES; }
    size_t first = TAIL_BYTES - tail_at;
    if (first > n) first = n;
    memcpy(tail + tail_at, s, first);
    memcpy(tail, s + first, n - first);
    tail_at = (tail_at + n) % TAIL_BYTES;
    tail_len = tail_len + n > TAIL_BYTES ? TAIL_BYTES : tail_len + n;
}

static size_t copy_tail(char *dst)
{
    size_t from = (tail_at + TAIL_BYTES - tail_len) % TAIL_BYTES;
    size_t first = TAIL_BYTES - from;
    if (first > tail_len) first = tail_len;
    memcpy(dst, tail + from, first);
    memcpy(dst + first, tail, tail_len - first);
    return tail_len;
}

static void request_stop(const char *why)
{
    atomic_store_explicit(&deadline, 0, memory_order_release);
    requested_stop = why;
    state = SCRAP_DIAG_STOPPING;
}

static ssize_t ram_write(struct _reent *r, void *fd, const char *data, size_t n)
{
    (void)r; (void)fd;
    if (atomic_load_explicit(&exiting, memory_order_relaxed)) return (ssize_t)n;
    bool quiet = noisy(data, n);
    if (quiet && !atomic_load_explicit(&deadline, memory_order_relaxed)) return (ssize_t)n;
    mutexLock(&state_lock);
    if (!quiet) write_tail(data, n);
    uint64_t end = atomic_load_explicit(&deadline, memory_order_relaxed);
    if (end) {
        if (now_tick() >= end) request_stop("timeout");
        else {
            size_t keep = n;
            if (keep > CHUNK_BYTES - pending_len) keep = CHUNK_BYTES - pending_len;
            if (keep > LOG_LIMIT - accepted) keep = LOG_LIMIT - accepted;
            memcpy(pending + pending_len, data, keep);
            pending_len += keep;
            accepted += keep;
            dropped += n - keep;
            if (accepted == LOG_LIMIT) request_stop("size-limit");
        }
    }
    mutexUnlock(&state_lock);
    return (ssize_t)n;
}

static const devoptab_t ram_device = { .name = "scrap-diag-ram", .write_r = ram_write };

bool scrap_diag_active(void)
{
    uint64_t end = atomic_load_explicit(&deadline, memory_order_acquire);
    return end && now_tick() < end;
}

ScrapDiagState scrap_diag_status(unsigned *seconds)
{
    uint64_t end, now;
    mutexLock(&state_lock);
    ScrapDiagState s = state;
    end = atomic_load_explicit(&deadline, memory_order_relaxed);
    mutexUnlock(&state_lock);
    now = now_tick();
    uint64_t hz = armGetSystemTickFreq();
    *seconds = end > now ? (unsigned)((end - now + hz - 1) / hz) : 0;
    return s == SCRAP_DIAG_ACTIVE && !*seconds ? SCRAP_DIAG_STOPPING : s;
}

bool scrap_diag_start(void)
{
    bool ok = false;
    mutexLock(&state_lock);
    if (have_worker && !atomic_load_explicit(&exiting, memory_order_relaxed) &&
        state != SCRAP_DIAG_ACTIVE && state != SCRAP_DIAG_STOPPING) {
        pending_len = (unsigned)copy_tail(pending);
        accepted = pending_len;
        dropped = 0;
        row_count = row_index = 0;
        started = now_tick();
        requested_stop = NULL;
        state = SCRAP_DIAG_ACTIVE;
        atomic_store_explicit(&deadline, started + SCRAP_DIAG_SECONDS * armGetSystemTickFreq(),
                              memory_order_release);
        ok = true;
    } else if (!have_worker) state = SCRAP_DIAG_ERROR;
    mutexUnlock(&state_lock);
    return ok;
}

void scrap_diag_stop(void)
{
    mutexLock(&state_lock);
    if (state == SCRAP_DIAG_ACTIVE) request_stop("manual");
    mutexUnlock(&state_lock);
}

void scrap_diag_save_report(void)
{
    mutexLock(&state_lock);
    if (have_worker) report_requested = true;
    else state = SCRAP_DIAG_ERROR;
    mutexUnlock(&state_lock);
}

void scrap_diag_profile(const char *line)
{
    mutexLock(&state_lock);
    uint64_t end = atomic_load_explicit(&deadline, memory_order_relaxed);
    if (end && now_tick() < end && row_index + row_count < PROFILE_ROWS) {
        snprintf(rows[row_index + row_count], PROFILE_ROW_BYTES, "%s", line);
        ++row_count;
    }
    mutexUnlock(&state_lock);
}

bool scrap_diag_reserve_bulk(size_t bytes)
{
    bool ok = false;
    mutexLock(&state_lock);
    if (bytes <= BULK_LIMIT - bulk_bytes && bulk_files < BULK_FILES) {
        bulk_bytes += bytes;
        ++bulk_files;
        ok = true;
    }
    mutexUnlock(&state_lock);
    return ok;
}

static bool ensure_directory(void) { return mkdir(DIR, 0777) == 0 || errno == EEXIST; }

static bool snapshot(const char *path, const char *kind, int status)
{
    mutexLock(&state_lock);
    size_t n = copy_tail(output);
    mutexUnlock(&state_lock);
    if (!ensure_directory()) return false;
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fprintf(f, "[DIAG] %s status=%d tick=%llu\n", kind, status,
                      (unsigned long long)now_tick()) >= 0;
    if (fwrite(output, 1, n, f) != n) ok = false;
    return fclose(f) == 0 && ok;
}

/* io_lock is writer-only, including explicit process shutdown. State lock is
 * never held during SD calls. Close/flush each batch so HOME close preserves
 * an already written partial session even when Horizon kills the process. */
static void drain_recording(bool periodic)
{
    mutexLock(&state_lock);
    uint64_t end = atomic_load_explicit(&deadline, memory_order_relaxed);
    if (end && now_tick() >= end) request_stop("timeout");
    bool stop = state == SCRAP_DIAG_STOPPING;
    bool live = state == SCRAP_DIAG_ACTIVE || stop;
    bool manual_report = report_requested;
    report_requested = false;
    if (!live || (!periodic && !stop)) {
        mutexUnlock(&state_lock);
        if (manual_report) {
            bool ok = snapshot(DIR "/report.log", "manual snapshot", 0);
            mutexLock(&state_lock);
            if (state != SCRAP_DIAG_ACTIVE && state != SCRAP_DIAG_STOPPING)
                state = ok ? SCRAP_DIAG_SAVED : SCRAP_DIAG_ERROR;
            mutexUnlock(&state_lock);
        }
        return;
    }
    const char *why = requested_stop;
    const unsigned n = pending_len, records = row_count, index = row_index;
    const uint64_t start = started, lost = dropped;
    memcpy(output, pending, n);
    for (unsigned i = 0; i < records; ++i)
        memcpy(write_rows[i], rows[index + i], PROFILE_ROW_BYTES);
    pending_len = row_count = 0;
    row_index += records;
    mutexUnlock(&state_lock);

    bool ok = log_opened || ensure_directory();
    if (ok && (!log_opened || n || stop)) {
        FILE *f = fopen(REPORT, log_opened ? "ab" : "wb");
        if (f) {
            if (!log_opened && fprintf(f,
                "[DIAG] start tick=%llu max_s=%d max_log_bytes=%d (includes recent RAM context)\n",
                (unsigned long long)start, SCRAP_DIAG_SECONDS, LOG_LIMIT) < 0) ok = false;
            if (n && fwrite(output, 1, n, f) != n) ok = false;
            if (stop && fprintf(f, "\n[DIAG] end reason=%s elapsed_ms=%llu dropped_bytes=%llu\n",
                               why, (unsigned long long)(armTicksToNs(now_tick() - start) / 1000000),
                               (unsigned long long)lost) < 0) ok = false;
            if (fclose(f) != 0) ok = false;
        } else ok = false;
    }
    if (ok && (!log_opened || records)) {
        FILE *f = fopen(PROFILE, log_opened ? "ab" : "wb");
        if (f) {
            if (!log_opened && fputs("tick,window_ms,flips,draws,submits,fence_ms,acquire_ms,draw_ms,record_ms,"
                "p95_ms,texture_uploads,texture_mib,program_binds,target_binds,reuse_state\n", f) == EOF) ok = false;
            for (unsigned i = 0; i < records; ++i)
                if (fputs(write_rows[i], f) == EOF) ok = false;
            if (fclose(f) != 0) ok = false;
        } else ok = false;
    }
    log_opened = ok && !stop;
    if (stop || !ok) {
        mutexLock(&state_lock);
        atomic_store_explicit(&deadline, 0, memory_order_release);
        state = ok ? SCRAP_DIAG_SAVED : SCRAP_DIAG_ERROR;
        mutexUnlock(&state_lock);
    }
    if (manual_report) {
        bool written = snapshot(DIR "/report.log", "manual snapshot", 0);
        mutexLock(&state_lock);
        if (!written && state != SCRAP_DIAG_ACTIVE && state != SCRAP_DIAG_STOPPING)
            state = SCRAP_DIAG_ERROR;
        mutexUnlock(&state_lock);
    }
}

static void *diag_worker(void *arg)
{
    (void)arg;
    uint64_t next = 0;
    while (!atomic_load_explicit(&exiting, memory_order_acquire)) {
        uint64_t now = now_tick();
        bool periodic = now >= next;
        mutexLock(&io_lock);
        if (!atomic_load_explicit(&exiting, memory_order_relaxed)) drain_recording(periodic);
        mutexUnlock(&io_lock);
        if (periodic) next = now + armNsToTicks(2 * NS);
        svcSleepThread(100000000);
    }
    return NULL;
}

void scrap_diag_init(void)
{
    /* Like libnx console/debug devices, replace the shared standard-device
     * slots before starting guest threads; do not freopen individual FILEs. */
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &ram_device;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    initialized = true;
    have_worker = pthread_create(&worker, NULL, diag_worker, NULL) == 0;
}

void scrap_diag_shutdown(int status)
{
    if (!initialized || atomic_exchange_explicit(&exiting, true, memory_order_acq_rel)) return;
    if (have_worker) pthread_join(worker, NULL);
    mutexLock(&io_lock);
    mutexLock(&state_lock);
    if (state == SCRAP_DIAG_ACTIVE) request_stop(status ? "error" : "exit");
    mutexUnlock(&state_lock);
    drain_recording(true);
    if (status) (void)snapshot(DIR "/crash.log", "controlled failure", status);
    mutexUnlock(&io_lock);
}

void __real_exit(int status) __attribute__((noreturn));
void __wrap_exit(int status)
{
    scrap_diag_shutdown(status);
    __real_exit(status);
}
