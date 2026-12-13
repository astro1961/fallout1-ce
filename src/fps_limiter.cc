#include "fps_limiter.h"

#include <SDL.h>

namespace fallout {

FpsLimiter::FpsLimiter(unsigned int fps)
    : _fps(fps)
    , _counter(0)
    , _frequency(SDL_GetPerformanceFrequency())
{
}

void FpsLimiter::setFps(unsigned int fps)
{
    _fps = fps;
}

unsigned int FpsLimiter::fps() const
{
    return _fps;
}

void FpsLimiter::mark()
{
    if (_frequency == 0) {
        _frequency = SDL_GetPerformanceFrequency();
    }
    _counter = SDL_GetPerformanceCounter();
}

void FpsLimiter::throttle() const
{
    if (_fps == 0 || _frequency == 0 || _counter == 0) {
        return;
    }

    const uint64_t targetTicks = _frequency / _fps;
    if (targetTicks == 0) {
        return;
    }

    const uint64_t deadline = _counter + targetTicks;
    uint64_t now = SDL_GetPerformanceCounter();
    if (now >= deadline) {
        return;
    }

    // Sleep until ~1.5 ms before the deadline, then yield briefly for sub-ms pacing.
    const uint64_t spinMargin = (_frequency * 3) / 2000;
    while (now < deadline) {
        const uint64_t remaining = deadline - now;
        if (remaining > spinMargin) {
            const uint64_t sleepMs = ((remaining - spinMargin) * 1000) / _frequency;
            SDL_Delay(sleepMs > 0 ? static_cast<Uint32>(sleepMs) : 1);
        } else {
            SDL_Delay(0);
        }
        now = SDL_GetPerformanceCounter();
    }
}

} // namespace fallout
