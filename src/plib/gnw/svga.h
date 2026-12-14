#ifndef FALLOUT_PLIB_GNW_SVGA_H_
#define FALLOUT_PLIB_GNW_SVGA_H_

#include <stdint.h>

#include <SDL.h>

#include "fps_limiter.h"
#include "plib/gnw/rect.h"
#include "plib/gnw/svga_types.h"

namespace fallout {

typedef struct SvgaDirtyRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool dirty = false;
} SvgaDirtyRect;

typedef struct SvgaPresentLayout {
    SDL_Rect destRect;
    int prescaleFactor;
    bool usePrescale;
} SvgaPresentLayout;

extern Rect scr_size;
extern ScreenBlitFunc* scr_blit;

extern SDL_Window* gSdlWindow;
extern SDL_Surface* gSdlSurface;
extern SDL_Renderer* gSdlRenderer;
extern SDL_Texture* gSdlTexture;
extern FpsLimiter sharedFpsLimiter;

void svgaDirtyRectReset(SvgaDirtyRect* state);
void svgaDirtyRectAdd(SvgaDirtyRect* state, int x, int y, int w, int h, int maxW, int maxH);
void svgaDirtyRectMarkFull(SvgaDirtyRect* state, int maxW, int maxH);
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
    int* outH);
void svgaBlitIndexedTo32(const unsigned char* src, int srcPitch, int srcX, int srcY, int width, int height, const uint32_t* paletteLut, unsigned char* dst, int dstPitch);
Uint8 svgaExpandVgaChannel(unsigned char value6Bit);
int svgaComputeAutoScale(int targetW, int targetH);
void svgaResolveResolution(int reqW, int reqH, int reqScale, int displayW, int displayH, int* outLogicalW, int* outLogicalH, int* outWindowW, int* outWindowH);
void svgaComputePresentLayout(int srcW, int srcH, int outW, int outH, VideoScaleFilter filter, int maxTexW, int maxTexH, SvgaPresentLayout* layout);

void GNW95_SetPaletteEntries(unsigned char* a1, int a2, int a3);
void GNW95_SetPalette(unsigned char* palette);
void GNW95_SetPaletteEntriesRGB888(const unsigned char* rgb888, int start, int count);
void GNW95_SetPaletteRGB888(const unsigned char* rgb888);
void GNW95_ShowRect(unsigned char* src, unsigned int src_pitch, unsigned int a3, unsigned int src_x, unsigned int src_y, unsigned int src_width, unsigned int src_height, unsigned int dest_x, unsigned int dest_y);
void GNW95_ShowMouseRect(unsigned char* src, unsigned int src_pitch, unsigned int a3, unsigned int src_x, unsigned int src_y, unsigned int src_width, unsigned int src_height, unsigned int dest_x, unsigned int dest_y);

bool svga_init(VideoOptions* video_options);
void svga_exit();
int screenGetWidth();
int screenGetHeight();
void screenGetActiveBounds(Rect* outBounds);
double screenGetMouseScale();
void screenWindowToLogical(int windowX, int windowY, float* logicalX, float* logicalY);
void screenToggleFullscreen();
void screenPushPresentationCrop(int x, int y, int width, int height);
void screenPopPresentationCrop();
void screenSetPresentationCrop(int x, int y, int width, int height);
void screenClearPresentationCrop();
void screenMarkDirtyRect(int x, int y, int width, int height);
void screenMarkFullDirty();
void screenForcePresent();
const unsigned char* screenGetActivePaletteRgb();
void handleWindowSizeChanged();
void renderPresent();

class ScopedPresentationCrop {
public:
    ScopedPresentationCrop(int x, int y, int width, int height);
    ~ScopedPresentationCrop();

    ScopedPresentationCrop(const ScopedPresentationCrop&) = delete;
    ScopedPresentationCrop& operator=(const ScopedPresentationCrop&) = delete;

private:
    bool _active;
};

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_SVGA_H_ */
