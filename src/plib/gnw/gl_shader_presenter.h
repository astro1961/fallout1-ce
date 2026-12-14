#ifndef FALLOUT_PLIB_GNW_GL_SHADER_PRESENTER_H_
#define FALLOUT_PLIB_GNW_GL_SHADER_PRESENTER_H_

#include <stdint.h>

#include <SDL.h>

#include "plib/gnw/svga_types.h"
#include "plib/gnw/truecolor.h"

namespace fallout {

typedef struct GlShaderParams {
    int sharpenStrength = 72;      // 0..100 (AMD FidelityFX CAS)
    bool bloomEnabled = true;      // GPU multi-pass Gaussian bloom
    bool filmicToneMap = true;     // Subtle ACES filmic tone mapping
    bool vignetteEnabled = true;   // Subtle atmospheric map vignette
    bool crtEffect = false;        // Optional retro CRT scanlines
    VideoScaleFilter scaleFilter = VIDEO_SCALE_FILTER_SHARP;
} GlShaderParams;

// Zero-dependency OpenGL 3.3 Core presentation backend loaded dynamically via
// SDL_GL_GetProcAddress (no GLEW/GLAD/libGL link required). Automatically falls
// back to SDL_Renderer in svga.cc if OpenGL 3.3 Core is unavailable.
class GlShaderPresenter {
public:
    GlShaderPresenter();
    ~GlShaderPresenter();

    GlShaderPresenter(const GlShaderPresenter&) = delete;
    GlShaderPresenter& operator=(const GlShaderPresenter&) = delete;

    // Must be called BEFORE SDL_CreateWindow when attempting GPU shader mode.
    static void configureWindowAttributes();

    bool init(SDL_Window* window, int logicalW, int logicalH, bool vsync, const GlShaderParams& params);
    void shutdown();
    bool isActive() const;
    bool isVsyncActive() const;
    int maxTextureSize() const;

    void setParams(const GlShaderParams& params);

    // Upload a dirty rectangle of the 1x logical RGBA8 scene texture.
    // Alpha encodes pixel class:
    //   255 = Map TrueColor pixel (edge-aware upscale + CAS + bloom + filmic + vignette)
    //   128 = UI / text / outline / cursor / emissive pixel (razor-sharp, zero map bleed)
    //     0 = Punched transparent pixel over active HD GPU backdrop
    void uploadSceneRect(int x, int y, int w, int h, const uint32_t* rgbaPixels, int stridePixels);

    // Upload half-resolution (logicalW/2 x logicalH/2) RGB emissive map for GPU bloom.
    void uploadEmissiveMap(int w, int h, const unsigned char* rgb24, bool hasEmissive);

    // Present the current frame to the native HiDPI OpenGL drawable.
    void present(
        const SDL_Rect& srcRect,
        int outW,
        int outH,
        const char* backdropNativePath,
        int backdropX,
        int backdropY,
        int backdropW,
        int backdropH,
        bool backdropReplaceScreen,
        const TrueColorFadeTransform& fade);

private:
    struct Impl;
    Impl* _impl;
};

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_GL_SHADER_PRESENTER_H_ */
