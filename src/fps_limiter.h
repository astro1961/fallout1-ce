#ifndef FALLOUT_FPS_LIMITER_H_
#define FALLOUT_FPS_LIMITER_H_

#include <stdint.h>

namespace fallout {

class FpsLimiter {
public:
    FpsLimiter(unsigned int fps = 60);
    void setFps(unsigned int fps);
    unsigned int fps() const;
    void mark();
    void throttle() const;

private:
    unsigned int _fps;
    uint64_t _counter;
    uint64_t _frequency;
};

} // namespace fallout

#endif /* FALLOUT_FPS_LIMITER_H_ */
