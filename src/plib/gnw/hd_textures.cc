#include "plib/gnw/hd_textures.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <list>
#include <stdio.h>
#include <string.h>
#include <unordered_map>
#include <vector>

#include "plib/gnw/svga.h"
#include "plib/gnw/truecolor.h"

namespace fallout {

namespace {

constexpr size_t kMaxRamCacheBytes = 64u * 1024u * 1024u; // 64 MiB decoded RGBA cache
constexpr size_t kMaxGpuCacheBytes = 128u * 1024u * 1024u; // 128 MiB GPU texture cache
constexpr int kMaxBackdropStackDepth = 8;

struct RamCacheEntry {
    std::string key;
    PngImage image;
    size_t bytes = 0;
    bool valid = false;
};

struct GpuCacheEntry {
    std::string key;
    SDL_Texture* texture = NULL;
    int width = 0;
    int height = 0;
    size_t bytes = 0;
    bool valid = false;
};

static bool gHdEnabled = true;
static bool gHdInitialized = false;
static bool gHasAnyOverrides = false;

// Normalized lowercase relative path ("art/intrface/mainmenu.png") -> native filesystem path.
static std::unordered_map<std::string, std::string> gOverrideIndex;

// LRU cache for decoded/resampled CPU RGBA sprites & tiles.
static std::list<RamCacheEntry> gRamLru;
static std::unordered_map<std::string, std::list<RamCacheEntry>::iterator> gRamMap;
static size_t gRamCacheBytes = 0;

// LRU cache for native-resolution GPU textures (UI screens, splashes, backdrops).
static std::list<GpuCacheEntry> gGpuLru;
static std::unordered_map<std::string, std::list<GpuCacheEntry>::iterator> gGpuMap;
static size_t gGpuCacheBytes = 0;
static SDL_Renderer* gGpuCacheRenderer = NULL;

// Active backdrop stack.
static std::vector<HdBackdropLayer> gBackdropStack;

static std::string toLowerSlash(const std::string& input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        if (ch == '\\') {
            out.push_back('/');
        } else {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    // Strip leading "./" or "/" if any.
    while (out.size() >= 2 && out[0] == '.' && out[1] == '/') {
        out.erase(0, 2);
    }
    while (!out.empty() && out[0] == '/') {
        out.erase(0, 1);
    }
    return out;
}

static std::string stripExtension(const std::string& path)
{
    size_t dot = path.find_last_of('.');
    size_t slash = path.find_last_of('/');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        return path.substr(0, dot);
    }
    return path;
}

static bool endsWithPng(const std::string& lowerPath)
{
    return lowerPath.size() >= 4
        && lowerPath.compare(lowerPath.size() - 4, 4, ".png") == 0;
}

static void clearRamCache()
{
    gRamMap.clear();
    gRamLru.clear();
    gRamCacheBytes = 0;
}

static void evictRamIfNeeded(size_t incomingBytes)
{
    while (!gRamLru.empty() && gRamCacheBytes + incomingBytes > kMaxRamCacheBytes) {
        const RamCacheEntry& victim = gRamLru.back();
        gRamCacheBytes -= victim.bytes;
        gRamMap.erase(victim.key);
        gRamLru.pop_back();
    }
}

static void evictGpuIfNeeded(size_t incomingBytes)
{
    while (!gGpuLru.empty() && gGpuCacheBytes + incomingBytes > kMaxGpuCacheBytes) {
        GpuCacheEntry& victim = gGpuLru.back();
        if (victim.texture != NULL) {
            SDL_DestroyTexture(victim.texture);
            victim.texture = NULL;
        }
        gGpuCacheBytes -= victim.bytes;
        gGpuMap.erase(victim.key);
        gGpuLru.pop_back();
    }
}

} // namespace

void hdTexturesSetEnabled(bool enabled)
{
    gHdEnabled = enabled;
}

bool hdTexturesIsEnabled()
{
    return gHdEnabled;
}

std::string hdTexturesNormalizeRelPath(const char* rawPath)
{
    if (rawPath == NULL || rawPath[0] == '\0') {
        return std::string();
    }

    std::string norm = toLowerSlash(std::string(rawPath));

    // If path contains "/art/" (e.g. prefixed with cd_path_base), trim to "art/...".
    size_t artPos = norm.find("/art/");
    if (artPos != std::string::npos) {
        norm.erase(0, artPos + 1);
    }

    return norm;
}

bool hdTexturesInit(const char* rootDir)
{
    hdTexturesExit();
    gHdInitialized = true;

    if (!gHdEnabled || rootDir == NULL || rootDir[0] == '\0') {
        return false;
    }

    std::error_code ec;
    std::filesystem::path rootPath(rootDir);
    if (!std::filesystem::exists(rootPath, ec) || !std::filesystem::is_directory(rootPath, ec)) {
        return false;
    }

    std::filesystem::recursive_directory_iterator it(
        rootPath,
        std::filesystem::directory_options::skip_permission_denied,
        ec);
    std::filesystem::recursive_directory_iterator end;

    for (; !ec && it != end; it.increment(ec)) {
        std::error_code entryEc;
        if (!it->is_regular_file(entryEc) || entryEc) {
            continue;
        }

        std::filesystem::path rel = std::filesystem::relative(it->path(), rootPath, entryEc);
        if (entryEc) {
            continue;
        }

        std::string key = toLowerSlash(rel.generic_string());
        if (!endsWithPng(key)) {
            continue;
        }

        gOverrideIndex[key] = it->path().string();
    }

    gHasAnyOverrides = !gOverrideIndex.empty();
    return gHasAnyOverrides;
}

void hdTexturesDestroyGpuCache()
{
    for (GpuCacheEntry& entry : gGpuLru) {
        if (entry.texture != NULL) {
            SDL_DestroyTexture(entry.texture);
            entry.texture = NULL;
        }
    }
    gGpuMap.clear();
    gGpuLru.clear();
    gGpuCacheBytes = 0;
    gGpuCacheRenderer = NULL;
}

void hdTexturesExit()
{
    hdTexturesDestroyGpuCache();
    clearRamCache();
    gBackdropStack.clear();
    gOverrideIndex.clear();
    gHasAnyOverrides = false;
    gHdInitialized = false;
}

bool hdTexturesHasAnyOverrides()
{
    return gHdEnabled && gHasAnyOverrides;
}

size_t hdTexturesGetIndexedCount()
{
    return gOverrideIndex.size();
}

bool hdTexturesResolveFile(const char* relPngPath, std::string* outNativePath)
{
    if (!gHdEnabled || !gHasAnyOverrides || relPngPath == NULL || relPngPath[0] == '\0') {
        return false;
    }

    std::string norm = hdTexturesNormalizeRelPath(relPngPath);
    if (!endsWithPng(norm)) {
        norm = stripExtension(norm) + ".png";
    }

    auto it = gOverrideIndex.find(norm);
    if (it == gOverrideIndex.end()) {
        return false;
    }

    if (outNativePath != NULL) {
        *outNativePath = it->second;
    }
    return true;
}

bool hdTexturesResolveArt(const char* artPath, int direction, int frame, std::string* outNativePath)
{
    if (!gHdEnabled || !gHasAnyOverrides || artPath == NULL || artPath[0] == '\0') {
        return false;
    }

    std::string stem = stripExtension(hdTexturesNormalizeRelPath(artPath));
    if (stem.empty()) {
        return false;
    }

    char suffix[64];
    if (direction >= 0 && frame >= 0) {
        snprintf(suffix, sizeof(suffix), "_d%d_f%d.png", direction, frame);
        auto it = gOverrideIndex.find(stem + suffix);
        if (it != gOverrideIndex.end()) {
            if (outNativePath != NULL) *outNativePath = it->second;
            return true;
        }
    }

    if (frame >= 0) {
        snprintf(suffix, sizeof(suffix), "_f%d.png", frame);
        auto it = gOverrideIndex.find(stem + suffix);
        if (it != gOverrideIndex.end()) {
            if (outNativePath != NULL) *outNativePath = it->second;
            return true;
        }
    }

    if (direction <= 0 && frame <= 0) {
        auto it = gOverrideIndex.find(stem + ".png");
        if (it != gOverrideIndex.end()) {
            if (outNativePath != NULL) *outNativePath = it->second;
            return true;
        }
    }

    return false;
}

const PngImage* hdTexturesGetArtRgba(const char* artPath, int direction, int frame, int targetWidth, int targetHeight)
{
    if (!gHdEnabled || !gHasAnyOverrides || artPath == NULL || targetWidth <= 0 || targetHeight <= 0) {
        return NULL;
    }

    std::string nativePath;
    if (!hdTexturesResolveArt(artPath, direction, frame, &nativePath)) {
        return NULL;
    }

    char dims[48];
    snprintf(dims, sizeof(dims), "|%dx%d", targetWidth, targetHeight);
    std::string cacheKey = nativePath + dims;

    auto it = gRamMap.find(cacheKey);
    if (it != gRamMap.end()) {
        gRamLru.splice(gRamLru.begin(), gRamLru, it->second);
        return it->second->valid ? &(it->second->image) : NULL;
    }

    PngImage decoded;
    PngImage finalImg;
    bool ok = pngDecodeFile(nativePath.c_str(), &decoded)
        && pngResampleRGBA(decoded, targetWidth, targetHeight, &finalImg);

    size_t entryBytes = ok ? finalImg.rgba.size() : 0u;
    evictRamIfNeeded(entryBytes);

    RamCacheEntry entry;
    entry.key = cacheKey;
    entry.valid = ok;
    entry.bytes = entryBytes;
    if (ok) {
        entry.image = std::move(finalImg);
    }

    gRamLru.push_front(std::move(entry));
    gRamMap[cacheKey] = gRamLru.begin();
    gRamCacheBytes += entryBytes;

    return gRamLru.front().valid ? &(gRamLru.front().image) : NULL;
}

void hdTexturesBlitMapRgba(
    const PngImage* img,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    int light)
{
    uint32_t* tcPixels = trueColorMapGetPixels();
    int mapW = trueColorMapGetWidth();
    int mapH = trueColorMapGetHeight();
    int tcPitch = trueColorMapGetPitch();
    if (img == NULL || tcPixels == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        int sy = srcY + row;
        int dy = destY + row;
        if (sy < 0 || sy >= img->height || dy < 0 || dy >= mapH) {
            continue;
        }
        const unsigned char* srcRow = img->rgba.data() + static_cast<size_t>(sy) * static_cast<size_t>(img->width) * 4u;
        uint32_t* dstRow = tcPixels + dy * tcPitch;
        for (int col = 0; col < width; ++col) {
            int sx = srcX + col;
            int dx = destX + col;
            if (sx < 0 || sx >= img->width || dx < 0 || dx >= mapW) {
                continue;
            }
            const unsigned char* px = srcRow + static_cast<size_t>(sx) * 4u;
            if (px[3] != 0) {
                dstRow[dx] = trueColorBlendRgba(dstRow[dx], px[0], px[1], px[2], px[3], light);
            }
        }
    }
}

void hdTexturesBlitMapRgbaIntensityMap(
    const PngImage* img,
    int srcX,
    int srcY,
    int width,
    int height,
    int destX,
    int destY,
    const int* intensityMap,
    int intensityPitch)
{
    uint32_t* tcPixels = trueColorMapGetPixels();
    int mapW = trueColorMapGetWidth();
    int mapH = trueColorMapGetHeight();
    int tcPitch = trueColorMapGetPitch();
    if (img == NULL || tcPixels == NULL || intensityMap == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        int sy = srcY + row;
        int dy = destY + row;
        if (sy < 0 || sy >= img->height || dy < 0 || dy >= mapH) {
            continue;
        }
        const unsigned char* srcRow = img->rgba.data() + static_cast<size_t>(sy) * static_cast<size_t>(img->width) * 4u;
        const int* lightRow = intensityMap + row * intensityPitch;
        uint32_t* dstRow = tcPixels + dy * tcPitch;
        for (int col = 0; col < width; ++col) {
            int sx = srcX + col;
            int dx = destX + col;
            if (sx < 0 || sx >= img->width || dx < 0 || dx >= mapW) {
                continue;
            }
            const unsigned char* px = srcRow + static_cast<size_t>(sx) * 4u;
            if (px[3] != 0) {
                dstRow[dx] = trueColorBlendRgba(dstRow[dx], px[0], px[1], px[2], px[3], lightRow[col]);
            }
        }
    }
}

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
    int light)
{
    uint32_t* tcPixels = trueColorMapGetPixels();
    int mapW = trueColorMapGetWidth();
    int mapH = trueColorMapGetHeight();
    int tcPitch = trueColorMapGetPitch();
    if (img == NULL || tcPixels == NULL || mask == NULL || width <= 0 || height <= 0) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        int sy = srcY + row;
        int dy = destY + row;
        if (sy < 0 || sy >= img->height || dy < 0 || dy >= mapH) {
            continue;
        }
        const unsigned char* srcRow = img->rgba.data() + static_cast<size_t>(sy) * static_cast<size_t>(img->width) * 4u;
        const unsigned char* maskRow = mask + row * maskPitch;
        uint32_t* dstRow = tcPixels + dy * tcPitch;
        for (int col = 0; col < width; ++col) {
            int sx = srcX + col;
            int dx = destX + col;
            if (sx < 0 || sx >= img->width || dx < 0 || dx >= mapW) {
                continue;
            }
            const unsigned char* px = srcRow + static_cast<size_t>(sx) * 4u;
            if (px[3] != 0) {
                uint32_t bgRgb = dstRow[dx];
                uint32_t fgRgb = trueColorBlendRgba(bgRgb, px[0], px[1], px[2], px[3], light);
                unsigned char m = maskRow[col];
                dstRow[dx] = (m != 0) ? trueColorBlendMask(fgRgb, bgRgb, m) : fgRgb;
            }
        }
    }
}

SDL_Texture* hdTexturesGetGpuTexture(SDL_Renderer* renderer, const char* relPngPath, int* outTexW, int* outTexH)
{
    if (!gHdEnabled || !gHasAnyOverrides || renderer == NULL || relPngPath == NULL) {
        return NULL;
    }

    if (gGpuCacheRenderer != renderer) {
        hdTexturesDestroyGpuCache();
        gGpuCacheRenderer = renderer;
    }

    std::string nativePath;
    if (!hdTexturesResolveFile(relPngPath, &nativePath)) {
        return NULL;
    }

    auto it = gGpuMap.find(nativePath);
    if (it != gGpuMap.end()) {
        gGpuLru.splice(gGpuLru.begin(), gGpuLru, it->second);
        if (!it->second->valid) {
            return NULL;
        }
        if (outTexW != NULL) *outTexW = it->second->width;
        if (outTexH != NULL) *outTexH = it->second->height;
        return it->second->texture;
    }

    PngImage decoded;
    SDL_Texture* tex = NULL;
    bool ok = false;
    if (pngDecodeFile(nativePath.c_str(), &decoded) && decoded.width > 0 && decoded.height > 0) {
        tex = SDL_CreateTexture(
            renderer,
            SDL_PIXELFORMAT_RGBA32,
            SDL_TEXTUREACCESS_STATIC,
            decoded.width,
            decoded.height);
        if (tex != NULL) {
            if (SDL_UpdateTexture(tex, NULL, decoded.rgba.data(), decoded.width * 4) == 0) {
                SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
#if SDL_VERSION_ATLEAST(2, 0, 12)
                SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
#endif
                ok = true;
            } else {
                SDL_DestroyTexture(tex);
                tex = NULL;
            }
        }
    }

    size_t entryBytes = ok ? static_cast<size_t>(decoded.width) * static_cast<size_t>(decoded.height) * 4u : 0u;
    evictGpuIfNeeded(entryBytes);

    GpuCacheEntry entry;
    entry.key = nativePath;
    entry.texture = tex;
    entry.width = ok ? decoded.width : 0;
    entry.height = ok ? decoded.height : 0;
    entry.bytes = entryBytes;
    entry.valid = ok;

    gGpuLru.push_front(std::move(entry));
    gGpuMap[nativePath] = gGpuLru.begin();
    gGpuCacheBytes += entryBytes;

    if (!ok) {
        return NULL;
    }

    if (outTexW != NULL) *outTexW = gGpuLru.front().width;
    if (outTexH != NULL) *outTexH = gGpuLru.front().height;
    return gGpuLru.front().texture;
}

bool hdTexturesPushBackdrop(
    const char* relPngPath,
    int logicalX,
    int logicalY,
    int logicalW,
    int logicalH,
    const unsigned char* vanillaIndexedRef,
    bool replaceEntireScreen)
{
    if (!gHdEnabled || !gHasAnyOverrides || relPngPath == NULL
        || logicalW <= 0 || logicalH <= 0
        || static_cast<int>(gBackdropStack.size()) >= kMaxBackdropStackDepth) {
        return false;
    }

    std::string nativePath;
    if (!hdTexturesResolveFile(relPngPath, &nativePath)) {
        return false;
    }

    HdBackdropLayer layer;
    layer.relPath = hdTexturesNormalizeRelPath(relPngPath);
    layer.logicalX = logicalX;
    layer.logicalY = logicalY;
    layer.logicalW = logicalW;
    layer.logicalH = logicalH;
    layer.replaceEntireScreen = replaceEntireScreen;
    if (vanillaIndexedRef != NULL && !replaceEntireScreen) {
        size_t count = static_cast<size_t>(logicalW) * static_cast<size_t>(logicalH);
        layer.refIndexed.assign(vanillaIndexedRef, vanillaIndexedRef + count);
    }

    gBackdropStack.push_back(std::move(layer));
    screenMarkFullDirty();
    return true;
}

void hdTexturesPopBackdrop()
{
    if (!gBackdropStack.empty()) {
        gBackdropStack.pop_back();
        screenMarkFullDirty();
    }
}

const HdBackdropLayer* hdTexturesGetActiveBackdrop()
{
    if (!gHdEnabled || !gHasAnyOverrides || gBackdropStack.empty()) {
        return NULL;
    }
    return &(gBackdropStack.back());
}

ScopedHdBackdrop::ScopedHdBackdrop(
    const char* relPngPath,
    int logicalX,
    int logicalY,
    int logicalW,
    int logicalH,
    const unsigned char* vanillaIndexedRef,
    bool replaceEntireScreen)
    : _active(hdTexturesPushBackdrop(relPngPath, logicalX, logicalY, logicalW, logicalH, vanillaIndexedRef, replaceEntireScreen))
{
}

ScopedHdBackdrop::~ScopedHdBackdrop()
{
    if (_active) {
        hdTexturesPopBackdrop();
    }
}

} // namespace fallout
