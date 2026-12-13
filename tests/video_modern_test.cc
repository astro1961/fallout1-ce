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

int main()
{
    testDirtyRectTracking();
    testIndexedTo32Blit();
    testFpsLimiter();
    return 0;
}
