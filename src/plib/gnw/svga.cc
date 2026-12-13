#include "plib/gnw/svga.h"

#include <string.h>

#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/winmain.h"

namespace fallout {

static bool createRenderer(int width, int height);
static void destroyRenderer();
static void rebuildPaletteLut();
static void uploadDirtyRect();

// screen rect
Rect scr_size;

// 0x6ACA18
ScreenBlitFunc* scr_blit = GNW95_ShowRect;

SDL_Window* gSdlWindow = NULL;
SDL_Surface* gSdlSurface = NULL;
SDL_Renderer* gSdlRenderer = NULL;
SDL_Texture* gSdlTexture = NULL;

static SDL_PixelFormat* gTexturePixelFormat = NULL;
static SDL_Color gPaletteColors[256];
static uint32_t gPaletteLut[256];
static SvgaDirtyRect gDirtyRect;
static bool gVsyncEnabled = true;

static int gLastOutputWidth = 0;
static int gLastOutputHeight = 0;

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

static void rebuildPaletteLut()
{
    if (gTexturePixelFormat == NULL) {
        return;
    }

    for (int index = 0; index < 256; ++index) {
        const SDL_Color& c = gPaletteColors[index];
        gPaletteLut[index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
    }
}

void screenMarkDirtyRect(int x, int y, int width, int height)
{
    svgaDirtyRectAdd(&gDirtyRect, x, y, width, height, screenGetWidth(), screenGetHeight());
}

void screenMarkFullDirty()
{
    svgaDirtyRectMarkFull(&gDirtyRect, screenGetWidth(), screenGetHeight());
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

    for (int index = 0; index < count; index++) {
        SDL_Color& c = gPaletteColors[start + index];
        c.r = palette[index * 3] << 2;
        c.g = palette[index * 3 + 1] << 2;
        c.b = palette[index * 3 + 2] << 2;
        c.a = 255;
        if (gTexturePixelFormat != NULL) {
            gPaletteLut[start + index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
        }
    }

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, &gPaletteColors[start], start, count);
    }

    screenMarkFullDirty();
}

// 0x4CB568
void GNW95_SetPalette(unsigned char* palette)
{
    if (palette == NULL) {
        return;
    }

    for (int index = 0; index < 256; index++) {
        SDL_Color& c = gPaletteColors[index];
        c.r = palette[index * 3] << 2;
        c.g = palette[index * 3 + 1] << 2;
        c.b = palette[index * 3 + 2] << 2;
        c.a = 255;
        if (gTexturePixelFormat != NULL) {
            gPaletteLut[index] = SDL_MapRGBA(gTexturePixelFormat, c.r, c.g, c.b, c.a);
        }
    }

    if (gSdlSurface != NULL && gSdlSurface->format->palette != NULL) {
        SDL_SetPaletteColors(gSdlSurface->format->palette, gPaletteColors, 0, 256);
    }

    screenMarkFullDirty();
}

// 0x4CB850
void GNW95_ShowRect(unsigned char* src, unsigned int srcPitch, unsigned int a3, unsigned int srcX, unsigned int srcY, unsigned int srcWidth, unsigned int srcHeight, unsigned int destX, unsigned int destY)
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
    sharedFpsLimiter.setFps(video_options->fpsLimit > 0 ? static_cast<unsigned int>(video_options->fpsLimit) : 0);

    // Let SDL2 auto-select the best native GPU backend (OpenGL/Vulkan/Metal/D3D11)
    // unless explicitly overridden in f1_res.ini.
    if (video_options->renderer[0] != '\0') {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, video_options->renderer);
    }

    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        return false;
    }

    Uint32 windowFlags = SDL_WINDOW_ALLOW_HIGHDPI;

    if (video_options->fullscreen) {
        windowFlags |= SDL_WINDOW_FULLSCREEN;
    }

    gSdlWindow = SDL_CreateWindow(GNW95_title, SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
        video_options->width * video_options->scale,
        video_options->height * video_options->scale,
        windowFlags);
    if (gSdlWindow == NULL) {
        return false;
    }

    gSdlSurface = SDL_CreateRGBSurface(0,
        video_options->width,
        video_options->height,
        8,
        0,
        0,
        0,
        0);
    if (gSdlSurface == NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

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
    scr_size.lrx = video_options->width - 1;
    scr_size.lry = video_options->height - 1;

    if (!createRenderer(video_options->width, video_options->height)) {
        destroyRenderer();

        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;

        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;

        return false;
    }

    mouse_blit_trans = NULL;
    scr_blit = GNW95_ShowRect;
    mouse_blit = GNW95_ShowRect;

    // Pump initial compositor events (e.g. Wayland configure / HiDPI scale) and present an initial frame.
    SDL_PumpEvents();
    renderPresent();

    return true;
}

void svga_exit()
{
    destroyRenderer();

    if (gSdlSurface != NULL) {
        SDL_FreeSurface(gSdlSurface);
        gSdlSurface = NULL;
    }

    if (gSdlWindow != NULL) {
        SDL_DestroyWindow(gSdlWindow);
        gSdlWindow = NULL;
    }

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

    double scaleX = static_cast<double>(windowWidth) / static_cast<double>(logicalWidth);
    double scaleY = static_cast<double>(windowHeight) / static_cast<double>(logicalHeight);
    double scale = scaleX < scaleY ? scaleX : scaleY;
    return scale > 0.0 ? scale : 1.0;
}

static bool createRenderer(int width, int height)
{
    Uint32 rendererFlags = SDL_RENDERER_ACCELERATED;
    if (gVsyncEnabled) {
        rendererFlags |= SDL_RENDERER_PRESENTVSYNC;
    }

    gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, rendererFlags);
    if (gSdlRenderer == NULL) {
        // Fallback if accelerated/VSync renderer is unavailable (e.g. headless/software).
        gSdlRenderer = SDL_CreateRenderer(gSdlWindow, -1, 0);
    }
    if (gSdlRenderer == NULL) {
        return false;
    }

    if (SDL_RenderSetLogicalSize(gSdlRenderer, width, height) != 0) {
        return false;
    }

    // Use 32-bit ARGB8888 streaming texture to decouple classic 8-bit surface upload
    // from GPU presentation and prepare the compositor for future 32-bit HD textures.
    gSdlTexture = SDL_CreateTexture(gSdlRenderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, width, height);
    if (gSdlTexture == NULL) {
        return false;
    }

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

    SDL_GetRendererOutputSize(gSdlRenderer, &gLastOutputWidth, &gLastOutputHeight);

    return true;
}

static void destroyRenderer()
{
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
    destroyRenderer();
    createRenderer(screenGetWidth(), screenGetHeight());
}

static void uploadDirtyRect()
{
    if (!gDirtyRect.dirty || gSdlSurface == NULL || gSdlTexture == NULL) {
        return;
    }

    SDL_Rect rect;
    rect.x = gDirtyRect.x;
    rect.y = gDirtyRect.y;
    rect.w = gDirtyRect.w;
    rect.h = gDirtyRect.h;

    void* dstPixels = NULL;
    int dstPitch = 0;
    if (SDL_LockTexture(gSdlTexture, &rect, &dstPixels, &dstPitch) == 0) {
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
        SDL_UnlockTexture(gSdlTexture);
        svgaDirtyRectReset(&gDirtyRect);
    }
}

void renderPresent()
{
    if (gSdlRenderer == NULL || gSdlTexture == NULL) {
        return;
    }

    int outW = 0;
    int outH = 0;
    if (SDL_GetRendererOutputSize(gSdlRenderer, &outW, &outH) == 0
        && outW > 0 && outH > 0
        && (outW != gLastOutputWidth || outH != gLastOutputHeight)) {
        handleWindowSizeChanged();
        if (gSdlRenderer == NULL || gSdlTexture == NULL) {
            return;
        }
    }

    uploadDirtyRect();

    SDL_RenderClear(gSdlRenderer);
    SDL_RenderCopy(gSdlRenderer, gSdlTexture, NULL, NULL);
    SDL_RenderPresent(gSdlRenderer);
}

} // namespace fallout
