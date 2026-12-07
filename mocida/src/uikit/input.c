#include <uikit/input.h>

static Uint8 g_keys[SDL_SCANCODE_COUNT];
static Uint8 g_mouse[8];
static SDL_Gamepad* g_pad = NULL;
static float g_rumbleScale = 1.0f;
static char g_padKind[32] = "";
static float g_mouseDx = 0.0f;
static float g_mouseDy = 0.0f;
static int g_relativeMouse = 0;
/* DualSense adaptive-trigger cache (DS5EffectsState_t trigger arrays). */
static Uint8 g_leftTriggerFx[11];
static Uint8 g_rightTriggerFx[11];

static float Clamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static Uint16 Motor(float intensity) {
    float v = Clamp01(intensity) * g_rumbleScale;
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 0xFFFF;
    return (Uint16)(v * 65535.0f);
}

static SDL_Scancode ScancodeOf(const char* name) {
    if (!name || !*name) return SDL_SCANCODE_UNKNOWN;
    /* Common game aliases — SDL3's canonical names are "Left Shift", etc. */
    if (!SDL_strcasecmp(name, "Shift") || !SDL_strcasecmp(name, "LShift")
        || !SDL_strcasecmp(name, "LeftShift") || !SDL_strcasecmp(name, "left shift"))
        return SDL_SCANCODE_LSHIFT;
    if (!SDL_strcasecmp(name, "RShift") || !SDL_strcasecmp(name, "RightShift")
        || !SDL_strcasecmp(name, "right shift"))
        return SDL_SCANCODE_RSHIFT;
    if (!SDL_strcasecmp(name, "LCtrl") || !SDL_strcasecmp(name, "LeftCtrl")
        || !SDL_strcasecmp(name, "left ctrl") || !SDL_strcasecmp(name, "Control"))
        return SDL_SCANCODE_LCTRL;
    if (!SDL_strcasecmp(name, "RCtrl") || !SDL_strcasecmp(name, "RightCtrl")
        || !SDL_strcasecmp(name, "right ctrl"))
        return SDL_SCANCODE_RCTRL;
    if (!SDL_strcasecmp(name, "LAlt") || !SDL_strcasecmp(name, "LeftAlt")
        || !SDL_strcasecmp(name, "left alt") || !SDL_strcasecmp(name, "Alt"))
        return SDL_SCANCODE_LALT;
    if (!SDL_strcasecmp(name, "RAlt") || !SDL_strcasecmp(name, "RightAlt")
        || !SDL_strcasecmp(name, "right alt"))
        return SDL_SCANCODE_RALT;
    SDL_Scancode sc = SDL_GetScancodeFromName(name);
    if (sc == SDL_SCANCODE_UNKNOWN) {
        const SDL_Keycode k = SDL_GetKeyFromName(name);
        if (k != SDLK_UNKNOWN) sc = SDL_GetScancodeFromKey(k, NULL);
    }
    return sc;
}

int UIInput_KeyDown(const char* name) {
    const SDL_Scancode sc = ScancodeOf(name);
    return (sc > SDL_SCANCODE_UNKNOWN && sc < SDL_SCANCODE_COUNT) ? g_keys[sc] : 0;
}

int UIInput_MouseDown(int button) {
    return (button > 0 && button < 8) ? g_mouse[button] : 0;
}

void UIInput_SetKey(const char* name, int down) {
    const SDL_Scancode sc = ScancodeOf(name);
    if (sc > SDL_SCANCODE_UNKNOWN && sc < SDL_SCANCODE_COUNT) g_keys[sc] = down ? 1 : 0;
}

void UIInput_Clear(void) {
    SDL_memset(g_keys, 0, sizeof(g_keys));
    SDL_memset(g_mouse, 0, sizeof(g_mouse));
    g_mouseDx = 0.0f;
    g_mouseDy = 0.0f;
}

void UIInput_ConsumeMouseDelta(float* dx, float* dy) {
    if (dx) *dx = g_mouseDx;
    if (dy) *dy = g_mouseDy;
    g_mouseDx = 0.0f;
    g_mouseDy = 0.0f;
}

int UIInput_SetRelativeMouse(int enabled) {
    SDL_Window* w = SDL_GetMouseFocus();
    if (!w) w = SDL_GetKeyboardFocus();
    if (!w) return 0;
    const bool on = enabled ? true : false;
    if (!SDL_SetWindowRelativeMouseMode(w, on)) return 0;
    g_relativeMouse = enabled ? 1 : 0;
    if (!enabled) {
        g_mouseDx = 0.0f;
        g_mouseDy = 0.0f;
    }
    return 1;
}

int UIInput_RelativeMouse(void) {
    return g_relativeMouse;
}

void UIInput__OnEvent(const SDL_Event* e) {
    switch (e->type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            if (e->key.scancode > SDL_SCANCODE_UNKNOWN && e->key.scancode < SDL_SCANCODE_COUNT)
                g_keys[e->key.scancode] = e->key.down ? 1 : 0;
            break;
        case SDL_EVENT_MOUSE_MOTION:
            g_mouseDx += e->motion.xrel;
            g_mouseDy += e->motion.yrel;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e->button.button < 8) g_mouse[e->button.button] = e->button.down ? 1 : 0;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            UIInput_Clear();
            if (g_relativeMouse) {
                UIInput_SetRelativeMouse(0);
            }
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            if (g_pad && SDL_GetGamepadID(g_pad) == e->gdevice.which) {
                SDL_RumbleGamepad(g_pad, 0, 0, 0);
                SDL_CloseGamepad(g_pad);
                g_pad = NULL;
                g_padKind[0] = '\0';
            }
            break;
        case SDL_EVENT_GAMEPAD_ADDED:
            /* Next PollGamepad will open the new pad. */
            if (!g_pad) { /* keep existing if already open */ }
            break;
        default:
            break;
    }
}

static void RefreshPadKind(void) {
    g_padKind[0] = '\0';
    if (!g_pad) return;
    SDL_GamepadType t = SDL_GetGamepadType(g_pad);
    const char* name = SDL_GetGamepadName(g_pad);
    const char* kind = "generic";
    switch (t) {
        case SDL_GAMEPAD_TYPE_PS3:
        case SDL_GAMEPAD_TYPE_PS4:
        case SDL_GAMEPAD_TYPE_PS5:
            kind = "playstation";
            break;
        case SDL_GAMEPAD_TYPE_XBOX360:
        case SDL_GAMEPAD_TYPE_XBOXONE:
            kind = "xbox";
            break;
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
        case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
            kind = "nintendo";
            break;
        default:
            if (name) {
                /* Name fallback when SDL type is standard/unknown. */
                if (SDL_strcasestr(name, "dualshock") || SDL_strcasestr(name, "dualsense")
                    || SDL_strcasestr(name, "playstation") || SDL_strcasestr(name, "sony"))
                    kind = "playstation";
                else if (SDL_strcasestr(name, "xbox") || SDL_strcasestr(name, "xinput"))
                    kind = "xbox";
                else if (SDL_strcasestr(name, "switch") || SDL_strcasestr(name, "joy-con")
                         || SDL_strcasestr(name, "joycon") || SDL_strcasestr(name, "pro controller"))
                    kind = "nintendo";
            }
            break;
    }
    SDL_strlcpy(g_padKind, kind, sizeof(g_padKind));
}

int UIInput_PollGamepad(void) {
    if (!(SDL_WasInit(SDL_INIT_GAMEPAD) & SDL_INIT_GAMEPAD)) {
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) return 0;
    }
    /* Still holding a live pad? */
    if (g_pad) {
        SDL_JoystickID id = SDL_GetGamepadID(g_pad);
        if (SDL_IsGamepad(id)) return 1;
        SDL_CloseGamepad(g_pad);
        g_pad = NULL;
        g_padKind[0] = '\0';
    }
    /* Hotplug: open the first available pad every time none is held. */
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (ids) {
        if (count > 0) {
            g_pad = SDL_OpenGamepad(ids[0]);
            if (g_pad) RefreshPadKind();
        }
        SDL_free(ids);
    }
    return g_pad != NULL;
}

int UIInput_PadButton(int button) {
    if (!g_pad || button < 0 || button >= SDL_GAMEPAD_BUTTON_COUNT) return 0;
    return SDL_GetGamepadButton(g_pad, (SDL_GamepadButton)button) ? 1 : 0;
}

float UIInput_PadAxis(int axis) {
    if (!g_pad || axis < 0 || axis >= SDL_GAMEPAD_AXIS_COUNT) return 0.0f;
    const Sint16 v = SDL_GetGamepadAxis(g_pad, (SDL_GamepadAxis)axis);
    return v < 0 ? (float)v / 32768.0f : (float)v / 32767.0f;
}

const char* UIInput_PadName(void) {
    const char* n = g_pad ? SDL_GetGamepadName(g_pad) : NULL;
    return n ? n : "";
}

const char* UIInput_PadKind(void) {
    if (!g_pad) return "";
    if (!g_padKind[0]) RefreshPadKind();
    return g_padKind;
}

float UIInput_SetRumbleScale(float scale) {
    g_rumbleScale = Clamp01(scale);
    return g_rumbleScale;
}

float UIInput_RumbleScale(void) {
    return g_rumbleScale;
}

int UIInput_Rumble(float low, float high, float left_trigger, float right_trigger, int duration_ms) {
    if (!UIInput_PollGamepad() || !g_pad) return 0;
    if (duration_ms < 0) duration_ms = 0;
    const int body = SDL_RumbleGamepad(
        g_pad, Motor(low), Motor(high), (Uint32)duration_ms) ? 1 : 0;
    const int triggers = SDL_RumbleGamepadTriggers(
        g_pad, Motor(left_trigger), Motor(right_trigger), (Uint32)duration_ms) ? 1 : 0;
    SDL_UpdateJoysticks();
    return body || triggers;
}

void UIInput_StopRumble(void) {
    if (!g_pad) return;
    SDL_RumbleGamepad(g_pad, 0, 0, 0);
    SDL_RumbleGamepadTriggers(g_pad, 0, 0, 0);
    SDL_UpdateJoysticks();
}

/* Packed DualSense effect state sent through SDL_SendGamepadEffect.
 * Layout matches HIDAPI DS5EffectsState_t (47 bytes). */
enum { kDS5EffectsSize = 47 };

static int Pos09(float v) {
    int n = (int)(Clamp01(v) * 9.0f + 0.5f);
    return n > 9 ? 9 : n;
}

static int Force08(float v) {
    int n = (int)(Clamp01(v) * 8.0f + 0.5f);
    return n > 8 ? 8 : n;
}

static int Freq255(float v) {
    int n = (int)(Clamp01(v) * 255.0f + 0.5f);
    if (n < 1) return 1;
    return n > 255 ? 255 : n;
}

static void PackTriggerEffect(Uint8 out[11], int mode,
    float start, float end, float force, float frequency, float amplitude)
{
    SDL_memset(out, 0, 11);
    const int startPos = Pos09(start);
    int endPos = Pos09(end);
    const int forceVal = Force08(force);
    const int ampVal = Force08(amplitude);
    const int freqVal = Freq255(frequency);
    switch (mode) {
    case 1: /* Feedback — continuous resistance from start */
        out[0] = 0x01;
        out[1] = (Uint8)startPos;
        out[2] = (Uint8)forceVal;
        break;
    case 2: /* Weapon — resistance between start and end */
        if (endPos <= startPos) endPos = startPos < 9 ? startPos + 1 : startPos;
        out[0] = 0x02;
        out[1] = (Uint8)startPos;
        out[2] = (Uint8)endPos;
        out[3] = (Uint8)forceVal;
        break;
    case 3: /* Vibration */
        out[0] = 0x06;
        out[1] = (Uint8)freqVal;
        out[2] = (Uint8)ampVal;
        break;
    default: /* Off */
        break;
    }
}

static int SendAdaptiveTriggers(void) {
    if (!UIInput_PollGamepad() || !g_pad) return 0;
    if (SDL_GetGamepadType(g_pad) != SDL_GAMEPAD_TYPE_PS5) return 0;

    Uint8 effects[kDS5EffectsSize];
    SDL_memset(effects, 0, sizeof(effects));
    /* ucEnableBits1: 0x04 = right trigger effect, 0x08 = left trigger effect */
    effects[0] = 0x04 | 0x08;
    SDL_memcpy(&effects[10], g_rightTriggerFx, 11);
    SDL_memcpy(&effects[21], g_leftTriggerFx, 11);

    const int ok = SDL_SendGamepadEffect(g_pad, effects, kDS5EffectsSize) ? 1 : 0;
    SDL_UpdateJoysticks();
    return ok;
}

int UIInput_HasAdaptiveTriggers(void) {
    if (!UIInput_PollGamepad() || !g_pad) return 0;
    return SDL_GetGamepadType(g_pad) == SDL_GAMEPAD_TYPE_PS5 ? 1 : 0;
}

int UIInput_SetAdaptiveTrigger(int side, int mode,
    float start, float end, float force,
    float frequency, float amplitude)
{
    if (side != 0 && side != 1) return 0;
    if (mode < 0 || mode > 3) mode = 0;
    Uint8* dest = side == 0 ? g_leftTriggerFx : g_rightTriggerFx;
    PackTriggerEffect(dest, mode, start, end, force, frequency, amplitude);
    return SendAdaptiveTriggers();
}

void UIInput_ClearAdaptiveTriggers(void) {
    SDL_memset(g_leftTriggerFx, 0, sizeof(g_leftTriggerFx));
    SDL_memset(g_rightTriggerFx, 0, sizeof(g_rightTriggerFx));
    if (!g_pad) return;
    (void)SendAdaptiveTriggers();
}
