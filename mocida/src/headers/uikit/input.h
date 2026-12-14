#ifndef UIKIT_INPUT_H
#define UIKIT_INPUT_H

#include <SDL3/SDL.h>

/**
 * Polled input state for games: which keys, mouse buttons and gamepad
 * buttons are held right now, and where the gamepad sticks are. Keys and
 * mouse buttons follow the window's events (and the automation API's
 * `keydown` / `keyup`), so a hidden window can be driven by a test.
 */

/** 1 while the key named `name` (an SDL key name: "Space", "A", "Left",
 *  "Left Shift", "Return") is held. */
int UIInput_KeyDown(const char* name);

/** 1 while mouse button `button` (1 = left, 2 = middle, 3 = right) is held. */
int UIInput_MouseDown(int button);

/** Tracks the most recently used gamepad. Hotplug-safe: call once
 *  per frame; returns 1 when a pad is available (PS / Xbox / Switch / … —
 *  SDL's gamepad DB maps them to the same button indices). */
int UIInput_PollGamepad(void);

/** 1 while gamepad button `button` (an SDL_GamepadButton value: 0 = south,
 *  1 = east, 2 = west, 3 = north, ... 14 = dpad right) is held. */
int UIInput_PadButton(int button);

/** Gamepad axis `axis` (an SDL_GamepadAxis value: 0..3 sticks in -1..1,
 *  4..5 triggers in 0..1). */
float UIInput_PadAxis(int axis);

/** The connected gamepad's name, or "" (for picking button labels). */
const char* UIInput_PadName(void);

/**
 * Coarse family for UI prompts: "playstation", "xbox", "nintendo", or
 * "generic". Empty string when no pad. Based on SDL_GamepadType + name.
 */
const char* UIInput_PadKind(void);
/** Stable SDL instance id, or zero without a gamepad. */
unsigned int UIInput_PadId(void);
/** Last intentional input was a gamepad, independent of connection state. */
int UIInput_PadActive(void);
/** UI display family, including DualSense Edge and Switch 2. */
const char* UIInput_PadModel(void);

/**
 * Scales every later rumble. `scale` is 0..1 (0 is off, 1 is full).
 * The value is clamped. Returns the scale that was stored.
 */
float UIInput_SetRumbleScale(float scale);

/** The scale from `UIInput_SetRumbleScale` (1 until changed). */
float UIInput_RumbleScale(void);

/**
 * Vibrates the connected gamepad.
 *
 * `low` / `high` are the heavy and light motors, 0..1.
 * `left_trigger` / `right_trigger` are the trigger motors, 0..1
 * (Xbox-style pads; other pads ignore them).
 * `duration_ms` is how long the effect lasts. 0 stops it now.
 *
 * The stored scale is applied on top of these intensities.
 * Returns 1 when a pad accepted the effect.
 */
int UIInput_Rumble(float low, float high, float left_trigger, float right_trigger, int duration_ms);

/** Stops every motor. */
void UIInput_StopRumble(void);

/**
 * DualSense adaptive triggers (resistance / weapon click / trigger vibration).
 *
 * `side`: 0 = left (L2), 1 = right (R2).
 * `mode`: 0 = Off, 1 = Feedback (continuous resistance from `start`),
 *         2 = Weapon (resistance between `start` and `end`),
 *         3 = Vibration.
 * `start` / `end` / `force` / `frequency` / `amplitude` are 0..1 (clamped).
 * Unused parameters for a given mode are ignored.
 *
 * Uses `SDL_SendGamepadEffect` on PS5 DualSense pads. Returns 1 when a
 * compatible pad accepted the effect, 0 otherwise.
 */
int UIInput_SetAdaptiveTrigger(int side, int mode,
    float start, float end, float force,
    float frequency, float amplitude);

/** Turns both adaptive triggers off. */
void UIInput_ClearAdaptiveTriggers(void);

/** 1 when the connected pad supports adaptive triggers (DualSense / PS5). */
int UIInput_HasAdaptiveTriggers(void);

/** Marks `name` held or released as if its key event had arrived. */
void UIInput_SetKey(const char* name, int down);

/** Releases every key and mouse button (focus lost). */
void UIInput_Clear(void);

/**
 * Accumulated mouse motion since the last consume (SDL xrel/yrel).
 * Writes into `dx`/`dy` (nullable) then clears the accumulator.
 */
void UIInput_ConsumeMouseDelta(float* dx, float* dy);

/**
 * Enable/disable relative mouse mode on the focused window (FPS look).
 * Returns 1 on success. When enabled, the OS cursor is hidden and motion
 * is reported as deltas via `UIInput_ConsumeMouseDelta`.
 */
int UIInput_SetRelativeMouse(int enabled);

/** 1 while relative mouse mode is active. */
int UIInput_RelativeMouse(void);

#endif // UIKIT_INPUT_H
