#include "plib/color/color.h"

#include <assert.h>
#include <string.h>

#include "fps_limiter.h"

namespace fallout {
FpsLimiter sharedFpsLimiter(60);
void GNW95_SetPalette(unsigned char*) {}
void GNW95_SetPaletteEntries(unsigned char*, int, int) {}
void GNW95_SetPaletteRGB888(const unsigned char*) {}
void GNW95_SetPaletteEntriesRGB888(const unsigned char*, int, int) {}
void renderPresent() {}
} // namespace fallout

using namespace fallout;

namespace {

struct MemStream {
    const unsigned char* data;
    size_t size;
    size_t pos;
};

static MemStream gStream = {};

void* memOpen(const char*)
{
    gStream.pos = 0;
    return &gStream;
}

int memRead(void* fd, void* buf, size_t size)
{
    MemStream* s = static_cast<MemStream*>(fd);
    size_t avail = s->size - s->pos;
    size_t n = size < avail ? size : avail;
    if (n > 0) {
        memcpy(buf, s->data + s->pos, n);
        s->pos += n;
    }
    return static_cast<int>(n);
}

int memClose(void*) { return 0; }

} // namespace

int main()
{
    colorInitIO(memOpen, memRead, memClose);

    // 1. Truncated color table must fail cleanly (no uninitialized reads).
    unsigned char truncated[100] = {};
    gStream = { truncated, sizeof(truncated), 0 };
    assert(!loadColorTable("trunc.pal"));

    // 2. Valid minimal color table (768 palette + 32768 rgb table, without NEWC).
    static unsigned char validTable[768 + 0x8000];
    for (int i = 0; i < 256; ++i) {
        validTable[i * 3 + 0] = static_cast<unsigned char>(i & 0x3F);
        validTable[i * 3 + 1] = static_cast<unsigned char>((i >> 2) & 0x3F);
        validTable[i * 3 + 2] = static_cast<unsigned char>((i >> 1) & 0x3F);
    }
    for (int i = 0; i < 0x8000; ++i) {
        validTable[768 + i] = static_cast<unsigned char>(i & 0xFF);
    }
    gStream = { validTable, sizeof(validTable), 0 };
    colorGamma(1.0);
    assert(loadColorTable("valid.pal"));

    // 3. setSystemPalette with out-of-range values (> 63) must clamp safely without OOB.
    unsigned char badPal[768];
    memset(badPal, 255, sizeof(badPal));
    setSystemPalette(badPal);
    setSystemPaletteEntries(badPal, 0, 10);

    // 4. Blend table refcounting must free properly on single get+free (no leak).
    unsigned char* bt = getColorBlendTable(5);
    assert(bt != NULL);
    freeColorBlendTable(5);
    assert(getColorBlendTable(-1) == NULL);
    assert(getColorBlendTable(256) == NULL);

    // 5. calculateColor must clamp extreme intensities safely.
    (void)calculateColor(-100000, 10);
    (void)calculateColor(1000000, 10);

    colorsClose();
    return 0;
}
