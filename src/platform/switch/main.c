#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>

#include "apu.h"
#include "apu_xaudio2.h"
#include "firmware_observer.h"
#include "fps_overlay.h"
#include "hitch_trace.h"
#include "kernel.h"
#include "nv2a_gl.h"
#include "nv2a_deko.h"
#include "nv2a_backend.h"
#include "nv2a_overlay.h"
#include "ohci.h"
#include "input/xinput_nx.h"
#include "recomp_types.h"
#include "scrap_image.h"
#include "sd_diagnostics.h"
#include "xbox_memory_layout.h"
#include "../../runtime/nv2a_draw_capture.h"
#include "../../runtime/pvideo.h"

#define APP_DIR "sdmc:/switch/scrapcomp-nx"
#define GAME_DIR APP_DIR "/game"
#define SAVE_DIR APP_DIR "/saves"
#define XBE_PATH GAME_DIR "/Default.xbe"
#define DIAGNOSTICS_FILE APP_DIR "/diagnostics.env"
#ifdef SCRAP_UAM_ABC
#define ABC_DIR "sdmc:/switch/scrapcomp-uam-abc"
char scrap_uam_abc_mode[2];
static char abc_save_dir[64];
#endif
static int use_deko;

extern MCPXAPUState *g_apu_state;
extern void xbe_entry_point(void);
extern int recomp_dispatch_init(void);
extern void xbox_path_init(const char *game_dir, const char *save_dir);
extern void xbox_nx_spread_thread(void);
extern void xbox_gil_mark_main(void);
extern void xbox_gil_enter(void);
extern void xbox_gil_leave(void);
extern int mcpx_apu_pacing_stats(char *buffer, int capacity);

static void *load_xbe(void)
{
    FILE *file = fopen(XBE_PATH, "rb");
    if (!file) {
        fprintf(stderr, "[BOOT] cannot open %s: %s\n", XBE_PATH, strerror(errno));
        return NULL;
    }
    void *image = malloc(SCRAP_IMAGE_SIZE);
    int valid_size = image && fread(image, 1, SCRAP_IMAGE_SIZE, file) == SCRAP_IMAGE_SIZE
        && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    if (valid_size) {
        unsigned char digest[32];
        char hex[65];
        sha256CalculateHash(digest, image, SCRAP_IMAGE_SIZE);
        for (unsigned i = 0; i < sizeof digest; ++i)
            snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
        if (strcmp(hex, SCRAP_IMAGE_SHA256) == 0)
            return image;
        fprintf(stderr, "[BOOT] XBE SHA256 mismatch: %s\n", hex);
    } else {
        fprintf(stderr, "[BOOT] cannot read %ld bytes from %s\n", SCRAP_IMAGE_SIZE, XBE_PATH);
    }
    free(image);
    return NULL;
}

static uint32_t apu_read(void *state, uint32_t offset, unsigned size)
{
    return (uint32_t)mcpx_apu_mmio_read(state, offset, size);
}

static void apu_write(void *state, uint32_t offset, uint32_t value, unsigned size)
{
    mcpx_apu_mmio_write(state, offset, value, size);
}

static void observe_audio(const int16_t *input, const int16_t *output, int frames,
                          int queued_before, const Xa2Stats *stats)
{
    static uint64_t start, last_report;
    static unsigned peak;
    (void)input;
    if (!scrap_diag_active()) { start = last_report = peak = 0; return; }
    uint64_t now = armTicksToNs(armGetSystemTick()) / 1000000;
    if (!start) start = last_report = now;
    for (int i = 0; i < frames * 2; ++i) {
        unsigned amplitude = (unsigned)abs(output[i]);
        if (amplitude > peak) peak = amplitude;
    }
    if (now - last_report < 2000) return;
    char pacing[256];
    mcpx_apu_pacing_stats(pacing, sizeof pacing);
    fprintf(stderr, "[SWITCH-AUDIO] ms=%llu frames=%llu submitted=%llu dropped=%llu "
        "underruns=%llu clipped=%llu peak=%u queue_before=%d apu_fps=%d busy=%.1f%%; %s\n",
        (unsigned long long)(now - start), (unsigned long long)stats->samples,
        (unsigned long long)stats->submitted, (unsigned long long)stats->dropped,
        (unsigned long long)stats->underruns, (unsigned long long)stats->clipped,
        peak, queued_before, mcpx_apu_frames_per_second(),
        100.0 * mcpx_apu_utilization(), pacing);
    last_report = now;
    peak = 0;
}

static void dump_video_frame(const uint32_t *pixels, uint32_t width, uint32_t height)
{
    static unsigned frames;
    if (++frames == 119) {
        const char *dump = getenv("RECOMP_PVIDEO_DUMP");
        if (dump && scrap_diag_reserve_bulk((size_t)width * height * sizeof *pixels)) {
            FILE *out = fopen(dump, "wb");
            size_t count = (size_t)width * height;
            size_t written = out ? fwrite(pixels, sizeof *pixels, count, out) : 0;
            int error = out ? fclose(out) : EOF;
            fprintf(stderr, "[PVIDEO] CPU scanout snapshot: %ux%u %zu/%zu pixels to %s\n",
                width, height, written, count, dump);
            if (written != count || error) exit(83);
        }
    }
}

static int present_video(const uint32_t *pixels, uint32_t width, uint32_t height,
                         uint32_t output_width, uint32_t output_height)
{
    dump_video_frame(pixels, width, height);
    return use_deko ? scrap_deko_video(pixels, width, height, output_width, output_height)
                    : nv2a_gl_present_overlay(pixels, width, height, output_width, output_height);
}

static int repeat_video(const uint32_t *pixels, uint32_t width, uint32_t height,
                        uint32_t output_width, uint32_t output_height)
{
    dump_video_frame(pixels, width, height);
    return scrap_deko_video_repeat(width, height, output_width, output_height);
}

static void poll_video(void)
{
    uint64_t us = armTicksToNs(armGetSystemTick()) / 1000;
    if (scrap_pvideo_tick_cached((uintptr_t)g_xbox_mem_offset, us, present_video,
                                use_deko ? repeat_video : NULL) < 0) {
        fprintf(stderr, "[FAULT] PVIDEO scanout failed\n");
        exit(83);
    }
}

void nv2a_host_frame_presented(uint32_t width, uint32_t height)
{
    scrap_fps_overlay_frame(width, height, use_deko);
    static unsigned count;
    ++count;
    if (count <= 3 || (count % 60 == 0 && scrap_diag_active()))
        fprintf(stderr, "[FRAME] present=%u drawn_surface=%ux%u\n", count, width, height);
}

static void firmware_report(uint32_t routine)
{
    const uintptr_t mem = (uintptr_t)g_xbox_mem_offset;
    fprintf(stderr, "[EXIT] firmware=%u engine_error=%u journal_index=%u: %.1023s\n",
        routine, *(const uint32_t *)(mem + 0x3AF554), *(const uint32_t *)(mem + 0x3AF54C),
        (const char *)(mem + 0x3AE570));
}

static int configure_diagnostics(void)
{
    static const char *const allowed[] = {
        "RECOMP_PAD_SCRIPT", "RECOMP_NX_PAD_MERGE", "RECOMP_USB_TRACE", "RECOMP_GL_DUMP", "RECOMP_GL_TRACE",
        "RECOMP_PVIDEO_DUMP", "RECOMP_NV2A_TRACE", "RECOMP_QUIET",
        "RECOMP_AUDIO_DUMP", "RECOMP_AUDIO_METRICS", "RECOMP_AUDIO_VOLUME", "RECOMP_SD_DIAGNOSTICS",
        "RECOMP_WATCHDOG_SECS", "RECOMP_WATCHDOG_KEEP",
        "RECOMP_NX_SHM", "RECOMP_NV2A_CAPTURE_AT",
        "RECOMP_GPU_BACKEND", "RECOMP_PROG_CACHE",
        "RECOMP_DEKO_DUMP", "RECOMP_DEKO_TRACE", "RECOMP_DEKO_SYNC_IO",
        "RECOMP_DEKO_DECODE_BC",
        "RECOMP_DEKO_UAM", "RECOMP_DEKO_UAM_FORCE_MISS", "RECOMP_DEKO_UAM_DUMP",
        "RECOMP_DEKO_UAM_NOTICE",
        "RECOMP_DEKO_PROFILE", "RECOMP_DEKO_REUSE_STATE", "RECOMP_DEKO_COMPACT_VERTICES",
        "RECOMP_DEKO_NATIVE_VERTICES", "RECOMP_DEKO_VERTEX_SIMD",
        "RECOMP_DEKO_PACKED_CMP", "RECOMP_DEKO_DIRECT_INDICES",
        "RECOMP_DEKO_GATHER_IN_UPLOAD", "RECOMP_DEKO_DRAW_OPTIMIZATIONS",
        "RECOMP_DEKO_ORBIT_TRACE",
        "RECOMP_DEKO_TEXTURE_TABLE", "RECOMP_HITCH_TRACE",
        "RECOMP_GIL_EAGER", "SCRAP_GUEST_OPT_MASK", "SCRAP_VB_ROTATE",
    };
    FILE *file = fopen(DIAGNOSTICS_FILE, "r");
    if (!file) {
        if (errno == ENOENT) return 1;
        perror(DIAGNOSTICS_FILE);
        return 0;
    }

    char line[4096];
    unsigned line_number = 0;
    int valid = 1;
    while (valid && fgets(line, sizeof line, file)) {
        ++line_number;
        size_t end = strcspn(line, "\r\n");
        if (!line[end] && !feof(file)) {
            valid = 0;
            break;
        }
        line[end] = '\0';
        if (!line[0] || line[0] == '#') continue;
        char *value = strchr(line, '=');
        if (!value || !value[1]) {
            valid = 0;
            break;
        }
        *value++ = '\0';
        valid = 0;
        for (unsigned i = 0; i < sizeof allowed / sizeof *allowed; ++i) {
            if (strcmp(line, allowed[i]) == 0) {
                valid = setenv(line, value, 1) == 0;
                break;
            }
        }
    }
    valid = valid && !ferror(file);
    fclose(file);
    if (!valid)
        fprintf(stderr, "[BOOT] invalid diagnostics configuration near line %u of %s\n",
            line_number, DIAGNOSTICS_FILE);
    return valid;
}

/* Generated hooks are optional when a different guest image fails a source guard. */
static bool configure_guest_optimizations(void)
{
    extern volatile bool scrap_vb_rotate __attribute__((weak));
    const char *rotate = getenv("SCRAP_VB_ROTATE");
    if (&scrap_vb_rotate) scrap_vb_rotate = !rotate || !strcmp(rotate, "1");
    extern volatile bool scrap_native_vtx_formats __attribute__((weak));
    extern volatile bool scrap_native_d3d_matrix __attribute__((weak));
    extern volatile bool scrap_native_triangle_store __attribute__((weak));
    extern volatile bool scrap_inline_leaf __attribute__((weak));
    extern volatile bool scrap_skin_batch_bounds, scrap_pose_cache;
    volatile bool *const options[] = {
        &scrap_native_vtx_formats, &scrap_native_d3d_matrix, &scrap_native_triangle_store,
        &scrap_skin_batch_bounds, &scrap_inline_leaf, &scrap_pose_cache,
    };
    const char *value = getenv("SCRAP_GUEST_OPT_MASK");
    const unsigned all = (1u << (sizeof options / sizeof *options)) - 1;
    unsigned long mask = all;
    if (value) {
        char *end;
        mask = strtoul(value, &end, 0);
        if (end == value || *end || mask > all) {
            fprintf(stderr, "[BOOT] invalid SCRAP_GUEST_OPT_MASK\n");
            return false;
        }
    }
    for (unsigned i = 0; i < sizeof options / sizeof *options; ++i)
        if (options[i]) *options[i] = (mask & (1u << i)) != 0;
    return true;
}

static int game_main(void)
{
    fprintf(stderr, "[BOOT] scrapcomp-nx Switch; expected XBE %s\n", SCRAP_IMAGE_SHA256);
#ifdef SCRAP_UAM_ABC
    if (setenv("RECOMP_DEKO_UAM", scrap_uam_abc_mode[0] == 'A' ? "0" : "1", 1)) return 3;
    fprintf(stderr, "[UAM-ABC] mode=%s auto_clock=off saves=isolated\n", scrap_uam_abc_mode);
#else
    if (!configure_diagnostics()) return 3;
    const char *record = getenv("RECOMP_SD_DIAGNOSTICS");
    if (record && strcmp(record, "0") && strcmp(record, "1")) {
        fprintf(stderr, "[BOOT] RECOMP_SD_DIAGNOSTICS must be 0 or 1\n");
        return 3;
    }
    const char *profile = getenv("RECOMP_DEKO_PROFILE");
    if ((record && !strcmp(record, "1")) || (profile && strcmp(profile, "0")) ||
        getenv("RECOMP_AUDIO_METRICS")) (void)scrap_diag_start();
#endif
    const char *backend = getenv("RECOMP_GPU_BACKEND");
    if (!backend) backend = "deko3d";
    use_deko = strcmp(backend, "deko3d") == 0;
    if (!use_deko && strcmp(backend, "opengl") != 0) {
        fprintf(stderr, "[BOOT] unknown GPU backend: %s\n", backend);
        return 3;
    }
    fprintf(stderr, "[BOOT] GPU backend: %s\n", backend);
    const char *uam = getenv("RECOMP_DEKO_UAM");
    if (!use_deko && ((uam && strcmp(uam, "0")) || getenv("RECOMP_DEKO_UAM_FORCE_MISS") ||
                      getenv("RECOMP_DEKO_UAM_DUMP") || getenv("RECOMP_DEKO_UAM_NOTICE"))) {
        fprintf(stderr, "[BOOT] runtime UAM requires deko3d\n");
        return 3;
    }
    if (use_deko && !configure_guest_optimizations()) return 3;
    /* Periodic runtime summaries do synchronous SD writes on guest threads. */
    if (setenv("RECOMP_USB", "1", 1) || setenv("RECOMP_PB_EXEC", "1", 1) ||
        setenv("RECOMP_VBLANK", "1", 1) || setenv("RECOMP_AC97_READY", "plain", 1) ||
        (use_deko && setenv("RECOMP_GIL_EAGER", "1", 0)) ||
        setenv("RECOMP_NV2A_TRACE", "0", 0) || setenv("RECOMP_QUIET", "1", 0)) {
        perror("[BOOT] setenv");
        return 3;
    }
    void *image = load_xbe();
    if (!image) return 2;
    if (use_deko) scrap_deko_check_library();
    if (!xbox_MemoryLayoutInit(image, SCRAP_IMAGE_SIZE)) {
        fprintf(stderr, "[BOOT] guest memory mapping failed\n");
        free(image);
        return 3;
    }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    fprintf(stderr, "[BOOT] guest memory mapped; offset=0x%llX\n", (unsigned long long)g_xbox_mem_offset);

    if (!xbox_Nv2aInstallPollHook(poll_video)) {
        fprintf(stderr, "[BOOT] failed to install the PVIDEO poll hook\n");
        exit(83);
    }
    SDL_SetMainReady();
    if (!scrap_nv2a_draw_capture_install()) {
        fprintf(stderr, "[BOOT] invalid NV2A capture settings\n");
        exit(83);
    }
    if (use_deko) scrap_deko_install();
    else nv2a_gl_install();
    xbox_OhciInit();
    xa2_set_observer(observe_audio);
    /* Preserve the level of quiet guest PCM on Switch. The output backend
     * still limits peaks, and an explicit audio-volume setting takes precedence. */
    xa2_set_master_volume(1.0f);
    g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
    if (!g_apu_state || xbox_MmioRegister(0xFE800000u, 0xFE880000u,
                                         apu_read, apu_write, g_apu_state)) {
        fprintf(stderr, "[BOOT] MCPX APU initialization or MMIO registration failed\n");
        exit(84);
    }
    fprintf(stderr, "[BOOT] MCPX APU connected to lifted DSOUND MMIO with real GP/EP execution\n");
    if (!xa2_is_active()) {
        fprintf(stderr, "[BOOT] audio output is inactive\n");
        exit(84);
    }
    xbox_kernel_init();
#ifdef SCRAP_UAM_ABC
    xbox_path_init(GAME_DIR, abc_save_dir);
#else
    xbox_path_init(GAME_DIR, SAVE_DIR);
#endif
    xbox_kernel_bridge_init();
    g_esp = XBOX_STACK_TOP - 4;
    *(uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp) = 0;
    if (!recomp_dispatch_init()) fprintf(stderr, "[BOOT] using binary-search dispatch\n");
    xbox_WatchdogStart();
    xbox_SetFirmwareObserver(firmware_report);
    fprintf(stderr, "[BOOT] enter guest=0x%08X esp=0x%08X\n", SCRAP_ENTRY_POINT, g_esp);
    xbox_gil_mark_main();
    xbox_gil_enter();
    xbe_entry_point();
    xbox_gil_leave();
    fprintf(stderr, "[BOOT] XBE entry returned\n");
    if (!xbox_Nv2aStopProducers()) {
        fprintf(stderr, "[EXIT] NV2A producers did not stop; leaving resources intact\n");
        exit(83);
    }
    nv2a_backend_register(NULL);
    if (use_deko) scrap_deko_finish();
    xbox_kernel_shutdown();
    mcpx_apu_shutdown(g_apu_state);
    g_apu_state = NULL;
    xbox_MemoryLayoutShutdown();
    free(image);
    return 0;
}

static void *game_thread(void *arg)
{
    xbox_nx_spread_thread();
    scrap_hitch_register_game_thread();
    *(int *)arg = game_main();
    return NULL;
}

void scrap_pace_start(void);
void scrap_pace_stop(void);

int main(void)
{
#ifdef SCRAP_UAM_ABC
    FILE *mode = fopen(ABC_DIR "/mode.txt", "rb");
    if (!mode) return 2;
    int value = fgetc(mode), line = fgetc(mode), eof = fgetc(mode);
    if (ferror(mode) || fclose(mode) || value < 'A' || value > 'C' || line != '\n' || eof != EOF)
        return 2;
    scrap_uam_abc_mode[0] = (char)value;
    char err_path[64], out_path[64];
    snprintf(abc_save_dir, sizeof abc_save_dir, ABC_DIR "/saves-%c", value);
    snprintf(err_path, sizeof err_path, ABC_DIR "/stderr-%c.log", value);
    snprintf(out_path, sizeof out_path, ABC_DIR "/stdout-%c.log", value);
    if ((mkdir(abc_save_dir, 0777) && errno != EEXIST) ||
        !freopen(err_path, "w", stderr) || !freopen(out_path, "w", stdout)) return 2;
#else
    if ((mkdir(APP_DIR, 0777) && errno != EEXIST) ||
        (mkdir(SAVE_DIR, 0777) && errno != EEXIST))
        return 2;
    scrap_diag_init();
#endif
#ifdef SCRAP_UAM_ABC
    setvbuf(stderr, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
#endif

    if (xbox_nx_input_init())
        fprintf(stderr, "[INPUT] Switch HID initialized on the libnx main thread\n");
    else
        fprintf(stderr, "[INPUT] Switch HID shared memory unavailable; XInput reads will fail closed\n");

    scrap_fps_overlay_init();
#ifndef SCRAP_UAM_ABC
    scrap_pace_start();
#endif
    /* The original entry runs inline and needs more native stack than the
     * libnx main thread. Runtime-created guest threads retain their own ABI. */
    pthread_attr_t attr;
    pthread_t thread;
    int result = 3;
    int status = pthread_attr_init(&attr);
    if (!status) {
        status = pthread_attr_setstacksize(&attr, 16 * 1024 * 1024);
        if (!status) status = pthread_create(&thread, &attr, game_thread, &result);
        pthread_attr_destroy(&attr);
        if (!status) status = pthread_join(thread, NULL);
    }
    if (status) {
        fprintf(stderr, "[BOOT] game thread: %s\n", strerror(status));
#ifndef SCRAP_UAM_ABC
        scrap_diag_shutdown(3);
#endif
        return 3;
    }
    scrap_pace_stop();
    scrap_fps_overlay_close();
#ifndef SCRAP_UAM_ABC
    scrap_diag_shutdown(result);
#endif
    return result;
}
