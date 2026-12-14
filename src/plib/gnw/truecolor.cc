#include "plib/gnw/truecolor.h"

#include <algorithm>
#include <cmath>
#include <stdlib.h>
#include <string.h>
#include <thread>

namespace fallout {

static bool gTrueColorEnabled = true;

// Reference gamma-corrected 24-bit palette (cmap[0..255]).
static unsigned char gRefPaletteRgb[256 * 3];
static bool gRefPaletteInitialized = false;

// Parallel 32-bit TrueColor framebuffer for display_win (map canvas).
static const unsigned char* gMapSourceBuf = NULL;
static uint32_t* gMapPixels = NULL;
static int gMapWidth = 0;
static int gMapHeight = 0;

// Parallel 32-bit TrueColor framebuffer for screen (mirrors gSdlSurface).
static uint32_t* gScreenPixels = NULL;
static int gScreenWidth = 0;
static int gScreenHeight = 0;
static bool gScreenHasPixels = false;

static inline unsigned char clampByte(int value)
{
    if (value < 0) {
        return 0;
    }
    if (value > 255) {
        return 255;
    }
    return static_cast<unsigned char>(value);
}

void trueColorSetEnabled(bool enabled)
{
    gTrueColorEnabled = enabled;
}

bool trueColorIsEnabled()
{
    return gTrueColorEnabled;
}

void trueColorSetReferencePalette(const unsigned char* rgb888)
{
    if (rgb888 == NULL) {
        return;
    }
    memcpy(gRefPaletteRgb, rgb888, sizeof(gRefPaletteRgb));
    gRefPaletteInitialized = true;
}

void trueColorGetReferenceRgb(unsigned char index, unsigned char* r, unsigned char* g, unsigned char* b)
{
    if (!gRefPaletteInitialized) {
        if (r != NULL) *r = index;
        if (g != NULL) *g = index;
        if (b != NULL) *b = index;
        return;
    }

    int base = static_cast<int>(index) * 3;
    if (r != NULL) *r = gRefPaletteRgb[base];
    if (g != NULL) *g = gRefPaletteRgb[base + 1];
    if (b != NULL) *b = gRefPaletteRgb[base + 2];
}

const unsigned char* trueColorGetReferencePalette()
{
    return gRefPaletteInitialized ? gRefPaletteRgb : NULL;
}

static void fitChannelTransform(
    const unsigned char* refRgb888,
    const unsigned char* activeRgb888,
    int channelOffset,
    int* outScale,
    int* outOffset)
{
    // Fit active[i] ~= offset + (scale / 256) * ref[i] over non-cycled palette range [0..228].
    constexpr int kCount = 229;
    double sumX = 0.0;
    double sumY = 0.0;

    for (int i = 0; i < kCount; ++i) {
        sumX += static_cast<double>(refRgb888[i * 3 + channelOffset]);
        sumY += static_cast<double>(activeRgb888[i * 3 + channelOffset]);
    }

    double meanX = sumX / kCount;
    double meanY = sumY / kCount;

    double num = 0.0;
    double den = 0.0;
    for (int i = 0; i < kCount; ++i) {
        double dx = static_cast<double>(refRgb888[i * 3 + channelOffset]) - meanX;
        double dy = static_cast<double>(activeRgb888[i * 3 + channelOffset]) - meanY;
        num += dx * dy;
        den += dx * dx;
    }

    double scale = 1.0;
    double offset = 0.0;
    if (den > 1.0) {
        scale = num / den;
        if (scale < 0.0) {
            scale = 0.0;
        } else if (scale > 4.0) {
            scale = 4.0;
        }
        offset = meanY - scale * meanX;
    } else {
        scale = 0.0;
        offset = meanY;
    }

    *outScale = static_cast<int>(std::lround(scale * 256.0));
    *outOffset = static_cast<int>(std::lround(offset));
}

void trueColorComputeFadeTransform(
    const unsigned char* refRgb888,
    const unsigned char* activeRgb888,
    TrueColorFadeTransform* outTransform)
{
    if (outTransform == NULL) {
        return;
    }

    outTransform->scaleR = 256;
    outTransform->scaleG = 256;
    outTransform->scaleB = 256;
    outTransform->offsetR = 0;
    outTransform->offsetG = 0;
    outTransform->offsetB = 0;
    outTransform->isIdentity = true;

    if (refRgb888 == NULL || activeRgb888 == NULL) {
        return;
    }

    // Fast path: check exact identity over non-cycled indices [0..228].
    if (memcmp(refRgb888, activeRgb888, 229 * 3) == 0) {
        return;
    }

    fitChannelTransform(refRgb888, activeRgb888, 0, &outTransform->scaleR, &outTransform->offsetR);
    fitChannelTransform(refRgb888, activeRgb888, 1, &outTransform->scaleG, &outTransform->offsetG);
    fitChannelTransform(refRgb888, activeRgb888, 2, &outTransform->scaleB, &outTransform->offsetB);

    outTransform->isIdentity =
        (outTransform->scaleR == 256 && outTransform->scaleG == 256 && outTransform->scaleB == 256
            && outTransform->offsetR == 0 && outTransform->offsetG == 0 && outTransform->offsetB == 0);
}

uint32_t trueColorApplyLight(unsigned char r, unsigned char g, unsigned char b, int light)
{
    if (light <= 0) {
        return 0xFF000000u;
    }

    if (light <= 0x10000) {
        unsigned int outR = (static_cast<unsigned int>(r) * static_cast<unsigned int>(light) + 0x8000u) >> 16;
        unsigned int outG = (static_cast<unsigned int>(g) * static_cast<unsigned int>(light) + 0x8000u) >> 16;
        unsigned int outB = (static_cast<unsigned int>(b) * static_cast<unsigned int>(light) + 0x8000u) >> 16;
        return 0xFF000000u | (outR << 16) | (outG << 8) | outB;
    }

    if (light > 0x20000) {
        light = 0x20000;
    }

    unsigned int boost = static_cast<unsigned int>(light - 0x10000);
    unsigned int outR = static_cast<unsigned int>(r) + (((255u - static_cast<unsigned int>(r)) * boost + 0x8000u) >> 16);
    unsigned int outG = static_cast<unsigned int>(g) + (((255u - static_cast<unsigned int>(g)) * boost + 0x8000u) >> 16);
    unsigned int outB = static_cast<unsigned int>(b) + (((255u - static_cast<unsigned int>(b)) * boost + 0x8000u) >> 16);
    return 0xFF000000u | (outR << 16) | (outG << 8) | outB;
}

uint32_t trueColorApplyLightIndexed(unsigned char index, int light)
{
    // Index 0 is transparent; indices >= 0xE5 are emissive/palette-cycled (fire, slime, monitors)
    // and intentionally fall back to 8-bit gPaletteLut so animations keep cycling smoothly.
    if (index == 0 || index >= 0xE5 || !gRefPaletteInitialized) {
        return 0;
    }

    int base = static_cast<int>(index) * 3;
    return trueColorApplyLight(
        gRefPaletteRgb[base],
        gRefPaletteRgb[base + 1],
        gRefPaletteRgb[base + 2],
        light);
}

uint32_t trueColorScaleRgb(uint32_t rgb, int light)
{
    unsigned char r = static_cast<unsigned char>((rgb >> 16) & 0xFFu);
    unsigned char g = static_cast<unsigned char>((rgb >> 8) & 0xFFu);
    unsigned char b = static_cast<unsigned char>(rgb & 0xFFu);
    return trueColorApplyLight(r, g, b, light);
}

uint32_t trueColorBlendMask(uint32_t fgRgb, uint32_t bgRgb, unsigned char mask)
{
    if (mask == 0) {
        return fgRgb | 0xFF000000u;
    }

    unsigned int m = mask > 128 ? 128u : static_cast<unsigned int>(mask);
    unsigned int invM = 128u - m;

    unsigned int fgR = (fgRgb >> 16) & 0xFFu;
    unsigned int fgG = (fgRgb >> 8) & 0xFFu;
    unsigned int fgB = fgRgb & 0xFFu;

    unsigned int bgR = (bgRgb >> 16) & 0xFFu;
    unsigned int bgG = (bgRgb >> 8) & 0xFFu;
    unsigned int bgB = bgRgb & 0xFFu;

    unsigned int outR = (fgR * m + bgR * invM + 64u) >> 7;
    unsigned int outG = (fgG * m + bgG * invM + 64u) >> 7;
    unsigned int outB = (fgB * m + bgB * invM + 64u) >> 7;

    return 0xFF000000u | (outR << 16) | (outG << 8) | outB;
}

uint32_t trueColorBlendTranslucent(uint32_t bgRgb, unsigned char tintIndex, unsigned char weight, int light)
{
    if (!gRefPaletteInitialized) {
        return 0;
    }

    unsigned char tintR = 0;
    unsigned char tintG = 0;
    unsigned char tintB = 0;
    trueColorGetReferenceRgb(tintIndex, &tintR, &tintG, &tintB);

    unsigned char r = static_cast<unsigned char>((bgRgb >> 16) & 0xFFu);
    unsigned char g = static_cast<unsigned char>((bgRgb >> 8) & 0xFFu);
    unsigned char b = static_cast<unsigned char>(bgRgb & 0xFFu);

    if (weight == 0) {
        // Unblended background, then lit by light.
    } else if (weight <= 7) {
        unsigned int w = static_cast<unsigned int>(weight);
        unsigned int invW = 7u - w;
        r = static_cast<unsigned char>((static_cast<unsigned int>(tintR) * w + static_cast<unsigned int>(r) * invW + 3u) / 7u);
        g = static_cast<unsigned char>((static_cast<unsigned int>(tintG) * w + static_cast<unsigned int>(g) * invW + 3u) / 7u);
        b = static_cast<unsigned char>((static_cast<unsigned int>(tintB) * w + static_cast<unsigned int>(b) * invW + 3u) / 7u);
    } else {
        // Matches buildBlendTable rows 8..13: brightened tint color.
        unsigned int extraSteps = static_cast<unsigned int>(weight - 8);
        if (extraSteps > 5u) {
            extraSteps = 5u;
        }
        int boostLight = 0x10000 + static_cast<int>((extraSteps * 0x10000u) / 7u);
        uint32_t boosted = trueColorApplyLight(tintR, tintG, tintB, boostLight);
        r = static_cast<unsigned char>((boosted >> 16) & 0xFFu);
        g = static_cast<unsigned char>((boosted >> 8) & 0xFFu);
        b = static_cast<unsigned char>(boosted & 0xFFu);
    }

    return trueColorApplyLight(r, g, b, light);
}

uint32_t trueColorBlendRgba(uint32_t bgRgb, unsigned char r, unsigned char g, unsigned char b, unsigned char a, int light)
{
    if (a == 0) {
        return bgRgb;
    }

    uint32_t litFg = trueColorApplyLight(r, g, b, light);
    if (a == 255) {
        return litFg;
    }

    unsigned int alpha = static_cast<unsigned int>(a);
    unsigned int invAlpha = 255u - alpha;

    unsigned int fgR = (litFg >> 16) & 0xFFu;
    unsigned int fgG = (litFg >> 8) & 0xFFu;
    unsigned int fgB = litFg & 0xFFu;

    unsigned int bgR = (bgRgb >> 16) & 0xFFu;
    unsigned int bgG = (bgRgb >> 8) & 0xFFu;
    unsigned int bgB = bgRgb & 0xFFu;

    unsigned int outR = (fgR * alpha + bgR * invAlpha + 127u) / 255u;
    unsigned int outG = (fgG * alpha + bgG * invAlpha + 127u) / 255u;
    unsigned int outB = (fgB * alpha + bgB * invAlpha + 127u) / 255u;

    return 0xFF000000u | (outR << 16) | (outG << 8) | outB;
}

uint32_t trueColorApplyFade(uint32_t rgb, const TrueColorFadeTransform* fade)
{
    if (fade == NULL || fade->isIdentity) {
        return rgb;
    }

    int r = static_cast<int>((rgb >> 16) & 0xFFu);
    int g = static_cast<int>((rgb >> 8) & 0xFFu);
    int b = static_cast<int>(rgb & 0xFFu);

    unsigned char outR = clampByte(((r * fade->scaleR + 128) >> 8) + fade->offsetR);
    unsigned char outG = clampByte(((g * fade->scaleG + 128) >> 8) + fade->offsetG);
    unsigned char outB = clampByte(((b * fade->scaleB + 128) >> 8) + fade->offsetB);

    return (rgb & 0xFF000000u)
        | (static_cast<uint32_t>(outR) << 16)
        | (static_cast<uint32_t>(outG) << 8)
        | static_cast<uint32_t>(outB);
}

bool trueColorMapInit(const unsigned char* sourceBuf, int width, int height)
{
    trueColorMapExit();

    if (sourceBuf == NULL || width <= 0 || height <= 0) {
        return false;
    }

    size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    gMapPixels = static_cast<uint32_t*>(calloc(pixelCount, sizeof(uint32_t)));
    if (gMapPixels == NULL) {
        return false;
    }

    gMapSourceBuf = sourceBuf;
    gMapWidth = width;
    gMapHeight = height;
    return true;
}

void trueColorMapExit()
{
    if (gMapPixels != NULL) {
        free(gMapPixels);
        gMapPixels = NULL;
    }
    gMapSourceBuf = NULL;
    gMapWidth = 0;
    gMapHeight = 0;
}

bool trueColorMapIsTarget(const unsigned char* destBuf)
{
    return gTrueColorEnabled && gMapPixels != NULL && destBuf != NULL && destBuf == gMapSourceBuf;
}

bool trueColorMapContainsPtr(const unsigned char* destPtr, int* outX, int* outY)
{
    if (!gTrueColorEnabled || gMapPixels == NULL || gMapSourceBuf == NULL || destPtr == NULL) {
        return false;
    }

    if (destPtr < gMapSourceBuf) {
        return false;
    }

    size_t total = static_cast<size_t>(gMapWidth) * static_cast<size_t>(gMapHeight);
    size_t offset = static_cast<size_t>(destPtr - gMapSourceBuf);
    if (offset >= total) {
        return false;
    }

    if (outX != NULL) {
        *outX = static_cast<int>(offset % static_cast<size_t>(gMapWidth));
    }
    if (outY != NULL) {
        *outY = static_cast<int>(offset / static_cast<size_t>(gMapWidth));
    }
    return true;
}

const unsigned char* trueColorMapGetSourceBuf()
{
    return gMapSourceBuf;
}

uint32_t* trueColorMapGetPixels()
{
    return gMapPixels;
}

int trueColorMapGetWidth()
{
    return gMapWidth;
}

int trueColorMapGetHeight()
{
    return gMapHeight;
}

int trueColorMapGetPitch()
{
    return gMapWidth;
}

void trueColorMapClearRect(int x, int y, int width, int height)
{
    if (gMapPixels == NULL || width <= 0 || height <= 0) {
        return;
    }

    int x1 = std::max(0, x);
    int y1 = std::max(0, y);
    int x2 = std::min(gMapWidth, x + width);
    int y2 = std::min(gMapHeight, y + height);
    if (x1 >= x2 || y1 >= y2) {
        return;
    }

    size_t rowBytes = static_cast<size_t>(x2 - x1) * sizeof(uint32_t);
    for (int row = y1; row < y2; ++row) {
        memset(gMapPixels + row * gMapWidth + x1, 0, rowBytes);
    }
}

void trueColorMapClearPixel(int x, int y)
{
    if (gMapPixels == NULL || x < 0 || y < 0 || x >= gMapWidth || y >= gMapHeight) {
        return;
    }
    gMapPixels[y * gMapWidth + x] = 0;
}

void trueColorMapClearTransMask(const unsigned char* src, int srcWidth, int srcHeight, int srcPitch, int destX, int destY)
{
    if (!gTrueColorEnabled || gMapPixels == NULL || src == NULL || srcWidth <= 0 || srcHeight <= 0) {
        return;
    }

    for (int row = 0; row < srcHeight; ++row) {
        int dy = destY + row;
        if (dy < 0 || dy >= gMapHeight) {
            continue;
        }
        const unsigned char* srcRow = src + row * srcPitch;
        uint32_t* dstRow = gMapPixels + dy * gMapWidth;
        for (int col = 0; col < srcWidth; ++col) {
            int dx = destX + col;
            if (dx >= 0 && dx < gMapWidth && srcRow[col] != 0) {
                dstRow[dx] = 0;
            }
        }
    }
}

void trueColorMapScroll(int screenDx, int screenDy)
{
    if (gMapPixels == NULL || gMapWidth <= 0 || gMapHeight <= 0) {
        return;
    }

    int copyWidth = gMapWidth;
    int copyHeight = gMapHeight;
    if (screenDx != 0) {
        copyWidth -= (screenDx > 0 ? screenDx : -screenDx);
    }
    if (screenDy != 0) {
        copyHeight -= (screenDy > 0 ? screenDy : -screenDy);
    }
    if (copyWidth <= 0 || copyHeight <= 0) {
        memset(gMapPixels, 0, static_cast<size_t>(gMapWidth) * static_cast<size_t>(gMapHeight) * sizeof(uint32_t));
        return;
    }

    int srcStartX = screenDx > 0 ? screenDx : 0;
    int dstStartX = screenDx < 0 ? -screenDx : 0;

    if (screenDy < 0) {
        int shiftY = -screenDy;
        for (int y = copyHeight - 1; y >= 0; --y) {
            memmove(
                gMapPixels + (y + shiftY) * gMapWidth + dstStartX,
                gMapPixels + y * gMapWidth + srcStartX,
                static_cast<size_t>(copyWidth) * sizeof(uint32_t));
        }
    } else {
        int shiftY = screenDy;
        for (int y = 0; y < copyHeight; ++y) {
            memmove(
                gMapPixels + y * gMapWidth + dstStartX,
                gMapPixels + (y + shiftY) * gMapWidth + srcStartX,
                static_cast<size_t>(copyWidth) * sizeof(uint32_t));
        }
    }
}

bool trueColorScreenInit(int width, int height)
{
    trueColorScreenExit();

    if (width <= 0 || height <= 0) {
        return false;
    }

    size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    gScreenPixels = static_cast<uint32_t*>(calloc(pixelCount, sizeof(uint32_t)));
    if (gScreenPixels == NULL) {
        return false;
    }

    gScreenWidth = width;
    gScreenHeight = height;
    gScreenHasPixels = false;
    return true;
}

void trueColorScreenExit()
{
    if (gScreenPixels != NULL) {
        free(gScreenPixels);
        gScreenPixels = NULL;
    }
    gScreenWidth = 0;
    gScreenHeight = 0;
    gScreenHasPixels = false;
}

bool trueColorScreenHasPixels()
{
    return gScreenHasPixels;
}

uint32_t* trueColorScreenGetPixels()
{
    return gScreenPixels;
}

int trueColorScreenGetWidth()
{
    return gScreenWidth;
}

int trueColorScreenGetHeight()
{
    return gScreenHeight;
}

int trueColorScreenGetPitch()
{
    return gScreenWidth;
}

void trueColorScreenBlitFromMap(int srcX, int srcY, int width, int height, int destX, int destY)
{
    if (gScreenPixels == NULL || width <= 0 || height <= 0) {
        return;
    }

    if (!gTrueColorEnabled || gMapPixels == NULL) {
        trueColorScreenClearRect(destX, destY, width, height);
        return;
    }

    gScreenHasPixels = true;

    for (int row = 0; row < height; ++row) {
        int sy = srcY + row;
        int dy = destY + row;
        if (dy < 0 || dy >= gScreenHeight) {
            continue;
        }
        if (sy < 0 || sy >= gMapHeight) {
            int dx1 = std::max(0, destX);
            int dx2 = std::min(gScreenWidth, destX + width);
            if (dx1 < dx2) {
                memset(gScreenPixels + dy * gScreenWidth + dx1, 0, static_cast<size_t>(dx2 - dx1) * sizeof(uint32_t));
            }
            continue;
        }

        int sx = srcX;
        int dx = destX;
        int w = width;
        if (sx < 0) {
            w += sx;
            dx -= sx;
            sx = 0;
        }
        if (dx < 0) {
            w += dx;
            sx -= dx;
            dx = 0;
        }
        if (sx + w > gMapWidth) {
            w = gMapWidth - sx;
        }
        if (dx + w > gScreenWidth) {
            w = gScreenWidth - dx;
        }
        if (w > 0) {
            memcpy(
                gScreenPixels + dy * gScreenWidth + dx,
                gMapPixels + sy * gMapWidth + sx,
                static_cast<size_t>(w) * sizeof(uint32_t));
        }
    }
}

void trueColorScreenClearRect(int x, int y, int width, int height)
{
    if (gScreenPixels == NULL || width <= 0 || height <= 0) {
        return;
    }

    int x1 = std::max(0, x);
    int y1 = std::max(0, y);
    int x2 = std::min(gScreenWidth, x + width);
    int y2 = std::min(gScreenHeight, y + height);
    if (x1 >= x2 || y1 >= y2) {
        return;
    }

    if (x1 == 0 && y1 == 0 && x2 == gScreenWidth && y2 == gScreenHeight) {
        gScreenHasPixels = false;
    }

    size_t rowBytes = static_cast<size_t>(x2 - x1) * sizeof(uint32_t);
    for (int row = y1; row < y2; ++row) {
        memset(gScreenPixels + row * gScreenWidth + x1, 0, rowBytes);
    }
}

void trueColorScreenApplyMouseMask(
    const unsigned char* shape,
    int shapePitch,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    unsigned char transColor)
{
    if (gScreenPixels == NULL || shape == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        int dy = destY + row;
        if (dy < 0 || dy >= gScreenHeight) {
            continue;
        }
        const unsigned char* srcRow = shape + (srcY + row) * shapePitch + srcX;
        uint32_t* dstRow = gScreenPixels + dy * gScreenWidth;
        for (int col = 0; col < width; ++col) {
            int dx = destX + col;
            if (dx >= 0 && dx < gScreenWidth && srcRow[col] != transColor) {
                dstRow[dx] = 0;
            }
        }
    }
}

void trueColorBlitToARGB8888(
    const unsigned char* indexedSrc,
    int indexedPitch,
    const uint32_t* tcSrc,
    int tcPitch,
    int srcX,
    int srcY,
    int width,
    int height,
    const uint32_t* paletteLut,
    const TrueColorFadeTransform* fade,
    bool directARGB8888,
    unsigned char rShift,
    unsigned char gShift,
    unsigned char bShift,
    uint32_t aMask,
    unsigned char* dst,
    int dstPitch)
{
    if (indexedSrc == NULL || dst == NULL || paletteLut == NULL || width <= 0 || height <= 0) {
        return;
    }

    const bool useFade = (fade != NULL && !fade->isIdentity);

    for (int y = 0; y < height; ++y) {
        const unsigned char* idxRow = indexedSrc + (srcY + y) * indexedPitch + srcX;
        const uint32_t* tcRow = (tcSrc != NULL) ? (tcSrc + (srcY + y) * tcPitch + srcX) : NULL;
        uint32_t* dstRow = reinterpret_cast<uint32_t*>(dst + y * dstPitch);

        for (int x = 0; x < width; ++x) {
            uint32_t tc = (tcRow != NULL) ? tcRow[x] : 0u;
            if ((tc & 0xFF000000u) == 0u) {
                dstRow[x] = paletteLut[idxRow[x]];
            } else {
                if (useFade) {
                    tc = trueColorApplyFade(tc, fade);
                }
                if (directARGB8888) {
                    dstRow[x] = tc;
                } else {
                    uint32_t r = (tc >> 16) & 0xFFu;
                    uint32_t g = (tc >> 8) & 0xFFu;
                    uint32_t b = tc & 0xFFu;
                    dstRow[x] = aMask | (r << rShift) | (g << gShift) | (b << bShift);
                }
            }
        }
    }
}

void trueColorBlitIndexed2xToARGB8888(
    const unsigned char* indexedSrc,
    int indexedPitch,
    int srcX,
    int srcY,
    int width,
    int height,
    const uint32_t* paletteLut,
    unsigned char* dst,
    int dstPitch)
{
    if (indexedSrc == NULL || dst == NULL || paletteLut == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int y = 0; y < height; ++y) {
        const unsigned char* idxRow = indexedSrc + (srcY + y) * indexedPitch + srcX;
        uint32_t* dstRow0 = reinterpret_cast<uint32_t*>(dst + (y * 2) * dstPitch);
        uint32_t* dstRow1 = reinterpret_cast<uint32_t*>(dst + (y * 2 + 1) * dstPitch);
        for (int x = 0; x < width; ++x) {
            uint32_t px = paletteLut[idxRow[x]];
            int dx = x * 2;
            dstRow0[dx] = px;
            dstRow0[dx + 1] = px;
            dstRow1[dx] = px;
            dstRow1[dx + 1] = px;
        }
    }
}

static inline uint32_t pickValidTc(uint32_t neighbor, uint32_t fallback)
{
    // neighbor is either 0xFFRRGGBB (bit 31 = 1) or 0x00000000 (bit 31 = 0).
    uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(neighbor >> 31));
    return (neighbor & mask) | (fallback & ~mask);
}

static inline int approxLuma(uint32_t rgb)
{
    return (static_cast<int>((rgb >> 16) & 0xFFu) * 2
        + static_cast<int>((rgb >> 8) & 0xFFu) * 5
        + static_cast<int>(rgb & 0xFFu)) >> 3;
}

static inline uint32_t swarBlend16(uint32_t c, uint32_t h, uint32_t v, uint32_t d, uint32_t wc, uint32_t wh, uint32_t wv, uint32_t wd)
{
    uint32_t rb = (((c & 0x00FF00FFu) * wc + (h & 0x00FF00FFu) * wh + (v & 0x00FF00FFu) * wv + (d & 0x00FF00FFu) * wd + 0x00080008u) >> 4) & 0x00FF00FFu;
    uint32_t g = (((c & 0x0000FF00u) * wc + (h & 0x0000FF00u) * wh + (v & 0x0000FF00u) * wv + (d & 0x0000FF00u) * wd + 0x00000800u) >> 4) & 0x0000FF00u;
    return 0xFF000000u | rb | g;
}

static inline uint32_t swarBilinear9331(uint32_t c, uint32_t h, uint32_t v, uint32_t d)
{
    uint32_t rb = (((c & 0x00FF00FFu) * 9u + ((h & 0x00FF00FFu) + (v & 0x00FF00FFu)) * 3u + (d & 0x00FF00FFu) + 0x00080008u) >> 4) & 0x00FF00FFu;
    uint32_t g = (((c & 0x0000FF00u) * 9u + ((h & 0x0000FF00u) + (v & 0x0000FF00u)) * 3u + (d & 0x0000FF00u) + 0x00000800u) >> 4) & 0x0000FF00u;
    return 0xFF000000u | rb | g;
}

static inline uint32_t edgeBlendCornerSwar(
    uint32_t c,
    uint32_t h,
    uint32_t v,
    uint32_t d,
    int lumC,
    int lumH,
    int lumV,
    int lumD)
{
    int diffMain = lumC >= lumD ? (lumC - lumD) : (lumD - lumC);
    int diffAnti = lumH >= lumV ? (lumH - lumV) : (lumV - lumH);

    if (diffAnti + 14 < diffMain) {
        return swarBlend16(c, h, v, d, 5u, 5u, 5u, 1u);
    }
    if (diffMain + 14 < diffAnti) {
        return swarBlend16(c, h, v, d, 11u, 1u, 1u, 3u);
    }
    return swarBilinear9331(c, h, v, d);
}

static inline uint32_t swarDitherPlus1(uint32_t rgb)
{
    // Safe +1 per channel when all channels are in [2..254]; zero unpacking.
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8) & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    if ((r | g | b) <= 2u || r == 255u || g == 255u || b == 255u) {
        return rgb;
    }
    return rgb + 0x00010101u;
}

static inline uint32_t swarDitherMinus1(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFFu;
    uint32_t g = (rgb >> 8) & 0xFFu;
    uint32_t b = rgb & 0xFFu;
    if (r <= 2u || g <= 2u || b <= 2u) {
        return rgb;
    }
    return rgb - 0x00010101u;
}

static inline uint32_t applyCasClamp(
    uint32_t rgb,
    int boostR,
    int boostG,
    int boostB,
    int minR,
    int maxR,
    int minG,
    int maxG,
    int minB,
    int maxB)
{
    int r = std::clamp(static_cast<int>((rgb >> 16) & 0xFFu) + boostR, minR, maxR);
    int g = std::clamp(static_cast<int>((rgb >> 8) & 0xFFu) + boostG, minG, maxG);
    int b = std::clamp(static_cast<int>(rgb & 0xFFu) + boostB, minB, maxB);
    return 0xFF000000u | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

static inline uint32_t packFinalPixel(
    uint32_t tc,
    const TrueColorFadeTransform* fade,
    bool useFade,
    bool directARGB8888,
    unsigned char rShift,
    unsigned char gShift,
    unsigned char bShift,
    uint32_t aMask)
{
    if (useFade) {
        tc = trueColorApplyFade(tc, fade);
    }
    if (directARGB8888) {
        return tc;
    }
    uint32_t fr = (tc >> 16) & 0xFFu;
    uint32_t fg = (tc >> 8) & 0xFFu;
    uint32_t fb = tc & 0xFFu;
    return aMask | (fr << rShift) | (fg << gShift) | (fb << bShift);
}

static void enhance2xRows(
    const unsigned char* indexedSrc,
    int indexedPitch,
    const uint32_t* tcSrc,
    int tcPitch,
    int fullWidth,
    int fullHeight,
    int srcX,
    int srcY,
    int width,
    int yStart,
    int yEnd,
    const uint32_t* paletteLut,
    const TrueColorFadeTransform* fade,
    bool useFade,
    bool fastPack,
    int maxCasGain,
    bool directARGB8888,
    unsigned char rShift,
    unsigned char gShift,
    unsigned char bShift,
    uint32_t aMask,
    unsigned char* dst,
    int dstPitch)
{
    for (int y = yStart; y < yEnd; ++y) {
        const int py = srcY + y;
        const int pyPrev = (py > 0) ? (py - 1) : 0;
        const int pyNext = (py + 1 < fullHeight) ? (py + 1) : (fullHeight - 1);

        const unsigned char* idxRow = indexedSrc + py * indexedPitch + srcX;
        const uint32_t* rowPrev = tcSrc + pyPrev * tcPitch;
        const uint32_t* rowCur = tcSrc + py * tcPitch;
        const uint32_t* rowNext = tcSrc + pyNext * tcPitch;

        uint32_t* dstRow0 = reinterpret_cast<uint32_t*>(dst + (y * 2) * dstPitch);
        uint32_t* dstRow1 = reinterpret_cast<uint32_t*>(dst + (y * 2 + 1) * dstPitch);

        for (int x = 0; x < width; ++x) {
            const int px = srcX + x;
            const int dx = x * 2;
            const uint32_t c = rowCur[px];
            if ((c & 0xFF000000u) == 0u) {
                uint32_t outPx = paletteLut[idxRow[x]];
                dstRow0[dx] = outPx;
                dstRow0[dx + 1] = outPx;
                dstRow1[dx] = outPx;
                dstRow1[dx + 1] = outPx;
                continue;
            }

            const int pxL = (px > 0) ? (px - 1) : 0;
            const int pxR = (px + 1 < fullWidth) ? (px + 1) : (fullWidth - 1);

            const uint32_t n = pickValidTc(rowPrev[px], c);
            const uint32_t s = pickValidTc(rowNext[px], c);
            const uint32_t w = pickValidTc(rowCur[pxL], c);
            const uint32_t e = pickValidTc(rowCur[pxR], c);
            const uint32_t nw = pickValidTc(rowPrev[pxL], c);
            const uint32_t ne = pickValidTc(rowPrev[pxR], c);
            const uint32_t sw = pickValidTc(rowNext[pxL], c);
            const uint32_t se = pickValidTc(rowNext[pxR], c);

            if (((c ^ n) | (c ^ s) | (c ^ w) | (c ^ e) | (c ^ nw) | (c ^ ne) | (c ^ sw) | (c ^ se)) == 0u) {
                uint32_t outPx = fastPack ? c : packFinalPixel(c, fade, useFade, directARGB8888, rShift, gShift, bShift, aMask);
                dstRow0[dx] = outPx;
                dstRow0[dx + 1] = outPx;
                dstRow1[dx] = outPx;
                dstRow1[dx + 1] = outPx;
                continue;
            }

            const int lumC = approxLuma(c);
            const int lumN = approxLuma(n);
            const int lumS = approxLuma(s);
            const int lumW = approxLuma(w);
            const int lumE = approxLuma(e);

            int minLum = lumC;
            int maxLum = lumC;
            if (lumN < minLum) minLum = lumN; else if (lumN > maxLum) maxLum = lumN;
            if (lumS < minLum) minLum = lumS; else if (lumS > maxLum) maxLum = lumS;
            if (lumW < minLum) minLum = lumW; else if (lumW > maxLum) maxLum = lumW;
            if (lumE < minLum) minLum = lumE; else if (lumE > maxLum) maxLum = lumE;
            const int contrast = maxLum - minLum;

            uint32_t p00, p10, p01, p11;
            if (contrast <= 14) {
                p00 = swarBilinear9331(c, w, n, nw);
                p10 = swarBilinear9331(c, e, n, ne);
                p01 = swarBilinear9331(c, w, s, sw);
                p11 = swarBilinear9331(c, e, s, se);
                if (lumC < 140) {
                    p00 = swarDitherMinus1(p00);
                    p10 = swarDitherPlus1(p10);
                    p01 = swarDitherPlus1(p01);
                    p11 = swarDitherMinus1(p11);
                }
            } else {
                const int lumNW = approxLuma(nw);
                const int lumNE = approxLuma(ne);
                const int lumSW = approxLuma(sw);
                const int lumSE = approxLuma(se);

                p00 = edgeBlendCornerSwar(c, w, n, nw, lumC, lumW, lumN, lumNW);
                p10 = edgeBlendCornerSwar(c, e, n, ne, lumC, lumE, lumN, lumNE);
                p01 = edgeBlendCornerSwar(c, w, s, sw, lumC, lumW, lumS, lumSW);
                p11 = edgeBlendCornerSwar(c, e, s, se, lumC, lumE, lumS, lumSE);

                if (maxCasGain > 0) {
                    int ramp = std::min(contrast - 12, 32);
                    int casWeight = (maxCasGain * ramp) >> 5;

                    int cr = static_cast<int>((c >> 16) & 0xFFu), cg = static_cast<int>((c >> 8) & 0xFFu), cb = static_cast<int>(c & 0xFFu);
                    int nr = static_cast<int>((n >> 16) & 0xFFu), ng = static_cast<int>((n >> 8) & 0xFFu), nb = static_cast<int>(n & 0xFFu);
                    int sr = static_cast<int>((s >> 16) & 0xFFu), sg = static_cast<int>((s >> 8) & 0xFFu), sb = static_cast<int>(s & 0xFFu);
                    int wr = static_cast<int>((w >> 16) & 0xFFu), wg = static_cast<int>((w >> 8) & 0xFFu), wb = static_cast<int>(w & 0xFFu);
                    int er = static_cast<int>((e >> 16) & 0xFFu), eg = static_cast<int>((e >> 8) & 0xFFu), eb = static_cast<int>(e & 0xFFu);

                    int minR = std::min({ cr, nr, sr, wr, er });
                    int maxR = std::max({ cr, nr, sr, wr, er });
                    int minG = std::min({ cg, ng, sg, wg, eg });
                    int maxG = std::max({ cg, ng, sg, wg, eg });
                    int minB = std::min({ cb, nb, sb, wb, eb });
                    int maxB = std::max({ cb, nb, sb, wb, eb });

                    int boostR = ((cr - ((nr + sr + wr + er + 2) >> 2)) * casWeight) >> 8;
                    int boostG = ((cg - ((ng + sg + wg + eg + 2) >> 2)) * casWeight) >> 8;
                    int boostB = ((cb - ((nb + sb + wb + eb + 2) >> 2)) * casWeight) >> 8;

                    p00 = applyCasClamp(p00, boostR, boostG, boostB, minR, maxR, minG, maxG, minB, maxB);
                    p10 = applyCasClamp(p10, boostR, boostG, boostB, minR, maxR, minG, maxG, minB, maxB);
                    p01 = applyCasClamp(p01, boostR, boostG, boostB, minR, maxR, minG, maxG, minB, maxB);
                    p11 = applyCasClamp(p11, boostR, boostG, boostB, minR, maxR, minG, maxG, minB, maxB);
                }
            }

            if (fastPack) {
                dstRow0[dx] = p00;
                dstRow0[dx + 1] = p10;
                dstRow1[dx] = p01;
                dstRow1[dx + 1] = p11;
            } else {
                dstRow0[dx] = packFinalPixel(p00, fade, useFade, directARGB8888, rShift, gShift, bShift, aMask);
                dstRow0[dx + 1] = packFinalPixel(p10, fade, useFade, directARGB8888, rShift, gShift, bShift, aMask);
                dstRow1[dx] = packFinalPixel(p01, fade, useFade, directARGB8888, rShift, gShift, bShift, aMask);
                dstRow1[dx + 1] = packFinalPixel(p11, fade, useFade, directARGB8888, rShift, gShift, bShift, aMask);
            }
        }
    }
}

void trueColorBlitEnhanced2xToARGB8888(
    const unsigned char* indexedSrc,
    int indexedPitch,
    const uint32_t* tcSrc,
    int tcPitch,
    int fullWidth,
    int fullHeight,
    int srcX,
    int srcY,
    int width,
    int height,
    const uint32_t* paletteLut,
    const TrueColorFadeTransform* fade,
    int sharpenStrength,
    bool directARGB8888,
    unsigned char rShift,
    unsigned char gShift,
    unsigned char bShift,
    uint32_t aMask,
    unsigned char* dst,
    int dstPitch)
{
    if (indexedSrc == NULL || dst == NULL || paletteLut == NULL || width <= 0 || height <= 0) {
        return;
    }

    if (tcSrc == NULL) {
        trueColorBlitIndexed2xToARGB8888(indexedSrc, indexedPitch, srcX, srcY, width, height, paletteLut, dst, dstPitch);
        return;
    }

    const bool useFade = (fade != NULL && !fade->isIdentity);
    const bool fastPack = (!useFade && directARGB8888);
    const int clampedSharp = std::clamp(sharpenStrength, 0, 100);
    const int maxCasGain = (clampedSharp * 192) / 100;

    // Parallelize large full-screen uploads (>= 65K logical pixels) across CPU cores
    // using portable C++17 threads for effortless 120+ FPS full-screen map scrolling.
    unsigned int hwThreads = std::thread::hardware_concurrency();
    int numThreads = (width * height >= 65536 && height >= 32 && hwThreads >= 2)
        ? static_cast<int>(std::min(hwThreads, 4u))
        : 1;

    if (numThreads <= 1) {
        enhance2xRows(
            indexedSrc, indexedPitch, tcSrc, tcPitch, fullWidth, fullHeight,
            srcX, srcY, width, 0, height, paletteLut, fade, useFade, fastPack,
            maxCasGain, directARGB8888, rShift, gShift, bShift, aMask, dst, dstPitch);
        return;
    }

    std::thread workers[3];
    int rowsPerSlice = (height + numThreads - 1) / numThreads;
    int launched = 0;
    for (int t = 1; t < numThreads; ++t) {
        int y0 = t * rowsPerSlice;
        int y1 = std::min(height, y0 + rowsPerSlice);
        if (y0 >= y1) {
            break;
        }
        workers[launched++] = std::thread(
            enhance2xRows,
            indexedSrc, indexedPitch, tcSrc, tcPitch, fullWidth, fullHeight,
            srcX, srcY, width, y0, y1, paletteLut, fade, useFade, fastPack,
            maxCasGain, directARGB8888, rShift, gShift, bShift, aMask, dst, dstPitch);
    }

    enhance2xRows(
        indexedSrc, indexedPitch, tcSrc, tcPitch, fullWidth, fullHeight,
        srcX, srcY, width, 0, std::min(height, rowsPerSlice), paletteLut, fade, useFade, fastPack,
        maxCasGain, directARGB8888, rShift, gShift, bShift, aMask, dst, dstPitch);

    for (int i = 0; i < launched; ++i) {
        workers[i].join();
    }
}

} // namespace fallout
