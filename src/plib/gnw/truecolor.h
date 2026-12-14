#ifndef FALLOUT_PLIB_GNW_TRUECOLOR_H_
#define FALLOUT_PLIB_GNW_TRUECOLOR_H_

#include <stddef.h>
#include <stdint.h>

namespace fallout {

// Affine per-channel fade/tint transform (8.8 fixed point scale + signed offset)
// automatically derived from active screen palette vs reference palette so that
// fadeSystemPalette(), black/white fades, and color flashes smoothly affect
// 32-bit TrueColor map pixels and HD textures.
typedef struct TrueColorFadeTransform {
    int scaleR = 256;
    int scaleG = 256;
    int scaleB = 256;
    int offsetR = 0;
    int offsetG = 0;
    int offsetB = 0;
    bool isIdentity = true;
} TrueColorFadeTransform;

// Global toggles (controlled via f1_res.ini).
void trueColorSetEnabled(bool enabled);
bool trueColorIsEnabled();
void trueColorSetColoredLightingEnabled(bool enabled);
bool trueColorIsColoredLightingEnabled();
void trueColorSetContactShadowsEnabled(bool enabled);
bool trueColorIsContactShadowsEnabled();
void trueColorSetEmissiveBloomEnabled(bool enabled);
bool trueColorIsEmissiveBloomEnabled();
void trueColorSetGpuBloomActive(bool active);
bool trueColorIsGpuBloomActive();

// Current RGB light tint (8.8 fixed-point; 256 = neutral white).
void trueColorSetLightTint(int tintR, int tintG, int tintB);
void trueColorResetLightTint();

// Reference 24-bit RGB palette (gamma-corrected cmap[0..255]).
void trueColorSetReferencePalette(const unsigned char* rgb888);
void trueColorGetReferenceRgb(unsigned char index, unsigned char* r, unsigned char* g, unsigned char* b);
const unsigned char* trueColorGetReferencePalette();

// Compute best-fit affine fade transform from reference palette to active screen palette.
void trueColorComputeFadeTransform(
    const unsigned char* refRgb888,
    const unsigned char* activeRgb888,
    TrueColorFadeTransform* outTransform);

// Pure 24-bit lighting and blending math (returns 0xFFRRGGBB, or 0 for palette fallback).
uint32_t trueColorApplyLight(unsigned char r, unsigned char g, unsigned char b, int light);
uint32_t trueColorApplyLightTinted(unsigned char r, unsigned char g, unsigned char b, int light, int tintR, int tintG, int tintB);
uint32_t trueColorApplyLightIndexed(unsigned char index, int light);
uint32_t trueColorApplyLightIndexedTinted(unsigned char index, int light, int tintR, int tintG, int tintB);
uint32_t trueColorScaleRgb(uint32_t rgb, int light);
uint32_t trueColorBlendMask(uint32_t fgRgb, uint32_t bgRgb, unsigned char mask);
uint32_t trueColorBlendTranslucent(uint32_t bgRgb, unsigned char tintIndex, unsigned char weight, int light);
uint32_t trueColorBlendRgba(uint32_t bgRgb, unsigned char r, unsigned char g, unsigned char b, unsigned char a, int light);
uint32_t trueColorApplyFade(uint32_t rgb, const TrueColorFadeTransform* fade);

// Map window (display_win) parallel 32-bit TrueColor framebuffer.
bool trueColorMapInit(const unsigned char* sourceBuf, int width, int height);
void trueColorMapExit();
bool trueColorMapIsTarget(const unsigned char* destBuf);
bool trueColorMapContainsPtr(const unsigned char* destPtr, int* outX, int* outY);
const unsigned char* trueColorMapGetSourceBuf();
uint32_t* trueColorMapGetPixels();
int trueColorMapGetWidth();
int trueColorMapGetHeight();
int trueColorMapGetPitch();

void trueColorMapClearRect(int x, int y, int width, int height);
void trueColorMapClearPixel(int x, int y);
void trueColorMapClearTransMask(const unsigned char* src, int srcWidth, int srcHeight, int srcPitch, int destX, int destY);
void trueColorMapScroll(int screenDx, int screenDy);
void trueColorMapDrawContactShadow(
    int centerX,
    int centerY,
    int radiusX,
    int radiusY,
    int maxDarkenAlpha,
    int clipUlx,
    int clipUly,
    int clipLrx,
    int clipLry);
void trueColorMapApplyEmissiveBloom(
    const unsigned char* indexedBuf,
    int indexedPitch,
    int x,
    int y,
    int width,
    int height,
    const unsigned char* activePaletteRgb);
bool trueColorMapConsumeEmissiveHalf(
    const unsigned char** outRgb24,
    int* outWidth,
    int* outHeight,
    bool* outHasPixels);

// Pack a 1x logical dirty rect into little-endian GL_RGBA8 (R,G,B,A bytes) for GPU shaders:
//   A = 255 for Map TrueColor pixels, A = 128 for crisp UI/text/outline/cursor pixels.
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
    int dstStridePixels);

// Screen-space parallel 32-bit TrueColor framebuffer (mirrors gSdlSurface).
bool trueColorScreenInit(int width, int height);
void trueColorScreenExit();
void trueColorShutdownWorkers();
bool trueColorScreenHasPixels();
uint32_t* trueColorScreenGetPixels();
int trueColorScreenGetWidth();
int trueColorScreenGetHeight();
int trueColorScreenGetPitch();

void trueColorScreenBlitFromMap(int srcX, int srcY, int width, int height, int destX, int destY);
void trueColorScreenClearRect(int x, int y, int width, int height);
void trueColorScreenApplyMouseMask(
    const unsigned char* shape,
    int shapePitch,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    unsigned char transColor);

// Composite 8-bit indexed surface + optional 32-bit TrueColor layer into ARGB8888 texture memory.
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
    int dstPitch);

// Crisp 2x pixel-doubling upload for 8-bit UI screens (no map TrueColor active).
void trueColorBlitIndexed2xToARGB8888(
    const unsigned char* indexedSrc,
    int indexedPitch,
    int srcX,
    int srcY,
    int width,
    int height,
    const uint32_t* paletteLut,
    unsigned char* dst,
    int dstPitch);

// 2x Super-Resolution TrueColor compositor:
// - Map TrueColor pixels (tc != 0): Edge-directed 2x interpolation (eliminates
//   pixelated shadow/penumbra gradients and diagonal jaggies) + halo-free
//   Contrast-Adaptive Sharpening (CAS, strength 0..100, disabled in smooth
//   low-contrast shadows) + subtle sub-pixel anti-banding dither.
// - UI / text / outlines / cursor / emissive pixels (tc == 0): exact crisp 2x2
//   copy from paletteLut with zero color bleed from neighboring map pixels.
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
    int dstPitch);

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_TRUECOLOR_H_ */
