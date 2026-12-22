/* Scrapcomp NX: optional independent libnx compositor layer. No game assets,
 * game backbuffer, deko3d queue, font service or sysmodule are used here. */
#include "uam_compile_notice.h"
#include <stdio.h>
#include <string.h>
#include <switch.h>

enum { WIDTH = 244, HEIGHT = 32, BASE_WIDTH = 1280, BASE_HEIGHT = 720 };
enum { C, O, M, P, I, L, N, G, SPACE, S, H, A, D, E, R, ELLIPSIS };
static const uint8_t glyphs[][7] = {
    [C]={14,17,16,16,16,17,14}, [O]={0,0,14,17,17,17,14},
    [M]={0,0,26,21,21,21,21}, [P]={0,0,30,17,30,16,16},
    [I]={4,0,12,4,4,4,14}, [L]={12,4,4,4,4,4,14},
    [N]={0,0,22,25,17,17,17}, [G]={0,0,15,17,15,1,14},
    [SPACE]={0}, [S]={0,0,15,16,14,1,30},
    [H]={16,16,22,25,17,17,17}, [A]={0,0,14,1,15,17,15},
    [D]={1,1,13,19,17,17,15}, [E]={0,0,14,17,31,16,14},
    [R]={0,0,22,25,16,16,16}, [ELLIPSIS]={0,0,0,0,0,0,21},
};
/* Compiling shaders… */
static const uint8_t text[] = {C,O,M,P,I,L,I,N,G,SPACE,S,H,A,D,E,R,S,ELLIPSIS};
_Static_assert(14 + 12 * sizeof text <= WIDTH, "compile notice text fits");

static ViDisplay display;
static ViLayer layer;
static NWindow win;
static Framebuffer frame;
static Event vsync;
static bool window_open, event_open, ready, disabled, visible;
extern u64 __nx_vi_layer_id;

void scrap_uam_notice_close(void)
{
    if (event_open) eventClose(&vsync);
    if (frame.has_init) framebufferClose(&frame);
    if (window_open) nwindowClose(&win);
    if (layer.initialized) viCloseLayer(&layer);
    if (display.initialized) viCloseDisplay(&display);
    event_open = window_open = ready = visible = false;
}

static bool unavailable(const char *step, Result rc)
{
    fprintf(stderr, "[UAM-NOTICE] unavailable at %s rc=%08x; shader resolution continues\n", step, rc);
    disabled = true;
    scrap_uam_notice_close();
    return false;
}

static bool open_badge(void)
{
    /* libnx viCreateLayer reuses an inherited managed layer ID. Never open
     * that path: this notice must not borrow or close the game's layer. */
    if (__nx_vi_layer_id || !nwindowIsValid(nwindowGetDefault()) ||
        !serviceIsActive(viGetSession_ISystemDisplayService()))
        return unavailable("independent layer support", 0);
    Result rc;
#define CHECK(label, expr) do { if (R_FAILED(rc = (expr))) return unavailable(label, rc); } while (0)
    CHECK("open-display", viOpenDefaultDisplay(&display));
    s32 width = 0, height = 0;
    CHECK("display-size", viGetDisplayResolution(&display, &width, &height));
    if (width < 640 || height < 480 || width > 4096 || height > 2160)
        return unavailable("display-size bounds", 0);
    CHECK("create-layer", viCreateLayer(&display, &layer));
    if (layer.igbp_binder_obj_id == (u32)nwindowGetDefault()->bq.id) {
        /* Do not close a VI handle that aliases the default layer. */
        layer.initialized = false;
        return unavailable("default layer alias", 0);
    }
    CHECK("position", viSetLayerPosition(&layer, 26.f * width / BASE_WIDTH,
                                        166.f * height / BASE_HEIGHT));
    CHECK("size", viSetLayerSize(&layer, WIDTH * width / BASE_WIDTH, HEIGHT * height / BASE_HEIGHT));
    CHECK("z", viSetLayerZ(&layer, 1));
    CHECK("scaling", viSetLayerScalingMode(&layer, ViScalingMode_FitToLayer));
    CHECK("new-window", nwindowCreateFromLayer(&win, &layer));
    window_open = true;
    CHECK("framebuffer", framebufferCreate(&frame, &win, WIDTH, HEIGHT, PIXEL_FORMAT_RGBA_8888, 3));
    CHECK("vsync-event", viGetDisplayVsyncEvent(&display, &vsync));
    event_open = true;
#undef CHECK
    if (!frame.buf || frame.height_aligned != 128 || frame.stride % 64 ||
        frame.stride < WIDTH * 4 || frame.fb_size < (uint64_t)frame.height_aligned * frame.stride)
        return unavailable("framebuffer layout", 0);
    ready = true;
    return true;
}

/* 16Bx2 sector ordering and 16 GOBs in a block, as used by libnx Framebuffer.
 * y stays within the single 128px block row checked above. */
static size_t tile(uint32_t x, uint32_t y)
{
    x *= 4;
    return (x/64)*8192 + (y/8)*512 + ((x%64)/32)*256 +
           ((y%8)/2)*64 + ((x%32)/16)*32 + (y%2)*16 + x%16;
}

static bool enqueue_badge(bool show)
{
    s32 slot = -1;
    NvMultiFence fence = {0};
    Result rc = nwindowDequeueBuffer(&win, &slot, &fence);
    if (R_FAILED(rc)) return unavailable("dequeue", rc);
    if (slot < 0 || (u32)slot >= frame.num_fbs || fence.num_fences > 4)
        return unavailable("dequeue metadata", 0);
    rc = nvMultiFenceWait(&fence, 16000);
    if (R_FAILED(rc)) {
        nwindowCancelBuffer(&win, slot, &fence);
        return unavailable("buffer fence", rc);
    }
    uint8_t *base = (uint8_t*)frame.buf + (size_t)slot * frame.fb_size;
    if (show) {
        uint32_t *pixels = (uint32_t*)base;
        for (size_t i = 0; i < frame.fb_size / 4; ++i) pixels[i] = RGBA8(18,23,37,255);
        for (uint32_t y = 0; y < HEIGHT; ++y)
            for (uint32_t x = 0; x < 3; ++x)
                *(uint32_t*)(base + tile(x,y)) = RGBA8(95,208,235,255);
        for (uint32_t n = 0; n < sizeof text; ++n)
            for (uint32_t y = 0; y < 7; ++y)
                for (uint32_t x = 0; x < 5; ++x)
                    if (glyphs[text[n]][y] & (16u >> x))
                        for (uint32_t dy = 0; dy < 2; ++dy)
                            for (uint32_t dx = 0; dx < 2; ++dx)
                                *(uint32_t*)(base + tile(14+n*12+x*2+dx,9+y*2+dy)) = RGBA8(236,245,251,255);
    } else memset(base, 0, frame.fb_size);
    armDCacheFlush(base, frame.fb_size);
    rc = nwindowQueueBuffer(&win, slot, NULL);
    if (R_FAILED(rc)) {
        nwindowCancelBuffer(&win, slot, NULL);
        return unavailable("queue", rc);
    }
    return true;
}

bool scrap_uam_notice_set(bool show)
{
    if (disabled || (!show && !visible)) return false;
    if (!ready && !open_badge()) return false;
    if (!enqueue_badge(show)) return false;
    visible = show;
    if (show) {
        /* Wait for the next compositor tick, not for a game present. No
         * synthetic long pause is added. Timeout disables the probe. */
        Result rc = eventClear(&vsync);
        if (R_SUCCEEDED(rc)) rc = eventWait(&vsync, 40000000);
        if (R_FAILED(rc)) return unavailable("vsync", rc);
    }
    fprintf(stderr, "[UAM-NOTICE] %s tick=%llu\n",
            show ? "enqueued-before-compile" : "hidden-after-compile",
            (unsigned long long)armGetSystemTick());
    return true;
}
