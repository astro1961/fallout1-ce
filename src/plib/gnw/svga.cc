#include "plib/gnw/svga.h"

#include <algorithm>
#include <cmath>
#include <string.h>

#include "plib/gnw/gl_shader_presenter.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/hd_textures.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/truecolor.h"
#include "plib/gnw/winmain.h"

#include <vector>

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
static unsigned char gActivePaletteRgb[256 * 3];
static uint32_t gPaletteLut[256];
static bool gPaletteInitialized = false;
static TrueColorFadeTransform gFadeTransform;
static SvgaDirtyRect gDirtyRect;
static bool gVsyncEnabled = true;
static int gRequestedFpsLimit = 60;
static VideoScaleFilter gScaleFilter = VIDEO_SCALE_FILTER_SHARP;
static bool gDetailEnhanceEnabled = true;
static int gSharpenStrength = 72;
static int gTextureScale = 1;
static GlShaderPresenter gGlPresenter;
static GlShaderParams gGlShaderParams;
static std::vector<uint32_t> gGlUploadStaging;

static constexpr int kMaxPresentationCropDepth = 8;
static SDL_Rect gCropStack[kMaxPresentationCropDepth];
static int gCropStackDepth = 0;

static int gLastOutputWidth = 0;
static int gLastOutputHeight = 0;
static int gForcePresentFrames = 2;
static SDL_Rect gLastPresentedSrcRect = { 0, 0, 0, 0 };
static const void* gLastPresentedBackdrop = NULL;
static std::string gLastPresentedBackdropPath;
static TrueColorFadeTransform gLastPresentedFade;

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

bool svgaFindChangedPaletteBounds(
    const unsigned char* pixels,
    int pitch,
    int width,
    int height,
    const unsigned char changedLut[256],
    unsigned char minChangedIdx,
    unsigned char maxChangedIdx,
    int* outX,
    int* outY,
    int* outW,
    int* outH)
{
    if (pixels == NULL || changedLut == NULL || pitch <= 0 || width <= 0 || height <= 0
        || minChangedIdx > maxChangedIdx) {
        return false;
    }

    int minX = width;
    int minY = height;
    int maxX = -1;
    int maxY = -1;

    for (int y = 0; y < height; ++y) {
        const unsigned char* row = pixels + y * pitch;
        int rowMinX = width;
        int rowMaxX = -1;
        for (int x = 0; x < width; ++x) {
            unsigned char idx = row[x];
            if (idx >= minChangedIdx && idx <= maxChangedIdx && changedLut[idx] != 0) {
                if (x < rowMinX) {
                    rowMinX = x;
                }
                rowMaxX = x;
            }
        }
        if (rowMaxX >= 0) {
            if (y < minY) {
                minY = y;
            }
            maxY = y;
            if (rowMinX < minX) {
                minX = rowMinX;
            }
            if (rowMaxX > maxX) {
                maxX = rowMaxX;
            }
        }
    }

    if (maxX < minX || maxY < minY) {
        return false;
    }

    if (outX != NULL) *outX = minX;
    if (outY != NULL) *outY = minY;
    if (outW != NULL) *outW = maxX - minX + 1;
    if (outH != NULL) *outH = maxY - minY + 1;
    return true;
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

static void updateFadeTransformFromPalette()
{
    for (int index = 0; index < 256; ++index) {
        gActivePaletteRgb[index * 3] = gPaletteColors[index].r;
        gActivePaletteRgb[index * 3 + 1] = gPaletteColors[index].g;
        gActivePaletteRgb[index * 3 + 2] = gPaletteColors[index].b;
    }

    trueColorComputeFadeTransform(
        trueColorGetReferencePalette(),
        gActivePaletteRgb,
        &gFadeTransform);
}

const unsigned char* screenGetActivePaletteRgb()
{
    return gActivePaletteRgb;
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

    updateFadeTransformFromPalette();
}

void screenMarkDirtyRect(int x, int y, int width, int height)
{
    svgaDirtyRectAdd(&gDirtyRect, x, y, width, height, screenGetWidth(), screenGetHeight());
}

void screenMarkFullDirty()
{
    svgaDirtyRectMarkFull(&gDirtyRect, screenGetWidth(), screenGetHeight());
}

void screenForcePresent()
{
    if (gForcePresentFrames < 2) {
        gForcePresentFrames = 2;
    }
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

static void finalizePaletteRangeUpdate(
    int start,
    int count,
    const unsigned char changedLut[256],
    bool anyChanged,
    bool baseRangeChanged,
    unsigned char minChanged,
    unsigned char maxChanged)
{
    if (!anyChanged) {
        return;
    }

    gPaletteInitialized = true;

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, &gPaletteColors[start], start, count);
    }

    if (baseRangeChanged) {
        updateFadeTransformFromPalette();
        screenMarkFullDirty();
        return;
    }

    // Only palette-cycled emissive/animation indices (>= 229) changed.
    // Keep gActivePaletteRgb live without refitting the 0..228 fade transform, and mark ONLY
    // the tight screen bounding box containing changed pixels (0 work if none are on screen!).
    for (int idx = static_cast<int>(minChanged); idx <= static_cast<int>(maxChanged); ++idx) {
        if (changedLut[idx] != 0) {
            gActivePaletteRgb[idx * 3] = gPaletteColors[idx].r;
            gActivePaletteRgb[idx * 3 + 1] = gPaletteColors[idx].g;
            gActivePaletteRgb[idx * 3 + 2] = gPaletteColors[idx].b;
        }
    }

    if (gSdlSurface == NULL || gSdlSurface->pixels == NULL) {
        screenMarkFullDirty();
        return;
    }

    int bx = 0;
    int by = 0;
    int bw = 0;
    int bh = 0;
    if (svgaFindChangedPaletteBounds(
            static_cast<const unsigned char*>(gSdlSurface->pixels),
            gSdlSurface->pitch,
            gSdlSurface->w,
            gSdlSurface->h,
            changedLut,
            minChanged,
            maxChanged,
            &bx,
            &by,
            &bw,
            &bh)) {
        screenMarkDirtyRect(bx, by, bw, bh);
    }
}

void GNW95_SetPaletteEntriesRGB888(const unsigned char* rgb888, int start, int count)
{
    if (rgb888 == NULL || count <= 0 || start < 0 || start >= 256) {
        return;
    }

    if (start + count > 256) {
        count = 256 - start;
    }

    unsigned char changedLut[256] = { 0 };
    bool anyChanged = false;
    bool baseRangeChanged = !gPaletteInitialized;
    unsigned char minChanged = 255;
    unsigned char maxChanged = 0;

    for (int index = 0; index < count; index++) {
        int palIdx = start + index;
        Uint8 nr = rgb888[index * 3];
        Uint8 ng = rgb888[index * 3 + 1];
        Uint8 nb = rgb888[index * 3 + 2];
        SDL_Color& c = gPaletteColors[palIdx];
        if (!gPaletteInitialized || c.r != nr || c.g != ng || c.b != nb || c.a != 255) {
            c.r = nr;
            c.g = ng;
            c.b = nb;
            c.a = 255;
            if (gTexturePixelFormat != NULL) {
                gPaletteLut[palIdx] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
            }
            changedLut[palIdx] = 1;
            anyChanged = true;
            if (palIdx < 229) {
                baseRangeChanged = true;
            }
            unsigned char uIdx = static_cast<unsigned char>(palIdx);
            if (uIdx < minChanged) minChanged = uIdx;
            if (uIdx > maxChanged) maxChanged = uIdx;
        }
    }

    finalizePaletteRangeUpdate(start, count, changedLut, anyChanged, baseRangeChanged, minChanged, maxChanged);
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

    unsigned char changedLut[256] = { 0 };
    bool anyChanged = false;
    bool baseRangeChanged = !gPaletteInitialized;
    unsigned char minChanged = 255;
    unsigned char maxChanged = 0;

    for (int index = 0; index < count; index++) {
        int palIdx = start + index;
        Uint8 nr = svgaExpandVgaChannel(palette[index * 3]);
        Uint8 ng = svgaExpandVgaChannel(palette[index * 3 + 1]);
        Uint8 nb = svgaExpandVgaChannel(palette[index * 3 + 2]);
        SDL_Color& c = gPaletteColors[palIdx];
        if (!gPaletteInitialized || c.r != nr || c.g != ng || c.b != nb || c.a != 255) {
            c.r = nr;
            c.g = ng;
            c.b = nb;
            c.a = 255;
            if (gTexturePixelFormat != NULL) {
                gPaletteLut[palIdx] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
            }
            changedLut[palIdx] = 1;
            anyChanged = true;
            if (palIdx < 229) {
                baseRangeChanged = true;
            }
            unsigned char uIdx = static_cast<unsigned char>(palIdx);
            if (uIdx < minChanged) minChanged = uIdx;
            if (uIdx > maxChanged) maxChanged = uIdx;
        }
    }

    finalizePaletteRangeUpdate(start, count, changedLut, anyChanged, baseRangeChanged, minChanged, maxChanged);
}

// 0x4CB568
void GNW95_SetPalette(unsigned char* palette)
{
    if (palette == NULL) {
        return;
    }

    GNW95_SetPaletteEntries(palette, 0, 256);
}

// 0x4CB850
void GNW95_ShowRect(unsigned char* src, unsigned int srcPitch, unsigned int a3, unsigned int srcX, unsigned int srcY, unsigned int srcWidth, unsigned int srcHeight, unsigned int destX, unsigned int destY)
{
    if (gSdlSurface == NULL || src == NULL || srcWidth == 0 || srcHeight == 0) {
        return;
    }

    unsigned char* srcStart = src + srcPitch * srcY + srcX;
    buf_to_buf(
        srcStart,
        srcWidth,
        srcHeight,
        srcPitch,
        static_cast<unsigned char*>(gSdlSurface->pixels) + gSdlSurface->pitch * destY + destX,
        gSdlSurface->pitch);

    int mapSrcX = 0;
    int mapSrcY = 0;
    if (trueColorMapContainsPtr(srcStart, &mapSrcX, &mapSrcY)) {
        trueColorScreenBlitFromMap(
            mapSrcX,
            mapSrcY,
            static_cast<int>(srcWidth),
            static_cast<int>(srcHeight),
            static_cast<int>(destX),
            static_cast<int>(destY));
    } else {
        trueColorScreenClearRect(
            static_cast<int>(destX),
            static_cast<int>(destY),
            static_cast<int>(srcWidth),
            static_cast<int>(srcHeight));
    }

    screenMarkDirtyRect(
        static_cast<int>(destX),
        static_cast<int>(destY),
        static_cast<int>(srcWidth),
        static_cast<int>(srcHeight));
}

void GNW95_ShowMouseRect(unsigned char* src, unsigned int srcPitch, unsigned int a3, unsigned int srcX, unsigned int srcY, unsigned int srcWidth, unsigned int srcHeight, unsigned int destX, unsigned int destY)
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
    gRequestedFpsLimit = video_options->fpsLimit > 0 ? video_options->fpsLimit : 0;
    gScaleFilter = video_options->scaleFilter;
    gDetailEnhanceEnabled = video_options->detailEnhance;
    gSharpenStrength = std::clamp(video_options->sharpenStrength, 0, 100);
    gGlShaderParams.sharpenStrength = gSharpenStrength;
    gGlShaderParams.bloomEnabled = video_options->emissiveBloom;
    gGlShaderParams.filmicToneMap = video_options->filmicToneMap;
    gGlShaderParams.vignetteEnabled = video_options->vignette;
    gGlShaderParams.crtEffect = video_options->crtEffect;
    gGlShaderParams.scaleFilter = video_options->scaleFilter;

    trueColorSetEnabled(video_options->trueColorLighting);
    trueColorSetColoredLightingEnabled(video_options->coloredLighting);
    trueColorSetContactShadowsEnabled(video_options->contactShadows);
    trueColorSetEmissiveBloomEnabled(video_options->emissiveBloom);
    trueColorSetGpuBloomActive(false);
    hdTexturesSetEnabled(video_options->hdTextures);
    gCropStackDepth = 0;
    sharedFpsLimiter.setFps(static_cast<unsigned int>(gRequestedFpsLimit));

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

    gSdlSurface = SDL_CreateRGBSurface(0,
        logicalW,
        logicalH,
        8,
        0,
        0,
        0,
        0);
    if (gSdlSurface == NULL) {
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

    trueColorScreenInit(logicalW, logicalH);

    bool useGlShaders = video_options->gpuShaders && video_options->renderer[0] == '\0';
    bool glReady = false;
    if (useGlShaders) {
        GlShaderPresenter::configureWindowAttributes();
        gSdlWindow = SDL_CreateWindow(GNW95_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            windowW,
            windowH,
            windowFlags | SDL_WINDOW_OPENGL);
        if (gSdlWindow != NULL && gGlPresenter.init(gSdlWindow, logicalW, logicalH, gVsyncEnabled, gGlShaderParams)) {
            glReady = true;
            gMaxTextureWidth = gGlPresenter.maxTextureSize();
            gMaxTextureHeight = gGlPresenter.maxTextureSize();
            trueColorSetGpuBloomActive(video_options->emissiveBloom);
            if (gVsyncEnabled && gGlPresenter.isVsyncActive() && (gRequestedFpsLimit == 0 || gRequestedFpsLimit == 60)) {
                sharedFpsLimiter.setFps(0);
            } else {
                sharedFpsLimiter.setFps(static_cast<unsigned int>(gRequestedFpsLimit));
            }
            updateFadeTransformFromPalette();
            screenMarkFullDirty();
            gForcePresentFrames = 2;
            SDL_GL_GetDrawableSize(gSdlWindow, &gLastOutputWidth, &gLastOutputHeight);
        } else {
            gGlPresenter.shutdown();
            if (gSdlWindow != NULL) {
                SDL_DestroyWindow(gSdlWindow);
                gSdlWindow = NULL;
            }
        }
    }

    if (!glReady) {
        gSdlWindow = SDL_CreateWindow(GNW95_title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            windowW,
            windowH,
            windowFlags);
        if (gSdlWindow == NULL) {
            trueColorScreenExit();
            SDL_FreeSurface(gSdlSurface);
            gSdlSurface = NULL;
            return false;
        }

        if (!createRenderer(logicalW, logicalH)) {
            destroyRenderer();
            trueColorScreenExit();

            SDL_FreeSurface(gSdlSurface);
            gSdlSurface = NULL;

            SDL_DestroyWindow(gSdlWindow);
            gSdlWindow = NULL;

            return false;
        }
    }

    mouse_blit_trans = NULL;
    scr_blit = GNW95_ShowRect;
    mouse_blit = GNW95_ShowMouseRect;

    // Pump initial compositor events (e.g. Wayland configure / HiDPI scale) and present an initial frame.
    SDL_PumpEvents();
    renderPresent();

    return true;
}

void svga_exit()
{
    trueColorSetGpuBloomActive(false);
    gGlPresenter.shutdown();
    gGlUploadStaging.clear();
    destroyRenderer();
    trueColorScreenExit();

    if (gSdlSurface != NULL) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;
    }

    if (gSdlWindow != NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;
    }

    gCropStackDepth = 0;
    gPaletteInitialized = false;
    gForcePresentFrames = 2;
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
    if (gGlPresenter.isActive()) {
        SDL_GL_GetDrawableSize(gSdlWindow, &outW, &outH);
    } else if (gSdlRenderer != NULL) {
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

    if (gSdlWindow == NULL || (!gGlPresenter.isActive() && gSdlRenderer == NULL)) {
        return;
    }

    int winW = 0;
    int winH = 0;
    int outW = 0;
    int outH = 0;
    SDL_GetWindowSize(gSdlWindow, &winW, &winH);
    if (gGlPresenter.isActive()) {
        SDL_GL_GetDrawableSize(gSdlWindow, &outW, &outH);
    } else {
        SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH);
    }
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
        screenForcePresent();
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
    bool actualVsync = false;
    if (SDL_GetRendererInfo(gSdlRenderer, &info) == 0) {
        gRendererSupportsTarget = (info.flags & SDL_RENDERER_TARGETTEXTURE) != 0;
        actualVsync = (info.flags & SDL_RENDERER_PRESENTVSYNC) != 0;
        gMaxTextureWidth = info.max_texture_width > 0 ? info.max_texture_width : 4096;
        gMaxTextureHeight = info.max_texture_height > 0 ? info.max_texture_height : 4096;
    } else {
        gRendererSupportsTarget = false;
        gMaxTextureWidth = 4096;
        gMaxTextureHeight = 4096;
    }

    // When hardware VSync is active, avoid double-pacing against a 60.00 Hz software
    // limiter (which causes 30 FPS phase beats on 59.97 Hz panels).
    if (gVsyncEnabled && actualVsync && (gRequestedFpsLimit == 0 || gRequestedFpsLimit == 60)) {
        sharedFpsLimiter.setFps(0);
    } else {
        sharedFpsLimiter.setFps(static_cast<unsigned int>(gRequestedFpsLimit));
    }

    // Use 2x high-resolution ARGB8888 streaming texture when detail enhancement
    // is enabled so map shadows/penumbras and edge-aware CAS render at 2x sub-pixel
    // precision while UI/fonts stay razor-sharp.
    gTextureScale = (gDetailEnhanceEnabled
        && trueColorIsEnabled()
        && gScaleFilter != VIDEO_SCALE_FILTER_NEAREST
        && gScaleFilter != VIDEO_SCALE_FILTER_INTEGER
        && width * 2 <= gMaxTextureWidth
        && height * 2 <= gMaxTextureHeight)
        ? 2
        : 1;

    gSdlTexture = SDL_CreateTexture(
        gSdlRenderer,
        SDL_PIXELFORMAT_ARGB8888,
        SDL_TEXTUREACCESS_STREAMING,
        width * gTextureScale,
        height * gTextureScale);
    if (gSdlTexture == NULL && gTextureScale == 2) {
        gTextureScale = 1;
        gSdlTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
    }
    if (gSdlTexture == NULL) {
        return false;
    }

#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_ScaleMode mode = (gTextureScale == 2 || gScaleFilter == VIDEO_SCALE_FILTER_LINEAR)
        ? SDL_ScaleModeLinear
        : SDL_ScaleModeNearest;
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
    gForcePresentFrames = 2;

    SDL_GetRendererOutputSize(gSdlRenderer, &gLastOutputWidth, &gLastOutputHeight);

    return true;
}

static void destroyRenderer()
{
    hdTexturesDestroyGpuCache();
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
    if (gGlPresenter.isActive()) {
        if (gSdlWindow != NULL) {
            SDL_GL_GetDrawableSize(gSdlWindow, &gLastOutputWidth, &gLastOutputHeight);
        }
        gForcePresentFrames = 2;
        return;
    }
    destroyRenderer();
    createRenderer(screenGetWidth(), screenGetHeight());
}

static void uploadDirtyRectGl()
{
    if (gSdlSurface == NULL || !gGlPresenter.isActive()) {
        return;
    }

    if (gDirtyRect.dirty) {
        SDL_Rect rect;
        rect.x = gDirtyRect.x;
        rect.y = gDirtyRect.y;
        rect.w = gDirtyRect.w;
        rect.h = gDirtyRect.h;

        if (rect.w > 0 && rect.h > 0) {
            size_t needed = static_cast<size_t>(rect.w) * static_cast<size_t>(rect.h);
            if (gGlUploadStaging.size() < needed) {
                gGlUploadStaging.resize(needed);
            }

            const uint32_t* tcPixels = (trueColorIsEnabled() && trueColorScreenHasPixels()) ? trueColorScreenGetPixels() : NULL;
            trueColorPackSceneRectRGBA8(
                static_cast<const unsigned char*>(gSdlSurface->pixels),
                gSdlSurface->pitch,
                tcPixels,
                trueColorScreenGetPitch(),
                rect.x,
                rect.y,
                rect.w,
                rect.h,
                gActivePaletteRgb,
                &gFadeTransform,
                gGlUploadStaging.data(),
                rect.w);

            const HdBackdropLayer* backdrop = hdTexturesGetActiveBackdrop();
            if (backdrop != NULL && !backdrop->replaceEntireScreen && !backdrop->refIndexed.empty()) {
                int x1 = std::max(rect.x, backdrop->logicalX);
                int y1 = std::max(rect.y, backdrop->logicalY);
                int x2 = std::min(rect.x + rect.w, backdrop->logicalX + backdrop->logicalW);
                int y2 = std::min(rect.y + rect.h, backdrop->logicalY + backdrop->logicalH);
                const unsigned char* surfacePixels = static_cast<const unsigned char*>(gSdlSurface->pixels);
                for (int py = y1; py < y2; ++py) {
                    const unsigned char* surfRow = surfacePixels + py * gSdlSurface->pitch;
                    const unsigned char* refRow = backdrop->refIndexed.data() + static_cast<size_t>(py - backdrop->logicalY) * static_cast<size_t>(backdrop->logicalW);
                    uint32_t* dstRow = gGlUploadStaging.data() + static_cast<size_t>(py - rect.y) * static_cast<size_t>(rect.w);
                    for (int px = x1; px < x2; ++px) {
                        if (surfRow[px] == refRow[px - backdrop->logicalX]) {
                            dstRow[px - rect.x] &= 0x00FFFFFFu;
                        }
                    }
                }
            }

            gGlPresenter.uploadSceneRect(rect.x, rect.y, rect.w, rect.h, gGlUploadStaging.data(), rect.w);
        }

        svgaDirtyRectReset(&gDirtyRect);
    }

    const unsigned char* emissiveRgb = NULL;
    int ew = 0;
    int eh = 0;
    bool hasEmissive = false;
    if (trueColorMapConsumeEmissiveHalf(&emissiveRgb, &ew, &eh, &hasEmissive)) {
        gGlPresenter.uploadEmissiveMap(ew, eh, emissiveRgb, hasEmissive);
    }
}

static void uploadDirtyRect()
{
    if (!gDirtyRect.dirty || gSdlSurface == NULL || gSdlTexture == NULL) {
        return;
    }

    int screenW = screenGetWidth();
    int screenH = screenGetHeight();

    SDL_Rect rect;
    rect.x = gDirtyRect.x;
    rect.y = gDirtyRect.y;
    rect.w = gDirtyRect.w;
    rect.h = gDirtyRect.h;

    if (gTextureScale == 2) {
        // Expand dirty rect by 1 logical pixel on each side so the 3x3 edge-aware
        // CAS kernel never leaves seams along incremental update boundaries.
        int x1 = std::max(0, rect.x - 1);
        int y1 = std::max(0, rect.y - 1);
        int x2 = std::min(screenW, rect.x + rect.w + 1);
        int y2 = std::min(screenH, rect.y + rect.h + 1);
        rect.x = x1;
        rect.y = y1;
        rect.w = x2 - x1;
        rect.h = y2 - y1;
        if (rect.w <= 0 || rect.h <= 0) {
            svgaDirtyRectReset(&gDirtyRect);
            return;
        }
    }

    SDL_Rect lockRect;
    lockRect.x = rect.x * gTextureScale;
    lockRect.y = rect.y * gTextureScale;
    lockRect.w = rect.w * gTextureScale;
    lockRect.h = rect.h * gTextureScale;

    void* dstPixels = NULL;
    int dstPitch = 0;
    if (SDL_LockTexture(gSdlTexture, &lockRect, &dstPixels, &dstPitch) == 0) {
        const uint32_t* tcPixels = (trueColorIsEnabled() && trueColorScreenHasPixels()) ? trueColorScreenGetPixels() : NULL;
        const bool directARGB8888 = (gTexturePixelFormat != NULL
            && gTexturePixelFormat->Rshift == 16
            && gTexturePixelFormat->Gshift == 8
            && gTexturePixelFormat->Bshift == 0
            && gTexturePixelFormat->Amask == 0xFF000000u);

        if (gTextureScale == 2) {
            if (tcPixels != NULL && gTexturePixelFormat != NULL) {
                trueColorBlitEnhanced2xToARGB8888(
                    static_cast<const unsigned char*>(gSdlSurface->pixels),
                    gSdlSurface->pitch,
                    tcPixels,
                    trueColorScreenGetPitch(),
                    screenW,
                    screenH,
                    rect.x,
                    rect.y,
                    rect.w,
                    rect.h,
                    gPaletteLut,
                    &gFadeTransform,
                    gSharpenStrength,
                    directARGB8888,
                    gTexturePixelFormat->Rshift,
                    gTexturePixelFormat->Gshift,
                    gTexturePixelFormat->Bshift,
                    gTexturePixelFormat->Amask,
                    static_cast<unsigned char*>(dstPixels),
                    dstPitch);
            } else {
                trueColorBlitIndexed2xToARGB8888(
                    static_cast<const unsigned char*>(gSdlSurface->pixels),
                    gSdlSurface->pitch,
                    rect.x,
                    rect.y,
                    rect.w,
                    rect.h,
                    gPaletteLut,
                    static_cast<unsigned char*>(dstPixels),
                    dstPitch);
            }
        } else if (tcPixels != NULL && gTexturePixelFormat != NULL) {
            trueColorBlitToARGB8888(
                static_cast<const unsigned char*>(gSdlSurface->pixels),
                gSdlSurface->pitch,
                tcPixels,
                trueColorScreenGetPitch(),
                rect.x,
                rect.y,
                rect.w,
                rect.h,
                gPaletteLut,
                &gFadeTransform,
                directARGB8888,
                gTexturePixelFormat->Rshift,
                gTexturePixelFormat->Gshift,
                gTexturePixelFormat->Bshift,
                gTexturePixelFormat->Amask,
                static_cast<unsigned char*>(dstPixels),
                dstPitch);
        } else {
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
        }

        // If an active HD GPU backdrop is displaying under a UI window, punch alpha=0
        // wherever the screen still matches the vanilla 8-bit backdrop so buttons,
        // text, animations, and the mouse cursor composite crisply on top of 4K art.
        const HdBackdropLayer* backdrop = hdTexturesGetActiveBackdrop();
        if (backdrop != NULL && !backdrop->replaceEntireScreen && !backdrop->refIndexed.empty() && gTexturePixelFormat != NULL) {
            const uint32_t alphaClearMask = ~gTexturePixelFormat->Amask;
            int x1 = std::max(rect.x, backdrop->logicalX);
            int y1 = std::max(rect.y, backdrop->logicalY);
            int x2 = std::min(rect.x + rect.w, backdrop->logicalX + backdrop->logicalW);
            int y2 = std::min(rect.y + rect.h, backdrop->logicalY + backdrop->logicalH);
            const unsigned char* surfacePixels = static_cast<const unsigned char*>(gSdlSurface->pixels);
            for (int py = y1; py < y2; ++py) {
                const unsigned char* surfRow = surfacePixels + py * gSdlSurface->pitch;
                const unsigned char* refRow = backdrop->refIndexed.data() + static_cast<size_t>(py - backdrop->logicalY) * static_cast<size_t>(backdrop->logicalW);
                if (gTextureScale == 2) {
                    uint32_t* dstRow0 = reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(dstPixels) + ((py - rect.y) * 2) * dstPitch);
                    uint32_t* dstRow1 = reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(dstPixels) + ((py - rect.y) * 2 + 1) * dstPitch);
                    for (int px = x1; px < x2; ++px) {
                        if (surfRow[px] == refRow[px - backdrop->logicalX]) {
                            int dx = (px - rect.x) * 2;
                            dstRow0[dx] &= alphaClearMask;
                            dstRow0[dx + 1] &= alphaClearMask;
                            dstRow1[dx] &= alphaClearMask;
                            dstRow1[dx + 1] &= alphaClearMask;
                        }
                    }
                } else {
                    uint32_t* dstRow = reinterpret_cast<uint32_t*>(static_cast<unsigned char*>(dstPixels) + (py - rect.y) * dstPitch);
                    for (int px = x1; px < x2; ++px) {
                        if (surfRow[px] == refRow[px - backdrop->logicalX]) {
                            dstRow[px - rect.x] &= alphaClearMask;
                        }
                    }
                }
            }
        }

        SDL_UnlockTexture(gSdlTexture);
        svgaDirtyRectReset(&gDirtyRect);
    }
}

void renderPresent()
{
    const bool useGl = gGlPresenter.isActive();
    if (!useGl && (gSdlRenderer == NULL || gSdlTexture == NULL)) {
        return;
    }

    int outW = 0;
    int outH = 0;
    if (useGl) {
        if (gSdlWindow == NULL) {
            return;
        }
        SDL_GL_GetDrawableSize(gSdlWindow, &outW, &outH);
        if (outW > 0 && outH > 0 && (outW != gLastOutputWidth || outH != gLastOutputHeight)) {
            gLastOutputWidth = outW;
            gLastOutputHeight = outH;
            gForcePresentFrames = 2;
        }
    } else if (SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH) == 0
        && outW > 0 && outH > 0
        && (outW != gLastOutputWidth || outH != gLastOutputHeight)) {
        handleWindowSizeChanged();
        if (gSdlRenderer == NULL || gSdlTexture == NULL) {
            return;
        }
        SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH);
    }

    const bool hadDirtyPixels = gDirtyRect.dirty;
    if (useGl) {
        uploadDirtyRectGl();
    } else {
        uploadDirtyRect();
    }

    SDL_Rect srcRect;
    getActiveSourceRect(&srcRect);

    const HdBackdropLayer* backdrop = hdTexturesGetActiveBackdrop();
    const bool srcChanged = (srcRect.x != gLastPresentedSrcRect.x
        || srcRect.y != gLastPresentedSrcRect.y
        || srcRect.w != gLastPresentedSrcRect.w
        || srcRect.h != gLastPresentedSrcRect.h);
    const bool backdropChanged = (backdrop != gLastPresentedBackdrop)
        || (backdrop != NULL
            && (backdrop->relPath != gLastPresentedBackdropPath
                || gFadeTransform.scaleR != gLastPresentedFade.scaleR
                || gFadeTransform.scaleG != gLastPresentedFade.scaleG
                || gFadeTransform.scaleB != gLastPresentedFade.scaleB
                || gFadeTransform.offsetR != gLastPresentedFade.offsetR
                || gFadeTransform.offsetG != gLastPresentedFade.offsetG
                || gFadeTransform.offsetB != gLastPresentedFade.offsetB));

    if (!hadDirtyPixels && !srcChanged && !backdropChanged && gForcePresentFrames <= 0) {
        // Nothing changed on screen: skip redundant GPU draw + compositor swap to save laptop
        // battery and sleep cleanly until the next input event (wakes in <0.1 ms on mouse/key).
        int idleWaitMs = (gRequestedFpsLimit > 0) ? std::clamp(1000 / gRequestedFpsLimit, 4, 16) : 12;
        SDL_WaitEventTimeout(NULL, idleWaitMs);
        return;
    }

    gLastPresentedSrcRect = srcRect;
    gLastPresentedBackdrop = backdrop;
    if (backdrop != NULL) {
        gLastPresentedBackdropPath = backdrop->relPath;
    } else {
        gLastPresentedBackdropPath.clear();
    }
    gLastPresentedFade = gFadeTransform;
    if (gForcePresentFrames > 0) {
        --gForcePresentFrames;
    }

    if (useGl) {
        std::string nativeBackdropPath;
        const char* backdropPathPtr = NULL;
        int bx = 0;
        int by = 0;
        int bw = 0;
        int bh = 0;
        bool replaceScreen = false;
        if (backdrop != NULL && hdTexturesResolveFile(backdrop->relPath.c_str(), &nativeBackdropPath)) {
            backdropPathPtr = nativeBackdropPath.c_str();
            bx = backdrop->logicalX;
            by = backdrop->logicalY;
            bw = backdrop->logicalW;
            bh = backdrop->logicalH;
            replaceScreen = backdrop->replaceEntireScreen;
        }
        gGlPresenter.present(
            srcRect,
            outW,
            outH,
            backdropPathPtr,
            bx,
            by,
            bw,
            bh,
            replaceScreen,
            gFadeTransform);
        return;
    }

    SvgaPresentLayout layout;
    svgaComputePresentLayout(srcRect.w, srcRect.h, outW, outH, gScaleFilter, gMaxTextureWidth, gMaxTextureHeight, &layout);

    SDL_SetRenderDrawColor(gSdlRenderer, 0, 0, 0, 255);

    SDL_Texture* hdTex = NULL;
    SDL_Rect hdDestRect = layout.destRect;
    if (backdrop != NULL) {
        hdTex = hdTexturesGetGpuTexture(gSdlRenderer, backdrop->relPath.c_str(), NULL, NULL);
        if (hdTex != NULL) {
            int mr = std::clamp(((255 * gFadeTransform.scaleR + 128) >> 8) + gFadeTransform.offsetR, 0, 255);
            int mg = std::clamp(((255 * gFadeTransform.scaleG + 128) >> 8) + gFadeTransform.offsetG, 0, 255);
            int mb = std::clamp(((255 * gFadeTransform.scaleB + 128) >> 8) + gFadeTransform.offsetB, 0, 255);
            SDL_SetTextureColorMod(hdTex, static_cast<Uint8>(mr), static_cast<Uint8>(mg), static_cast<Uint8>(mb));

            if (!backdrop->replaceEntireScreen && srcRect.w > 0 && srcRect.h > 0) {
                double sx = static_cast<double>(layout.destRect.w) / static_cast<double>(srcRect.w);
                double sy = static_cast<double>(layout.destRect.h) / static_cast<double>(srcRect.h);
                hdDestRect.x = layout.destRect.x + static_cast<int>(std::lround((backdrop->logicalX - srcRect.x) * sx));
                hdDestRect.y = layout.destRect.y + static_cast<int>(std::lround((backdrop->logicalY - srcRect.y) * sy));
                hdDestRect.w = static_cast<int>(std::lround(backdrop->logicalW * sx));
                hdDestRect.h = static_cast<int>(std::lround(backdrop->logicalH * sy));
            }

            if (backdrop->replaceEntireScreen) {
                SDL_RenderClear(gSdlRenderer);
                SDL_RenderCopy(gSdlRenderer, hdTex, NULL, &layout.destRect);
                SDL_RenderPresent(gSdlRenderer);
                return;
            }
        }
    }

    const bool blendOverlay = (hdTex != NULL && backdrop != NULL && !backdrop->refIndexed.empty());
    SDL_SetTextureBlendMode(gSdlTexture, blendOverlay ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);

    SDL_Rect texSrcRect;
    texSrcRect.x = srcRect.x * gTextureScale;
    texSrcRect.y = srcRect.y * gTextureScale;
    texSrcRect.w = srcRect.w * gTextureScale;
    texSrcRect.h = srcRect.h * gTextureScale;

    if (gTextureScale == 1 && layout.usePrescale && gRendererSupportsTarget) {
        int targetW = srcRect.w * layout.prescaleFactor;
        int targetH = srcRect.h * layout.prescaleFactor;
        ensurePrescaleTexture(targetW, targetH);
        if (gPrescaleTexture != NULL) {
            SDL_SetTextureBlendMode(gPrescaleTexture, blendOverlay ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);

            // Pass 1: crisp nearest integer prescale into offscreen GPU target.
            SDL_SetRenderTarget(gSdlRenderer, gPrescaleTexture);
            if (blendOverlay) {
                SDL_SetRenderDrawColor(gSdlRenderer, 0, 0, 0, 0);
                SDL_RenderClear(gSdlRenderer);
                SDL_SetRenderDrawColor(gSdlRenderer, 0, 0, 0, 255);
            }
            SDL_RenderCopy(gSdlRenderer, gSdlTexture, &texSrcRect, NULL);
            SDL_SetRenderTarget(gSdlRenderer, NULL);

            // Pass 2: smooth aspect-preserving linear fit to physical output (over HD backdrop if active).
            SDL_RenderClear(gSdlRenderer);
            if (blendOverlay) {
                SDL_RenderCopy(gSdlRenderer, hdTex, NULL, &hdDestRect);
            }
            SDL_RenderCopy(gSdlRenderer, gPrescaleTexture, NULL, &layout.destRect);
            SDL_RenderPresent(gSdlRenderer);
            return;
        }
    }

    SDL_RenderClear(gSdlRenderer);
    if (blendOverlay) {
        SDL_RenderCopy(gSdlRenderer, hdTex, NULL, &hdDestRect);
    }
    SDL_RenderCopy(gSdlRenderer, gSdlTexture, &texSrcRect, &layout.destRect);
    SDL_RenderPresent(gSdlRenderer);
}

} // namespace fallout
