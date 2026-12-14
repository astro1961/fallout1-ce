#include "plib/gnw/truecolor.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <vector>

namespace fallout {

static bool gTrueColorEnabled = true;
static bool gColoredLightingEnabled = true;
static bool gContactShadowsEnabled = true;
static bool gEmissiveBloomEnabled = true;
static bool gGpuBloomActive = false;

// Half-resolution RGB24 emissive map populated before obj_render_post_roof when GPU bloom is active.
static std::vector<unsigned char> gMapEmissiveHalfRgb;
static int gMapEmissiveHalfW = 0;
static int gMapEmissiveHalfH = 0;
static bool gMapEmissiveDirty = false;
static bool gMapEmissiveHasPixels = false;

// Active per-channel light tint (8.8 fixed point; 256 = neutral).
static int gLightTintR = 256;
static int gLightTintG = 256;
static int gLightTintB = 256;
static bool gHasActiveLightTint = false;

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

void trueColorSetColoredLightingEnabled(bool enabled)
{
    gColoredLightingEnabled = enabled;
    if (!enabled) {
        gLightTintR = 256;
        gLightTintG = 256;
        gLightTintB = 256;
        gHasActiveLightTint = false;
    }
}

bool trueColorIsColoredLightingEnabled()
{
    return gColoredLightingEnabled;
}

void trueColorSetContactShadowsEnabled(bool enabled)
{
    gContactShadowsEnabled = enabled;
}

bool trueColorIsContactShadowsEnabled()
{
    return gContactShadowsEnabled;
}

void trueColorSetEmissiveBloomEnabled(bool enabled)
{
    gEmissiveBloomEnabled = enabled;
}

bool trueColorIsEmissiveBloomEnabled()
{
    return gEmissiveBloomEnabled;
}

void trueColorSetGpuBloomActive(bool active)
{
    gGpuBloomActive = active;
    if (active) {
        gMapEmissiveDirty = true;
    }
}

bool trueColorIsGpuBloomActive()
{
    return gGpuBloomActive;
}

void trueColorSetLightTint(int tintR, int tintG, int tintB)
{
    if (!gColoredLightingEnabled) {
        gLightTintR = 256;
        gLightTintG = 256;
        gLightTintB = 256;
        gHasActiveLightTint = false;
        return;
    }

    gLightTintR = std::clamp(tintR, 64, 384);
    gLightTintG = std::clamp(tintG, 64, 384);
    gLightTintB = std::clamp(tintB, 64, 384);
    gHasActiveLightTint = (gLightTintR != 256 || gLightTintG != 256 || gLightTintB != 256);
}

void trueColorResetLightTint()
{
    gLightTintR = 256;
    gLightTintG = 256;
    gLightTintB = 256;
    gHasActiveLightTint = false;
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

static inline unsigned int applyChannelLight(unsigned char c, int channelLight)
{
    if (channelLight <= 0) {
        return 0u;
    }

    if (channelLight <= 0x10000) {
        return (static_cast<unsigned int>(c) * static_cast<unsigned int>(channelLight) + 0x8000u) >> 16;
    }

    if (channelLight > 0x20000) {
        channelLight = 0x20000;
    }

    unsigned int boost = static_cast<unsigned int>(channelLight - 0x10000);
    return static_cast<unsigned int>(c) + (((255u - static_cast<unsigned int>(c)) * boost + 0x8000u) >> 16);
}

uint32_t trueColorApplyLightTinted(unsigned char r, unsigned char g, unsigned char b, int light, int tintR, int tintG, int tintB)
{
    if (light <= 0) {
        return 0xFF000000u;
    }

    if (!gColoredLightingEnabled || (tintR == 256 && tintG == 256 && tintB == 256)) {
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

    int clampedLight = light > 0x20000 ? 0x20000 : light;
    int lightR = (clampedLight * std::clamp(tintR, 64, 384) + 128) >> 8;
    int lightG = (clampedLight * std::clamp(tintG, 64, 384) + 128) >> 8;
    int lightB = (clampedLight * std::clamp(tintB, 64, 384) + 128) >> 8;

    unsigned int outR = applyChannelLight(r, lightR);
    unsigned int outG = applyChannelLight(g, lightG);
    unsigned int outB = applyChannelLight(b, lightB);
    return 0xFF000000u | (outR << 16) | (outG << 8) | outB;
}

uint32_t trueColorApplyLight(unsigned char r, unsigned char g, unsigned char b, int light)
{
    if (gColoredLightingEnabled && gHasActiveLightTint) {
        return trueColorApplyLightTinted(r, g, b, light, gLightTintR, gLightTintG, gLightTintB);
    }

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

uint32_t trueColorApplyLightIndexedTinted(unsigned char index, int light, int tintR, int tintG, int tintB)
{
    if (index == 0 || index >= 0xE5 || !gRefPaletteInitialized) {
        return 0;
    }

    int base = static_cast<int>(index) * 3;
    return trueColorApplyLightTinted(
        gRefPaletteRgb[base],
        gRefPaletteRgb[base + 1],
        gRefPaletteRgb[base + 2],
        light,
        tintR,
        tintG,
        tintB);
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
    gMapEmissiveHalfW = std::max(1, (width + 1) / 2);
    gMapEmissiveHalfH = std::max(1, (height + 1) / 2);
    gMapEmissiveHalfRgb.assign(static_cast<size_t>(gMapEmissiveHalfW) * static_cast<size_t>(gMapEmissiveHalfH) * 3u, 0);
    gMapEmissiveDirty = true;
    gMapEmissiveHasPixels = false;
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
    gMapEmissiveHalfRgb.clear();
    gMapEmissiveHalfW = 0;
    gMapEmissiveHalfH = 0;
    gMapEmissiveDirty = false;
    gMapEmissiveHasPixels = false;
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

    if (gGpuBloomActive && gMapEmissiveHasPixels && !gMapEmissiveHalfRgb.empty()) {
        int hdx = screenDx / 2;
        int hdy = screenDy / 2;
        int copyW = gMapEmissiveHalfW - (hdx > 0 ? hdx : -hdx);
        int copyH = gMapEmissiveHalfH - (hdy > 0 ? hdy : -hdy);
        if (copyW <= 0 || copyH <= 0) {
            memset(gMapEmissiveHalfRgb.data(), 0, gMapEmissiveHalfRgb.size());
            gMapEmissiveHasPixels = false;
        } else {
            int srcX0 = hdx > 0 ? hdx : 0;
            int dstX0 = hdx < 0 ? -hdx : 0;
            size_t rowBytes = static_cast<size_t>(copyW) * 3u;
            int stride = gMapEmissiveHalfW * 3;
            if (hdy < 0) {
                int sy = -hdy;
                for (int y = copyH - 1; y >= 0; --y) {
                    memmove(
                        gMapEmissiveHalfRgb.data() + (y + sy) * stride + dstX0 * 3,
                        gMapEmissiveHalfRgb.data() + y * stride + srcX0 * 3,
                        rowBytes);
                }
            } else {
                int sy = hdy;
                for (int y = 0; y < copyH; ++y) {
                    memmove(
                        gMapEmissiveHalfRgb.data() + y * stride + dstX0 * 3,
                        gMapEmissiveHalfRgb.data() + (y + sy) * stride + srcX0 * 3,
                        rowBytes);
                }
            }
        }
        gMapEmissiveDirty = true;
    }
}

void trueColorMapDrawContactShadow(
    int centerX,
    int centerY,
    int radiusX,
    int radiusY,
    int maxDarkenAlpha,
    int clipUlx,
    int clipUly,
    int clipLrx,
    int clipLry)
{
    if (!gTrueColorEnabled || !gContactShadowsEnabled || gMapPixels == NULL
        || radiusX <= 0 || radiusY <= 0 || maxDarkenAlpha <= 0) {
        return;
    }

    int clampedAlpha = std::clamp(maxDarkenAlpha, 0, 140);
    int x0 = std::max(0, std::max(clipUlx, centerX - radiusX));
    int y0 = std::max(0, std::max(clipUly, centerY - radiusY));
    int x1 = std::min(gMapWidth - 1, std::min(clipLrx, centerX + radiusX));
    int y1 = std::min(gMapHeight - 1, std::min(clipLry, centerY + radiusY));
    if (x0 > x1 || y0 > y1) {
        return;
    }

    int rx2 = radiusX * radiusX;
    int ry2 = radiusY * radiusY;
    int invRx2 = (65536 + rx2 / 2) / rx2;
    int invRy2 = (65536 + ry2 / 2) / ry2;

    for (int y = y0; y <= y1; ++y) {
        int dy = y - centerY;
        int dyTerm = dy * dy * invRy2;
        if (dyTerm >= 65536) {
            continue;
        }

        uint32_t* dstRow = gMapPixels + y * gMapWidth;
        for (int x = x0; x <= x1; ++x) {
            int dx = x - centerX;
            int d2 = dx * dx * invRx2 + dyTerm;
            if (d2 >= 65536) {
                continue;
            }

            uint32_t tc = dstRow[x];
            if ((tc & 0xFF000000u) == 0u) {
                continue;
            }

            int rem = (65536 - d2) >> 8;
            int falloff = (rem * rem) >> 8;
            int darken = (falloff * clampedAlpha) >> 8;
            if (darken <= 0) {
                continue;
            }

            unsigned int scale = static_cast<unsigned int>(256 - darken);
            unsigned int r = (((tc >> 16) & 0xFFu) * scale + 128u) >> 8;
            unsigned int g = (((tc >> 8) & 0xFFu) * scale + 128u) >> 8;
            unsigned int b = ((tc & 0xFFu) * scale + 128u) >> 8;
            dstRow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

static inline bool isEmissivePaletteIndex(unsigned char idx)
{
    // 229..232: slime, 233..237: monitors, 238..247: slow/fast fire, 254: alarm bobber.
    // Excludes 248..253 (muddy shoreline water) and 255 (unused/white).
    return (idx >= 229 && idx <= 247) || idx == 254;
}

void trueColorMapApplyEmissiveBloom(
    const unsigned char* indexedBuf,
    int indexedPitch,
    int x,
    int y,
    int width,
    int height,
    const unsigned char* activePaletteRgb)
{
    if (!gTrueColorEnabled || !gEmissiveBloomEnabled || gMapPixels == NULL
        || indexedBuf == NULL || indexedPitch <= 0 || width <= 0 || height <= 0) {
        return;
    }

    const unsigned char* palRgb = activePaletteRgb != NULL ? activePaletteRgb : trueColorGetReferencePalette();
    if (palRgb == NULL) {
        return;
    }

    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(gMapWidth, x + width);
    int y1 = std::min(gMapHeight, y + height);
    if (x0 >= x1 || y0 >= y1) {
        return;
    }

    // Fast GPU-bloom capture path: populate half-resolution emissive buffer and let the
    // OpenGL multi-pass Gaussian blur shader handle bloom at native display resolution.
    if (gGpuBloomActive && !gMapEmissiveHalfRgb.empty()) {
        int hx0 = x0 >> 1;
        int hy0 = y0 >> 1;
        int hx1 = std::min(gMapEmissiveHalfW, (x1 + 1) >> 1);
        int hy1 = std::min(gMapEmissiveHalfH, (y1 + 1) >> 1);
        bool anyInRect = false;

        for (int hy = hy0; hy < hy1; ++hy) {
            int py0 = hy << 1;
            int py1 = std::min(gMapHeight, py0 + 2);
            unsigned char* outRow = gMapEmissiveHalfRgb.data() + static_cast<size_t>(hy) * static_cast<size_t>(gMapEmissiveHalfW) * 3u;
            for (int hx = hx0; hx < hx1; ++hx) {
                int px0 = hx << 1;
                int px1 = std::min(gMapWidth, px0 + 2);
                int sumR = 0;
                int sumG = 0;
                int sumB = 0;
                int count = 0;
                for (int py = py0; py < py1; ++py) {
                    const unsigned char* row = indexedBuf + py * indexedPitch;
                    for (int px = px0; px < px1; ++px) {
                        unsigned char idx = row[px];
                        if (idx >= 229 && isEmissivePaletteIndex(idx)) {
                            int base = static_cast<int>(idx) * 3;
                            int sr = static_cast<int>(palRgb[base]);
                            int sg = static_cast<int>(palRgb[base + 1]);
                            int sb = static_cast<int>(palRgb[base + 2]);
                            if (idx >= 233 && idx <= 237) {
                                int avg = (sr + sg + sb) / 3;
                                sr = (sr + avg * 2) / 3;
                                sg = (sg + avg * 2) / 3;
                                sb = (sb + avg * 2) / 3;
                            }
                            sumR += sr;
                            sumG += sg;
                            sumB += sb;
                            ++count;
                        }
                    }
                }
                int dst = hx * 3;
                if (count > 0) {
                    anyInRect = true;
                    // Boost sparse 1-2 px flames slightly so small torches produce a clean GPU glow.
                    int div = std::max(2, count);
                    outRow[dst] = static_cast<unsigned char>(std::min(255, (sumR + div / 2) / div));
                    outRow[dst + 1] = static_cast<unsigned char>(std::min(255, (sumG + div / 2) / div));
                    outRow[dst + 2] = static_cast<unsigned char>(std::min(255, (sumB + div / 2) / div));
                } else {
                    outRow[dst] = 0;
                    outRow[dst + 1] = 0;
                    outRow[dst + 2] = 0;
                }
            }
        }

        if (anyInRect) {
            gMapEmissiveHasPixels = true;
            gMapEmissiveDirty = true;
        } else if (gMapEmissiveHasPixels) {
            // Check if clearing this rect removed the last emissive pixel on screen.
            gMapEmissiveDirty = true;
            bool anyLeft = false;
            for (size_t i = 0; i < gMapEmissiveHalfRgb.size(); ++i) {
                if (gMapEmissiveHalfRgb[i] != 0) {
                    anyLeft = true;
                    break;
                }
            }
            gMapEmissiveHasPixels = anyLeft;
        }
        return;
    }

    // Expand source sampling region so glow never clips at dirty-rect edges.
    constexpr int kBloomPad = 12;
    int sx0 = std::max(0, x0 - kBloomPad);
    int sy0 = std::max(0, y0 - kBloomPad);
    int sx1 = std::min(gMapWidth, x1 + kBloomPad);
    int sy1 = std::min(gMapHeight, y1 + kBloomPad);

    int cellX0 = sx0 >> 2;
    int cellY0 = sy0 >> 2;
    int cellX1 = (sx1 + 3) >> 2;
    int cellY1 = (sy1 + 3) >> 2;
    int gw = cellX1 - cellX0;
    int gh = cellY1 - cellY0;
    if (gw <= 0 || gh <= 0) {
        return;
    }

    // Reuse static scratch buffers so bloom performs zero per-frame allocations.
    static std::vector<int> sBufA;
    static std::vector<int> sBufB;
    static std::vector<int> sCellCount;
    static std::vector<unsigned char> sRowActive;
    size_t cellTotal = static_cast<size_t>(gw) * static_cast<size_t>(gh);
    size_t needed = cellTotal * 3u;
    if (sBufA.size() < needed) {
        sBufA.resize(needed);
        sBufB.resize(needed);
    }
    if (sCellCount.size() < cellTotal) {
        sCellCount.resize(cellTotal);
    }
    if (sRowActive.size() < static_cast<size_t>(gh)) {
        sRowActive.resize(static_cast<size_t>(gh));
    }

    // Sequential row-major emissive scan for L1 cache locality; skips 99.9% of non-emissive pixels immediately.
    bool foundEmissive = false;
    bool clearedGrid = false;
    for (int py = sy0; py < sy1; ++py) {
        const unsigned char* row = indexedBuf + py * indexedPitch;
        int gy = (py >> 2) - cellY0;
        for (int px = sx0; px < sx1; ++px) {
            unsigned char idx = row[px];
            if (idx < 229) {
                continue;
            }
            if (!isEmissivePaletteIndex(idx)) {
                continue;
            }
            if (!clearedGrid) {
                memset(sBufA.data(), 0, needed * sizeof(int));
                memset(sCellCount.data(), 0, cellTotal * sizeof(int));
                clearedGrid = true;
                foundEmissive = true;
            }
            int gx = (px >> 2) - cellX0;
            size_t cellIdx = static_cast<size_t>(gy) * static_cast<size_t>(gw) + static_cast<size_t>(gx);
            int base = static_cast<int>(idx) * 3;
            int sr = static_cast<int>(palRgb[base]);
            int sg = static_cast<int>(palRgb[base + 1]);
            int sb = static_cast<int>(palRgb[base + 2]);
            if (idx >= 233 && idx <= 237) {
                // Soften cold cyan-blue CRT monitor bloom toward natural cool-white to match Fallout's warm palette.
                int avg = (sr + sg + sb) / 3;
                sr = (sr + avg * 2) / 3;
                sg = (sg + avg * 2) / 3;
                sb = (sb + avg * 2) / 3;
            }
            sBufA[cellIdx * 3u] += sr;
            sBufA[cellIdx * 3u + 1u] += sg;
            sBufA[cellIdx * 3u + 2u] += sb;
            sCellCount[cellIdx] += 1;
        }
    }

    if (!foundEmissive) {
        return;
    }

    // Normalize accumulated emissive cells.
    for (size_t c = 0; c < cellTotal; ++c) {
        int count = sCellCount[c];
        if (count > 0) {
            int divisor = std::max(6, count);
            size_t dst = c * 3u;
            sBufA[dst] = std::min(255, (sBufA[dst] + divisor / 2) / divisor);
            sBufA[dst + 1u] = std::min(255, (sBufA[dst + 1u] + divisor / 2) / divisor);
            sBufA[dst + 2u] = std::min(255, (sBufA[dst + 2u] + divisor / 2) / divisor);
        }
    }

    // Separable 5-tap Gaussian blur [1, 4, 6, 4, 1] / 16 on the 1/4-res grid (~10-12 px smooth halo).
    // Horizontal: sBufA -> sBufB
    int rowStride = gw * 3;
    for (int gy = 0; gy < gh; ++gy) {
        const int* srcRow = sBufA.data() + static_cast<size_t>(gy) * static_cast<size_t>(rowStride);
        int* dstRow = sBufB.data() + static_cast<size_t>(gy) * static_cast<size_t>(rowStride);
        for (int gx = 0; gx < gw; ++gx) {
            int xm2 = std::max(0, gx - 2) * 3;
            int xm1 = std::max(0, gx - 1) * 3;
            int x0i = gx * 3;
            int xp1 = std::min(gw - 1, gx + 1) * 3;
            int xp2 = std::min(gw - 1, gx + 2) * 3;

            dstRow[x0i] = (srcRow[xm2] + 4 * srcRow[xm1] + 6 * srcRow[x0i] + 4 * srcRow[xp1] + srcRow[xp2] + 8) >> 4;
            dstRow[x0i + 1] = (srcRow[xm2 + 1] + 4 * srcRow[xm1 + 1] + 6 * srcRow[x0i + 1] + 4 * srcRow[xp1 + 1] + srcRow[xp2 + 1] + 8) >> 4;
            dstRow[x0i + 2] = (srcRow[xm2 + 2] + 4 * srcRow[xm1 + 2] + 6 * srcRow[x0i + 2] + 4 * srcRow[xp1 + 2] + srcRow[xp2 + 2] + 8) >> 4;
        }
    }

    // Vertical: sBufB -> sBufA, tracking which blurred grid rows contain any non-zero glow.
    for (int gy = 0; gy < gh; ++gy) {
        const int* ym2 = sBufB.data() + static_cast<size_t>(std::max(0, gy - 2)) * static_cast<size_t>(rowStride);
        const int* ym1 = sBufB.data() + static_cast<size_t>(std::max(0, gy - 1)) * static_cast<size_t>(rowStride);
        const int* y0r = sBufB.data() + static_cast<size_t>(gy) * static_cast<size_t>(rowStride);
        const int* yp1 = sBufB.data() + static_cast<size_t>(std::min(gh - 1, gy + 1)) * static_cast<size_t>(rowStride);
        const int* yp2 = sBufB.data() + static_cast<size_t>(std::min(gh - 1, gy + 2)) * static_cast<size_t>(rowStride);
        int* dstRow = sBufA.data() + static_cast<size_t>(gy) * static_cast<size_t>(rowStride);

        int rowAny = 0;
        for (int k = 0; k < rowStride; ++k) {
            int val = (ym2[k] + 4 * ym1[k] + 6 * y0r[k] + 4 * yp1[k] + yp2[k] + 8) >> 4;
            dstRow[k] = val;
            rowAny |= val;
        }
        sRowActive[static_cast<size_t>(gy)] = rowAny != 0 ? 1u : 0u;
    }

    // Bilinear upsample + subtle additive glow onto TrueColor map pixels inside [x0, x1) x [y0, y1).
    // Gain = 210/256 (~0.82x) gives a rich atmospheric halo around fires, monitors, and slime without washing out detail.
    constexpr int kBloomGain = 210;

    for (int py = y0; py < y1; ++py) {
        // Map pixel center to 1/4-res cell center ((cellY0 + gy) * 4 + 1.5) in 24.8 fixed point.
        int fy = (py << 6) - (cellY0 << 8) - 96;
        int gy0 = 0;
        int wy = 0;
        if (fy > 0) {
            gy0 = fy >> 8;
            wy = fy & 255;
        }
        int gy1 = gy0 + 1;
        if (gy1 >= gh) {
            gy0 = gh - 1;
            gy1 = gh - 1;
            wy = 0;
        }

        // Skip entire scanlines where neither surrounding bloom grid row has glow.
        if (sRowActive[static_cast<size_t>(gy0)] == 0u && sRowActive[static_cast<size_t>(gy1)] == 0u) {
            continue;
        }

        int iwy = 256 - wy;
        const int* row0 = sBufA.data() + static_cast<size_t>(gy0) * static_cast<size_t>(rowStride);
        const int* row1 = sBufA.data() + static_cast<size_t>(gy1) * static_cast<size_t>(rowStride);
        uint32_t* dstRow = gMapPixels + py * gMapWidth;

        for (int px = x0; px < x1; ++px) {
            int fx = (px << 6) - (cellX0 << 8) - 96;
            int gx0 = 0;
            int wx = 0;
            if (fx > 0) {
                gx0 = fx >> 8;
                wx = fx & 255;
            }
            int gx1 = gx0 + 1;
            if (gx1 >= gw) {
                gx0 = gw - 1;
                gx1 = gw - 1;
                wx = 0;
            }

            int c0 = gx0 * 3;
            int c1 = gx1 * 3;
            if ((row0[c0] | row0[c0 + 1] | row0[c0 + 2]
                    | row0[c1] | row0[c1 + 1] | row0[c1 + 2]
                    | row1[c0] | row1[c0 + 1] | row1[c0 + 2]
                    | row1[c1] | row1[c1 + 1] | row1[c1 + 2]) == 0) {
                continue;
            }

            uint32_t tc = dstRow[px];
            if ((tc & 0xFF000000u) == 0u) {
                continue;
            }

            int iwx = 256 - wx;

            int topR = row0[c0] * iwx + row0[c1] * wx;
            int botR = row1[c0] * iwx + row1[c1] * wx;
            int glowR = (((topR * iwy + botR * wy) >> 16) * kBloomGain) >> 8;

            int topG = row0[c0 + 1] * iwx + row0[c1 + 1] * wx;
            int botG = row1[c0 + 1] * iwx + row1[c1 + 1] * wx;
            int glowG = (((topG * iwy + botG * wy) >> 16) * kBloomGain) >> 8;

            int topB = row0[c0 + 2] * iwx + row0[c1 + 2] * wx;
            int botB = row1[c0 + 2] * iwx + row1[c1 + 2] * wx;
            int glowB = (((topB * iwy + botB * wy) >> 16) * kBloomGain) >> 8;

            if ((glowR | glowG | glowB) == 0) {
                continue;
            }

            unsigned int outR = std::min(255u, ((tc >> 16) & 0xFFu) + static_cast<unsigned int>(glowR));
            unsigned int outG = std::min(255u, ((tc >> 8) & 0xFFu) + static_cast<unsigned int>(glowG));
            unsigned int outB = std::min(255u, (tc & 0xFFu) + static_cast<unsigned int>(glowB));
            dstRow[px] = 0xFF000000u | (outR << 16) | (outG << 8) | outB;
        }
    }
}

bool trueColorMapConsumeEmissiveHalf(
    const unsigned char** outRgb24,
    int* outWidth,
    int* outHeight,
    bool* outHasPixels)
{
    if (!gMapEmissiveDirty || gMapEmissiveHalfRgb.empty()) {
        if (outHasPixels != NULL) {
            *outHasPixels = gMapEmissiveHasPixels;
        }
        return false;
    }

    gMapEmissiveDirty = false;
    if (outRgb24 != NULL) *outRgb24 = gMapEmissiveHalfRgb.data();
    if (outWidth != NULL) *outWidth = gMapEmissiveHalfW;
    if (outHeight != NULL) *outHeight = gMapEmissiveHalfH;
    if (outHasPixels != NULL) *outHasPixels = gMapEmissiveHasPixels;
    return true;
}

void trueColorPackSceneRectRGBA8(
    const unsigned char* indexedSrc,
    int indexedPitch,
    const uint32_t* tcSrc,
    int tcPitch,
    int srcX,
    int srcY,
    int width,
    int height,
    const unsigned char* activePaletteRgb,
    const TrueColorFadeTransform* fade,
    uint32_t* dstRgba,
    int dstStridePixels)
{
    if (indexedSrc == NULL || activePaletteRgb == NULL || dstRgba == NULL || width <= 0 || height <= 0) {
        return;
    }

    const bool useFade = (fade != NULL && !fade->isIdentity);

    for (int y = 0; y < height; ++y) {
        const unsigned char* idxRow = indexedSrc + (srcY + y) * indexedPitch + srcX;
        const uint32_t* tcRow = (tcSrc != NULL) ? (tcSrc + (srcY + y) * tcPitch + srcX) : NULL;
        uint32_t* dstRow = dstRgba + y * dstStridePixels;

        for (int x = 0; x < width; ++x) {
            uint32_t tc = (tcRow != NULL) ? tcRow[x] : 0u;
            if ((tc & 0xFF000000u) == 0u) {
                int base = static_cast<int>(idxRow[x]) * 3;
                uint32_t r = activePaletteRgb[base];
                uint32_t g = activePaletteRgb[base + 1];
                uint32_t b = activePaletteRgb[base + 2];
                // Alpha = 128 marks crisp UI / text / outline / cursor / emissive pixels.
                dstRow[x] = 0x80000000u | (b << 16) | (g << 8) | r;
            } else {
                if (useFade) {
                    tc = trueColorApplyFade(tc, fade);
                }
                uint32_t r = (tc >> 16) & 0xFFu;
                uint32_t g = (tc >> 8) & 0xFFu;
                uint32_t b = tc & 0xFFu;
                // Alpha = 255 marks Map TrueColor pixels for edge-aware GPU upscaling + CAS + bloom.
                dstRow[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
            }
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
    trueColorShutdownWorkers();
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
            if (contrast <= 10) {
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
                    int ramp = std::min(contrast - 8, 24);
                    int casWeight = (maxCasGain * ramp) / 24;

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

namespace {

struct Enhance2xJob {
    const unsigned char* indexedSrc = NULL;
    int indexedPitch = 0;
    const uint32_t* tcSrc = NULL;
    int tcPitch = 0;
    int fullWidth = 0;
    int fullHeight = 0;
    int srcX = 0;
    int srcY = 0;
    int width = 0;
    int height = 0;
    int totalSlices = 1;
    const uint32_t* paletteLut = NULL;
    const TrueColorFadeTransform* fade = NULL;
    bool useFade = false;
    bool fastPack = false;
    int maxCasGain = 0;
    bool directARGB8888 = true;
    unsigned char rShift = 16;
    unsigned char gShift = 8;
    unsigned char bShift = 0;
    uint32_t aMask = 0xFF000000u;
    unsigned char* dst = NULL;
    int dstPitch = 0;
};

// Persistent low-power worker pool for 2x detail enhancement.
// Avoids creating/destroying OS threads on every full-screen frame while sleeping at 0% CPU when idle.
class Enhance2xWorkerPool {
public:
    ~Enhance2xWorkerPool()
    {
        shutdown();
    }

    void run(const Enhance2xJob& job)
    {
        std::unique_lock<std::mutex> lock(_mutex);
        ensureStartedLocked();
        int workerCount = static_cast<int>(_workers.size());
        if (workerCount <= 0) {
            lock.unlock();
            enhance2xRows(
                job.indexedSrc, job.indexedPitch, job.tcSrc, job.tcPitch,
                job.fullWidth, job.fullHeight, job.srcX, job.srcY, job.width,
                0, job.height, job.paletteLut, job.fade, job.useFade, job.fastPack,
                job.maxCasGain, job.directARGB8888, job.rShift, job.gShift, job.bShift,
                job.aMask, job.dst, job.dstPitch);
            return;
        }

        _job = job;
        _job.totalSlices = workerCount + 1;
        _pendingWorkers = workerCount;
        ++_generation;
        lock.unlock();
        _workCv.notify_all();

        // Main thread processes slice 0 while workers process slices 1..workerCount.
        int rowsPerSlice = (job.height + _job.totalSlices - 1) / _job.totalSlices;
        int y1 = std::min(job.height, rowsPerSlice);
        if (y1 > 0) {
            enhance2xRows(
                job.indexedSrc, job.indexedPitch, job.tcSrc, job.tcPitch,
                job.fullWidth, job.fullHeight, job.srcX, job.srcY, job.width,
                0, y1, job.paletteLut, job.fade, job.useFade, job.fastPack,
                job.maxCasGain, job.directARGB8888, job.rShift, job.gShift, job.bShift,
                job.aMask, job.dst, job.dstPitch);
        }

        lock.lock();
        _doneCv.wait(lock, [this]() { return _pendingWorkers == 0; });
    }

    void shutdown()
    {
        std::vector<std::thread> toJoin;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_workers.empty()) {
                return;
            }
            _stop = true;
            ++_generation;
            toJoin.swap(_workers);
        }
        _workCv.notify_all();
        for (std::thread& worker : toJoin) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        std::lock_guard<std::mutex> lock(_mutex);
        _stop = false;
        _pendingWorkers = 0;
    }

private:
    void ensureStartedLocked()
    {
        if (!_workers.empty() || _stop) {
            return;
        }
        unsigned int hwThreads = std::thread::hardware_concurrency();
        int desiredWorkers = (hwThreads >= 2) ? static_cast<int>(std::min(hwThreads, 4u) - 1u) : 0;
        if (desiredWorkers <= 0) {
            return;
        }
        _workers.reserve(static_cast<size_t>(desiredWorkers));
        for (int idx = 0; idx < desiredWorkers; ++idx) {
            int sliceIndex = idx + 1;
            _workers.emplace_back([this, sliceIndex]() { workerLoop(sliceIndex); });
        }
    }

    void workerLoop(int sliceIndex)
    {
        uint64_t seenGeneration = 0;
        for (;;) {
            Enhance2xJob localJob;
            {
                std::unique_lock<std::mutex> lock(_mutex);
                _workCv.wait(lock, [this, seenGeneration]() {
                    return _stop || _generation != seenGeneration;
                });
                if (_stop) {
                    return;
                }
                seenGeneration = _generation;
                localJob = _job;
            }

            int rowsPerSlice = (localJob.height + localJob.totalSlices - 1) / localJob.totalSlices;
            int y0 = sliceIndex * rowsPerSlice;
            int y1 = std::min(localJob.height, y0 + rowsPerSlice);
            if (y0 < y1) {
                enhance2xRows(
                    localJob.indexedSrc, localJob.indexedPitch, localJob.tcSrc, localJob.tcPitch,
                    localJob.fullWidth, localJob.fullHeight, localJob.srcX, localJob.srcY, localJob.width,
                    y0, y1, localJob.paletteLut, localJob.fade, localJob.useFade, localJob.fastPack,
                    localJob.maxCasGain, localJob.directARGB8888, localJob.rShift, localJob.gShift,
                    localJob.bShift, localJob.aMask, localJob.dst, localJob.dstPitch);
            }

            {
                std::lock_guard<std::mutex> lock(_mutex);
                if (--_pendingWorkers == 0) {
                    _doneCv.notify_one();
                }
            }
        }
    }

    std::mutex _mutex;
    std::condition_variable _workCv;
    std::condition_variable _doneCv;
    std::vector<std::thread> _workers;
    Enhance2xJob _job;
    uint64_t _generation = 0;
    int _pendingWorkers = 0;
    bool _stop = false;
};

Enhance2xWorkerPool& getEnhance2xPool()
{
    static Enhance2xWorkerPool pool;
    return pool;
}

} // namespace

void trueColorShutdownWorkers()
{
    getEnhance2xPool().shutdown();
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
    const int maxCasGain = (clampedSharp * 256) / 100;

    // Parallelize large full-screen uploads (>= 65K logical pixels) using persistent sleeping
    // worker threads — zero per-frame OS thread creation overhead and 0% CPU when idle.
    unsigned int hwThreads = std::thread::hardware_concurrency();
    if (width * height < 65536 || height < 32 || hwThreads < 2) {
        enhance2xRows(
            indexedSrc, indexedPitch, tcSrc, tcPitch, fullWidth, fullHeight,
            srcX, srcY, width, 0, height, paletteLut, fade, useFade, fastPack,
            maxCasGain, directARGB8888, rShift, gShift, bShift, aMask, dst, dstPitch);
        return;
    }

    Enhance2xJob job;
    job.indexedSrc = indexedSrc;
    job.indexedPitch = indexedPitch;
    job.tcSrc = tcSrc;
    job.tcPitch = tcPitch;
    job.fullWidth = fullWidth;
    job.fullHeight = fullHeight;
    job.srcX = srcX;
    job.srcY = srcY;
    job.width = width;
    job.height = height;
    job.paletteLut = paletteLut;
    job.fade = fade;
    job.useFade = useFade;
    job.fastPack = fastPack;
    job.maxCasGain = maxCasGain;
    job.directARGB8888 = directARGB8888;
    job.rShift = rShift;
    job.gShift = gShift;
    job.bShift = bShift;
    job.aMask = aMask;
    job.dst = dst;
    job.dstPitch = dstPitch;

    getEnhance2xPool().run(job);
}

} // namespace fallout
