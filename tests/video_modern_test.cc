#include "fps_limiter.h"
#include "plib/gnw/svga.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <vector>

namespace fallout {
char GNW95_title[256] = "test";
ScreenBlitFunc* mouse_blit = NULL;
ScreenTransBlitFunc* mouse_blit_trans = NULL;
void buf_to_buf(unsigned char*, int, int, int, unsigned char*, int) {}
} // namespace fallout

using namespace fallout;

static void testDirtyRectTracking()
{
    SvgaDirtyRect dirty;
    assert(!dirty.dirty);

    // Empty / invalid rects are ignored.
    svgaDirtyRectAdd(&dirty, 10, 10, 0, 20, 640, 480);
    assert(!dirty.dirty);
    svgaDirtyRectAdd(&dirty, 10, 10, 20, -5, 640, 480);
    assert(!dirty.dirty);
    svgaDirtyRectAdd(&dirty, 700, 10, 20, 20, 640, 480);
    assert(!dirty.dirty);
    svgaDirtyRectAdd(&dirty, -50, -50, 20, 20, 640, 480);
    assert(!dirty.dirty);

    // Clamping partially negative / out-of-bounds rects.
    svgaDirtyRectAdd(&dirty, -10, -5, 30, 25, 640, 480);
    assert(dirty.dirty);
    assert(dirty.x == 0 && dirty.y == 0 && dirty.w == 20 && dirty.h == 20);

    // Union with a second rect at bottom-right (clamped to screen edge).
    svgaDirtyRectAdd(&dirty, 630, 470, 50, 50, 640, 480);
    assert(dirty.dirty);
    assert(dirty.x == 0 && dirty.y == 0 && dirty.w == 640 && dirty.h == 480);

    // Reset & disjoint union.
    svgaDirtyRectReset(&dirty);
    assert(!dirty.dirty);
    svgaDirtyRectAdd(&dirty, 100, 50, 40, 20, 640, 480);
    svgaDirtyRectAdd(&dirty, 200, 100, 10, 30, 640, 480);
    assert(dirty.dirty);
    assert(dirty.x == 100 && dirty.y == 50);
    assert(dirty.w == 110 && dirty.h == 80);

    // Mark full.
    svgaDirtyRectMarkFull(&dirty, 800, 600);
    assert(dirty.dirty && dirty.x == 0 && dirty.y == 0 && dirty.w == 800 && dirty.h == 600);
}

static void testIndexedTo32Blit()
{
    constexpr int srcW = 16;
    constexpr int srcH = 8;
    constexpr int srcPitch = 20; // padded stride
    std::vector<unsigned char> src(srcPitch * srcH, 0);
    for (int y = 0; y < srcH; ++y) {
        for (int x = 0; x < srcW; ++x) {
            src[y * srcPitch + x] = static_cast<unsigned char>((y * 16 + x) & 0xFF);
        }
    }

    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) {
        lut[i] = 0xFF000000u | (static_cast<uint32_t>(i) << 16) | (static_cast<uint32_t>(255 - i) << 8) | static_cast<uint32_t>(i ^ 0x5Au);
    }

    constexpr int subX = 3;
    constexpr int subY = 2;
    constexpr int subW = 7;
    constexpr int subH = 4;
    constexpr int dstPitch = (subW + 3) * 4; // padded 32-bit stride
    constexpr uint32_t kSentinel = 0xDEADBEEFu;

    std::vector<uint32_t> dst((dstPitch / 4) * subH, kSentinel);

    svgaBlitIndexedTo32(
        src.data(),
        srcPitch,
        subX,
        subY,
        subW,
        subH,
        lut,
        reinterpret_cast<unsigned char*>(dst.data()),
        dstPitch);

    for (int y = 0; y < subH; ++y) {
        const uint32_t* row = dst.data() + y * (dstPitch / 4);
        for (int x = 0; x < subW; ++x) {
            unsigned char idx = src[(subY + y) * srcPitch + (subX + x)];
            assert(row[x] == lut[idx]);
        }
        // Padding pixels beyond subW must remain untouched.
        for (int x = subW; x < dstPitch / 4; ++x) {
            assert(row[x] == kSentinel);
        }
    }
}

static void testFpsLimiter()
{
    // Unmarked limiter must not block.
    FpsLimiter limiter(60);
    limiter.throttle();

    // Disabled limiter (fps == 0) must not block.
    limiter.setFps(0);
    assert(limiter.fps() == 0);
    limiter.mark();
    limiter.throttle();

    // 100 FPS target (~10 ms): verify accurate pacing with performance counter.
    limiter.setFps(100);
    assert(limiter.fps() == 100);
    const uint64_t freq = SDL_GetPerformanceFrequency();
    const uint64_t t0 = SDL_GetPerformanceCounter();
    limiter.mark();
    limiter.throttle();
    const uint64_t t1 = SDL_GetPerformanceCounter();
    const double elapsedMs = static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(freq);
    assert(elapsedMs >= 9.0 && elapsedMs < 50.0);
}

static void testVgaDacExpansion()
{
    assert(svgaExpandVgaChannel(0) == 0);
    assert(svgaExpandVgaChannel(32) == 130);
    assert(svgaExpandVgaChannel(63) == 255);
    // Bits above 6-bit are masked cleanly.
    assert(svgaExpandVgaChannel(0xFF) == 255);
    assert(svgaExpandVgaChannel(0x40) == 0);

    // Strictly monotonic across all 64 VGA DAC levels.
    for (int i = 1; i < 64; ++i) {
        assert(svgaExpandVgaChannel(static_cast<unsigned char>(i)) > svgaExpandVgaChannel(static_cast<unsigned char>(i - 1)));
    }
}

static void testResolutionAndAutoScale()
{
    int lw = 0, lh = 0, ww = 0, wh = 0;

    // 1600x1000 logical display (e.g. 2560x1600 @ 1.6x Wayland) with auto scale -> 800x500 (2x).
    svgaResolveResolution(0, 0, 0, 1600, 1000, &lw, &lh, &ww, &wh);
    assert(lw == 800 && lh == 500 && ww == 1600 && wh == 1000);

    // 2560x1600 physical display with auto scale -> 852x532 (3x, even dimensions).
    svgaResolveResolution(0, 0, 0, 2560, 1600, &lw, &lh, &ww, &wh);
    assert(lw == 852 && lh == 532);
    assert((lw & 1) == 0 && (lh & 1) == 0);

    // 1920x1080 with auto scale -> 960x540 (exact 2x).
    svgaResolveResolution(0, 0, 0, 1920, 1080, &lw, &lh, &ww, &wh);
    assert(lw == 960 && lh == 540 && ww == 1920 && wh == 1080);

    // 3840x2160 (4K) with auto scale -> 960x540 (exact 4x).
    svgaResolveResolution(0, 0, 0, 3840, 2160, &lw, &lh, &ww, &wh);
    assert(lw == 960 && lh == 540 && ww == 3840 && wh == 2160);

    // Legacy 1440x960 with SCALE_2X=1 (reqScale=2) -> 720x480.
    svgaResolveResolution(1440, 960, 2, 1600, 1000, &lw, &lh, &ww, &wh);
    assert(lw == 720 && lh == 480 && ww == 1440 && wh == 960);

    // Explicit SCALE_FACTOR=1 -> native wide tactical view.
    svgaResolveResolution(0, 0, 1, 1600, 1000, &lw, &lh, &ww, &wh);
    assert(lw == 1600 && lh == 1000 && ww == 1600 && wh == 1000);

    // Sub-minimum requested size safely clamps to 640x480.
    svgaResolveResolution(320, 200, 2, 1600, 1000, &lw, &lh, &ww, &wh);
    assert(lw == 640 && lh == 480);
}

static void testSharpPresentLayout()
{
    SvgaPresentLayout layout;

    // Fractional 1.6x HiDPI (800x500 -> 2560x1600): needs sharp integer prescale.
    svgaComputePresentLayout(800, 500, 2560, 1600, VIDEO_SCALE_FILTER_SHARP, 4096, 4096, &layout);
    assert(layout.destRect.x == 0 && layout.destRect.y == 0);
    assert(layout.destRect.w == 2560 && layout.destRect.h == 1600);
    assert(layout.usePrescale);
    assert(layout.prescaleFactor == 4);

    // Exact integer multiple (960x540 -> 1920x1080): skips unnecessary prescale target.
    svgaComputePresentLayout(960, 540, 1920, 1080, VIDEO_SCALE_FILTER_SHARP, 4096, 4096, &layout);
    assert(layout.destRect.x == 0 && layout.destRect.y == 0);
    assert(layout.destRect.w == 1920 && layout.destRect.h == 1080);
    assert(!layout.usePrescale);
    assert(layout.prescaleFactor == 1);

    // 4:3 movie crop (640x480 -> 2560x1600): pillarboxed centered 4:3 with sharp prescale.
    svgaComputePresentLayout(640, 480, 2560, 1600, VIDEO_SCALE_FILTER_SHARP, 4096, 4096, &layout);
    assert(layout.destRect.y == 0 && layout.destRect.h == 1600);
    assert(layout.destRect.w == 2133);
    assert(layout.destRect.x == (2560 - 2133) / 2);
    assert(layout.usePrescale && layout.prescaleFactor == 4);

    // Integer filter mode (800x500 -> 2560x1600): exact 3x = 2400x1500 centered.
    svgaComputePresentLayout(800, 500, 2560, 1600, VIDEO_SCALE_FILTER_INTEGER, 4096, 4096, &layout);
    assert(layout.destRect.w == 2400 && layout.destRect.h == 1500);
    assert(layout.destRect.x == 80 && layout.destRect.y == 50);
    assert(!layout.usePrescale);

    // Max texture size cap (maxTexW=2048 limits 800x500 prescale to 2x).
    svgaComputePresentLayout(800, 500, 2560, 1600, VIDEO_SCALE_FILTER_SHARP, 2048, 2048, &layout);
    assert(layout.usePrescale && layout.prescaleFactor == 2);
}

static void testCropStack()
{
    scr_size = { 0, 0, 799, 499 };
    screenClearPresentationCrop();

    Rect bounds;
    screenGetActiveBounds(&bounds);
    assert(bounds.ulx == 0 && bounds.uly == 0 && bounds.lrx == 799 && bounds.lry == 499);

    {
        ScopedPresentationCrop outer(80, 10, 640, 480);
        screenGetActiveBounds(&bounds);
        assert(bounds.ulx == 80 && bounds.uly == 10 && bounds.lrx == 719 && bounds.lry == 489);

        {
            // Nested crop (e.g. Dialog -> Review) pushes cleanly and restores outer on exit.
            ScopedPresentationCrop inner(80, 10, 640, 480);
            screenGetActiveBounds(&bounds);
            assert(bounds.ulx == 80 && bounds.uly == 10 && bounds.lrx == 719 && bounds.lry == 489);
        }

        screenGetActiveBounds(&bounds);
        assert(bounds.ulx == 80 && bounds.uly == 10 && bounds.lrx == 719 && bounds.lry == 489);
    }

    screenGetActiveBounds(&bounds);
    assert(bounds.ulx == 0 && bounds.uly == 0 && bounds.lrx == 799 && bounds.lry == 499);
}

static void testPaletteDirtyBoundsScan()
{
    const int W = 64;
    const int H = 48;
    std::vector<unsigned char> buf(W * H, 12);
    unsigned char changedLut[256] = { 0 };
    changedLut[254] = 1; // bobber_red

    int x = -1, y = -1, w = -1, h = -1;
    // No pixel uses index 254 -> returns false (zero dirty work!).
    assert(!svgaFindChangedPaletteBounds(buf.data(), W, W, H, changedLut, 254, 254, &x, &y, &w, &h));

    // Place two small campfire pixels using indices 240 and 245.
    changedLut[240] = 1;
    changedLut[245] = 1;
    buf[10 * W + 15] = 240;
    buf[18 * W + 29] = 245;
    assert(svgaFindChangedPaletteBounds(buf.data(), W, W, H, changedLut, 240, 254, &x, &y, &w, &h));
    assert(x == 15 && y == 10 && w == 15 && h == 9);
}

int main()
{
    testDirtyRectTracking();
    testIndexedTo32Blit();
    testFpsLimiter();
    testVgaDacExpansion();
    testResolutionAndAutoScale();
    testSharpPresentLayout();
    testCropStack();
    testPaletteDirtyBoundsScan();
    return 0;
}
