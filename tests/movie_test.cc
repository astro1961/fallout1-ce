#include "movie_lib.h"

#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

namespace fallout {
bool GNW95_isActive = true;
} // namespace fallout

using namespace fallout;

namespace {

struct MemMve {
    std::vector<uint8_t> bytes;
    size_t pos = 0;
};

bool readMemMve(void* handle, void* buffer, int count)
{
    MemMve* m = static_cast<MemMve*>(handle);
    if (count < 0 || m->pos + static_cast<size_t>(count) > m->bytes.size()) {
        return false;
    }
    memcpy(buffer, m->bytes.data() + m->pos, static_cast<size_t>(count));
    m->pos += static_cast<size_t>(count);
    return true;
}

void push16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
}

void pushOpcode(std::vector<uint8_t>& chunk, uint8_t type, uint8_t version, const std::vector<uint8_t>& payload)
{
    push16(chunk, static_cast<uint16_t>(payload.size()));
    chunk.push_back(type);
    chunk.push_back(version);
    chunk.insert(chunk.end(), payload.begin(), payload.end());
}

static uint8_t gCapturedBlock[64];
static bool gCaptured = false;

void onShowFrame(SDL_Surface* surface, int srcWidth, int srcHeight, int srcX, int srcY, int, int, int, int)
{
    (void)srcWidth;
    (void)srcHeight;
    (void)srcX;
    (void)srcY;
    if (SDL_LockSurface(surface) == 0) {
        // Capture block (x=0, y=8) — 8x8 pixels at row 8..15, col 0..7.
        const uint8_t* pixels = static_cast<const uint8_t*>(surface->pixels);
        for (int row = 0; row < 8; ++row) {
            memcpy(gCapturedBlock + row * 8, pixels + (8 + row) * surface->pitch, 8);
        }
        gCaptured = true;
        SDL_UnlockSurface(surface);
    }
}

void onSetPalette(unsigned char*, int, int) {}
int onRmCallback() { return 0; }

} // namespace

int main()
{
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);

    movieLibSetMemoryProcs(malloc, free);
    movieLibSetReadProc(readMemMve);
    movieLibSetPaletteEntriesProc(onSetPalette);
    _MVE_sfSVGA(320, 200, 320, 0, 0, 0, 0, 0, 0);
    _MVE_sfCallbacks(onShowFrame);
    _MVE_rmCallbacks(onRmCallback);

    // Build a minimal valid MVE with a 16x16 video (2x2 blocks of 8x8):
    // Frame 1: fill top-left block (0,0) with solid color 0x5A (opcode 14).
    // Frame 2: copy from previous frame with motion vector dx=0, dy=-8 (opcode 5: 0xF800)
    //          into bottom-left block (0,8). Before the getOffset fix, dy=-8*16=-128 got
    //          truncated to uint8_t (+128), reading the wrong row and corrupting the block!
    MemMve mve;
    const char sig[20] = "Interplay MVE File\x1A";
    mve.bytes.insert(mve.bytes.end(), sig, sig + 20);
    push16(mve.bytes, 26);       // field_14
    push16(mve.bytes, 256);      // field_16
    push16(mve.bytes, 0x1133);   // field_18 (~256 - 0x1133 == 0xFFFFEDCC)

    // Chunk 1: Init video buffers (opcode 5: 2x2 blocks, count=2, truecolor=0),
    //          Frame 1 decode map + video data + send buffer (opcode 7),
    //          End chunk (opcode 1).
    std::vector<uint8_t> chunk1;
    {
        std::vector<uint8_t> p5;
        push16(p5, 2); // width in 8px blocks -> 16px
        push16(p5, 2); // height in 8px blocks -> 16px
        push16(p5, 1); // count = 1 (normal vertical stride)
        push16(p5, 0); // 8-bit paletted
        pushOpcode(chunk1, 5, 2, p5);

        // Decoding map for 2x2 blocks = 4 nibbles = 2 bytes:
        // row 0: block(0,0)=14 (solid 1 byte), block(1,0)=1 (skip) => 0x1E
        // row 1: block(0,1)=1 (skip), block(1,1)=1 (skip)          => 0x11
        pushOpcode(chunk1, 15, 0, { 0x1E, 0x11 });

        std::vector<uint8_t> p17;
        push16(p17, 0); // cur frame
        push16(p17, 0); // last frame
        push16(p17, 0); // x offset
        push16(p17, 0); // y offset
        push16(p17, 2); // w blocks
        push16(p17, 2); // h blocks
        push16(p17, 1); // flags: swap surfaces
        p17.push_back(0x5A); // solid color for block(0,0)
        pushOpcode(chunk1, 17, 3, p17);

        std::vector<uint8_t> p7;
        push16(p7, 0);
        push16(p7, 0);
        push16(p7, 0);
        pushOpcode(chunk1, 7, 1, p7);

        pushOpcode(chunk1, 1, 0, {}); // end chunk
    }

    // Chunk 2: Frame 2 swaps surfaces (so Frame 1 becomes previous buffer2),
    //          block(0,1) uses opcode 5 (inter-frame motion vector) with dx=0, dy=-8
    //          (in 16-bit LE: low=0x00, high=0xF8 -> -8 rows = -8*16 = -128 bytes).
    std::vector<uint8_t> chunk2;
    {
        // row 0: skip, skip => 0x11
        // row 1: opcode 5 (motion from prev frame), skip => 0x15
        pushOpcode(chunk2, 15, 0, { 0x11, 0x15 });

        std::vector<uint8_t> p17;
        push16(p17, 1);
        push16(p17, 0);
        push16(p17, 0);
        push16(p17, 0);
        push16(p17, 2);
        push16(p17, 2);
        push16(p17, 1); // swap surfaces so Frame 1 is now prev buffer2
        p17.push_back(0x00); // dx = 0
        p17.push_back(0xF8); // dy = -8 (int8_t(-8) == 0xF8)
        pushOpcode(chunk2, 17, 3, p17);

        std::vector<uint8_t> p7;
        push16(p7, 0);
        push16(p7, 0);
        push16(p7, 0);
        pushOpcode(chunk2, 7, 1, p7);

        // End of stream opcode 0
        pushOpcode(chunk2, 0, 0, {});
    }

    // Write chunk 1 header (len, type=3) into MVE header field_1A, then chunk 1 body + chunk 2 header + chunk 2 body.
    push16(mve.bytes, static_cast<uint16_t>(chunk1.size()));
    push16(mve.bytes, 3);
    mve.bytes.insert(mve.bytes.end(), chunk1.begin(), chunk1.end());
    push16(mve.bytes, static_cast<uint16_t>(chunk2.size()));
    push16(mve.bytes, 3);
    mve.bytes.insert(mve.bytes.end(), chunk2.begin(), chunk2.end());
    push16(mve.bytes, 0);
    push16(mve.bytes, 0);

    assert(_MVE_rmPrepMovie(&mve, 0, 0, 0) == 0);
    assert(_MVE_rmStepMovie() == 0); // Frame 1

    gCaptured = false;
    memset(gCapturedBlock, 0, sizeof(gCapturedBlock));
    assert(_MVE_rmStepMovie() == 0); // Frame 2
    assert(gCaptured);
    for (int i = 0; i < 64; ++i) {
        assert(gCapturedBlock[i] == 0x5A);
    }

    assert(_MVE_rmStepMovie() == -1); // End of stream
    _MVE_rmEndMovie();
    _MVE_ReleaseMem();

    SDL_Quit();
    return 0;
}
