#include <assert.h>
#include <filesystem>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "plib/gnw/hd_textures.h"
#include "plib/gnw/png_decoder.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/truecolor.h"

namespace fallout {

// Minimal stub needed by hd_textures.cc without linking full svga.cc.
void screenMarkFullDirty() {}

namespace {

static uint32_t crc32Bytes(const unsigned char* data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 1u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

static uint32_t adler32Bytes(const unsigned char* data, size_t len)
{
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

static void appendBe32(std::vector<unsigned char>& out, uint32_t v)
{
    out.push_back(static_cast<unsigned char>((v >> 24) & 0xFFu));
    out.push_back(static_cast<unsigned char>((v >> 16) & 0xFFu));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFFu));
    out.push_back(static_cast<unsigned char>(v & 0xFFu));
}

static void appendChunk(std::vector<unsigned char>& out, const char type[4], const std::vector<unsigned char>& data)
{
    appendBe32(out, static_cast<uint32_t>(data.size()));
    size_t crcStart = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = crc32Bytes(out.data() + crcStart, 4 + data.size());
    appendBe32(out, crc);
}

// Builds a valid uncompressed-deflate PNG for testing (colorType 6 RGBA or 2 RGB or 3 Indexed).
static std::vector<unsigned char> buildTestPng(
    int width,
    int height,
    int colorType,
    const std::vector<unsigned char>& rawScanlines,
    const std::vector<unsigned char>* palette = NULL,
    const std::vector<unsigned char>* trns = NULL)
{
    std::vector<unsigned char> png = { 137, 80, 78, 71, 13, 10, 26, 10 };

    std::vector<unsigned char> ihdr;
    appendBe32(ihdr, static_cast<uint32_t>(width));
    appendBe32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(8); // bit depth
    ihdr.push_back(static_cast<unsigned char>(colorType));
    ihdr.push_back(0); // compression
    ihdr.push_back(0); // filter
    ihdr.push_back(0); // interlace
    appendChunk(png, "IHDR", ihdr);

    if (palette != NULL && !palette->empty()) {
        appendChunk(png, "PLTE", *palette);
    }
    if (trns != NULL && !trns->empty()) {
        appendChunk(png, "tRNS", *trns);
    }

    // Wrap rawScanlines in a valid zlib stream using stored deflate blocks.
    std::vector<unsigned char> zlib;
    zlib.push_back(0x78);
    zlib.push_back(0x01);

    size_t offset = 0;
    while (offset < rawScanlines.size()) {
        size_t chunk = rawScanlines.size() - offset;
        if (chunk > 65535u) {
            chunk = 65535u;
        }
        bool last = (offset + chunk == rawScanlines.size());
        zlib.push_back(last ? 0x01u : 0x00u);
        uint16_t len = static_cast<uint16_t>(chunk);
        uint16_t nlen = static_cast<uint16_t>(~len);
        zlib.push_back(static_cast<unsigned char>(len & 0xFFu));
        zlib.push_back(static_cast<unsigned char>(len >> 8));
        zlib.push_back(static_cast<unsigned char>(nlen & 0xFFu));
        zlib.push_back(static_cast<unsigned char>(nlen >> 8));
        zlib.insert(zlib.end(), rawScanlines.begin() + offset, rawScanlines.begin() + offset + chunk);
        offset += chunk;
    }

    appendBe32(zlib, adler32Bytes(rawScanlines.data(), rawScanlines.size()));
    appendChunk(png, "IDAT", zlib);
    appendChunk(png, "IEND", {});
    return png;
}

static void testTrueColorLightingMath()
{
    unsigned char refPal[256 * 3];
    for (int i = 0; i < 256; ++i) {
        refPal[i * 3 + 0] = static_cast<unsigned char>(i);
        refPal[i * 3 + 1] = static_cast<unsigned char>((i * 2) & 0xFF);
        refPal[i * 3 + 2] = static_cast<unsigned char>(255 - i);
    }
    trueColorSetReferencePalette(refPal);
    trueColorSetEnabled(true);

    // 0 light -> pure black (opaque alpha 0xFF)
    assert(trueColorApplyLight(200, 100, 50, 0) == 0xFF000000u);

    // 50% light -> exact 24-bit half brightness (no 5-bit RGB555 stepping)
    assert(trueColorApplyLight(200, 100, 50, 0x8000) == 0xFF643219u);

    // 100% light -> exact original RGB
    assert(trueColorApplyLight(200, 100, 50, 0x10000) == 0xFFC86432u);

    // 150% light -> smooth highlight halfway to white
    uint32_t hi = trueColorApplyLight(100, 150, 200, 0x18000);
    assert(((hi >> 16) & 0xFFu) == 178u);
    assert(((hi >> 8) & 0xFFu) == 203u);
    assert((hi & 0xFFu) == 228u);

    // 200% light -> pure white
    assert(trueColorApplyLight(10, 20, 30, 0x20000) == 0xFFFFFFFFu);

    // Index 0 (transparent) and >= 0xE5 (emissive/palette-cycled) return 0 to fall back to LUT.
    assert(trueColorApplyLightIndexed(0, 0x10000) == 0u);
    assert(trueColorApplyLightIndexed(0xE5, 0x10000) == 0u);
    assert(trueColorApplyLightIndexed(0xFF, 0x10000) == 0u);
    assert(trueColorApplyLightIndexed(100, 0x10000) != 0u);

    // Wall mask blend (50/50 at m=64)
    uint32_t blended = trueColorBlendMask(0xFFFF0000u, 0xFF0000FFu, 64);
    assert(((blended >> 16) & 0xFFu) == 128u);
    assert(((blended >> 8) & 0xFFu) == 0u);
    assert((blended & 0xFFu) == 128u);

    // RGBA blend with lighting
    uint32_t rgbaBlended = trueColorBlendRgba(0xFF000000u, 200, 100, 50, 128, 0x10000);
    assert(((rgbaBlended >> 16) & 0xFFu) == 100u);
    assert(((rgbaBlended >> 8) & 0xFFu) == 50u);
    assert((rgbaBlended & 0xFFu) == 25u);
}

static void testTrueColorFadeTransform()
{
    unsigned char refPal[256 * 3];
    unsigned char activePal[256 * 3];
    for (int i = 0; i < 256; ++i) {
        refPal[i * 3 + 0] = static_cast<unsigned char>(i);
        refPal[i * 3 + 1] = static_cast<unsigned char>((i * 3) & 0xFF);
        refPal[i * 3 + 2] = static_cast<unsigned char>(255 - i);
    }

    // Identity
    TrueColorFadeTransform xf;
    trueColorComputeFadeTransform(refPal, refPal, &xf);
    assert(xf.isIdentity);
    assert(trueColorApplyFade(0xFF804020u, &xf) == 0xFF804020u);

    // 50% fade to black
    for (int i = 0; i < 256 * 3; ++i) {
        activePal[i] = static_cast<unsigned char>(refPal[i] / 2);
    }
    trueColorComputeFadeTransform(refPal, activePal, &xf);
    assert(!xf.isIdentity);
    uint32_t half = trueColorApplyFade(0xFFC86432u, &xf);
    int hr = static_cast<int>((half >> 16) & 0xFFu);
    int hg = static_cast<int>((half >> 8) & 0xFFu);
    int hb = static_cast<int>(half & 0xFFu);
    assert(hr >= 98 && hr <= 102);
    assert(hg >= 48 && hg <= 52);
    assert(hb >= 23 && hb <= 27);

    // Full black
    memset(activePal, 0, sizeof(activePal));
    trueColorComputeFadeTransform(refPal, activePal, &xf);
    assert(!xf.isIdentity);
    assert(trueColorApplyFade(0xFFC86432u, &xf) == 0xFF000000u);

    // 50% fade to white
    for (int i = 0; i < 256 * 3; ++i) {
        activePal[i] = static_cast<unsigned char>((static_cast<int>(refPal[i]) + 255) / 2);
    }
    trueColorComputeFadeTransform(refPal, activePal, &xf);
    assert(!xf.isIdentity);
    uint32_t whiteHalf = trueColorApplyFade(0xFF000000u, &xf);
    int wr = static_cast<int>((whiteHalf >> 16) & 0xFFu);
    assert(wr >= 126 && wr <= 129);
}

static void testMapScreenAndMouseMask()
{
    const int W = 16;
    const int H = 16;
    std::vector<unsigned char> mapBuf(W * H, 10);
    assert(trueColorMapInit(mapBuf.data(), W, H));
    assert(trueColorScreenInit(W, H));

    uint32_t* mapTc = trueColorMapGetPixels();
    for (int i = 0; i < W * H; ++i) {
        mapTc[i] = 0xFF112233u;
    }

    // Blit map to screen
    trueColorScreenBlitFromMap(0, 0, W, H, 0, 0);
    assert(trueColorScreenGetPixels()[0] == 0xFF112233u);

    // Apply 4x4 mouse cursor where (1,1) is opaque and corners are transparent (0)
    unsigned char shape[16];
    memset(shape, 0, sizeof(shape));
    shape[1 * 4 + 1] = 250; // opaque cursor pixel
    trueColorScreenApplyMouseMask(shape, 4, 0, 0, 4, 4, 2, 2, 0);

    // Corner of cursor box (2,2) stays TrueColor; opaque pixel (3,3) falls back to 8-bit LUT (0)
    assert(trueColorScreenGetPixels()[2 * W + 2] == 0xFF112233u);
    assert(trueColorScreenGetPixels()[3 * W + 3] == 0u);

    // Composite into ARGB8888 destination
    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) lut[i] = 0xFFAA0000u | static_cast<uint32_t>(i);
    mapBuf[3 * W + 3] = 250;
    std::vector<uint32_t> out(W * H, 0);
    TrueColorFadeTransform id;
    trueColorBlitToARGB8888(
        mapBuf.data(), W,
        trueColorScreenGetPixels(), W,
        0, 0, W, H,
        lut, &id,
        true, 16, 8, 0, 0xFF000000u,
        reinterpret_cast<unsigned char*>(out.data()), W * 4);
    assert(out[2 * W + 2] == 0xFF112233u);
    assert(out[3 * W + 3] == lut[250]);

    // Test map scroll
    trueColorMapClearRect(0, 0, W, H);
    mapTc[4 * W + 4] = 0xFFABCDEFu;
    trueColorMapScroll(2, 1); // shift left by 2, up by 1 -> (4,4) moves to (2,3)
    assert(mapTc[3 * W + 2] == 0xFFABCDEFu);

    trueColorScreenExit();
    trueColorMapExit();
}

static void testPngDecoderAndResampler()
{
    // 1. 2x2 RGBA PNG using filter 0 (None) + filter 1 (Sub)
    std::vector<unsigned char> scanlines = {
        0, 255, 0, 0, 255, 0, 255, 0, 128,        // row 0 (None): red opaque, green 50%
        1, 0, 0, 255, 255, 10, 20, 0, 0           // row 1 (Sub): blue (0,0,255,255), then (10,20,255,255)
    };
    std::vector<unsigned char> png = buildTestPng(2, 2, 6, scanlines);

    PngImage img;
    assert(pngDecodeMemory(png.data(), png.size(), &img));
    assert(img.width == 2 && img.height == 2);
    assert(img.rgba[0] == 255 && img.rgba[1] == 0 && img.rgba[2] == 0 && img.rgba[3] == 255);
    assert(img.rgba[4] == 0 && img.rgba[5] == 255 && img.rgba[6] == 0 && img.rgba[7] == 128);
    assert(img.rgba[8] == 0 && img.rgba[9] == 0 && img.rgba[10] == 255 && img.rgba[11] == 255);
    assert(img.rgba[12] == 10 && img.rgba[13] == 20 && img.rgba[14] == 255 && img.rgba[15] == 255);

    // 2. Indexed PLTE + tRNS PNG
    std::vector<unsigned char> pal = { 10, 20, 30, 200, 150, 100 };
    std::vector<unsigned char> trns = { 0, 255 };
    std::vector<unsigned char> idxScan = { 0, 0, 1 };
    std::vector<unsigned char> idxPng = buildTestPng(2, 1, 3, idxScan, &pal, &trns);
    PngImage idxImg;
    assert(pngDecodeMemory(idxPng.data(), idxPng.size(), &idxImg));
    assert(idxImg.width == 2 && idxImg.height == 1);
    assert(idxImg.rgba[3] == 0);
    assert(idxImg.rgba[4] == 200 && idxImg.rgba[5] == 150 && idxImg.rgba[6] == 100 && idxImg.rgba[7] == 255);

    // 3. Reject garbage/truncated PNG cleanly
    unsigned char garbage[16] = { 1, 2, 3, 4 };
    assert(!pngDecodeMemory(garbage, sizeof(garbage), &img));
    assert(!pngDecodeMemory(png.data(), 20, &img));

    // 4. Resampler (4x4 -> 2x2 area downsample & 2x2 -> 4x4 bilinear upscale)
    PngImage hi;
    hi.width = 4;
    hi.height = 4;
    hi.rgba.resize(4 * 4 * 4, 255);
    for (int i = 0; i < 16; ++i) {
        hi.rgba[i * 4 + 0] = 100;
        hi.rgba[i * 4 + 1] = 150;
        hi.rgba[i * 4 + 2] = 200;
        hi.rgba[i * 4 + 3] = 255;
    }
    PngImage down;
    assert(pngResampleRGBA(hi, 2, 2, &down));
    assert(down.width == 2 && down.height == 2);
    assert(down.rgba[0] == 100 && down.rgba[1] == 150 && down.rgba[2] == 200 && down.rgba[3] == 255);

    PngImage up;
    assert(pngResampleRGBA(down, 4, 4, &up));
    assert(up.width == 4 && up.height == 4);
    assert(up.rgba[0] == 100 && up.rgba[1] == 150 && up.rgba[2] == 200 && up.rgba[3] == 255);
}

static void testHdTextureManagerDiscoveryAndBlit()
{
    std::filesystem::path root = std::filesystem::temp_directory_path() / "fallout_hd_test_root";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "art" / "intrface", ec);
    std::filesystem::create_directories(root / "art" / "tiles", ec);
    std::filesystem::create_directories(root / "art" / "critters", ec);

    // Write 4x4 solid bright cyan PNG
    std::vector<unsigned char> scan;
    for (int y = 0; y < 4; ++y) {
        scan.push_back(0); // filter None
        for (int x = 0; x < 4; ++x) {
            scan.push_back(40);
            scan.push_back(200);
            scan.push_back(240);
            scan.push_back(255);
        }
    }
    std::vector<unsigned char> png = buildTestPng(4, 4, 6, scan);

    auto writeBytes = [&](const std::filesystem::path& p) {
        FILE* f = fopen(p.string().c_str(), "wb");
        assert(f != NULL);
        assert(fwrite(png.data(), 1, png.size(), f) == png.size());
        fclose(f);
    };

    writeBytes(root / "art" / "intrface" / "MainMenu.PNG");
    writeBytes(root / "art" / "tiles" / "edg3000.png");
    writeBytes(root / "art" / "critters" / "hmjmpsaa_d2_f3.png");

    hdTexturesSetEnabled(true);
    assert(hdTexturesInit(root.string().c_str()));
    assert(hdTexturesHasAnyOverrides());
    assert(hdTexturesGetIndexedCount() == 3u);

    // Case-insensitive & slash-normalized lookup
    std::string resolved;
    assert(hdTexturesResolveFile("ART\\INTRFACE\\mainmenu.png", &resolved));
    assert(hdTexturesResolveArt("art\\tiles\\EDG3000.FRM", 0, 0, &resolved));
    assert(hdTexturesResolveArt("art\\critters\\hmjmpsaa.frm", 2, 3, &resolved));
    assert(!hdTexturesResolveArt("art\\critters\\hmjmpsaa.frm", 1, 0, &resolved));

    // Decode + 2x downsample + cache hit
    const PngImage* tileImg = hdTexturesGetArtRgba("art\\tiles\\edg3000.frm", 0, 0, 2, 2);
    assert(tileImg != NULL);
    assert(tileImg->width == 2 && tileImg->height == 2);
    assert(tileImg->rgba[0] == 40 && tileImg->rgba[1] == 200 && tileImg->rgba[2] == 240);
    // Second fetch hits RAM LRU cache
    assert(hdTexturesGetArtRgba("art\\tiles\\edg3000.frm", 0, 0, 2, 2) == tileImg);

    // Blit HD RGBA onto map TrueColor buffer at 50% light
    std::vector<unsigned char> mapBuf(8 * 8, 0);
    assert(trueColorMapInit(mapBuf.data(), 8, 8));
    hdTexturesBlitMapRgba(tileImg, 0, 0, 2, 2, 1, 1, 0x8000);
    uint32_t px = trueColorMapGetPixels()[1 * 8 + 1];
    assert(((px >> 16) & 0xFFu) == 20u);
    assert(((px >> 8) & 0xFFu) == 100u);
    assert((px & 0xFFu) == 120u);

    trueColorMapExit();
    hdTexturesExit();
    std::filesystem::remove_all(root, ec);
}

static void testEnhanced2xUpscalerAndAntiBanding()
{
    const int W = 8;
    const int H = 4;
    std::vector<unsigned char> idx(W * H, 1);
    std::vector<uint32_t> tc(W * H, 0);
    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) {
        lut[i] = 0xFF000000u | (static_cast<uint32_t>(i) << 16) | (static_cast<uint32_t>(i) << 8) | static_cast<uint32_t>(i);
    }
    lut[250] = 0xFF00FF00u; // bright green UI/outline pixel

    // Smooth dark penumbra gradient across row 0..3 (columns 0..6), with a crisp UI/outline pixel at col 7.
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W - 1; ++x) {
            unsigned char v = static_cast<unsigned char>(x * 16);
            tc[y * W + x] = 0xFF000000u | (static_cast<uint32_t>(v) << 16) | (static_cast<uint32_t>(v) << 8) | static_cast<uint32_t>(v);
        }
        idx[y * W + (W - 1)] = 250;
        tc[y * W + (W - 1)] = 0u; // UI/outline pixel
    }

    std::vector<uint32_t> out((W * 2) * (H * 2), 0);
    TrueColorFadeTransform id;
    trueColorBlitEnhanced2xToARGB8888(
        idx.data(), W,
        tc.data(), W,
        W, H,
        0, 0, W, H,
        lut, &id,
        50,
        true, 16, 8, 0, 0xFF000000u,
        reinterpret_cast<unsigned char*>(out.data()), W * 2 * 4);

    // 1. Smooth penumbra sub-pixels between x=2 (32) and x=3 (48) must interpolate smoothly (not flat 32,32 | 48,48).
    int row2 = 2 * (W * 2);
    int subLeft = static_cast<int>((out[row2 + 2 * 2 + 0] >> 16) & 0xFFu);
    int subRight = static_cast<int>((out[row2 + 2 * 2 + 1] >> 16) & 0xFFu);
    assert(subRight > subLeft);
    assert(subLeft >= 27 && subLeft <= 33);
    assert(subRight >= 35 && subRight <= 41);

    // 2. UI/outline pixel at col 7 must render as exact 2x2 bright green with zero map bleed.
    assert(out[row2 + 7 * 2 + 0] == 0xFF00FF00u);
    assert(out[row2 + 7 * 2 + 1] == 0xFF00FF00u);
    assert(out[row2 + (W * 2) + 7 * 2 + 0] == 0xFF00FF00u);
    assert(out[row2 + (W * 2) + 7 * 2 + 1] == 0xFF00FF00u);

    // 3. Adjacent map pixel at col 6 must NOT pick up any bright green from col 7 UI pixel.
    int col6G = static_cast<int>((out[row2 + 6 * 2 + 1] >> 8) & 0xFFu);
    assert(col6G <= 100);

    // 4. Crisp indexed 2x pixel doubling for UI-only screens.
    std::vector<uint32_t> outIdx((W * 2) * (H * 2), 0);
    trueColorBlitIndexed2xToARGB8888(
        idx.data(), W,
        0, 0, W, H,
        lut,
        reinterpret_cast<unsigned char*>(outIdx.data()), W * 2 * 4);
    assert(outIdx[row2 + 7 * 2 + 0] == 0xFF00FF00u);
    assert(outIdx[row2 + 7 * 2 + 1] == 0xFF00FF00u);
}

static void testColoredLightingShadowsAndBloom()
{
    unsigned char pal[256 * 3];
    for (int i = 0; i < 256; ++i) {
        pal[i * 3 + 0] = 200;
        pal[i * 3 + 1] = 200;
        pal[i * 3 + 2] = 200;
    }
    // Fire index 241 -> vivid warm orange
    pal[241 * 3 + 0] = 255;
    pal[241 * 3 + 1] = 120;
    pal[241 * 3 + 2] = 0;
    // Shoreline index 250 -> muddy brown (must NOT trigger emissive bloom)
    pal[250 * 3 + 0] = 80;
    pal[250 * 3 + 1] = 60;
    pal[250 * 3 + 2] = 40;

    trueColorSetEnabled(true);
    trueColorSetReferencePalette(pal);

    // 1. Colored dynamic lighting tinting
    trueColorSetColoredLightingEnabled(true);
    uint32_t warm = trueColorApplyLightTinted(200, 200, 200, 0x10000, 256, 186, 112);
    unsigned int wr = (warm >> 16) & 0xFFu;
    unsigned int wg = (warm >> 8) & 0xFFu;
    unsigned int wb = warm & 0xFFu;
    assert(wr == 200u);
    assert(wg < wr && wg >= 140u && wg <= 150u);
    assert(wb < wg && wb >= 84u && wb <= 92u);

    trueColorSetLightTint(152, 256, 160); // emerald green
    uint32_t greenLit = trueColorApplyLightIndexed(10, 0x10000);
    assert(((greenLit >> 8) & 0xFFu) == 200u);
    assert(((greenLit >> 16) & 0xFFu) < 130u);
    trueColorResetLightTint();

    trueColorSetColoredLightingEnabled(false);
    uint32_t neutral = trueColorApplyLightTinted(200, 200, 200, 0x10000, 256, 186, 112);
    assert(neutral == 0xFFC8C8C8u);
    trueColorSetColoredLightingEnabled(true);

    // 2. Soft elliptical contact shadows + strict clip bounds
    const int W = 40;
    const int H = 40;
    std::vector<unsigned char> idxBuf(W * H, 10);
    assert(trueColorMapInit(idxBuf.data(), W, H));
    uint32_t* tc = trueColorMapGetPixels();
    for (int i = 0; i < W * H; ++i) {
        tc[i] = 0xFF808080u;
    }
    tc[20 * W + 21] = 0u; // non-TrueColor pixel must stay 0

    trueColorSetContactShadowsEnabled(true);
    trueColorMapDrawContactShadow(20, 20, 10, 5, 108, 12, 16, 28, 22);
    // Center is smoothly darkened (~42% darker than 0x80 -> ~0x4A)
    unsigned int centerR = (tc[20 * W + 20] >> 16) & 0xFFu;
    unsigned int edgeR = (tc[20 * W + 27] >> 16) & 0xFFu;
    assert(centerR < 0x60u && centerR > 0x38u);
    assert(edgeR > centerR && edgeR < 0x80u);
    // Pixel with alpha==0 stayed untouched
    assert(tc[20 * W + 21] == 0u);
    // Pixel outside clipLry (y=23) stayed untouched (0x80)
    assert(tc[23 * W + 20] == 0xFF808080u);

    // 3. Soft emissive bloom (early-out, shoreline skip, and fire glow across dirty-rect border)
    for (int i = 0; i < W * H; ++i) {
        tc[i] = 0xFF202020u;
        idxBuf[i] = 10;
    }
    // Shoreline indices 248..253 must NOT bloom
    idxBuf[20 * W + 20] = 250;
    trueColorSetEmissiveBloomEnabled(true);
    trueColorMapApplyEmissiveBloom(idxBuf.data(), W, 0, 0, W, H, pal);
    assert(tc[20 * W + 24] == 0xFF202020u);

    // Place a 4x4 fire cluster at (16..19, 16..19), tc == 0 on emissive pixels themselves
    for (int y = 16; y < 20; ++y) {
        for (int x = 16; x < 20; ++x) {
            idxBuf[y * W + x] = 241;
            tc[y * W + x] = 0u;
        }
    }
    // Update ONLY a dirty rect to the right of the fire (x=20..35, y=12..28):
    // padded sampling must pick up the fire at x=16..19 and cast warm orange glow onto x=21..24!
    trueColorMapApplyEmissiveBloom(idxBuf.data(), W, 20, 12, 16, 16, pal);
    uint32_t nearFire = tc[18 * W + 21];
    unsigned int nr = (nearFire >> 16) & 0xFFu;
    unsigned int ng = (nearFire >> 8) & 0xFFu;
    unsigned int nb = nearFire & 0xFFu;
    assert(nr > 0x30u);
    assert(ng > 0x24u && ng < nr);
    assert(nb == 0x20u); // fire has B=0 so blue channel stays unchanged
    // Fire pixels themselves (tc == 0) must remain 0
    assert(tc[18 * W + 18] == 0u);
    // Pixels outside the dirty rect (x=14) must remain untouched
    assert(tc[18 * W + 14] == 0xFF202020u);

    trueColorMapExit();
}

static void testPersistentEnhance2xWorkerPool()
{
    // >= 65536 logical pixels triggers the persistent multi-threaded 2x worker pool.
    const int W = 320;
    const int H = 220;
    std::vector<unsigned char> idx(W * H, 10);
    std::vector<uint32_t> tc(W * H, 0);
    uint32_t lut[256];
    for (int i = 0; i < 256; ++i) {
        lut[i] = 0xFF000000u | (static_cast<uint32_t>(i) << 16) | (static_cast<uint32_t>(i) << 8) | static_cast<uint32_t>(i);
    }
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            unsigned char r = static_cast<unsigned char>((x * 255) / W);
            unsigned char g = static_cast<unsigned char>((y * 255) / H);
            unsigned char b = static_cast<unsigned char>((x + y) & 0xFF);
            tc[y * W + x] = 0xFF000000u | (static_cast<uint32_t>(r) << 16) | (static_cast<uint32_t>(g) << 8) | b;
        }
    }

    std::vector<uint32_t> outA((W * 2) * (H * 2), 0);
    std::vector<uint32_t> outB((W * 2) * (H * 2), 0);
    TrueColorFadeTransform id;

    for (int iter = 0; iter < 5; ++iter) {
        trueColorBlitEnhanced2xToARGB8888(
            idx.data(), W, tc.data(), W, W, H, 0, 0, W, H, lut, &id, 50,
            true, 16, 8, 0, 0xFF000000u,
            reinterpret_cast<unsigned char*>(iter == 0 ? outA.data() : outB.data()), W * 2 * 4);
    }
    assert(outA == outB);

    // Clean shutdown and automatic lazy restart must stay deterministic and leak-free.
    trueColorShutdownWorkers();
    std::fill(outB.begin(), outB.end(), 0u);
    trueColorBlitEnhanced2xToARGB8888(
        idx.data(), W, tc.data(), W, W, H, 0, 0, W, H, lut, &id, 50,
        true, 16, 8, 0, 0xFF000000u,
        reinterpret_cast<unsigned char*>(outB.data()), W * 2 * 4);
    assert(outA == outB);
    trueColorShutdownWorkers();
}

static void testGpuShaderPackerAndEmissiveCapture()
{
    unsigned char pal[256 * 3];
    for (int i = 0; i < 256; ++i) {
        pal[i * 3 + 0] = static_cast<unsigned char>(i);
        pal[i * 3 + 1] = static_cast<unsigned char>(255 - i);
        pal[i * 3 + 2] = 64;
    }
    pal[241 * 3 + 0] = 255;
    pal[241 * 3 + 1] = 120;
    pal[241 * 3 + 2] = 0;

    const int W = 16;
    const int H = 16;
    std::vector<unsigned char> idx(W * H, 10);
    std::vector<uint32_t> tc(W * H, 0);
    tc[2 * W + 3] = 0xFF112233u; // Map TrueColor pixel
    idx[2 * W + 4] = 200;        // UI/indexed pixel (tc == 0)

    std::vector<uint32_t> rgba(W * H, 0);
    TrueColorFadeTransform id;
    trueColorPackSceneRectRGBA8(idx.data(), W, tc.data(), W, 0, 0, W, H, pal, &id, rgba.data(), W);

    // Map pixel gets A=255 (0xFF) and RGBA bytes (0x11, 0x22, 0x33, 0xFF) -> 0xFF332211u
    assert(rgba[2 * W + 3] == 0xFF332211u);
    // UI pixel gets A=128 (0x80) and palette RGB (200, 55, 64)
    assert(rgba[2 * W + 4] == (0x80000000u | (64u << 16) | (55u << 8) | 200u));

    // GPU bloom half-res emissive capture path
    assert(trueColorMapInit(idx.data(), W, H));
    trueColorSetEnabled(true);
    trueColorSetEmissiveBloomEnabled(true);
    trueColorSetGpuBloomActive(true);
    idx[6 * W + 6] = 241; // fire pixel
    trueColorMapApplyEmissiveBloom(idx.data(), W, 0, 0, W, H, pal);

    const unsigned char* halfRgb = NULL;
    int hw = 0, hh = 0;
    bool hasPx = false;
    assert(trueColorMapConsumeEmissiveHalf(&halfRgb, &hw, &hh, &hasPx));
    assert(hw == W / 2 && hh == H / 2 && hasPx && halfRgb != NULL);
    // Cell (3, 3) covers (6..7, 6..7) and captured warm orange fire
    int base = (3 * hw + 3) * 3;
    assert(halfRgb[base] > 100 && halfRgb[base + 1] > 40 && halfRgb[base + 2] == 0);
    // Second consume without updates returns false (no redundant GPU upload)
    assert(!trueColorMapConsumeEmissiveHalf(&halfRgb, &hw, &hh, &hasPx));

    trueColorSetGpuBloomActive(false);
    trueColorMapExit();
}

} // namespace
} // namespace fallout

int main()
{
    fallout::testTrueColorLightingMath();
    fallout::testTrueColorFadeTransform();
    fallout::testMapScreenAndMouseMask();
    fallout::testPngDecoderAndResampler();
    fallout::testHdTextureManagerDiscoveryAndBlit();
    fallout::testEnhanced2xUpscalerAndAntiBanding();
    fallout::testColoredLightingShadowsAndBloom();
    fallout::testPersistentEnhance2xWorkerPool();
    fallout::testGpuShaderPackerAndEmissiveCapture();
    printf("truecolor_hd_test passed!\n");
    return 0;
}
