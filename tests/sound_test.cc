#include "int/sound.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

namespace fallout {
bool GNW95_isActive = true;
int debug_printf(const char*, ...) { return 0; }
} // namespace fallout

using namespace fallout;

namespace {

struct MockFile {
    const unsigned char* data;
    long length;
    long pos;
    bool failReads;
};

static MockFile gMockFile = {};

int mockOpen(const char*, int) { return 1; }
int mockClose(int) { return 0; }
long mockFileLength(int) { return gMockFile.length; }
long mockTell(int) { return gMockFile.pos; }
long mockSeek(int, long offset, int origin)
{
    long target = offset;
    if (origin == SEEK_CUR) target += gMockFile.pos;
    else if (origin == SEEK_END) target += gMockFile.length;
    if (target < 0) target = 0;
    if (target > gMockFile.length) target = gMockFile.length;
    gMockFile.pos = target;
    return gMockFile.pos;
}

int mockRead(int, void* buf, unsigned int size)
{
    if (gMockFile.failReads) {
        return -1;
    }
    long avail = gMockFile.length - gMockFile.pos;
    if (avail <= 0) {
        return 0;
    }
    long toRead = static_cast<long>(size) < avail ? static_cast<long>(size) : avail;
    memcpy(buf, gMockFile.data + gMockFile.pos, static_cast<size_t>(toRead));
    gMockFile.pos += toRead;
    return static_cast<int>(toRead);
}

int mockWrite(int, const void*, unsigned int) { return -1; }

} // namespace

int main()
{
    setenv("SDL_AUDIODRIVER", "dummy", 1);

    assert(soundInit(0, 4, 0, 1024, 22050) == 0);

    // 1. Empty file (length == 0) must fail cleanly without allocating 0 or infinite looping.
    gMockFile = { NULL, 0, 0, false };
    Sound* sEmpty = soundAllocate(SOUND_TYPE_MEMORY, SOUND_16BIT);
    assert(sEmpty != NULL);
    soundSetFileIO(sEmpty, mockOpen, mockClose, mockRead, mockWrite, mockSeek, mockTell, mockFileLength);
    char dummyName[] = "empty.acm";
    assert(soundLoad(sEmpty, dummyName) != SOUND_NO_ERROR);
    assert(soundDelete(sEmpty) == SOUND_NO_ERROR);

    // 2. Short looping streaming sound with failing read (0 bytes) must not infinite loop.
    unsigned char tinyData[16];
    memset(tinyData, 0x55, sizeof(tinyData));
    gMockFile = { tinyData, sizeof(tinyData), 0, true };
    Sound* sFail = soundAllocate(SOUND_TYPE_STREAMING | SOUND_TYPE_INFINITE, SOUND_16BIT);
    assert(sFail != NULL);
    soundSetFileIO(sFail, mockOpen, mockClose, mockRead, mockWrite, mockSeek, mockTell, mockFileLength);
    assert(soundLoad(sFail, dummyName) == SOUND_NO_ERROR);
    assert(soundDelete(sFail) == SOUND_NO_ERROR);

    // 3. Normal short looping streaming sound exercises doubling memcpy & playback/delete accounting.
    gMockFile = { tinyData, sizeof(tinyData), 0, false };
    Sound* sLoop = soundAllocate(SOUND_TYPE_STREAMING | SOUND_TYPE_INFINITE, SOUND_16BIT);
    assert(sLoop != NULL);
    soundSetFileIO(sLoop, mockOpen, mockClose, mockRead, mockWrite, mockSeek, mockTell, mockFileLength);
    assert(soundLoad(sLoop, dummyName) == SOUND_NO_ERROR);
    assert(soundPlay(sLoop) == SOUND_NO_ERROR);
    assert(numSoundsPlaying() == 1);
    assert(soundContinue(sLoop) == SOUND_NO_ERROR);
    assert(soundDelete(sLoop) == SOUND_NO_ERROR);
    assert(numSoundsPlaying() == 0);

    soundClose();
    return 0;
}
