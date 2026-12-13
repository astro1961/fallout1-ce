#include "audio_engine.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

namespace fallout {
bool GNW95_isActive = true;
} // namespace fallout

using namespace fallout;

int main()
{
    setenv("SDL_AUDIODRIVER", "dummy", 1);

    // Init & idempotent re-init.
    assert(audioEngineInit());
    assert(audioEngineInit());

    // Invalid parameters must fail cleanly.
    assert(audioEngineCreateSoundBuffer(0, 16, 2, 22050) == -1);
    assert(audioEngineCreateSoundBuffer(1024, 24, 2, 22050) == -1);
    assert(audioEngineCreateSoundBuffer(1024, 16, 3, 22050) == -1);
    assert(audioEngineCreateSoundBuffer(1024, 16, 2, 0) == -1);
    assert(audioEngineCreateSoundBuffer(2, 16, 2, 22050) == -1);

    // Create a valid 16-bit stereo buffer (frameSize = 4).
    int buf = audioEngineCreateSoundBuffer(4096, 16, 2, 22050);
    assert(buf >= 0);

    // Circular Lock/Unlock wraparound test.
    void* p1 = NULL;
    void* p2 = NULL;
    unsigned int b1 = 0;
    unsigned int b2 = 0;
    assert(audioEngineSoundBufferLock(buf, 3072, 2048, &p1, &b1, &p2, &b2, 0));
    assert(p1 != NULL && b1 == 1024);
    assert(p2 != NULL && b2 == 1024);
    memset(p1, 0x11, b1);
    memset(p2, 0x22, b2);

    // Nested double lock must fail.
    void* dup1 = NULL;
    unsigned int dupB1 = 0;
    assert(!audioEngineSoundBufferLock(buf, 0, 512, &dup1, &dupB1, NULL, NULL, 0));

    // Unlock with bad args must return false BUT NOT wedge the slot!
    assert(!audioEngineSoundBufferUnlock(buf, p1, b1 + 1, p2, b2));
    // Re-lock immediately proves the slot was unwedged.
    assert(audioEngineSoundBufferLock(buf, 3072, 2048, &p1, &b1, &p2, &b2, 0));
    memset(p1, 0x33, b1);
    memset(p2, 0x44, b2);
    assert(audioEngineSoundBufferUnlock(buf, p1, b1, p2, b2));

    // Seek alignment down to frame boundary (4 bytes).
    assert(audioEngineSoundBufferSetCurrentPosition(buf, 103));
    unsigned int readPos = 0;
    unsigned int writePos = 0;
    assert(audioEngineSoundBufferGetCurrentPosition(buf, &readPos, &writePos));
    assert(readPos == 100);

    // Looping flag must update cleanly on replay.
    assert(audioEngineSoundBufferPlay(buf, AUDIO_ENGINE_SOUND_BUFFER_PLAY_LOOPING));
    unsigned int status = 0;
    assert(audioEngineSoundBufferGetStatus(buf, &status));
    assert((status & AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING) != 0);
    assert((status & AUDIO_ENGINE_SOUND_BUFFER_STATUS_LOOPING) != 0);

    // Let dummy audio callback run concurrently while we lock/unlock.
    for (int i = 0; i < 5; ++i) {
        assert(audioEngineSoundBufferLock(buf, 0, 1024, &p1, &b1, &p2, &b2, AUDIO_ENGINE_SOUND_BUFFER_LOCK_FROM_WRITE_POS));
        memset(p1, static_cast<int>(i), b1);
        if (p2 != NULL && b2 > 0) {
            memset(p2, static_cast<int>(i), b2);
        }
        assert(audioEngineSoundBufferUnlock(buf, p1, b1, p2, b2));
        SDL_Delay(5);
    }

    assert(audioEngineSoundBufferStop(buf));
    assert(audioEngineSoundBufferPlay(buf, 0));
    assert(audioEngineSoundBufferGetStatus(buf, &status));
    assert((status & AUDIO_ENGINE_SOUND_BUFFER_STATUS_LOOPING) == 0);
    assert(audioEngineSoundBufferStop(buf));

    // Lock the buffer and intentionally call audioEngineExit() while writing == true:
    // must unconditionally free all memory without leaking!
    assert(audioEngineSoundBufferLock(buf, 0, 512, &p1, &b1, NULL, NULL, 0));
    audioEngineExit();

    // Re-init after exit must work cleanly with all slots available.
    assert(audioEngineInit());
    int slots[24];
    for (int i = 0; i < 24; ++i) {
        slots[i] = audioEngineCreateSoundBuffer(1024, 16, 1, 22050);
        assert(slots[i] == i);
    }
    for (int i = 0; i < 24; ++i) {
        assert(audioEngineSoundBufferRelease(slots[i]));
    }
    audioEngineExit();

    return 0;
}
