/* Isolated display-layer control. Real UAM, no game/seed/SD shader cache. */
#include "../src/platform/switch/uam_compile_notice.h"
#include "../src/runtime/uam_bridge.h"
#include <errno.h>
#include <stdio.h>
#include <switch.h>
#include <sys/stat.h>

#define DIR "sdmc:/switch/scrapcomp-uam-notice-probe"
extern u64 __nx_vi_layer_id;

int main(void)
{
    if (mkdir(DIR, 0777) && errno != EEXIST) return 2;
    if (!freopen(DIR "/report.log", "w", stderr)) return 2;
    setvbuf(stderr, NULL, _IONBF, 0);
    fprintf(stderr, "inherited_layer=%llu applet=%u system_session=%u\n",
            (unsigned long long)__nx_vi_layer_id, appletGetAppletType(),
            serviceIsActive(viGetSession_ISystemDisplayService()));

    /* The test owns a blue background. The actual badge module never
     * writes the default framebuffer; the production game has no control
     * background and never repeats compilations just to show a notice. */
    Framebuffer background = {0};
    Result rc = framebufferCreate(&background, nwindowGetDefault(), 1280, 720,
                                  PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        fprintf(stderr, "background rc=%08x; end status=2\n", rc);
        return 2;
    }
    uint32_t *pixels = framebufferBegin(&background, NULL);
    for (size_t i = 0; i < background.fb_size / 4; ++i) pixels[i] = RGBA8(38,72,109,255);
    framebufferEnd(&background);
    svcSleepThread(300000000);

    const bool shown = scrap_uam_notice_set(true);
    int status = shown ? 0 : 3;
    unsigned completed = 0;
    const char shader[] = "#version 460\nlayout(location=0) out vec4 c; void main(){c=vec4(0.7,0.2,0.9,1.0);}\n";
    fprintf(stderr, "compile-start tick=%llu\n", (unsigned long long)armGetSystemTick());
    for (unsigned i = 0; i < 16; ++i) {
        ScrapUamDksh blob = {0};
        int result = scrap_uam_compile(SCRAP_UAM_FRAGMENT, shader, sizeof shader - 1, &blob);
        const bool ok = result == SCRAP_UAM_OK && scrap_uam_validate(SCRAP_UAM_FRAGMENT, &blob);
        scrap_uam_free(&blob);
        if (!ok) {
            fprintf(stderr, "compile-error=%d\n", result);
            status = 4;
            break;
        }
        ++completed;
    }
    fprintf(stderr, "compile-end count=%u tick=%llu\n",
            completed, (unsigned long long)armGetSystemTick());
    if (shown && !scrap_uam_notice_set(false) && !status) status = 5;
    svcSleepThread(220000000);
    scrap_uam_notice_close();
    framebufferClose(&background);
    fprintf(stderr, "end status=%d\n", status);
    return status;
}
