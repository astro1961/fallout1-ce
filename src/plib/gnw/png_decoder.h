#ifndef FALLOUT_PLIB_GNW_PNG_DECODER_H_
#define FALLOUT_PLIB_GNW_PNG_DECODER_H_

#include <stddef.h>
#include <stdint.h>

#include <vector>

namespace fallout {

typedef struct PngImage {
    int width = 0;
    int height = 0;
    // Row-major top-to-bottom 32-bit RGBA pixels (width * height * 4 bytes).
    std::vector<unsigned char> rgba;
} PngImage;

// Decodes a PNG image from memory into 32-bit RGBA (supports Grayscale, RGB,
// Indexed PLTE+tRNS, Grayscale+Alpha, RGBA, 1/2/4/8/16-bit depths, Adam7).
// Strictly bounds-checked with max 8192x8192 dimensions.
bool pngDecodeMemory(const unsigned char* data, size_t size, PngImage* outImage);

// Decodes a PNG file from disk into 32-bit RGBA.
bool pngDecodeFile(const char* path, PngImage* outImage);

// Resamples a 32-bit RGBA image cleanly to targetWidth x targetHeight
// using box/area averaging when downscaling and bilinear filtering when upscaling.
bool pngResampleRGBA(const PngImage& src, int targetWidth, int targetHeight, PngImage* outImage);

} // namespace fallout

#endif /* FALLOUT_PLIB_GNW_PNG_DECODER_H_ */
