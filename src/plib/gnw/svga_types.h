#ifndef FALLOUT_PLIB_GNW_SVGA_TYPES_H_
#define FALLOUT_PLIB_GNW_SVGA_TYPES_H_

namespace fallout {

// NOTE: These typedefs always appear in this order in every implementation file
// with extended debug info. However `mouse.c` does not have DirectX types
// implying it does not include `svga.h` which does so to expose primary
// DirectDraw objects.

typedef void(UpdatePaletteFunc)();
typedef void(ResetModeFunc)();
typedef int(SetModeFunc)();
typedef void(ScreenTransBlitFunc)(unsigned char* srcBuf, unsigned int srcW, unsigned int srcH, unsigned int subX, unsigned int subY, unsigned int subW, unsigned int subH, unsigned int dstX, unsigned int dstY, unsigned char trans);
typedef void(ScreenBlitFunc)(unsigned char* srcBuf, unsigned int srcW, unsigned int srcH, unsigned int subX, unsigned int subY, unsigned int subW, unsigned int subH, unsigned int dstX, unsigned int dstY);

typedef enum VideoScaleFilter {
    VIDEO_SCALE_FILTER_SHARP = 0,
    VIDEO_SCALE_FILTER_NEAREST = 1,
    VIDEO_SCALE_FILTER_LINEAR = 2,
    VIDEO_SCALE_FILTER_INTEGER = 3,
} VideoScaleFilter;

typedef struct VideoOptions {
    int width = 0;
    int height = 0;
    bool fullscreen = true;
    int scale = 0;
    bool vsync = true;
    int fpsLimit = 60;
    VideoScaleFilter scaleFilter = VIDEO_SCALE_FILTER_SHARP;
    bool trueColorLighting = true;
    bool coloredLighting = true;
    bool contactShadows = true;
    bool emissiveBloom = true;
    bool gpuShaders = true;
    bool filmicToneMap = true;
    bool vignette = true;
    bool crtEffect = false;
    bool hdTextures = true;
    bool detailEnhance = true;
    int sharpenStrength = 72;
    char renderer[32] = "";
} VideoOptions;

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_SVGA_TYPES_H_ */
