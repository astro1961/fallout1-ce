#ifndef FALLOUT_PLIB_GNW_HD_TEXTURES_H_
#define FALLOUT_PLIB_GNW_HD_TEXTURES_H_

#include <stddef.h>
#include <stdint.h>

#include <string>

#include <SDL.h>

#include "plib/gnw/png_decoder.h"

namespace fallout {

// Active GPU HD backdrop descriptor used by svga.cc during upload & presentation.
typedef struct HdBackdropLayer {
    std::string relPath;
    int logicalX = 0;
    int logicalY = 0;
    int logicalW = 0;
    int logicalH = 0;
    bool replaceEntireScreen = false;
    // Optional snapshot of vanilla 8-bit indexed backdrop pixels (logicalW * logicalH).
    // Pixels in gSdlSurface still equal to refIndexed become alpha=0 so the native-res
    // 32-bit GPU backdrop shines through underneath buttons, text, and mouse cursor.
    std::vector<unsigned char> refIndexed;
} HdBackdropLayer;

// Lifecycle & configuration.
void hdTexturesSetEnabled(bool enabled);
bool hdTexturesIsEnabled();
bool hdTexturesInit(const char* rootDir);
void hdTexturesExit();
void hdTexturesDestroyGpuCache();

// Fast check whether any HD PNG overrides were discovered in rootDir.
bool hdTexturesHasAnyOverrides();
size_t hdTexturesGetIndexedCount();

// Normalizes an art/relative path (e.g. "art\\tiles\\edg3000.frm" -> "art/tiles/edg3000.png").
std::string hdTexturesNormalizeRelPath(const char* rawPath);

// Resolves a relative PNG path (case-insensitive) to a native filesystem path if present.
bool hdTexturesResolveFile(const char* relPngPath, std::string* outNativePath);

// Resolves a Fallout .frm art path + optional direction/frame to a native HD PNG path.
// Checks <stem>_d<dir>_f<frame>.png -> <stem>_f<frame>.png -> <stem>.png (when dir<=0 && frame<=0).
bool hdTexturesResolveArt(const char* artPath, int direction, int frame, std::string* outNativePath);

// Loads (with LRU RAM caching & optional smooth resampling) a 32-bit RGBA PNG override
// for a Fallout art asset. Returns NULL immediately if no override exists.
const PngImage* hdTexturesGetArtRgba(const char* artPath, int direction, int frame, int targetWidth, int targetHeight);

// Blit a 32-bit RGBA HD override onto the map TrueColor framebuffer with 24-bit lighting.
void hdTexturesBlitMapRgba(
    const PngImage* img,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    int light);
void hdTexturesBlitMapRgbaIntensityMap(
    const PngImage* img,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    const int* intensityMap,
    int intensityPitch);
void hdTexturesBlitMapRgbaMasked(
    const PngImage* img,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    const unsigned char* mask,
    int maskPitch,
    int light);

// Loads (with LRU GPU texture caching) a full native-resolution SDL_Texture* for a
// relative PNG path (e.g. "art/intrface/mainmenu.png", "art/splash/splash0.png").
SDL_Texture* hdTexturesGetGpuTexture(SDL_Renderer* renderer, const char* relPngPath, int* outTexW, int* outTexH);

// Backdrop stack API (nested safely like ScopedPresentationCrop).
bool hdTexturesPushBackdrop(
    const char* relPngPath,
    int logicalX,
    int logicalY,
    int logicalW,
    int logicalH,
    const unsigned char* vanillaIndexedRef,
    bool replaceEntireScreen);
void hdTexturesPopBackdrop();
const HdBackdropLayer* hdTexturesGetActiveBackdrop();

class ScopedHdBackdrop {
public:
    ScopedHdBackdrop(
        const char* relPngPath,
        int logicalX,
        int logicalY,
        int logicalW,
        int logicalH,
        const unsigned char* vanillaIndexedRef,
        bool replaceEntireScreen = false);
    ~ScopedHdBackdrop();

    ScopedHdBackdrop(const ScopedHdBackdrop&) = delete;
    ScopedHdBackdrop& operator=(const ScopedHdBackdrop&) = delete;

    bool isActive() const { return _active; }

private:
    bool _active;
};

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_HD_TEXTURES_H_ */
