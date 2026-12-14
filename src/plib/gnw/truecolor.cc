#include "plib/gnw/truecolor.h"

#include <algorithm>
#include <cmath>
#include <stdlib.h>
#include <string.h>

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

} // namespace fallout
