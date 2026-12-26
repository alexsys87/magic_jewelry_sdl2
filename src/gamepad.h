#ifndef GAMEPAD_H
#define GAMEPAD_H

#include <SDL2/SDL.h>
#include <stdbool.h>

/*
 * SDL2 GameController (gamepad) support, up to two pads:
 *   pad 1 (first opened controller) -> player 1 input
 *   pad 2 (second opened controller) -> player 2 input
 * The keyboard stays active in parallel: gamepad_poll() only ORs pad state into the
 * caller's Input structs already filled from the keyboard.
 *
 * Mapping (physical positions, SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS=0):
 *   D-pad / left stick (deadzone 0.5)        -> up/down/left/right
 *   A (bottom face button)                   -> a (primary action / jump)
 *   B / X / LB / RB / trigger axes           -> b (secondary action / run / fire)
 *   START                                    -> start
 *   BACK                                     -> select
 *
 * Hot-plugging: forward SDL_CONTROLLERDEVICEADDED / REMOVED events to
 * gamepad_handle_event().  Safe when SDL controller support or hardware is absent.
 */

/* Generic controller state (also used for keyboard input). */
typedef struct {
    bool up, down, left, right;
    bool a, b;
    bool start, select;
} Input;

typedef struct {
    bool up, down, left, right;
    bool a, b;
    bool start, select;
} GamepadState;

/* Pure mapping helpers (exposed for automated tests); OR into the output, never clear. */
void gamepad_stick_to_dpad(float x, float y, GamepadState *st);
void gamepad_map_state(const GamepadState *st, Input *out);

/* Initialize controller subsystem and open the first two connected controllers. */
bool gamepad_init(void);
void gamepad_shutdown(void);

/* Feed one SDL event: opens a pad on ADDED (device index), closes it on REMOVED (instance id). */
void gamepad_handle_event(const SDL_Event *ev);

/* OR pad 1 into p1 and pad 2 into p2 (NULL pointers are ignored). */
void gamepad_poll(Input *p1, Input *p2);

/* Number of currently opened controllers (0..2). */
int gamepad_count(void);

#endif /* GAMEPAD_H */
