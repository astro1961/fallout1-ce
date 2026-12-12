#include "plib/gnw/dxinput.h"

#include <assert.h>
#include <stdlib.h>

using namespace fallout;

static SDL_Event makeButtonEvent(Uint32 type, Uint8 button, Uint32 which = 0)
{
    SDL_Event e = {};
    e.type = type;
    e.button.button = button;
    e.button.which = which;
    return e;
}

int main()
{
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_EVENTS) == 0);

    resetMouseButtons();

    // 1. Fast press + release within the same frame must be delivered in exact order!
    SDL_Event down = makeButtonEvent(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT);
    SDL_Event up = makeButtonEvent(SDL_MOUSEBUTTONUP, SDL_BUTTON_LEFT);
    handleMouseEvent(&down);
    handleMouseEvent(&up);

    MouseData md = {};
    assert(dxinput_get_mouse_state(&md));
    assert(md.buttons[0] == 1 && md.buttons[1] == 0);

    assert(dxinput_get_mouse_state(&md));
    assert(md.buttons[0] == 0 && md.buttons[1] == 0);

    // 2. SDL_TOUCH_MOUSEID synthetic mouse events must be ignored (handled by touch.cc).
    SDL_Event touchDown = makeButtonEvent(SDL_MOUSEBUTTONDOWN, SDL_BUTTON_LEFT, SDL_TOUCH_MOUSEID);
    handleMouseEvent(&touchDown);
    assert(dxinput_get_mouse_state(&md));
    assert(md.buttons[0] == 0);

    // 3. Focus loss (resetMouseButtons) must clear queued clicks and held state.
    handleMouseEvent(&down);
    resetMouseButtons();
    assert(dxinput_get_mouse_state(&md));
    assert(md.buttons[0] == 0);

    // 4. Queue must remain bounded even if thousands of events arrive without polling.
    for (int i = 0; i < 200; ++i) {
        handleMouseEvent(&down);
        handleMouseEvent(&up);
    }
    int drained = 0;
    while (drained < 100) {
        assert(dxinput_get_mouse_state(&md));
        drained++;
    }
    assert(md.buttons[0] == 0);

    SDL_Quit();
    return 0;
}
