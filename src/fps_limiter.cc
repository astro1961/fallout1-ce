#include "fps_limiter.h"

#include <SDL.h>

namespace fallout {

FpsLimiter::FpsLimiter(unsigned int fps)
    : _fps(fps)
    , _ticks(0)
{
}

void FpsLimiter::mark()
{
    _ticks = SDL_GetTicks();
}

void FpsLimiter::throttle() const
{
    if (_fps == 0) {
        return;
    }

    const Uint32 target = 1000 / _fps;
    const Uint32 elapsed = SDL_GetTicks() - _ticks;
    if (elapsed < target) {
        SDL_Delay(target - elapsed);
    }
}

} // namespace fallout
