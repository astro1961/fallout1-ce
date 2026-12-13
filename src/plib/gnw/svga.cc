#include "plib/gnw/svga.h"

#include <algorithm>
#include <cmath>
#include <string.h>

#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/winmain.h"

namespace fallout {

static bool createRenderer(int width, int height);
static void destroyRenderer();
static void rebuildPaletteLut();
static void uploadDirtyRect();
static void ensurePrescaleTexture(int width, int height);
static void destroyPrescaleTexture();
static void getActiveSourceRect(SDL_Rect* outRect);

// screen rect
Rect scr_size;

// 0x6ACA18
ScreenBlitFunc* scr_blit = GNW95_ShowRect;

SDL_Window* gSdlWindow = NULL;
SDL_Surface* gSdlSurface = NULL;
SDL_Renderer* gSdlRenderer = NULL;
SDL_Texture* gSdlTexture = NULL;

static SDL_PixelFormat* gTexturePixelFormat = NULL;
static SDL_Texture* gPrescaleTexture = NULL;
static int gPrescaleTexWidth = 0;
static int gPrescaleTexHeight = 0;
static bool gRendererSupportsTarget = false;
static int gMaxTextureWidth = 4096;
static int gMaxTextureHeight = 4096;

static SDL_Color gPaletteColors[256];
static uint32_t gPaletteLut[256];
static SvgaDirtyRect gDirtyRect;
static bool gVsyncEnabled = true;
static VideoScaleFilter gScaleFilter = VIDEO_SCALE_FILTER_SHARP;

static constexpr int kMaxPresentationCropDepth = 8;
static SDL_Rect gCropStack[kMaxPresentationCropDepth];
static int gCropStackDepth = 0;

static int gLastOutputWidth = 0;
static int gLastOutputHeight = 0;

// TODO: Remove once migration to update-render cycle is completed.
FpsLimiter sharedFpsLimiter;

void svgaDirtyRectReset(SvgaDirtyRect* state)
{
    if (state == NULL) {
        return;
    }
    state->x = 0;
    state->y = 0;
    state->w = 0;
    state->h = 0;
    state->dirty = false;
}

void svgaDirtyRectAdd(SvgaDirtyRect* state, int x, int y, int w, int h, int maxW, int maxH)
{
    if (state == NULL || w <= 0 || h <= 0 || maxW <= 0 || maxH <= 0) {
        return;
    }

    int x1 = x < 0 ? 0 : x;
    int y1 = y < 0 ? 0 : y;
    int x2 = x + w;
    int y2 = y + h;
    if (x2 > maxW) {
        x2 = maxW;
    }
    if (y2 > maxH) {
        y2 = maxH;
    }

    if (x1 >= x2 || y1 >= y2) {
        return;
    }

    if (!state->dirty) {
        state->x = x1;
        state->y = y1;
        state->w = x2 - x1;
        state->h = y2 - y1;
        state->dirty = true;
        return;
    }

    int oldX2 = state->x + state->w;
    int oldY2 = state->y + state->h;
    int nx1 = state->x < x1 ? state->x : x1;
    int ny1 = state->y < y1 ? state->y : y1;
    int nx2 = oldX2 > x2 ? oldX2 : x2;
    int ny2 = oldY2 > y2 ? oldY2 : y2;

    state->x = nx1;
    state->y = ny1;
    state->w = nx2 - nx1;
    state->h = ny2 - ny1;
}

void svgaDirtyRectMarkFull(SvgaDirtyRect* state, int maxW, int maxH)
{
    if (state == NULL) {
        return;
    }
    if (maxW <= 0 || maxH <= 0) {
        svgaDirtyRectReset(state);
        return;
    }
    state->x = 0;
    state->y = 0;
    state->w = maxW;
    state->h = maxH;
    state->dirty = true;
}

void svgaBlitIndexedTo32(
    const unsigned char* src,
    int srcPitch,
    int srcX,
    int srcY,
    int width,
    int height,
    const uint32_t* paletteLut,
    unsigned char* dst,
    int dstPitch)
{
    if (src == NULL || dst == NULL || paletteLut == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int y = 0; y < height; ++y) {
        const unsigned char* srcRow = src + (srcY + y) * srcPitch + srcX;
        uint32_t* dstRow = reinterpret_cast<uint32_t*>(dst + y * dstPitch);
        for (int x = 0; x < width; ++x) {
            dstRow[x] = paletteLut[srcRow[x]];
        }
    }
}

Uint8 svgaExpandVgaChannel(unsigned char value6Bit)
{
    unsigned char c = value6Bit & 0x3Fu;
    return static_cast<Uint8>((c << 2) | (c >> 4));
}

int svgaComputeAutoScale(int targetW, int targetH)
{
    // Pick the largest integer scale (up to 4) that yields a comfortable widescreen
    // logical canvas (>= 768x480) so classic 640x480 dialogs/fonts stay large & crisp.
    for (int s = 4; s >= 2; --s) {
        if (targetW / s >= 768 && targetH / s >= 480) {
            return s;
        }
    }

    // Fallback to classic >= 640x480 minimum if display is narrower (e.g. 1440x960 -> 720x480).
    for (int s = 4; s >= 2; --s) {
        if (targetW / s >= 640 && targetH / s >= 480) {
            return s;
        }
    }

    return 1;
}

void svgaResolveResolution(
    int reqW,
    int reqH,
    int reqScale,
    int displayW,
    int displayH,
    int* outLogicalW,
    int* outLogicalH,
    int* outWindowW,
    int* outWindowH)
{
    int baseW = reqW > 0 ? reqW : (displayW > 0 ? displayW : 640);
    int baseH = reqH > 0 ? reqH : (displayH > 0 ? displayH : 480);

    if (baseW < 640) {
        baseW = 640;
    }
    if (baseH < 480) {
        baseH = 480;
    }

    int scale = reqScale;
    if (scale <= 0) {
        scale = svgaComputeAutoScale(baseW, baseH);
    } else if (scale > 4) {
        scale = 4;
    }

    while (scale > 1 && (baseW / scale < 640 || baseH / scale < 480)) {
        scale--;
    }

    int logicalW = baseW / scale;
    int logicalH = baseH / scale;

    // Keep even dimensions for clean centering & alignment.
    logicalW &= ~1;
    logicalH &= ~1;
    if (logicalW < 640) {
        logicalW = 640;
    }
    if (logicalH < 480) {
        logicalH = 480;
    }

    int windowW = logicalW * scale;
    int windowH = logicalH * scale;
    if (displayW > 0 && windowW > displayW) {
        windowW = displayW;
    }
    if (displayH > 0 && windowH > displayH) {
        windowH = displayH;
    }

    if (outLogicalW != NULL) {
        *outLogicalW = logicalW;
    }
    if (outLogicalH != NULL) {
        *outLogicalH = logicalH;
    }
    if (outWindowW != NULL) {
        *outWindowW = windowW;
    }
    if (outWindowH != NULL) {
        *outWindowH = windowH;
    }
}

void svgaComputePresentLayout(
    int srcW,
    int srcH,
    int outW,
    int outH,
    VideoScaleFilter filter,
    int maxTexW,
    int maxTexH,
    SvgaPresentLayout* layout)
{
    if (layout == NULL) {
        return;
    }

    layout->destRect = { 0, 0, outW > 0 ? outW : 1, outH > 0 ? outH : 1 };
    layout->prescaleFactor = 1;
    layout->usePrescale = false;

    if (srcW <= 0 || srcH <= 0 || outW <= 0 || outH <= 0) {
        return;
    }

    int destW = outW;
    int destH = outH;

    if (filter == VIDEO_SCALE_FILTER_INTEGER && outW >= srcW && outH >= srcH) {
        int factor = std::min(outW / srcW, outH / srcH);
        if (factor < 1) {
            factor = 1;
        }
        destW = srcW * factor;
        destH = srcH * factor;
    } else {
        double scaleX = static_cast<double>(outW) / static_cast<double>(srcW);
        double scaleY = static_cast<double>(outH) / static_cast<double>(srcH);
        double scale = scaleX < scaleY ? scaleX : scaleY;
        destW = static_cast<int>(std::lround(static_cast<double>(srcW) * scale));
        destH = static_cast<int>(std::lround(static_cast<double>(srcH) * scale));
        if (destW > outW) {
            destW = outW;
        }
        if (destH > outH) {
            destH = outH;
        }
        if (destW < 1) {
            destW = 1;
        }
        if (destH < 1) {
            destH = 1;
        }
    }

    layout->destRect.x = (outW - destW) / 2;
    layout->destRect.y = (outH - destH) / 2;
    layout->destRect.w = destW;
    layout->destRect.h = destH;

    if (filter == VIDEO_SCALE_FILTER_SHARP && destW > srcW && destH > srcH) {
        bool exactInteger = (destW % srcW == 0) && (destH % srcH == 0);
        if (!exactInteger) {
            int kx = (destW + srcW - 1) / srcW;
            int ky = (destH + srcH - 1) / srcH;
            int k = std::min(kx, ky);
            if (k < 2) {
                k = 2;
            }
            if (k > 4) {
                k = 4;
            }
            while (k > 1 && ((maxTexW > 0 && srcW * k > maxTexW) || (maxTexH > 0 && srcH * k > maxTexH))) {
                k--;
            }
            if (k >= 2) {
                layout->prescaleFactor = k;
                layout->usePrescale = true;
            }
        }
    }
}

static void rebuildPaletteLut()
{
    if (gTexturePixelFormat == NULL) {
        return;
    }

    for (int index = 0; index < 256; ++index) {
        const SDL_Color& c = gPaletteColors[index];
        gPaletteLut[index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
    }
}

void screenMarkDirtyRect(int x, int y, int width, int height)
{
    svgaDirtyRectAdd(&gDirtyRect, x, y, width, height, screenGetWidth(), screenGetHeight());
}

void screenMarkFullDirty()
{
    svgaDirtyRectMarkFull(&gDirtyRect, screenGetWidth(), screenGetHeight());
}

void screenGetActiveBounds(Rect* outBounds)
{
    if (outBounds == NULL) {
        return;
    }

    if (gCropStackDepth > 0) {
        const SDL_Rect& top = gCropStack[gCropStackDepth - 1];
        outBounds->ulx = top.x;
        outBounds->uly = top.y;
        outBounds->lrx = top.x + top.w - 1;
        outBounds->lry = top.y + top.h - 1;
        return;
    }

    *outBounds = scr_size;
}

void screenPushPresentationCrop(int x, int y, int width, int height)
{
    int scrW = screenGetWidth();
    int scrH = screenGetHeight();
    if (gCropStackDepth >= kMaxPresentationCropDepth
        || width <= 0 || height <= 0
        || x < 0 || y < 0
        || x + width > scrW || y + height > scrH) {
        return;
    }

    gCropStack[gCropStackDepth].x = x;
    gCropStack[gCropStackDepth].y = y;
    gCropStack[gCropStackDepth].w = width;
    gCropStack[gCropStackDepth].h = height;
    gCropStackDepth++;
}

void screenPopPresentationCrop()
{
    if (gCropStackDepth > 0) {
        gCropStackDepth--;
    }
}

void screenSetPresentationCrop(int x, int y, int width, int height)
{
    gCropStackDepth = 0;
    screenPushPresentationCrop(x, y, width, height);
}

void screenClearPresentationCrop()
{
    gCropStackDepth = 0;
}

ScopedPresentationCrop::ScopedPresentationCrop(int x, int y, int width, int height)
    : _active(false)
{
    int scrW = screenGetWidth();
    int scrH = screenGetHeight();
    if ((scrW > width || scrH > height)
        && width > 0 && height > 0
        && x >= 0 && y >= 0
        && x + width <= scrW && y + height <= scrH
        && gCropStackDepth < kMaxPresentationCropDepth) {
        screenPushPresentationCrop(x, y, width, height);
        _active = true;
    }
}

ScopedPresentationCrop::~ScopedPresentationCrop()
{
    if (_active) {
        screenPopPresentationCrop();
    }
}

static void getActiveSourceRect(SDL_Rect* outRect)
{
    if (gCropStackDepth > 0) {
        *outRect = gCropStack[gCropStackDepth - 1];
        return;
    }

    outRect->x = 0;
    outRect->y = 0;
    outRect->w = screenGetWidth();
    outRect->h = screenGetHeight();
}

void GNW95_SetPaletteEntriesRGB888(const unsigned char* rgb888, int start, int count)
{
    if (rgb888 == NULL || count <= 0 || start < 0 || start >= 256) {
        return;
    }

    if (start + count > 256) {
        count = 256 - start;
    }

    for (int index = 0; index < count; index++) {
        SDL_Color& c = gPaletteColors[start + index];
        c.r = rgb888[index * 3];
        c.g = rgb888[index * 3 + 1];
        c.b = rgb888[index * 3 + 2];
        c.a = 255;
        if (gTexturePixelFormat != NULL) {
            gPaletteLut[start + index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
        }
    }

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, &gPaletteColors[start], start, count);
    }

    screenMarkFullDirty();
}

void GNW95_SetPaletteRGB888(const unsigned char* rgb888)
{
    if (rgb888 == NULL) {
        return;
    }

    GNW95_SetPaletteEntriesRGB888(rgb888, 0, 256);
}

// 0x4CB310
void GNW95_SetPaletteEntries(unsigned char* palette, int start, int count)
{
    if (palette == NULL || count <= 0 || start < 0 || start >= 256) {
        return;
    }

    if (start + count > 256) {
        count = 256 - start;
    }

    for (int index = 0; index < count; index++) {
        SDL_Color& c = gPaletteColors[start + index];
        c.r = svgaExpandVgaChannel(palette[index * 3]);
        c.g = svgaExpandVgaChannel(palette[index * 3 + 1]);
        c.b = svgaExpandVgaChannel(palette[index * 3 + 2]);
        c.a = 255;
        if (gTexturePixelFormat != NULL) {
            gPaletteLut[start + index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
        }
    }

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, &gPaletteColors[start], start, count);
    }

    screenMarkFullDirty();
}

// 0x4CB568
void GNW95_SetPalette(unsigned char* palette)
{
    if (palette == NULL) {
        return;
    }

    for (int index = 0; index < 256; index++) {
        SDL_Color& c = gPaletteColors[index];
        c.r = svgaExpandVgaChannel(palette[index * 3]);
        c.g = svgaExpandVgaChannel(palette[index * 3 + 1]);
        c.b = svgaExpandVgaChannel(palette[index * 3 + 2]);
        c.a = 255;
        if (gTexturePixelFormat != NULL) {
            gPaletteLut[index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
        }
    }

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, gPaletteColors, 0, 256);
    }

    screenMarkFullDirty();
}

// 0x4CB850
void GNW95_ShowRect(unsigned char* src, unsigned int srcPitch, unsigned int a3, unsigned int srcX, unsigned int srcY, unsigned int srcWidth, unsigned int srcHeight, unsigned int destX, unsigned int destY)
{
    if (gSdlSurface == NULL || src == NULL || srcWidth == 0 || srcHeight == 0) {
        return;
    }

    buf_to_buf(
        src + srcPitch * srcY + srcX,
        srcWidth,
        srcHeight,
        srcPitch,
        static_cast<unsigned char*>(gSdlSurface->pixels) + gSdlSurface->pitch * destY + destX,
        gSdlSurface->pitch);

    screenMarkDirtyRect(
        static_cast<int>(destX),
        static_cast<int>(destY),
        static_cast<int>(srcWidth),
        static_cast<int>(srcHeight));
}

bool svga_init(VideoOptions* video_options)
{
    gVsyncEnabled = video_options->vsync;
    gScaleFilter = video_options->scaleFilter;
    gCropStackDepth = 0;
    sharedFpsLimiter.setFps(video_options->fpsLimit > 0 ? static_cast<unsigned int>(video_options->fpsLimit) : 0);

    // Let SDL2 auto-select the best native GPU backend (OpenGL/Vulkan/Metal/D3D11)
    // unless explicitly overridden in f1_res.ini.
    if (video_options->renderer[0] != '\0') {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, video_options->renderer);
    }

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        return false;
    }

    int displayW = 0;
    int displayH = 0;
    SDL_DisplayMode dm;
    if (video_options->fullscreen && SDL_GetCurrentDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
        displayW = dm.w;
        displayH = dm.h;
    } else {
        SDL_Rect usable;
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0 && usable.h > 0) {
            displayW = usable.w;
            displayH = usable.h;
        } else if (SDL_GetCurrentDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) {
            displayW = dm.w;
            displayH = dm.h;
        }
    }

    int logicalW = 640;
    int logicalH = 480;
    int windowW = 640;
    int windowH = 480;
    svgaResolveResolution(
        video_options->width,
        video_options->height,
        video_options->scale,
        displayW,
        displayH,
        &logicalW,
        &logicalH,
        &windowW,
        &windowH);

    video_options->width = logicalW;
    video_options->height = logicalH;

    Uint32 windowFlags = SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_RESIZABLE;

    if (video_options->fullscreen) {
        windowFlags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }

    gSdlWindow = SDL_CreateWindow(GNW95_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        windowW,
        windowH,
        windowFlags);
    if (gSdlWindow == NULL) {
        return false;
    }

    gSdlSurface = SDL_CreateRGBSurface(0,
        logicalW,
        logicalH,
        8,
        0,
        0,
        0,
        0);
    if (gSdlSurface == NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

        return false;
    }

    for (int index = 0; index < 256; index++) {
        gPaletteColors[index].r = static_cast<Uint8>(index);
        gPaletteColors[index].g = static_cast<Uint8>(index);
        gPaletteColors[index].b = static_cast<Uint8>(index);
        gPaletteColors[index].a = 255;
    }

    SDL_SetPaletteColors(gSdlSurface->format->palette, gPaletteColors, 0, 256);

    scr_size.ulx = 0;
    scr_size.uly = 0;
    scr_size.lrx = logicalW - 1;
    scr_size.lry = logicalH - 1;

    if (!createRenderer(logicalW, logicalH)) {
        destroyRenderer();

        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;

        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

        return false;
    }

    mouse_blit_trans = NULL;
    scr_blit = GNW95_ShowRect;
    mouse_blit = GNW95_ShowRect;

    // Pump initial compositor events (e.g. Wayland configure / HiDPI scale) and present an initial frame.
    SDL_PumpEvents();
    renderPresent();

    return true;
}

void svga_exit()
{
    destroyRenderer();

    if (gSdlSurface != NULL) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;
    }

    if (gSdlWindow != NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;
    }

    gCropStackDepth = 0;
    svgaDirtyRectReset(&gDirtyRect);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

int screenGetWidth()
{
    // TODO: Make it on par with _xres;
    return rectGetWidth(&scr_size);
}

int screenGetHeight()
{
    // TODO: Make it on par with _yres.
    return rectGetHeight(&scr_size);
}

double screenGetMouseScale()
{
    if (gSdlWindow == NULL) {
        return 1.0;
    }

    int windowWidth = 0;
    int windowHeight = 0;
    SDL_GetWindowSize(gSdlWindow, &windowWidth, &windowHeight);

    int logicalWidth = screenGetWidth();
    int logicalHeight = screenGetHeight();
    if (windowWidth <= 0 || windowHeight <= 0 || logicalWidth <= 0 || logicalHeight <= 0) {
        return 1.0;
    }

    int outW = windowWidth;
    int outH = windowHeight;
    if (gSdlRenderer != NULL) {
        SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH);
    }
    if (outW <= 0 || outH <= 0) {
        outW = windowWidth;
        outH = windowHeight;
    }

    SDL_Rect srcRect;
    getActiveSourceRect(&srcRect);

    SvgaPresentLayout layout;
    svgaComputePresentLayout(srcRect.w, srcRect.h, outW, outH, gScaleFilter, gMaxTextureWidth, gMaxTextureHeight, &layout);

    double dpiX = static_cast<double>(outW) / static_cast<double>(windowWidth);
    double dpiY = static_cast<double>(outH) / static_cast<double>(windowHeight);
    double winDestW = static_cast<double>(layout.destRect.w) / dpiX;
    double winDestH = static_cast<double>(layout.destRect.h) / dpiY;

    double scaleX = winDestW / static_cast<double>(srcRect.w);
    double scaleY = winDestH / static_cast<double>(srcRect.h);
    double scale = scaleX < scaleY ? scaleX : scaleY;
    return scale > 0.0 ? scale : 1.0;
}

void screenWindowToLogical(int windowX, int windowY, float* logicalX, float* logicalY)
{
    if (logicalX == NULL || logicalY == NULL) {
        return;
    }

    *logicalX = static_cast<float>(windowX);
    *logicalY = static_cast<float>(windowY);

    if (gSdlWindow == NULL || gSdlRenderer == NULL) {
        return;
    }

    int winW = 0;
    int winH = 0;
    int outW = 0;
    int outH = 0;
    SDL_GetWindowSize(gSdlWindow, &winW, &winH);
    SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH);
    if (winW <= 0 || winH <= 0 || outW <= 0 || outH <= 0) {
        return;
    }

    SDL_Rect srcRect;
    getActiveSourceRect(&srcRect);

    SvgaPresentLayout layout;
    svgaComputePresentLayout(srcRect.w, srcRect.h, outW, outH, gScaleFilter, gMaxTextureWidth, gMaxTextureHeight, &layout);
    if (layout.destRect.w <= 0 || layout.destRect.h <= 0) {
        return;
    }

    double dpiX = static_cast<double>(outW) / static_cast<double>(winW);
    double dpiY = static_cast<double>(outH) / static_cast<double>(winH);
    double physX = static_cast<double>(windowX) * dpiX;
    double physY = static_cast<double>(windowY) * dpiY;

    double normX = (physX - static_cast<double>(layout.destRect.x)) / static_cast<double>(layout.destRect.w);
    double normY = (physY - static_cast<double>(layout.destRect.y)) / static_cast<double>(layout.destRect.h);

    *logicalX = static_cast<float>(srcRect.x + normX * static_cast<double>(srcRect.w));
    *logicalY = static_cast<float>(srcRect.y + normY * static_cast<double>(srcRect.h));
}

void screenToggleFullscreen()
{
    if (gSdlWindow == NULL) {
        return;
    }

    Uint32 flags = SDL_GetWindowFlags(gSdlWindow);
    bool isFullscreen = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
    if (SDL_SetWindowFullscreen(gSdlWindow, isFullscreen ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP) == 0) {
        SDL_PumpEvents();
        handleWindowSizeChanged();
        renderPresent();
    }
}

static void destroyPrescaleTexture()
{
    if (gPrescaleTexture != NULL) {
        SDL_DestroyTexture(gPrescaleTexture);
        gPrescaleTexture = NULL;
    }
    gPrescaleTexWidth = 0;
    gPrescaleTexHeight = 0;
}

static void ensurePrescaleTexture(int width, int height)
{
    if (gSdlRenderer == NULL || !gRendererSupportsTarget || width <= 0 || height <= 0) {
        destroyPrescaleTexture();
        return;
    }

    if (gPrescaleTexture != NULL && gPrescaleTexWidth == width && gPrescaleTexHeight == height) {
        return;
    }

    destroyPrescaleTexture();

    gPrescaleTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, width, height);
    if (gPrescaleTexture != NULL) {
        gPrescaleTexWidth = width;
        gPrescaleTexHeight = height;
#if SDL_VERSION_ATLEAST(2, 0, 12)
        SDL_SetTextureScaleMode(gPrescaleTexture, SDL_ScaleModeLinear);
#endif
    }
}

static bool createRenderer(int width, int height)
{
    Uint32 rendererFlags = SDL_RENDERER_ACCELERATED | SDL_RENDERER_TARGETTEXTURE;
    if (gVsyncEnabled) {
        rendererFlags |= SDL_RENDERER_PRESENTVSYNC;
    }

    gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, rendererFlags);
    if (gSdlRenderer == NULL) {
        rendererFlags = SDL_RENDERER_ACCELERATED | (gVsyncEnabled ? SDL_RENDERER_PRESENTVSYNC : 0);
        gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, rendererFlags);
    }
    if (gSdlRenderer == NULL) {
        gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, 0);
    }
    if (gSdlRenderer == NULL) {
        return false;
    }

    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(gSdlRenderer, &info) == 0) {
        gRendererSupportsTarget = (info.flags & SDL_RENDERER_TARGETTEXTURE) != 0;
        gMaxTextureWidth = info.max_texture_width > 0 ? info.max_texture_width : 4096;
        gMaxTextureHeight = info.max_texture_height > 0 ? info.max_texture_height : 4096;
    } else {
        gRendererSupportsTarget = false;
        gMaxTextureWidth = 4096;
        gMaxTextureHeight = 4096;
    }

    // Use 32-bit ARGB8888 streaming texture to decouple classic 8-bit surface upload
    // from GPU presentation and prepare the compositor for future 32-bit HD textures.
    gSdlTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
    if (gSdlTexture == NULL) {
        return false;
    }

#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_ScaleMode mode = (gScaleFilter == VIDEO_SCALE_FILTER_LINEAR) ? SDL_ScaleModeLinear : SDL_ScaleModeNearest;
    SDL_SetTextureScaleMode(gSdlTexture, mode);
#endif

    Uint32 format = SDL_PIXELFORMAT_ARGB8888;
    if (SDL_QueryTexture(gSdlTexture, &format, NULL, NULL, NULL) != 0) {
        return false;
    }

    gTexturePixelFormat = SDL_AllocFormat(format);
    if (gTexturePixelFormat == NULL || gTexturePixelFormat->BytesPerPixel != 4) {
        return false;
    }

    rebuildPaletteLut();
    screenMarkFullDirty();

    SDL_GetRendererOutputSize(gSdlRenderer, &gLastOutputWidth, &gLastOutputHeight);

    return true;
}

static void destroyRenderer()
{
    destroyPrescaleTexture();

    if (gTexturePixelFormat != NULL) {
        SDL_FreeFormat(gTexturePixelFormat);
        gTexturePixelFormat = NULL;
    }

    if (gSdlTexture != NULL) {
        SDL_DestroyTexture(gSdlTexture);
        gSdlTexture = NULL;
    }

    if (gSdlRenderer != NULL) {
        SDL_DestroyRenderer(gSdlRenderer);
        gSdlRenderer = NULL;
    }
}

void handleWindowSizeChanged()
{
    destroyRenderer();
    createRenderer(screenGetWidth(), screenGetHeight());
}

static void uploadDirtyRect()
{
    if (!gDirtyRect.dirty || gSdlSurface == NULL || gSdlTexture == NULL) {
        return;
    }

    SDL_Rect rect;
    rect.x = gDirtyRect.x;
    rect.y = gDirtyRect.y;
    rect.w = gDirtyRect.w;
    rect.h = gDirtyRect.h;

    void* dstPixels = NULL;
    int dstPitch = 0;
    if (SDL_LockTexture(gSdlTexture, &rect, &dstPixels, &dstPitch) == 0) {
        svgaBlitIndexedTo32(
            static_cast<const unsigned char*>(gSdlSurface->pixels),
            gSdlSurface->pitch,
            rect.x,
            rect.y,
            rect.w,
            rect.h,
            gPaletteLut,
            static_cast<unsigned char*>(dstPixels),
            dstPitch);
        SDL_UnlockTexture(gSdlTexture);
        svgaDirtyRectReset(&gDirtyRect);
    }
}

void renderPresent()
{
    if (gSdlRenderer == NULL || gSdlTexture == NULL) {
        return;
    }

    int outW = 0;
    int outH = 0;
    if (SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH) == 0
        && outW > 0 && outH > 0
        && (outW != gLastOutputWidth || outH != gLastOutputHeight)) {
        handleWindowSizeChanged();
        if (gSdlRenderer == NULL || gSdlTexture == NULL) {
            return;
        }
        SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH);
    }

    uploadDirtyRect();

    SDL_Rect srcRect;
    getActiveSourceRect(&srcRect);

    SvgaPresentLayout layout;
    svgaComputePresentLayout(srcRect.w, srcRect.h, outW, outH, gScaleFilter, gMaxTextureWidth, gMaxTextureHeight, &layout);

    SDL_SetRenderDrawColor(gSdlRenderer, 0, 0, 0, 255);

    if (layout.usePrescale && gRendererSupportsTarget) {
        int targetW = srcRect.w * layout.prescaleFactor;
        int targetH = srcRect.h * layout.prescaleFactor;
        ensurePrescaleTexture(targetW, targetH);
        if (gPrescaleTexture != NULL) {
            // Pass 1: crisp nearest integer prescale into offscreen GPU target.
            SDL_SetRenderTarget(gSdlRenderer, gPrescaleTexture);
            SDL_RenderCopy(gSdlRenderer, gSdlTexture, &srcRect, NULL);
            SDL_SetRenderTarget(gSdlRenderer, NULL);

            // Pass 2: smooth aspect-preserving linear fit to physical output.
            SDL_RenderClear(gSdlRenderer);
            SDL_RenderCopy(gSdlRenderer, gPrescaleTexture, NULL, &layout.destRect);
            SDL_RenderPresent(gSdlRenderer);
            return;
        }
    }

    SDL_RenderClear(gSdlRenderer);
    SDL_RenderCopy(gSdlRenderer, gSdlTexture, &srcRect, &layout.destRect);
    SDL_RenderPresent(gSdlRenderer);
}

} // namespace fallout
