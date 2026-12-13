#include "plib/gnw/dxinput.h"

#include <deque>

namespace fallout {

static constexpr size_t kMaxQueuedButtonStates = 64;

static bool dxinput_mouse_init();
static void dxinput_mouse_exit();
static bool dxinput_keyboard_init();
static void dxinput_keyboard_exit();

static int gMouseWheelDeltaX = 0;
static int gMouseWheelDeltaY = 0;
static Uint32 gTrackedButtonMask = 0;
static std::deque<Uint32> gQueuedButtonStates;
static bool gMouseCaptureManaged = false;
static bool gMouseCaptured = false;

// 0x4E0400
bool dxinput_init()
{
    if (SDL_InitSubSystem(SDL_INIT_EVENTS) != 0) {
        return false;
    }

    if (!dxinput_mouse_init()) {
        goto err;
    }

    if (!dxinput_keyboard_init()) {
        goto err;
    }

    return true;

err:

    dxinput_mouse_exit();

    return false;
}

// 0x4E0478
void dxinput_exit()
{
    dxinput_mouse_exit();
    SDL_QuitSubSystem(SDL_INIT_EVENTS);
}

// 0x4E04E8
bool dxinput_acquire_mouse()
{
    return true;
}

// 0x4E0514
bool dxinput_unacquire_mouse()
{
    return true;
}

// 0x4E053C
bool dxinput_get_mouse_state(MouseData* mouseState)
{
    SDL_PumpEvents();

    if (gMouseCaptureManaged && !gMouseCaptured) {
        // Pointer is outside the focused game window: discard stray relative deltas so
        // the Wayland/desktop cursor can move freely into the window without trapping.
        SDL_GetRelativeMouseState(NULL, NULL);
        mouseState->x = 0;
        mouseState->y = 0;
        if (!gQueuedButtonStates.empty()) {
            Uint32 buttons = gQueuedButtonStates.front();
            gQueuedButtonStates.pop_front();
            mouseState->buttons[0] = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
            mouseState->buttons[1] = (buttons & SDL_BUTTON(SDL_BUTTON_RIGHT)) != 0;
        } else {
            mouseState->buttons[0] = 0;
            mouseState->buttons[1] = 0;
        }
        mouseState->wheelX = 0;
        mouseState->wheelY = 0;
        gMouseWheelDeltaX = 0;
        gMouseWheelDeltaY = 0;
        return true;
    }

    Uint32 buttons = SDL_GetRelativeMouseState(&(mouseState->x), &(mouseState->y));
    if (!gQueuedButtonStates.empty()) {
        buttons = gQueuedButtonStates.front();
        gQueuedButtonStates.pop_front();
    }

    mouseState->buttons[0] = (buttons & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
    mouseState->buttons[1] = (buttons & SDL_BUTTON(SDL_BUTTON_RIGHT)) != 0;
    mouseState->wheelX = gMouseWheelDeltaX;
    mouseState->wheelY = gMouseWheelDeltaY;

    gMouseWheelDeltaX = 0;
    gMouseWheelDeltaY = 0;

    return true;
}

// 0x4E05A8
bool dxinput_acquire_keyboard()
{
    return true;
}

// 0x4E05D4
bool dxinput_unacquire_keyboard()
{
    return true;
}

// 0x4E05FC
bool dxinput_flush_keyboard_buffer()
{
    SDL_FlushEvents(SDL_KEYDOWN, SDL_TEXTINPUT);
    return true;
}

// 0x4E0650
bool dxinput_read_keyboard_buffer(KeyboardData* keyboardData)
{
    (void)keyboardData;
    return true;
}

// 0x4E070C
bool dxinput_mouse_init()
{
    resetMouseButtons();
#ifdef SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");
#endif
    gMouseCaptureManaged = true;
    gMouseCaptured = false;

    // Only engage relative mouse mode immediately if the cursor is already well inside
    // the focused window (away from Wayland/Hyprland resize borders). Otherwise keep
    // relative mode off until the pointer moves cleanly into the client interior.
    SDL_Window* mouseWin = SDL_GetMouseFocus();
    SDL_Window* kbWin = SDL_GetKeyboardFocus();
    if (mouseWin != NULL && mouseWin == kbWin) {
        int winW = 0;
        int winH = 0;
        int mx = 0;
        int my = 0;
        SDL_GetWindowSize(mouseWin, &winW, &winH);
        SDL_GetMouseState(&mx, &my);
        constexpr int kBorderMargin = 32;
        int marginX = (winW > kBorderMargin * 3) ? kBorderMargin : 0;
        int marginY = (winH > kBorderMargin * 3) ? kBorderMargin : 0;
        if (mx >= marginX && mx < winW - marginX && my >= marginY && my < winH - marginY) {
            dxinput_set_mouse_captured(true);
        } else {
            SDL_SetRelativeMouseMode(SDL_FALSE);
        }
    } else {
        SDL_SetRelativeMouseMode(SDL_FALSE);
    }
    return true;
}

// 0x4E078C
void dxinput_mouse_exit()
{
    SDL_SetRelativeMouseMode(SDL_FALSE);
    gMouseCaptured = false;
    gMouseCaptureManaged = false;
    resetMouseButtons();
}

// 0x4E07B8
bool dxinput_keyboard_init()
{
    return true;
}

// 0x4E0874
void dxinput_keyboard_exit()
{
}

void resetMouseButtons()
{
    gTrackedButtonMask = 0;
    gQueuedButtonStates.clear();
    gMouseWheelDeltaX = 0;
    gMouseWheelDeltaY = 0;
}

void dxinput_set_mouse_captured(bool captured)
{
    if (!gMouseCaptureManaged) {
        return;
    }

    if (captured == gMouseCaptured) {
        return;
    }

    if (captured) {
        if (SDL_SetRelativeMouseMode(SDL_TRUE) == 0) {
            gMouseCaptured = true;
            // Discard any accumulated delta from before capture started.
            SDL_GetRelativeMouseState(NULL, NULL);
        }
    } else {
        SDL_SetRelativeMouseMode(SDL_FALSE);
        gMouseCaptured = false;
        resetMouseButtons();
    }
}

bool dxinput_is_mouse_captured()
{
    return !gMouseCaptureManaged || gMouseCaptured;
}

void handleMouseEvent(SDL_Event* event)
{
    if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP) {
        if (event->button.which == SDL_TOUCH_MOUSEID) {
            return;
        }

        Uint32 mask = 0;
        if (event->button.button == SDL_BUTTON_LEFT) {
            mask = SDL_BUTTON(SDL_BUTTON_LEFT);
        } else if (event->button.button == SDL_BUTTON_RIGHT) {
            mask = SDL_BUTTON(SDL_BUTTON_RIGHT);
        } else {
            return;
        }

        Uint32 next = (event->type == SDL_MOUSEBUTTONDOWN)
            ? (gTrackedButtonMask | mask)
            : (gTrackedButtonMask & ~mask);
        if (next != gTrackedButtonMask) {
            gTrackedButtonMask = next;
            if (gQueuedButtonStates.size() >= kMaxQueuedButtonStates) {
                gQueuedButtonStates.pop_front();
            }
            gQueuedButtonStates.push_back(next);
        }
    } else if (event->type == SDL_MOUSEWHEEL) {
        gMouseWheelDeltaX += event->wheel.x;
        gMouseWheelDeltaY += event->wheel.y;
    }
}

} // namespace fallout
