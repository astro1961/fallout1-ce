#include "plib/color/color.h"

#include <math.h>
#include <string.h>

#include <algorithm>
#include <cmath>

#include "plib/gnw/input.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/truecolor.h"

namespace fallout {

static void* colorOpen(const char* filePath);
static int colorRead(void* handle, void* buffer, size_t size);
static int colorClose(void* handle);
static void* defaultMalloc(size_t size);
static void* defaultRealloc(void* ptr, size_t size);
static void defaultFree(void* ptr);
static void setIntensityTableColor(int a1);
static void setIntensityTables();
static void setMixTableColor(int a1);
static void setMixTable();
static void buildBlendTable(unsigned char* ptr, unsigned char ch);
static void rebuildColorBlendTables();
static void syncTrueColorReferencePalette();
static void maxfill();

// 0x4FE0DC
static char _aColor_cNoError[] = "color.c: No errors\n";

// 0x4FE108
static char _aColor_cColorTa[] = "color.c: color table not found\n";

// 0x4FE130
static char _aColor_cColorpa[] = "color.c: colorpalettestack overflow";

// 0x4FE158
static char aColor_cColor_0[] = "color.c: colorpalettestack underflow";

// 0x539EE0
static char* errorStr = _aColor_cNoError;

// 0x539EE4
static bool colorsInited = false;

// 0x539EE8
static double currentGamma = 1.0;

// 0x539EF0
static fade_bk_func* colorFadeBkFuncP = NULL;

// 0x539EF4
static ColorMallocFunc* mallocPtr = defaultMalloc;

// 0x539EF8
static ColorReallocFunc* reallocPtr = defaultRealloc;

// 0x539EFC
static ColorFreeFunc* freePtr = defaultFree;

// 0x539F00
static ColorNameMangleFunc* colorNameMangler = NULL;

// 0x539F04
unsigned char cmap[768] = {
    0x3F, 0x3F, 0x3F
};

// 0x673280
static ColorPaletteStackEntry* colorPaletteStack[COLOR_PALETTE_STACK_CAPACITY];

// 0x6732C0
static unsigned char systemCmap[256 * 3];

// 0x6735C0
static unsigned char currentGammaTable[64];
static unsigned char currentGammaTable8[64];

// 0x673600
static unsigned char* blendTable[256];

// 0x673A00
unsigned char mappedColor[256];

// 0x673B00
Color colorMixAddTable[256][256];

// 0x683B00
Color intensityColorTable[256][256];

// 0x693B00
Color colorMixMulTable[256][256];

// 0x6A3B00
unsigned char colorTable[32768];

// 0x6ABB00
static int tos;

// 0x6ABB58
static ColorReadFunc* readFunc;

// 0x6ABB5C
static ColorCloseFunc* closeFunc;

// 0x6ABB60
static ColorOpenFunc* openFunc;

// 0x4BFDC0
static void* colorOpen(const char* filePath)
{
    if (openFunc != NULL) {
        return openFunc(filePath);
    }

    return nullptr;
}

// 0x4BFDD8
static int colorRead(void* fd, void* buffer, size_t size)
{
    if (readFunc != NULL) {
        return readFunc(fd, buffer, size);
    }

    return -1;
}

// 0x4BFDF0
static int colorClose(void* fd)
{
    if (closeFunc != NULL) {
        return closeFunc(fd);
    }

    return -1;
}

// 0x4BFE08
void colorInitIO(ColorOpenFunc* openProc, ColorReadFunc* readProc, ColorCloseFunc* closeProc)
{
    openFunc = openProc;
    readFunc = readProc;
    closeFunc = closeProc;
}

// 0x4BFE1C
static void* defaultMalloc(size_t size)
{
    return malloc(size);
}

// 0x4BFE24
static void* defaultRealloc(void* ptr, size_t size)
{
    return realloc(ptr, size);
}

// 0x4BFE2C
static void defaultFree(void* ptr)
{
    free(ptr);
}

// 0x4BFE34
void colorSetNameMangler(ColorNameMangleFunc* c)
{
    colorNameMangler = c;
}

// 0x4BFE3C
Color colorMixAdd(Color a, Color b)
{
    return colorMixAddTable[a][b];
}

// 0x4BFE58
Color colorMixMul(Color a, Color b)
{
    return colorMixMulTable[a][b];
}

// 0x4BFE74
int calculateColor(int a1, int a2)
{
    int intensity = a1 >> 9;
    if (intensity < 0) {
        intensity = 0;
    } else if (intensity > 255) {
        intensity = 255;
    }
    return intensityColorTable[a2 & 0xFF][intensity];
}

// 0x4BFE8C
Color RGB2Color(ColorRGB c)
{
    return colorTable[c];
}

// 0x4BFEA0
int Color2RGB(int a1)
{
    int v1, v2, v3;

    v1 = cmap[3 * a1] >> 1;
    v2 = cmap[3 * a1 + 1] >> 1;
    v3 = cmap[3 * a1 + 2] >> 1;

    return (((v1 << 5) | v2) << 5) | v3;
}

// Performs animated palette transition in smooth 24-bit TrueColor precision
// paced by real wall-clock time (~360 ms) regardless of display refresh rate.
//
// 0x4BFEE0
void fadeSystemPalette(unsigned char* oldPalette, unsigned char* newPalette, int steps)
{
    if (steps <= 0 || memcmp(oldPalette, newPalette, 768) == 0) {
        setSystemPalette(newPalette);
        SDL_PumpEvents();
        renderPresent();
        return;
    }

    unsigned char oldRgb[768];
    unsigned char newRgb[768];
    for (int index = 0; index < 768; index++) {
        unsigned char oc = oldPalette[index] <= 63 ? oldPalette[index] : 63;
        unsigned char nc = newPalette[index] <= 63 ? newPalette[index] : 63;
        oldRgb[index] = currentGammaTable8[oc];
        newRgb[index] = currentGammaTable8[nc];
    }

    const uint64_t freq = SDL_GetPerformanceFrequency();
    const uint64_t durationMs = static_cast<uint64_t>(std::clamp(steps * 12, 120, 450));
    const uint64_t durationTicks = (freq > 0) ? ((freq * durationMs) / 1000u) : 0u;
    const uint64_t startTicks = SDL_GetPerformanceCounter();

    int frame = 0;
    while (durationTicks > 0) {
        sharedFpsLimiter.mark();

        uint64_t elapsed = SDL_GetPerformanceCounter() - startTicks;
        if (elapsed >= durationTicks) {
            break;
        }

        double t = static_cast<double>(elapsed) / static_cast<double>(durationTicks);
        unsigned char rgb888[768];
        for (int index = 0; index < 768; index++) {
            int o = oldRgb[index];
            int n = newRgb[index];
            rgb888[index] = static_cast<unsigned char>(o + static_cast<int>(std::lround((n - o) * t)));
        }

        if (colorFadeBkFuncP != NULL && (frame % 4 == 0)) {
            colorFadeBkFuncP();
        }

        GNW95_SetPaletteRGB888(rgb888);
        SDL_PumpEvents();
        renderPresent();
        sharedFpsLimiter.throttle();
        frame++;
    }

    setSystemPalette(newPalette);
    SDL_PumpEvents();
    renderPresent();
}

// 0x4BFF94
void colorSetFadeBkFunc(fade_bk_func* callback)
{
    colorFadeBkFuncP = callback;
}

// 0x4BFF9C
void setBlackSystemPalette()
{
    // 0x6AB934
    static unsigned char tmp[768];
    setSystemPalette(tmp);
}

// 0x4BFFA4
void setSystemPalette(unsigned char* palette)
{
    unsigned char rgb888[768];

    for (int index = 0; index < 768; index++) {
        unsigned char c = palette[index] <= 63 ? palette[index] : 63;
        rgb888[index] = currentGammaTable8[c];
        systemCmap[index] = palette[index];
    }

    GNW95_SetPaletteRGB888(rgb888);
}

// 0x4BFFE0
unsigned char* getSystemPalette()
{
    return systemCmap;
}

// 0x4BFFE8
void setSystemPaletteEntries(unsigned char* palette, int start, int end)
{
    if (start < 0 || end < start || end >= 256) {
        return;
    }

    unsigned char rgb888[768];

    int length = end - start + 1;
    for (int index = 0; index < length; index++) {
        unsigned char r = palette[index * 3];
        unsigned char g = palette[index * 3 + 1];
        unsigned char b = palette[index * 3 + 2];

        rgb888[index * 3] = currentGammaTable8[r <= 63 ? r : 63];
        rgb888[index * 3 + 1] = currentGammaTable8[g <= 63 ? g : 63];
        rgb888[index * 3 + 2] = currentGammaTable8[b <= 63 ? b : 63];

        systemCmap[start * 3 + index * 3] = r;
        systemCmap[start * 3 + index * 3 + 1] = g;
        systemCmap[start * 3 + index * 3 + 2] = b;
    }

    GNW95_SetPaletteEntriesRGB888(rgb888, start, length);
}

// 0x4C00D8
void getSystemPaletteEntry(int entry, unsigned char* r, unsigned char* g, unsigned char* b)
{
    int baseIndex;

    baseIndex = entry * 3;
    *r = systemCmap[baseIndex];
    *g = systemCmap[baseIndex + 1];
    *b = systemCmap[baseIndex + 2];
}

// 0x4C00FC
static void setIntensityTableColor(int a1)
{
    int rgb = Color2RGB(a1);
    int v1 = (rgb & 0x7C00) >> 10;
    int v2 = (rgb & 0x3E0) >> 5;
    int v3 = (rgb & 0x1F);

    int v5 = 0;

    for (int index = 0; index < 128; index++) {
        int v4 = (((v1 * v5) >> 16) << 10) | (((v2 * v5) >> 16) << 5) | ((v3 * v5) >> 16);
        intensityColorTable[a1][index] = colorTable[v4];

        int v6 = v1 + (((0x1F - v1) * v5) >> 16);
        int v7 = v2 + (((0x1F - v2) * v5) >> 16);
        int v8 = v3 + (((0x1F - v3) * v5) >> 16);

        int v9 = (v6 << 10) | (v7 << 5) | v8;
        intensityColorTable[a1][0x7F + index + 1] = colorTable[v9];

        v5 += 0x200;
    }
}

// 0x4C0204
static void setIntensityTables()
{
    for (int index = 0; index < 256; index++) {
        if (mappedColor[index] != 0) {
            setIntensityTableColor(index);
        } else {
            memset(intensityColorTable[index], 0, 256);
        }
    }
}

// 0x4C0248
static void setMixTableColor(int a1)
{
    int rgbA = Color2RGB(a1);
    int v2 = (rgbA & 0x7C00) >> 10;
    int v3 = (rgbA & 0x3E0) >> 5;
    int v4 = (rgbA & 0x1F);

    for (int i = 0; i < 256; i++) {
        if (mappedColor[a1] && mappedColor[i]) {
            int rgbI = Color2RGB(i);
            int v5 = (rgbI & 0x7C00) >> 10;
            int v6 = (rgbI & 0x3E0) >> 5;
            int v7 = (rgbI & 0x1F);

            int v8 = v2 + v5;
            int v9 = v3 + v6;
            int v10 = v4 + v7;

            int v11 = v8;

            if (v9 > v11) {
                v11 = v9;
            }

            if (v10 > v11) {
                v11 = v10;
            }

            int v12;
            if (v11 <= 0x1F) {
                int paletteIndex = (v8 << 10) | (v9 << 5) | v10;
                v12 = colorTable[paletteIndex];
            } else {
                int v13 = v11 - 0x1F;

                int v14 = v8 - v13;
                int v15 = v9 - v13;
                int v16 = v10 - v13;

                if (v14 < 0) {
                    v14 = 0;
                }

                if (v15 < 0) {
                    v15 = 0;
                }

                if (v16 < 0) {
                    v16 = 0;
                }

                int v17 = (v14 << 10) | (v15 << 5) | v16;
                int v18 = colorTable[v17];

                int v19 = (int)((((double)v11 + (-31.0)) * 0.0078125 + 1.0) * 65536.0);
                v12 = calculateColor(v19, v18);
            }

            colorMixAddTable[a1][i] = v12;

            int v26 = (v2 * v5) >> 5;
            int v27 = (v3 * v6) >> 5;
            int v28 = (v4 * v7) >> 5;

            int v29 = (v26 << 10) | (v27 << 5) | v28;
            colorMixMulTable[a1][i] = colorTable[v29];
        } else {
            if (mappedColor[i]) {
                colorMixAddTable[a1][i] = i;
                colorMixMulTable[a1][i] = i;
            } else {
                colorMixAddTable[a1][i] = a1;
                colorMixMulTable[a1][i] = a1;
            }
        }
    }
}

// 0x4C0454
static void setMixTable()
{
    int i;

    for (i = 0; i < 256; i++) {
        setMixTableColor(i);
    }
}

// 0x4C046C
bool loadColorTable(const char* path)
{
    if (colorNameMangler != NULL) {
        path = colorNameMangler(path);
    }

    // NOTE: Uninline.
    void* handle = colorOpen(path);
    if (handle == nullptr) {
        errorStr = _aColor_cColorTa;
        return false;
    }

    unsigned char rawPalette[768];
    if (colorRead(handle, rawPalette, sizeof(rawPalette)) != static_cast<int>(sizeof(rawPalette))) {
        colorClose(handle);
        errorStr = _aColor_cColorTa;
        return false;
    }

    for (int index = 0; index < 256; index++) {
        unsigned char r = rawPalette[index * 3];
        unsigned char g = rawPalette[index * 3 + 1];
        unsigned char b = rawPalette[index * 3 + 2];

        if (r <= 0x3F && g <= 0x3F && b <= 0x3F) {
            mappedColor[index] = 1;
        } else {
            r = 0;
            g = 0;
            b = 0;
            mappedColor[index] = 0;
        }

        cmap[index * 3] = r;
        cmap[index * 3 + 1] = g;
        cmap[index * 3 + 2] = b;
    }

    if (colorRead(handle, colorTable, 0x8000) != 0x8000) {
        colorClose(handle);
        errorStr = _aColor_cColorTa;
        return false;
    }

    unsigned int type = 0;
    bool hasNewc = (colorRead(handle, &type, sizeof(type)) == static_cast<int>(sizeof(type))) && (type == 'NEWC');

    if (hasNewc) {
        if (colorRead(handle, intensityColorTable, 0x10000) != 0x10000
            || colorRead(handle, colorMixAddTable, 0x10000) != 0x10000
            || colorRead(handle, colorMixMulTable, 0x10000) != 0x10000) {
            setIntensityTables();
            for (int index = 0; index < 256; index++) {
                setMixTableColor(index);
            }
        }
    } else {
        setIntensityTables();

        for (int index = 0; index < 256; index++) {
            setMixTableColor(index);
        }
    }

    rebuildColorBlendTables();
    syncTrueColorReferencePalette();

    // NOTE: Uninline.
    colorClose(handle);

    return true;
}

static void syncTrueColorReferencePalette()
{
    unsigned char refRgb888[768];
    for (int index = 0; index < 768; index++) {
        unsigned char c = cmap[index] <= 63 ? cmap[index] : 63;
        refRgb888[index] = currentGammaTable8[c];
    }
    trueColorSetReferencePalette(refRgb888);
}

// 0x4C063C
char* colorError()
{
    return errorStr;
}

// 0x4C0644
void setColorPalette(unsigned char* pal)
{
    memcpy(cmap, pal, sizeof(cmap));
    memset(mappedColor, 1, sizeof(mappedColor));
    syncTrueColorReferencePalette();
}

// 0x4C0680
void setColorPaletteEntry(int entry, unsigned char r, unsigned char g, unsigned char b)
{
    int baseIndex;

    baseIndex = entry * 3;
    cmap[baseIndex] = r;
    cmap[baseIndex + 1] = g;
    cmap[baseIndex + 2] = b;
    syncTrueColorReferencePalette();
}

// 0x4C06A8
void getColorPaletteEntry(int entry, unsigned char* r, unsigned char* g, unsigned char* b)
{
    int baseIndex;

    baseIndex = entry * 3;
    *r = cmap[baseIndex];
    *g = cmap[baseIndex + 1];
    *b = cmap[baseIndex + 2];
}

// 0x4C06CC
static void buildBlendTable(unsigned char* ptr, unsigned char ch)
{
    int r, g, b;
    int i, j;
    int v12, v14, v16;

    int rgbCh = Color2RGB(ch);
    r = (rgbCh & 0x7C00) >> 10;
    g = (rgbCh & 0x3E0) >> 5;
    b = (rgbCh & 0x1F);

    for (i = 0; i < 256; i++) {
        ptr[i] = i;
    }

    ptr += 256;

    int b_1 = b;
    int v31 = 6;
    int g_1 = g;
    int r_1 = r;

    int b_2 = b_1;
    int g_2 = g_1;
    int r_2 = r_1;

    for (j = 0; j < 7; j++) {
        for (i = 0; i < 256; i++) {
            v12 = (Color2RGB(i) & 0x7C00) >> 10;
            v14 = (Color2RGB(i) & 0x3E0) >> 5;
            v16 = (Color2RGB(i) & 0x1F);
            int index = 0;
            index |= (r_2 + v12 * v31) / 7 << 10;
            index |= (g_2 + v14 * v31) / 7 << 5;
            index |= (b_2 + v16 * v31) / 7;
            ptr[i] = colorTable[index];
        }
        v31--;
        ptr += 256;
        r_2 += r_1;
        g_2 += g_1;
        b_2 += b_1;
    }

    int v18 = 0;
    for (j = 0; j < 6; j++) {
        int v20 = v18 / 7 + 0xFFFF;

        for (i = 0; i < 256; i++) {
            ptr[i] = calculateColor(v20, ch);
        }

        v18 += 0x10000;
        ptr += 256;
    }
}

// 0x4C0918
static void rebuildColorBlendTables()
{
    int i;

    for (i = 0; i < 256; i++) {
        if (blendTable[i]) {
            buildBlendTable(blendTable[i], i);
        }
    }
}

// 0x4C0948
unsigned char* getColorBlendTable(int ch)
{
    if (ch < 0 || ch >= 256) {
        return NULL;
    }

    unsigned char* ptr;

    if (blendTable[ch] == NULL) {
        ptr = (unsigned char*)mallocPtr(4100);
        if (ptr == NULL) {
            return NULL;
        }
        *(int*)ptr = 0;
        blendTable[ch] = ptr + 4;
        buildBlendTable(blendTable[ch], static_cast<unsigned char>(ch));
    }

    ptr = blendTable[ch];
    *(int*)((unsigned char*)ptr - 4) = *(int*)((unsigned char*)ptr - 4) + 1;

    return ptr;
}

// 0x4C09A8
void freeColorBlendTable(int a1)
{
    if (a1 < 0 || a1 >= 256) {
        return;
    }

    unsigned char* v2 = blendTable[a1];
    if (v2 != NULL) {
        int* count = (int*)(v2 - sizeof(int));
        *count -= 1;
        if (*count <= 0) {
            freePtr(count);
            blendTable[a1] = NULL;
        }
    }
}

// 0x4C09E0
void colorRegisterAlloc(ColorMallocFunc* mallocProc, ColorReallocFunc* reallocProc, ColorFreeFunc* freeProc)
{
    mallocPtr = mallocProc;
    reallocPtr = reallocProc;
    freePtr = freeProc;
}

// 0x4C09F4
void colorGamma(double value)
{
    currentGamma = value;

    for (int i = 0; i < 64; i++) {
        double v6 = pow(static_cast<double>(i), currentGamma);
        currentGammaTable[i] = static_cast<unsigned char>(std::clamp(v6, 0.0, 63.0));
        double v8 = std::lround(std::clamp(v6 * (255.0 / 63.0), 0.0, 255.0));
        currentGammaTable8[i] = static_cast<unsigned char>(v8);
    }

    syncTrueColorReferencePalette();
    setSystemPalette(systemCmap);
}

// 0x4C0A90
double colorGetGamma()
{
    return currentGamma;
}

// 0x4C0A98
int colorMappedColor(ColorIndex i)
{
    return mappedColor[i];
}

// 0x4C1388
static void maxfill(unsigned long* buffer, int side)
{
    unsigned long maxv;
    long i;
    unsigned long* bp;

    bp = buffer;
    maxv = side * side * side;
    for (i = maxv; i > 0; i--) {
        *bp++ = -1;
    }
}

// 0x4C13AC
bool colorPushColorPalette()
{
    if (tos >= COLOR_PALETTE_STACK_CAPACITY) {
        errorStr = _aColor_cColorpa;
        return false;
    }

    ColorPaletteStackEntry* entry = (ColorPaletteStackEntry*)malloc(sizeof(*entry));
    if (entry == NULL) {
        return false;
    }
    colorPaletteStack[tos] = entry;

    memcpy(entry->mappedColors, mappedColor, sizeof(mappedColor));
    memcpy(entry->cmap, cmap, sizeof(cmap));
    memcpy(entry->colorTable, colorTable, sizeof(colorTable));

    tos++;

    return true;
}

// 0x4C1464
bool colorPopColorPalette()
{
    if (tos == 0) {
        errorStr = aColor_cColor_0;
        return false;
    }

    tos--;

    ColorPaletteStackEntry* entry = colorPaletteStack[tos];

    memcpy(mappedColor, entry->mappedColors, sizeof(mappedColor));
    memcpy(cmap, entry->cmap, sizeof(cmap));
    memcpy(colorTable, entry->colorTable, sizeof(colorTable));

    free(entry);
    colorPaletteStack[tos] = NULL;

    setIntensityTables();

    for (int index = 0; index < 256; index++) {
        setMixTableColor(index);
    }

    rebuildColorBlendTables();
    syncTrueColorReferencePalette();

    return true;
}

// 0x4C1550
bool initColors()
{
    if (colorsInited) {
        return true;
    }

    colorsInited = true;

    colorGamma(1.0);

    if (!loadColorTable("color.pal")) {
        return false;
    }

    setSystemPalette(cmap);

    return true;
}

// 0x4C159C
void colorsClose()
{
    for (int index = 0; index < 256; index++) {
        if (blendTable[index] != NULL) {
            freePtr(blendTable[index] - sizeof(int));
            blendTable[index] = NULL;
        }
    }

    for (int index = 0; index < tos; index++) {
        free(colorPaletteStack[index]);
        colorPaletteStack[index] = NULL;
    }

    tos = 0;
    colorsInited = false;
}

// 0x4C15E8
unsigned char* getColorPalette()
{
    return cmap;
}

} // namespace fallout
