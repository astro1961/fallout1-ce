#include "audio_engine.h"

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include <SDL.h>

namespace fallout {

#define AUDIO_ENGINE_SOUND_BUFFERS 32

struct AudioEngineSoundBuffer {
    bool active = false;
    unsigned int size = 0;
    int bitsPerSample = 0;
    int channels = 0;
    int rate = 0;
    unsigned char* data = NULL;
    int volume = SDL_MIX_MAXVOLUME;
    bool playing = false;
    bool looping = false;
    unsigned int pos = 0;
    SDL_AudioStream* stream = NULL;

    bool writing = false;
    unsigned int lockOffset = 0;
    unsigned int lockBytes1 = 0;
    unsigned int lockBytes2 = 0;
    std::vector<unsigned char> staging;

    std::mutex mutex;
};

extern bool GNW95_isActive;

static bool soundBufferIsValid(int soundBufferIndex);
static void audioEngineMixin(void* userData, Uint8* stream, int length);

static SDL_AudioSpec gAudioEngineSpec;
static SDL_AudioDeviceID gAudioEngineDeviceId = 0;
static bool gAudioEngineSubsystemInitialized = false;
static AudioEngineSoundBuffer gAudioEngineSoundBuffers[AUDIO_ENGINE_SOUND_BUFFERS];

static bool audioEngineIsInitialized()
{
    return gAudioEngineDeviceId != 0;
}

static bool soundBufferIsValid(int soundBufferIndex)
{
    return soundBufferIndex >= 0 && soundBufferIndex < AUDIO_ENGINE_SOUND_BUFFERS;
}

static unsigned int getFrameSize(const AudioEngineSoundBuffer* soundBuffer)
{
    return static_cast<unsigned int>((soundBuffer->bitsPerSample / 8) * soundBuffer->channels);
}

static unsigned int getWritePosLocked(const AudioEngineSoundBuffer* soundBuffer)
{
    unsigned int writePos = soundBuffer->pos;
    if (soundBuffer->playing && soundBuffer->size > 0) {
        // 15 ms lead in whole source frames.
        unsigned int frameSize = getFrameSize(soundBuffer);
        unsigned int leadFrames = static_cast<unsigned int>((static_cast<Uint64>(soundBuffer->rate) * 15u) / 1000u);
        unsigned int leadBytes = leadFrames * frameSize;
        writePos = static_cast<unsigned int>((static_cast<Uint64>(writePos) + leadBytes) % soundBuffer->size);
    }
    return writePos;
}

static void resetSoundBufferLocked(AudioEngineSoundBuffer* soundBuffer)
{
    soundBuffer->active = false;
    soundBuffer->playing = false;
    soundBuffer->looping = false;
    soundBuffer->writing = false;
    soundBuffer->pos = 0;
    soundBuffer->size = 0;
    soundBuffer->bitsPerSample = 0;
    soundBuffer->channels = 0;
    soundBuffer->rate = 0;
    soundBuffer->volume = SDL_MIX_MAXVOLUME;
    soundBuffer->lockOffset = 0;
    soundBuffer->lockBytes1 = 0;
    soundBuffer->lockBytes2 = 0;

    free(soundBuffer->data);
    soundBuffer->data = NULL;

    soundBuffer->staging.clear();
    soundBuffer->staging.shrink_to_fit();

    if (soundBuffer->stream != NULL) {
        SDL_FreeAudioStream(soundBuffer->stream);
        soundBuffer->stream = NULL;
    }
}

static void audioEngineMixin(void* userData, Uint8* stream, int length)
{
    (void)userData;

    if (length <= 0) {
        return;
    }

    memset(stream, gAudioEngineSpec.silence, static_cast<size_t>(length));

    if (!GNW95_isActive) {
        return;
    }

    unsigned char buffer[2048];

    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[index]);
        std::lock_guard<std::mutex> lock(soundBuffer->mutex);

        if (!soundBuffer->active || !soundBuffer->playing || soundBuffer->data == NULL || soundBuffer->stream == NULL) {
            continue;
        }

        unsigned int srcFrameSize = getFrameSize(soundBuffer);
        if (srcFrameSize == 0 || soundBuffer->size < srcFrameSize) {
            soundBuffer->playing = false;
            continue;
        }

        // Batch source audio into the SDL_AudioStream in chunks instead of one frame at a time.
        const unsigned int maxChunkBytes = std::max(srcFrameSize, 256u * srcFrameSize);
        int pos = 0;
        while (pos < length) {
            int remaining = length - pos;
            if (remaining > static_cast<int>(sizeof(buffer))) {
                remaining = static_cast<int>(sizeof(buffer));
            }

            // Ensure the conversion stream has enough converted data ready.
            while (SDL_AudioStreamAvailable(soundBuffer->stream) < remaining) {
                if (soundBuffer->pos >= soundBuffer->size) {
                    if (soundBuffer->looping) {
                        soundBuffer->pos = 0;
                    } else {
                        SDL_AudioStreamFlush(soundBuffer->stream);
                        break;
                    }
                }

                unsigned int availSrc = soundBuffer->size - soundBuffer->pos;
                unsigned int toPut = std::min(availSrc, maxChunkBytes);
                toPut -= (toPut % srcFrameSize);
                if (toPut == 0) {
                    if (soundBuffer->looping) {
                        soundBuffer->pos = 0;
                        continue;
                    } else {
                        soundBuffer->pos = soundBuffer->size;
                        SDL_AudioStreamFlush(soundBuffer->stream);
                        break;
                    }
                }

                if (SDL_AudioStreamPut(soundBuffer->stream, soundBuffer->data + soundBuffer->pos, static_cast<int>(toPut)) == -1) {
                    soundBuffer->playing = false;
                    break;
                }
                soundBuffer->pos += toPut;

                if (soundBuffer->pos >= soundBuffer->size && soundBuffer->looping) {
                    soundBuffer->pos = 0;
                }
            }

            int bytesRead = SDL_AudioStreamGet(soundBuffer->stream, buffer, remaining);
            if (bytesRead <= 0) {
                if (!soundBuffer->looping && soundBuffer->pos >= soundBuffer->size) {
                    soundBuffer->playing = false;
                }
                break;
            }

            SDL_MixAudioFormat(stream + pos, buffer, gAudioEngineSpec.format, static_cast<Uint32>(bytesRead), soundBuffer->volume);
            pos += bytesRead;
        }
    }
}

bool audioEngineInit()
{
    if (audioEngineIsInitialized()) {
        return true;
    }

    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
            return false;
        }
        gAudioEngineSubsystemInitialized = true;
    }

    SDL_AudioSpec desiredSpec;
    SDL_zero(desiredSpec);
    desiredSpec.freq = 48000;
    desiredSpec.format = AUDIO_S16;
    desiredSpec.channels = 2;
    desiredSpec.samples = 1024;
    desiredSpec.callback = audioEngineMixin;

    gAudioEngineDeviceId = SDL_OpenAudioDevice(NULL, 0, &desiredSpec, &gAudioEngineSpec, SDL_AUDIO_ALLOW_ANY_CHANGE);
    if (gAudioEngineDeviceId == 0) {
        if (gAudioEngineSubsystemInitialized) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            gAudioEngineSubsystemInitialized = false;
        }
        return false;
    }

    SDL_PauseAudioDevice(gAudioEngineDeviceId, 0);

    return true;
}

void audioEngineExit()
{
    if (audioEngineIsInitialized()) {
        SDL_CloseAudioDevice(gAudioEngineDeviceId);
        gAudioEngineDeviceId = 0;
    }

    // Unconditionally release all buffers even if a slot was mid-write.
    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[index]);
        std::lock_guard<std::mutex> lock(soundBuffer->mutex);
        resetSoundBufferLocked(soundBuffer);
    }

    if (gAudioEngineSubsystemInitialized) {
        if (SDL_WasInit(SDL_INIT_AUDIO)) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
        gAudioEngineSubsystemInitialized = false;
    }
}

void audioEnginePause()
{
    if (audioEngineIsInitialized()) {
        SDL_PauseAudioDevice(gAudioEngineDeviceId, 1);
    }
}

void audioEngineResume()
{
    if (audioEngineIsInitialized()) {
        SDL_PauseAudioDevice(gAudioEngineDeviceId, 0);
    }
}

int audioEngineCreateSoundBuffer(unsigned int size, int bitsPerSample, int channels, int rate)
{
    if (!audioEngineIsInitialized()) {
        return -1;
    }

    if (size == 0 || rate <= 0) {
        return -1;
    }

    if (bitsPerSample != 8 && bitsPerSample != 16) {
        return -1;
    }

    if (channels != 1 && channels != 2) {
        return -1;
    }

    unsigned int frameSize = static_cast<unsigned int>((bitsPerSample / 8) * channels);
    if (size < frameSize) {
        return -1;
    }

    for (int index = 0; index < AUDIO_ENGINE_SOUND_BUFFERS; index++) {
        AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[index]);
        std::lock_guard<std::mutex> lock(soundBuffer->mutex);

        if (!soundBuffer->active) {
            unsigned char* data = static_cast<unsigned char*>(calloc(1, size));
            if (data == NULL) {
                return -1;
            }

            SDL_AudioStream* audioStream = SDL_NewAudioStream(
                bitsPerSample == 16 ? AUDIO_S16 : AUDIO_S8,
                static_cast<Uint8>(channels),
                rate,
                gAudioEngineSpec.format,
                gAudioEngineSpec.channels,
                gAudioEngineSpec.freq);
            if (audioStream == NULL) {
                free(data);
                return -1;
            }

            soundBuffer->active = true;
            soundBuffer->size = size;
            soundBuffer->bitsPerSample = bitsPerSample;
            soundBuffer->channels = channels;
            soundBuffer->rate = rate;
            soundBuffer->volume = SDL_MIX_MAXVOLUME;
            soundBuffer->playing = false;
            soundBuffer->looping = false;
            soundBuffer->pos = 0;
            soundBuffer->writing = false;
            soundBuffer->lockOffset = 0;
            soundBuffer->lockBytes1 = 0;
            soundBuffer->lockBytes2 = 0;
            soundBuffer->data = data;
            soundBuffer->stream = audioStream;
            return index;
        }
    }

    return -1;
}

bool audioEngineSoundBufferRelease(int soundBufferIndex)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    resetSoundBufferLocked(soundBuffer);

    return true;
}

bool audioEngineSoundBufferSetVolume(int soundBufferIndex, int volume)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    soundBuffer->volume = std::clamp(volume, 0, SDL_MIX_MAXVOLUME);

    return true;
}

bool audioEngineSoundBufferGetVolume(int soundBufferIndex, int* volumePtr)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex) || volumePtr == NULL) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    *volumePtr = soundBuffer->volume;

    return true;
}

bool audioEngineSoundBufferSetPan(int soundBufferIndex, int pan)
{
    (void)pan;

    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    return true;
}

bool audioEngineSoundBufferPlay(int soundBufferIndex, unsigned int flags)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    if (!soundBuffer->playing && soundBuffer->pos >= soundBuffer->size) {
        soundBuffer->pos = 0;
        if (soundBuffer->stream != NULL) {
            SDL_AudioStreamClear(soundBuffer->stream);
        }
    }

    soundBuffer->playing = true;
    soundBuffer->looping = (flags & AUDIO_ENGINE_SOUND_BUFFER_PLAY_LOOPING) != 0;

    return true;
}

bool audioEngineSoundBufferStop(int soundBufferIndex)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    soundBuffer->playing = false;

    return true;
}

bool audioEngineSoundBufferGetCurrentPosition(int soundBufferIndex, unsigned int* readPosPtr, unsigned int* writePosPtr)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    if (readPosPtr != NULL) {
        *readPosPtr = soundBuffer->pos < soundBuffer->size ? soundBuffer->pos : 0;
    }

    if (writePosPtr != NULL) {
        *writePosPtr = getWritePosLocked(soundBuffer);
    }

    return true;
}

bool audioEngineSoundBufferSetCurrentPosition(int soundBufferIndex, unsigned int pos)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active || soundBuffer->size == 0) {
        return false;
    }

    unsigned int frameSize = getFrameSize(soundBuffer);
    unsigned int wrappedPos = pos % soundBuffer->size;
    if (frameSize > 1) {
        wrappedPos -= (wrappedPos % frameSize);
    }

    soundBuffer->pos = wrappedPos;
    if (soundBuffer->stream != NULL) {
        SDL_AudioStreamClear(soundBuffer->stream);
    }

    return true;
}

bool audioEngineSoundBufferLock(int soundBufferIndex, unsigned int writePos, unsigned int writeBytes, void** audioPtr1, unsigned int* audioBytes1, void** audioPtr2, unsigned int* audioBytes2, unsigned int flags)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    if (audioPtr1 == NULL || audioBytes1 == NULL) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active || soundBuffer->writing) {
        return false;
    }

    if ((flags & AUDIO_ENGINE_SOUND_BUFFER_LOCK_FROM_WRITE_POS) != 0) {
        writePos = getWritePosLocked(soundBuffer);
    }

    if ((flags & AUDIO_ENGINE_SOUND_BUFFER_LOCK_ENTIRE_BUFFER) != 0) {
        writeBytes = soundBuffer->size;
    }

    if (writePos >= soundBuffer->size || writeBytes == 0 || writeBytes > soundBuffer->size) {
        return false;
    }

    unsigned int firstLen = std::min(writeBytes, soundBuffer->size - writePos);
    unsigned int secondLen = writeBytes - firstLen;
    if (secondLen > 0 && (audioPtr2 == NULL || audioBytes2 == NULL)) {
        secondLen = 0;
        writeBytes = firstLen;
    }

    if (soundBuffer->staging.size() < writeBytes) {
        soundBuffer->staging.resize(writeBytes);
    }

    *audioPtr1 = soundBuffer->staging.data();
    *audioBytes1 = firstLen;

    if (secondLen > 0) {
        *audioPtr2 = soundBuffer->staging.data() + firstLen;
        *audioBytes2 = secondLen;
    } else {
        if (audioPtr2 != NULL) {
            *audioPtr2 = NULL;
        }
        if (audioBytes2 != NULL) {
            *audioBytes2 = 0;
        }
    }

    soundBuffer->writing = true;
    soundBuffer->lockOffset = writePos;
    soundBuffer->lockBytes1 = firstLen;
    soundBuffer->lockBytes2 = secondLen;

    return true;
}

bool audioEngineSoundBufferUnlock(int soundBufferIndex, void* audioPtr1, unsigned int audioBytes1, void* audioPtr2, unsigned int audioBytes2)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active || !soundBuffer->writing) {
        return false;
    }

    // Always release the write lock even if arguments are invalid so the slot can never wedge.
    soundBuffer->writing = false;

    const unsigned char* expectedPtr1 = soundBuffer->staging.data();
    const unsigned char* expectedPtr2 = soundBuffer->lockBytes2 > 0
        ? (soundBuffer->staging.data() + soundBuffer->lockBytes1)
        : NULL;

    if (audioBytes1 > soundBuffer->lockBytes1 || audioBytes2 > soundBuffer->lockBytes2) {
        return false;
    }

    if (audioBytes1 > 0 && audioPtr1 != expectedPtr1) {
        return false;
    }

    if (audioBytes2 > 0 && audioPtr2 != expectedPtr2) {
        return false;
    }

    if (audioBytes1 > 0) {
        memcpy(soundBuffer->data + soundBuffer->lockOffset, expectedPtr1, audioBytes1);
    }

    if (audioBytes2 > 0) {
        memcpy(soundBuffer->data, expectedPtr2, audioBytes2);
    }

    return true;
}

bool audioEngineSoundBufferGetStatus(int soundBufferIndex, unsigned int* statusPtr)
{
    if (!audioEngineIsInitialized()) {
        return false;
    }

    if (!soundBufferIsValid(soundBufferIndex)) {
        return false;
    }

    AudioEngineSoundBuffer* soundBuffer = &(gAudioEngineSoundBuffers[soundBufferIndex]);
    std::lock_guard<std::mutex> lock(soundBuffer->mutex);

    if (!soundBuffer->active) {
        return false;
    }

    if (statusPtr == NULL) {
        return false;
    }

    *statusPtr = 0;

    if (soundBuffer->playing) {
        *statusPtr |= AUDIO_ENGINE_SOUND_BUFFER_STATUS_PLAYING;

        if (soundBuffer->looping) {
            *statusPtr |= AUDIO_ENGINE_SOUND_BUFFER_STATUS_LOOPING;
        }
    }

    return true;
}

} // namespace fallout
