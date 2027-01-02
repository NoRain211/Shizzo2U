#include "input_host_win32.h"
#include "input_bindings.h"
#include "input_pulse_source.h"
#include "input_keyboard_win32.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <SDL3/SDL.h>

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* Protects cross-thread pad handles/metadata, vibration stop, owner thread id and keyboard port. */
#ifdef _WIN32
static SRWLOCK host_lock = SRWLOCK_INIT;
#define lock_host() AcquireSRWLockExclusive(&host_lock)
#define unlock_host() ReleaseSRWLockExclusive(&host_lock)
#else
#include <pthread.h>
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;
#define lock_host() pthread_mutex_lock(&host_lock)
#define unlock_host() pthread_mutex_unlock(&host_lock)
#endif

enum {
    XBOX_LEFT_THUMB = 0x0040u,
    XBOX_RIGHT_THUMB = 0x0080u,
    /* The game resends motors every frame; a stalled game stops rumbling. */
    RUMBLE_DURATION_MS = 1000u,
};

/* What a port holds: a gamepad and its joystick, or, for a device SDL has no
   gamepad mapping for, the joystick alone. Written by the owner under lock_host. */
typedef struct PadSlot {
    SDL_Gamepad *pad;
    SDL_Joystick *joystick; /* NULL for an empty port */
    char id[RECOMP_INPUT_PAD_ID_MAX];
    char name[RECOMP_INPUT_PAD_NAME_MAX]; /* SDL frees its name with the pad, so the menus get this copy */
} PadSlot;
static PadSlot slots[RECOMP_INPUT_PORT_COUNT];
static bool vibration_stopped; /* under lock_host */
static uint8_t pad_poll_seen;
static uint8_t keyboard[RECOMP_INPUT_KEY_COUNT];
static uint32_t keyboard_port;
static unsigned socd_mode;       /* RecompInputSocd; under lock_host */
static unsigned stick_deadzone;  /* percent; under lock_host */
static bool last_input_keyboard;
static bool port_keyboard_used[RECOMP_INPUT_PORT_COUNT]; /* under lock_host */
static uint32_t keyboard_snapshot_port;
static uint32_t keyboard_snapshot_generation;
static uint8_t keyboard_snapshot_seen;
static bool keyboard_last_focused;
static uint32_t keyboard_text_exit_generation;

#ifdef _WIN32
static uint8_t async_swallowed[RECOMP_INPUT_KEY_COUNT];
static unsigned async_swallowed_count;
static bool text_wanted_last;
#ifdef RECOMP_INPUT_TEST_FOCUSED
static const uint8_t *test_async_keys;

void recomp_input_host_test_set_async_keys(const uint8_t *keys)
{
    test_async_keys = keys;
}
#endif

static bool async_key_down(int key)
{
    if (key < 0 || key >= (int)RECOMP_INPUT_KEY_COUNT) return false;
#ifdef RECOMP_INPUT_TEST_FOCUSED
    if (test_async_keys != NULL) return test_async_keys[key] != 0u;
#endif
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

static bool is_modifier_vk(int key)
{
    return key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT ||
        key == VK_CONTROL || key == VK_LCONTROL || key == VK_RCONTROL ||
        key == VK_MENU || key == VK_LMENU || key == VK_RMENU;
}

static void set_async_swallowed(int key, bool swallowed)
{
    const uint8_t next = swallowed ? 1u : 0u;
    if (async_swallowed[key] != next) {
        async_swallowed[key] = next;
        if (swallowed) ++async_swallowed_count;
        else --async_swallowed_count;
    }
}

static void swallow_held_async_keys(void)
{
    for (int k = 0; k < (int)RECOMP_INPUT_KEY_COUNT; ++k) {
        if (async_key_down(k)) set_async_swallowed(k, true);
    }
}

static void clear_async_swallow(void)
{
    if (async_swallowed_count != 0u) {
        memset(async_swallowed, 0, sizeof async_swallowed);
        async_swallowed_count = 0u;
    }
}

static bool alt_held(void)
{
    return keyboard[VK_MENU] != 0u || async_key_down(VK_MENU);
}

static void sync_text_swallow(bool text_wanted, bool clear_cached_keyboard)
{
    const uint32_t exit_gen = recomp_input_keyboard_text_exit_generation();
    const bool exited = keyboard_text_exit_generation != exit_gen;
    const bool entered = text_wanted && !text_wanted_last;
    text_wanted_last = text_wanted;
    if (exited) {
        keyboard_text_exit_generation = exit_gen;
        if (clear_cached_keyboard) memset(keyboard, 0, sizeof keyboard);
    }
    if (entered || exited) swallow_held_async_keys();
    if (alt_held() && async_key_down(VK_TAB)) set_async_swallowed(VK_TAB, true);
    if (!text_wanted && async_swallowed_count != 0u) {
        for (int k = 0; k < (int)RECOMP_INPUT_KEY_COUNT; ++k) {
            if (async_swallowed[k] && !async_key_down(k)) {
                async_swallowed[k] = 0u;
                if (--async_swallowed_count == 0u) break;
            }
        }
    }
}

/* Modifier guards queried via recomp_input_host_key() keep seeing physically
   held Shift/Ctrl/Alt across focus regain even when D3D11 did not cache
   WM_SYSKEYDOWN, while bound game actions and rebind presses still swallow
   stale held Shift/Ctrl until release. */
static bool pressed_key(int key, bool ignore_modifier_swallow)
{
    if (key < 0 || key >= (int)RECOMP_INPUT_KEY_COUNT) return false;
    if (recomp_input_keyboard_text_wanted()) return false;
    if (key == VK_TAB && alt_held()) {
        if (async_key_down(VK_TAB)) set_async_swallowed(VK_TAB, true);
        return false;
    }
    const bool swallowed = async_swallowed[key] != 0u &&
        !(ignore_modifier_swallow && is_modifier_vk(key));
    return keyboard[key] != 0u || (!swallowed && async_key_down(key));
}

static bool pressed(int key)
{
    return pressed_key(key, false);
}

static bool focused(void)
{
#ifndef RECOMP_INPUT_TEST_FOCUSED
    static bool cached_valid;
    static bool cached_value;
    static unsigned long long cached_ms;
    const unsigned long long now = GetTickCount64();
    if (cached_valid && now == cached_ms) return cached_value;
#endif
    HWND fg = GetForegroundWindow();
    bool is_fg = false;
    if (fg != NULL) {
        DWORD foreground_process = 0;
        GetWindowThreadProcessId(fg, &foreground_process);
        is_fg = foreground_process == GetCurrentProcessId();
    }
#ifndef RECOMP_INPUT_TEST_FOCUSED
    cached_value = is_fg;
    cached_ms = now;
    cached_valid = true;
#endif
    return is_fg;
}

static unsigned long long tick_ms(void)
{
    return GetTickCount64();
}
#else
/* Virtual-key codes the keyboard model is indexed by; the SDL_GPU presenter
   forwards SDL key events under these codes. */
enum {
    VK_BACK = 0x08, VK_TAB = 0x09, VK_RETURN = 0x0d, VK_SHIFT = 0x10, VK_CONTROL = 0x11, VK_MENU = 0x12,
    VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_F1 = 0x70, VK_F2 = 0x71, VK_F3 = 0x72,
    VK_F4 = 0x73, VK_F5 = 0x74, VK_F6 = 0x75, VK_F9 = 0x78, VK_F12 = 0x7b,
    VK_OEM_PLUS = 0xbb, VK_OEM_MINUS = 0xbd, VK_OEM_PERIOD = 0xbe, VK_OEM_3 = 0xc0, VK_OEM_4 = 0xdb, VK_OEM_5 = 0xdc, VK_OEM_6 = 0xdd, VK_ESCAPE = 0x1b,
};

static void swallow_held_async_keys(void) {}
static void clear_async_swallow(void) {}

static void sync_text_swallow(bool text_wanted, bool clear_cached_keyboard)
{
    (void)text_wanted;
    const uint32_t exit_gen = recomp_input_keyboard_text_exit_generation();
    if (keyboard_text_exit_generation != exit_gen) {
        keyboard_text_exit_generation = exit_gen;
        if (clear_cached_keyboard) memset(keyboard, 0, sizeof keyboard);
    }
}

static bool pressed(int key)
{
    if (key < 0 || key >= (int)RECOMP_INPUT_KEY_COUNT) return false;
    if (recomp_input_keyboard_text_wanted()) return false;
    if (key == VK_TAB && keyboard[VK_MENU] != 0u) return false;
    return keyboard[key] != 0u;
}

static bool pressed_key(int key, bool ignore_modifier_swallow)
{
    (void)ignore_modifier_swallow;
    return pressed(key);
}

static bool focused(void)
{
#ifndef RECOMP_INPUT_TEST_FOCUSED
    static bool cached_valid;
    static bool cached_value;
    static unsigned long long cached_ms;
    const unsigned long long now = SDL_GetTicks();
    if (cached_valid && now == cached_ms) return cached_value;
#endif
    const bool is_fg = SDL_GetKeyboardFocus() != NULL;
#ifndef RECOMP_INPUT_TEST_FOCUSED
    cached_value = is_fg;
    cached_ms = now;
    cached_valid = true;
#endif
    return is_fg;
}

static unsigned long long tick_ms(void)
{
    return SDL_GetTicks();
}
#endif

static bool trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("RECOMP_INPUT_TRACE") != NULL;
    return enabled != 0;
}

/* Maps each host pad source index (input_bindings.h) to its SDL button or axis. */
static const struct { int button, axis; } sdl_pad_sources[RECOMP_INPUT_PAD_SOURCE_COUNT] = {
    [RECOMP_INPUT_PAD_SOURCE_A] = {SDL_GAMEPAD_BUTTON_SOUTH, -1},
    [RECOMP_INPUT_PAD_SOURCE_B] = {SDL_GAMEPAD_BUTTON_EAST, -1},
    [RECOMP_INPUT_PAD_SOURCE_X] = {SDL_GAMEPAD_BUTTON_WEST, -1},
    [RECOMP_INPUT_PAD_SOURCE_Y] = {SDL_GAMEPAD_BUTTON_NORTH, -1},
    [RECOMP_INPUT_PAD_SOURCE_BACK] = {SDL_GAMEPAD_BUTTON_BACK, -1},
    [RECOMP_INPUT_PAD_SOURCE_START] = {SDL_GAMEPAD_BUTTON_START, -1},
    [RECOMP_INPUT_PAD_SOURCE_LB] = {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, -1},
    [RECOMP_INPUT_PAD_SOURCE_RB] = {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, -1},
    [RECOMP_INPUT_PAD_SOURCE_LT] = {-1, SDL_GAMEPAD_AXIS_LEFT_TRIGGER},
    [RECOMP_INPUT_PAD_SOURCE_RT] = {-1, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
    [RECOMP_INPUT_PAD_SOURCE_LS] = {SDL_GAMEPAD_BUTTON_LEFT_STICK, -1},
    [RECOMP_INPUT_PAD_SOURCE_RS] = {SDL_GAMEPAD_BUTTON_RIGHT_STICK, -1},
    [RECOMP_INPUT_PAD_SOURCE_UP] = {SDL_GAMEPAD_BUTTON_DPAD_UP, -1},
    [RECOMP_INPUT_PAD_SOURCE_DOWN] = {SDL_GAMEPAD_BUTTON_DPAD_DOWN, -1},
    [RECOMP_INPUT_PAD_SOURCE_LEFT] = {SDL_GAMEPAD_BUTTON_DPAD_LEFT, -1},
    [RECOMP_INPUT_PAD_SOURCE_RIGHT] = {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, -1},
    [RECOMP_INPUT_PAD_SOURCE_MISC] = {SDL_GAMEPAD_BUTTON_MISC1, -1},
    [RECOMP_INPUT_PAD_SOURCE_P1] = {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, -1},
    [RECOMP_INPUT_PAD_SOURCE_P2] = {SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, -1},
    [RECOMP_INPUT_PAD_SOURCE_P3] = {SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, -1},
    [RECOMP_INPUT_PAD_SOURCE_P4] = {SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, -1},
    [RECOMP_INPUT_PAD_SOURCE_TOUCHPAD] = {SDL_GAMEPAD_BUTTON_TOUCHPAD, -1},
};

/* A joystick SDL cannot map: buttons 0, 1, 2... in the order most arcade
   encoders and DirectInput pads number them. */
static const uint8_t joystick_buttons[] = {
    RECOMP_INPUT_PAD_SOURCE_A, RECOMP_INPUT_PAD_SOURCE_B, RECOMP_INPUT_PAD_SOURCE_X, RECOMP_INPUT_PAD_SOURCE_Y,
    RECOMP_INPUT_PAD_SOURCE_LB, RECOMP_INPUT_PAD_SOURCE_RB, RECOMP_INPUT_PAD_SOURCE_LT, RECOMP_INPUT_PAD_SOURCE_RT,
    RECOMP_INPUT_PAD_SOURCE_BACK, RECOMP_INPUT_PAD_SOURCE_START, RECOMP_INPUT_PAD_SOURCE_LS, RECOMP_INPUT_PAD_SOURCE_RS,
    RECOMP_INPUT_PAD_SOURCE_MISC, RECOMP_INPUT_PAD_SOURCE_P1, RECOMP_INPUT_PAD_SOURCE_P2, RECOMP_INPUT_PAD_SOURCE_P3,
    RECOMP_INPUT_PAD_SOURCE_P4,
};

static char lost_ids[RECOMP_INPUT_PORT_COUNT][RECOMP_INPUT_PAD_ID_MAX]; /* the pad that left each empty port */
static char mapping_file[1024];
static RecompInputPadRebindPredicate pad_rebind_predicate;
static RecompInputPadTransition pad_transitions[RECOMP_INPUT_PORT_COUNT];
static RecompInputSocdState socd_states[RECOMP_INPUT_PORT_COUNT];
static bool port_settling[RECOMP_INPUT_PORT_COUNT]; /* moved: silent until what is held is released */
static bool test_unplugged(void);

/* SDL frees a pad's handle when it closes it, so one thread owns the handles:
   the first that samples, the game's. Only it opens, closes, reads and rumbles
   them; the menus that run there see the pad set change only between samples.
   Another thread gets no input, and the copied names and ids are safe anywhere.
   Only a sample claims them (claim); before one, nothing reads or rumbles. */
static SDL_ThreadID pad_thread;

static bool pad_owner(bool claim)
{
    static bool warned;
    const SDL_ThreadID self = SDL_GetCurrentThreadID();
    lock_host();
    if (pad_thread == 0) {
        if (!claim) {
            unlock_host();
            return false;
        }
        pad_thread = self;
    }
    const bool owner = pad_thread == self;
    const bool warn = !owner && !warned;
    if (warn) warned = true;
    unlock_host();
    if (warn) fprintf(stderr, "recomp input: pads belong to thread %llu; thread %llu gets no input\n",
        (unsigned long long)pad_thread, (unsigned long long)self);
    return owner;
}

/* The port of the pad the menus speak for: port 0, else the first with a pad;
   RECOMP_INPUT_PORT_COUNT for none. */
static uint32_t active_port(void)
{
    uint32_t port = 0u;
    while (port < RECOMP_INPUT_PORT_COUNT && slots[port].joystick == NULL) ++port;
    return port;
}

static RecompInputPadFamily pad_family(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT || slots[port].pad == NULL) return RECOMP_INPUT_PAD_FAMILY_XBOX;
#ifdef RECOMP_INPUT_TEST_PAD_TYPE
    /* input_host_win32_test's virtual pads carry no PS3/PS4/PS5 identity. */
    const char *fake = getenv("RECOMP_TEST_PAD_TYPE");
    if (fake != NULL) {
        if (strcmp(fake, "ps3") == 0) return RECOMP_INPUT_PAD_FAMILY_PS3;
        if (strcmp(fake, "ps4") == 0) return RECOMP_INPUT_PAD_FAMILY_PS4;
        if (strcmp(fake, "ps5") == 0) return RECOMP_INPUT_PAD_FAMILY_PS5;
        if (strcmp(fake, "xbox") == 0) return RECOMP_INPUT_PAD_FAMILY_XBOX;
    }
#endif
    switch (SDL_GetGamepadType(slots[port].pad)) {
    case SDL_GAMEPAD_TYPE_PS3: return RECOMP_INPUT_PAD_FAMILY_PS3;
    case SDL_GAMEPAD_TYPE_PS4: return RECOMP_INPUT_PAD_FAMILY_PS4;
    case SDL_GAMEPAD_TYPE_PS5: return RECOMP_INPUT_PAD_FAMILY_PS5;
    default: return RECOMP_INPUT_PAD_FAMILY_XBOX;
    }
}

bool recomp_input_host_playstation_pad(void)
{
    return pad_family(active_port()) != RECOMP_INPUT_PAD_FAMILY_XBOX;
}

bool recomp_input_host_port_playstation_pad(uint32_t port)
{
    return pad_family(port) != RECOMP_INPUT_PAD_FAMILY_XBOX;
}

RecompInputPromptMode recomp_input_host_prompt_mode(void)
{
    const uint32_t port = active_port();
    if (port == RECOMP_INPUT_PORT_COUNT || last_input_keyboard) return RECOMP_INPUT_PROMPT_KEYBOARD;
    return pad_family(port) != RECOMP_INPUT_PAD_FAMILY_XBOX
        ? RECOMP_INPUT_PROMPT_PLAYSTATION : RECOMP_INPUT_PROMPT_XBOX;
}

const char *recomp_input_host_source_label(bool pad, int source)
{
    return recomp_input_bindings_source_label(pad_family(active_port()), pad, source);
}

const char *recomp_input_host_port_source_label(uint32_t port, int source)
{
    return recomp_input_bindings_source_label(pad_family(port), true, source);
}

const char *recomp_input_host_binding_label(unsigned binding)
{
    const int source = recomp_input_bindings_default_pad_source(binding);
    return source >= 0 ? recomp_input_host_source_label(true, source) : NULL;
}

bool recomp_input_host_pad_id(uint32_t port, char id[RECOMP_INPUT_PAD_ID_MAX])
{
    lock_host();
    const bool present = port < RECOMP_INPUT_PORT_COUNT && slots[port].joystick != NULL &&
        !(port == 0u && test_unplugged());
    strcpy(id, present ? slots[port].id : "");
    unlock_host();
    return present;
}

void recomp_input_host_set_pad_rebind_predicate(RecompInputPadRebindPredicate predicate)
{
    lock_host();
    pad_rebind_predicate = predicate;
    unlock_host();
}

static bool pad_rebind_active(void)
{
    lock_host();
    const RecompInputPadRebindPredicate predicate = pad_rebind_predicate;
    unlock_host();
    return predicate == NULL || predicate();
}

/* recomp_input_host_test has no window; only its target defines RECOMP_INPUT_TEST_FOCUSED,
   so RECOMP_TEST_FOCUSED never takes the focus check away in the game. */
static bool is_focused(void)
{
#ifdef RECOMP_INPUT_TEST_FOCUSED
    const char *value = getenv("RECOMP_TEST_FOCUSED");
    if (value != NULL) return value[0] != '\0' && strcmp(value, "0") != 0;
#endif
    return focused();
}

static RecompInputGamepad keyboard_buttons; /* what the keymap pressed in the last sample */

void recomp_input_host_keyboard_buttons(RecompInputGamepad *pressed_buttons)
{
    if (recomp_input_keyboard_text_wanted()) {
        memset(pressed_buttons, 0, sizeof *pressed_buttons);
        return;
    }
    *pressed_buttons = keyboard_buttons;
}

void recomp_input_host_set_keyboard_port(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return;
    lock_host();
    if (keyboard_port != port) {
        keyboard_port = port;
        memset(port_keyboard_used, 0, sizeof port_keyboard_used);
    }
    unlock_host();
}

uint32_t recomp_input_host_keyboard_port(void)
{
    lock_host();
    const uint32_t port = keyboard_port;
    unlock_host();
    return port;
}

void recomp_input_host_set_socd(unsigned mode)
{
    lock_host();
    socd_mode = mode < RECOMP_INPUT_SOCD_MODES ? mode : RECOMP_INPUT_SOCD_NEUTRAL;
    unlock_host();
}

void recomp_input_host_set_stick_deadzone(unsigned percent)
{
    lock_host();
    stick_deadzone = percent < 100u ? percent : 0u;
    unlock_host();
}

void recomp_input_host_set_mapping_file(const char *path)
{
    snprintf(mapping_file, sizeof mapping_file, "%s", path);
}

static int16_t clamp_axis(float value)
{
    return value >= 32767.0f ? INT16_MAX : value <= -32768.0f ? INT16_MIN : (int16_t)value;
}

void recomp_input_host_apply_deadzone(unsigned percent, int16_t *x, int16_t *y)
{
    if (percent == 0u) return;
    const float full = 32767.0f, inner = full * (float)percent / 100.0f;
    const float length = SDL_sqrtf((float)*x * (float)*x + (float)*y * (float)*y);
    if (length <= inner) {
        *x = *y = 0;
        return;
    }
    float scale = full * (length - inner) / ((full - inner) * length);
    if (scale > 1.0f) scale = 1.0f;
    *x = clamp_axis((float)*x * scale);
    *y = clamp_axis((float)*y * scale);
}

static const char *test_unplug_file(void)
{
    static const char *path;
    static bool read;
    if (!read) {
        read = true;
        path = getenv("RECOMP_TEST_UNPLUG");
        if (path != NULL && *path == '\0') path = NULL;
    }
    return path;
}

static bool test_unplugged(void)
{
    const char *path = test_unplug_file();
    FILE *file = path != NULL ? fopen(path, "rb") : NULL;
    if (file == NULL) return false;
    fclose(file);
    return true;
}

static void pad_identity(SDL_Joystick *joystick, char id[RECOMP_INPUT_PAD_ID_MAX])
{
    const unsigned vendor = SDL_GetJoystickVendor(joystick), product = SDL_GetJoystickProduct(joystick);
    if (vendor != 0u || product != 0u) {
        snprintf(id, RECOMP_INPUT_PAD_ID_MAX, "%04x:%04x", vendor, product);
        return;
    }
    char guid[33];
    SDL_GUIDToString(SDL_GetJoystickGUID(joystick), guid, sizeof guid);
    snprintf(id, RECOMP_INPUT_PAD_ID_MAX, "guid:%s", guid);
}

static void set_slot(uint32_t port, const PadSlot *slot)
{
    lock_host();
    slots[port] = *slot;
    unlock_host();
}

/* A device SDL has no gamepad mapping for. Wheels, throttles and flight
   sticks rest off centre, so they would steer the menus. */
static bool usable_joystick(SDL_JoystickID id)
{
    const SDL_JoystickType type = SDL_GetJoystickTypeForID(id);
    return type != SDL_JOYSTICK_TYPE_WHEEL && type != SDL_JOYSTICK_TYPE_THROTTLE &&
        type != SDL_JOYSTICK_TYPE_FLIGHT_STICK;
}

/* Opens a device on the empty port a pad of its model last left, else the lowest. */
static void open_device(SDL_JoystickID id, bool gamepad)
{
    uint32_t to = RECOMP_INPUT_PORT_COUNT;
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick == NULL) {
            if (to == RECOMP_INPUT_PORT_COUNT) to = port;
        } else if (SDL_GetJoystickID(slots[port].joystick) == id) {
            return;
        }
    }
    if (to == RECOMP_INPUT_PORT_COUNT) return;
    PadSlot slot = {0};
    if (gamepad) {
        slot.pad = SDL_OpenGamepad(id);
        slot.joystick = slot.pad != NULL ? SDL_GetGamepadJoystick(slot.pad) : NULL;
    } else {
        slot.joystick = SDL_OpenJoystick(id);
    }
    if (slot.joystick == NULL) return;
    pad_identity(slot.joystick, slot.id);
    const char *name = gamepad ? SDL_GetGamepadName(slot.pad) : SDL_GetJoystickName(slot.joystick);
    snprintf(slot.name, sizeof slot.name, "%s", name != NULL ? name : "");
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick == NULL && strcmp(lost_ids[port], slot.id) == 0) {
            to = port;
            break;
        }
    }
    lost_ids[to][0] = '\0';
    set_slot(to, &slot);
    fprintf(stderr, "recomp input: %s '%s' (%s) on port=%u\n",
        gamepad ? "gamepad" : "joystick", slot.name, slot.id, (unsigned)to);
}

/* SDL starts lazily on the guest thread that polls it. There is no SDL event
   loop; SDL_UpdateGamepads pumps it. A device keeps its port until it
   disconnects or the player moves it (recomp_input_host_step_port). */
static void update_pads(void)
{
    static bool initialized;
    static unsigned long long last_discovery_ms;
    bool force_discovery = false;

    if (!initialized) {
        initialized = true;
        force_discovery = true;
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            fprintf(stderr, "recomp input: SDL gamepad init failed: %s\n", SDL_GetError());
        }
        if (mapping_file[0] != '\0' && SDL_GetPathInfo(mapping_file, NULL)) {
            const int added = SDL_AddGamepadMappingsFromFile(mapping_file);
            if (added < 0) fprintf(stderr, "recomp input: cannot read %s: %s\n", mapping_file, SDL_GetError());
            else fprintf(stderr, "recomp input: %d controller mappings from %s\n", added, mapping_file);
        }
        SDL_SetJoystickEventsEnabled(false);
        SDL_SetGamepadEventsEnabled(false);
    }
    SDL_UpdateGamepads();
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick != NULL && !SDL_JoystickConnected(slots[port].joystick)) {
            const PadSlot closed = slots[port];
            strcpy(lost_ids[port], closed.id);
            set_slot(port, &(PadSlot){0});
            if (closed.pad != NULL) SDL_CloseGamepad(closed.pad);
            else SDL_CloseJoystick(closed.joystick);
            memset(&pad_transitions[port], 0, sizeof pad_transitions[port]);
            memset(&socd_states[port], 0, sizeof socd_states[port]);
            force_discovery = true;
        }
    }
#ifndef RECOMP_INPUT_TEST_FOCUSED
    const unsigned long long now = tick_ms();
    if (!force_discovery && now - last_discovery_ms < 100ull) {
        return;
    }
    last_discovery_ms = now;
#else
    (void)force_discovery;
    (void)last_discovery_ms;
#endif
    int count = 0;
    SDL_JoystickID *ids = SDL_GetJoysticks(&count);
    /* Gamepads first, so an unmapped device never takes a port from one found with it. */
    for (int i = 0; ids != NULL && i < count; ++i)
        if (SDL_IsGamepad(ids[i])) open_device(ids[i], true);
    for (int i = 0; ids != NULL && i < count; ++i)
        if (!SDL_IsGamepad(ids[i]) && usable_joystick(ids[i])) open_device(ids[i], false);
    SDL_free(ids);
}

/* What a player can put on a port besides another port's pad. */
enum { DEVICE_KEYBOARD = RECOMP_INPUT_PORT_COUNT, DEVICE_NONE, DEVICE_COUNT };

/* Puts a device (the port of a pad, or one of the above) on a port, and what
   the port had where the device was. The keyboard can share a port with a pad;
   it moves only when it is what the port shows. False when no port is free
   for what has to move. */
static bool give_port(uint32_t port, uint32_t device)
{
    const uint32_t old_keyboard = recomp_input_host_keyboard_port();
    uint32_t keyboard = old_keyboard, other = 0u;
    while (other < RECOMP_INPUT_PORT_COUNT &&
           (other == port || other == old_keyboard || slots[other].joystick != NULL)) ++other;
    if (device == DEVICE_KEYBOARD) {
        if (slots[port].joystick == NULL) other = port;
        else if (slots[old_keyboard].joystick == NULL) other = old_keyboard;
        keyboard = port;
    } else {
        if (device != DEVICE_NONE) other = device;
        if (old_keyboard == port && (device == DEVICE_NONE || slots[port].joystick == NULL)) keyboard = other;
    }
    if (other == RECOMP_INPUT_PORT_COUNT) return false;
    lock_host();
    const PadSlot moved = slots[port];
    slots[port] = slots[other];
    slots[other] = moved;
    if (keyboard_port != keyboard) memset(port_keyboard_used, 0, sizeof port_keyboard_used);
    keyboard_port = keyboard;
    unlock_host();
    /* The press that moved a device must not press again on its new port. */
    for (uint32_t p = 0u; p < RECOMP_INPUT_PORT_COUNT; ++p) port_settling[p] = true;
    memset(pad_transitions, 0, sizeof pad_transitions);
    memset(socd_states, 0, sizeof socd_states);
    keyboard_snapshot_seen = 0u;
    return true;
}

uint32_t recomp_input_host_step_port(uint32_t port, bool forward)
{
    if (port >= RECOMP_INPUT_PORT_COUNT || !pad_owner(false)) return recomp_input_host_keyboard_port();
    /* Pads in the order they connected, which no move changes, so stepping reaches each. */
    uint32_t order[DEVICE_COUNT];
    unsigned count = 0u, at = 0u;
    for (uint32_t p = 0u; p < RECOMP_INPUT_PORT_COUNT; ++p) {
        if (slots[p].joystick == NULL) continue;
        unsigned i = count++;
        for (; i > 0u && SDL_GetJoystickID(slots[order[i - 1u]].joystick) > SDL_GetJoystickID(slots[p].joystick); --i)
            order[i] = order[i - 1u];
        order[i] = p;
    }
    order[count++] = DEVICE_KEYBOARD;
    order[count++] = DEVICE_NONE;
    const uint32_t now = slots[port].joystick != NULL ? port
        : recomp_input_host_keyboard_port() == port ? DEVICE_KEYBOARD : DEVICE_NONE;
    while (order[at] != now) ++at;
    do {
        at = (at + (forward ? 1u : count - 1u)) % count;
    } while (order[at] != now && !give_port(port, order[at]));
    return recomp_input_host_keyboard_port();
}

void recomp_input_host_set_vibration(
    uint32_t port,
    uint16_t left_motor,
    uint16_t right_motor)
{
    static uint32_t traced[RECOMP_INPUT_PORT_COUNT];
    uint32_t motors = (uint32_t)left_motor << 16 | right_motor;

    if (port >= RECOMP_INPUT_PORT_COUNT || !pad_owner(false) || slots[port].joystick == NULL) {
        return;
    }
    /* SDL sends only changed values and keeps a held value alive. lock_host
       orders this against a stop on another thread. */
    lock_host();
    bool sent = !vibration_stopped &&
        SDL_RumbleJoystick(slots[port].joystick, left_motor, right_motor, RUMBLE_DURATION_MS);
    unlock_host();
    if (trace_enabled() && traced[port] != motors) {
        traced[port] = motors;
        fprintf(stderr, "recomp input: vibration port=%u left=%u right=%u sent=%u\n",
            (unsigned)port, (unsigned)left_motor, (unsigned)right_motor, (unsigned)sent);
    }
}

/* Exit and the crash filter may run on any thread, while the game's goes on
   rumbling, so this stops every pad for good under lock_host, which also holds
   off closing one on the owner thread. */
void recomp_input_host_stop_vibration(void)
{
    bool sent = false;
    lock_host();
    vibration_stopped = true;
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) {
        if (slots[port].joystick != NULL) sent = SDL_RumbleJoystick(slots[port].joystick, 0u, 0u, 0u) || sent;
    }
    unlock_host();
    /* shortcut: SDL's HIDAPI pads (DualSense) write rumble from a queue thread with
       no flush call, so give it time; replace if SDL adds a flush. */
    if (sent) SDL_Delay(100u);
}

static void trace_sample(
    const RecompInputGamepad *pad, SDL_Joystick *host, bool is_focused)
{
    static bool seen;
    static unsigned lines;
    static RecompInputGamepad previous;
    static SDL_JoystickID previous_id;
    static bool previous_focused;
    if (!trace_enabled() || lines >= 4096u) return;
    SDL_JoystickID id = host != NULL ? SDL_GetJoystickID(host) : 0;
    if (seen && memcmp(&previous, pad, sizeof previous) == 0 &&
        previous_id == id && previous_focused == is_focused) return;
    const char *host_name = host != NULL ? SDL_GetJoystickName(host) : NULL;
    fprintf(stderr,
        "[DEBUG-r501-input] tick_ms=%llu pad='%s' focused=%u"
        " digital=%04x analog=%02x,%02x,%02x,%02x,%02x,%02x,%02x,%02x"
        " axes=%d,%d,%d,%d\n",
        tick_ms(), host_name != NULL ? host_name : "none",
        is_focused ? 1u : 0u,
        (unsigned)pad->buttons, pad->analog_buttons[0], pad->analog_buttons[1],
        pad->analog_buttons[2], pad->analog_buttons[3], pad->analog_buttons[4],
        pad->analog_buttons[5], pad->analog_buttons[6], pad->analog_buttons[7],
        pad->thumb_lx, pad->thumb_ly, pad->thumb_rx, pad->thumb_ry);
    previous = *pad;
    previous_id = id;
    previous_focused = is_focused;
    seen = true;
    ++lines;
}

/* An unmapped joystick's hat is the D-pad. Without a hat its stick is, as on
   arcade encoders that report the lever as two axes. */
static bool joystick_pressed(SDL_Joystick *joystick, int source)
{
    const bool lever = SDL_GetNumJoystickHats(joystick) <= 0;
    const Uint8 hat = lever ? SDL_HAT_CENTERED : SDL_GetJoystickHat(joystick, 0);
    const int x = lever ? SDL_GetJoystickAxis(joystick, 0) : 0, y = lever ? SDL_GetJoystickAxis(joystick, 1) : 0;
    switch (source) {
    case RECOMP_INPUT_PAD_SOURCE_UP: return (hat & SDL_HAT_UP) != 0 || y < -16000;
    case RECOMP_INPUT_PAD_SOURCE_DOWN: return (hat & SDL_HAT_DOWN) != 0 || y > 16000;
    case RECOMP_INPUT_PAD_SOURCE_LEFT: return (hat & SDL_HAT_LEFT) != 0 || x < -16000;
    case RECOMP_INPUT_PAD_SOURCE_RIGHT: return (hat & SDL_HAT_RIGHT) != 0 || x > 16000;
    default: break;
    }
    for (int i = 0; i < (int)sizeof joystick_buttons; ++i)
        if (joystick_buttons[i] == source) return SDL_GetJoystickButton(joystick, i);
    return false;
}

/* How far a host pad button is pressed: 0 or 0xff, or 0..0xff for a trigger. */
static uint8_t source_value(const PadSlot *slot, int source)
{
    if (source < 0 || source >= RECOMP_INPUT_PAD_SOURCE_COUNT) return 0u;
    if (slot->pad == NULL) return joystick_pressed(slot->joystick, source) ? 0xffu : 0u;
    /* SDL triggers are 0..32767; the guest expects 0..255. */
    if (sdl_pad_sources[source].axis >= 0)
        return (uint8_t)(SDL_GetGamepadAxis(slot->pad, (SDL_GamepadAxis)sdl_pad_sources[source].axis) >> 7);
    return SDL_GetGamepadButton(slot->pad, (SDL_GamepadButton)sdl_pad_sources[source].button) ? 0xffu : 0u;
}

/* SDL Y axes point down; XInput Y axes point up. */
static int16_t up_axis(int16_t down)
{
    return down == INT16_MIN ? INT16_MAX : (int16_t)-down;
}

static void read_pad(uint32_t port, RecompInputGamepad *gamepad)
{
    const PadSlot *slot = &slots[port];
    uint8_t values[RECOMP_INPUT_PAD_SOURCE_COUNT];
    for (int s = 0; s < RECOMP_INPUT_PAD_SOURCE_COUNT; ++s) values[s] = source_value(slot, s);
    if (values[RECOMP_INPUT_PAD_SOURCE_LS] != 0u) gamepad->buttons |= XBOX_LEFT_THUMB;
    if (values[RECOMP_INPUT_PAD_SOURCE_RS] != 0u) gamepad->buttons |= XBOX_RIGHT_THUMB;
    recomp_input_bindings_apply_pad(&pad_transitions[port], slot->id, pad_rebind_active(), values, gamepad);
    if (slot->pad != NULL) {
        gamepad->thumb_lx = SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_LEFTX);
        gamepad->thumb_ly = up_axis(SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_LEFTY));
        gamepad->thumb_rx = SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_RIGHTX);
        gamepad->thumb_ry = up_axis(SDL_GetGamepadAxis(slot->pad, SDL_GAMEPAD_AXIS_RIGHTY));
    } else {
        /* shortcut: later axes may be triggers resting at an end, so only the first stick is
           read; a gamecontrollerdb.txt line maps the rest. */
        gamepad->thumb_lx = SDL_GetJoystickAxis(slot->joystick, 0);
        gamepad->thumb_ly = up_axis(SDL_GetJoystickAxis(slot->joystick, 1));
    }
    lock_host();
    const unsigned deadzone = stick_deadzone;
    unlock_host();
    recomp_input_host_apply_deadzone(deadzone, &gamepad->thumb_lx, &gamepad->thumb_ly);
    recomp_input_host_apply_deadzone(deadzone, &gamepad->thumb_rx, &gamepad->thumb_ry);
}

static RecompInputComboHook combo_hook;
static RecompInputCaptureHook capture_hook;

void recomp_input_host_set_combo_hook(RecompInputComboHook hook)
{
    combo_hook = hook;
}

void recomp_input_host_set_capture_hook(RecompInputCaptureHook hook)
{
    capture_hook = hook;
}

static bool sample(uint32_t port, RecompInputGamepad *gamepad);
static bool pad_has_input(const RecompInputGamepad *gamepad, int stick);

bool recomp_input_host_sample(uint32_t port, RecompInputGamepad *gamepad)
{
    const bool present = sample(port, gamepad);
    if (present) {
        if (port_settling[port]) {
            port_settling[port] = pad_has_input(gamepad, 8000);
            memset(gamepad, 0, sizeof *gamepad);
        }
        /* Here, so the keyboard, the D-pad and both on one port clean alike. */
        lock_host();
        const unsigned mode = socd_mode;
        unlock_host();
        gamepad->buttons = recomp_input_bindings_socd(&socd_states[port], mode, gamepad->buttons);
        const uint16_t stick_clicks = gamepad->buttons & (XBOX_LEFT_THUMB | XBOX_RIGHT_THUMB);
        if (combo_hook != NULL) {
            const bool consumed = combo_hook(port, gamepad);
            gamepad->buttons &= (uint16_t)~(XBOX_LEFT_THUMB | XBOX_RIGHT_THUMB);
            if (consumed) {
                /* Keep buttons, triggers, d-pad, Start and sticks from the game while
                   the swimsuit menu is open on this pad. */
                gamepad->buttons &= 0x0020u; /* Back stays free */
                memset(gamepad->analog_buttons, 0, sizeof gamepad->analog_buttons);
                gamepad->thumb_lx = gamepad->thumb_ly = 0;
                gamepad->thumb_rx = gamepad->thumb_ry = 0;
            }
        }
        if (capture_hook != NULL) {
            /* Port 0's right stick click is the free camera's own. */
            if (port == 0u) gamepad->buttons &= (uint16_t)~XBOX_RIGHT_THUMB;
            capture_hook(port, gamepad, stick_clicks);
        }
    } else if (combo_hook != NULL) {
        combo_hook(port, NULL);
    }
    return present;
}

static bool pad_has_input(const RecompInputGamepad *gamepad, int stick)
{
    if (gamepad->buttons != 0u) return true;
    for (unsigned i = 0u; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i)
        if (gamepad->analog_buttons[i] > RECOMP_INPUT_ANALOG_DOWN) return true;
    return gamepad->thumb_lx > stick || gamepad->thumb_lx < -stick ||
        gamepad->thumb_ly > stick || gamepad->thumb_ly < -stick ||
        gamepad->thumb_rx > stick || gamepad->thumb_rx < -stick ||
        gamepad->thumb_ry > stick || gamepad->thumb_ry < -stick;
}

static bool sync_keyboard_focus(void)
{
    const bool now_focused = is_focused();
    if (!now_focused) {
        if (keyboard_last_focused) {
            keyboard_last_focused = false;
            keyboard_snapshot_seen = 0u;
        }
        clear_async_swallow();
        recomp_input_keyboard_reset();
        memset(keyboard, 0, sizeof keyboard);
        memset(&keyboard_buttons, 0, sizeof keyboard_buttons);
        keyboard_snapshot_generation = recomp_input_keyboard_generation();
        return false;
    }
    if (!keyboard_last_focused) {
        keyboard_last_focused = true;
        keyboard_snapshot_seen = 0u;
        swallow_held_async_keys();
    }
    return true;
}

static bool sample_keyboard(void)
{
    memset(&keyboard_buttons, 0, sizeof keyboard_buttons);
    if (!sync_keyboard_focus()) return false;
    keyboard_snapshot_generation = recomp_input_keyboard_generation();
    recomp_input_keyboard_sample(keyboard);
    const bool text_wanted = recomp_input_keyboard_text_wanted();
    sync_text_swallow(text_wanted, false);
    if (text_wanted) return true;
    recomp_input_bindings_apply_keyboard(pressed, pad_rebind_active(), &keyboard_buttons);
    if (pad_has_input(&keyboard_buttons, 16000)) last_input_keyboard = true;
    return true;
}

static bool sample(uint32_t port, RecompInputGamepad *gamepad)
{
    if (gamepad == NULL || port >= RECOMP_INPUT_PORT_COUNT) {
        return false;
    }
    memset(gamepad, 0, sizeof *gamepad);
    if (!pad_owner(true)) return false;
#ifdef RECOMP_INPUT_TEST_FOCUSED
    /* Tests mutate virtual joysticks and attach/detach pads between distinct
       port samples inside the same polling sequence. */
    update_pads();
    (void)pad_poll_seen;
#else
    {
        const uint8_t pad_bit = (uint8_t)(1u << port);
        if (pad_poll_seen == 0u || (pad_poll_seen & pad_bit) != 0u) {
            update_pads();
            pad_poll_seen = pad_bit;
        } else {
            pad_poll_seen |= pad_bit;
        }
    }
#endif
    SDL_Joystick *host = port == 0u && test_unplugged() ? NULL : slots[port].joystick;
    bool pad_active = false;
    if (host != NULL) {
        read_pad(port, gamepad);
        pad_active = pad_has_input(gamepad, 16000);
        if (pad_active) last_input_keyboard = false;
    }
    const uint32_t kb_port = recomp_input_host_keyboard_port();
    if (port == 0u || port == kb_port) {
        /* Share one keyboard snapshot between port 0 (for host hotkeys) and a
           nonzero kb_port within a polling pass, regardless of which port is
           sampled first. Any repeated port, port change, focus change or new
           key event starts a fresh snapshot. */
        const uint8_t bit = (uint8_t)(1u << port);
        const uint32_t gen = recomp_input_keyboard_generation();
        const bool now_focused = is_focused();
        if (kb_port == 0u || keyboard_snapshot_port != kb_port ||
            keyboard_snapshot_seen == 0u || (keyboard_snapshot_seen & bit) != 0u ||
            keyboard_snapshot_generation != gen || keyboard_last_focused != now_focused) {
            sample_keyboard();
            keyboard_snapshot_port = kb_port;
            keyboard_snapshot_seen = kb_port == 0u ? 0u : bit;
        } else {
            keyboard_snapshot_seen |= bit;
        }
    }
    if (port != kb_port) {
        if (pad_active) {
            lock_host();
            port_keyboard_used[port] = false;
            unlock_host();
        }
        if (port == 0u) trace_sample(gamepad, host, keyboard_last_focused);
        /* Port 0 stays connected in input_adapter.c; return a zeroed sample
           when no host pad is present so stale buttons do not linger. */
        return port == 0u || host != NULL;
    }
    if (keyboard_last_focused) {
        gamepad->buttons |= keyboard_buttons.buttons;
        for (unsigned i = 0; i < RECOMP_INPUT_ANALOG_BUTTON_COUNT; ++i)
            gamepad->analog_buttons[i] |= keyboard_buttons.analog_buttons[i];
    }
    const bool kb_active = keyboard_last_focused && pad_has_input(&keyboard_buttons, 16000);
    if (pad_active || kb_active) {
        lock_host();
        port_keyboard_used[port] = !pad_active && kb_active;
        unlock_host();
    }
    if (port == 0u) trace_sample(gamepad, host, keyboard_last_focused);
    return true;
}

bool recomp_input_host_pad_connected(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    if (port == 0u && test_unplug_file() != NULL) return !test_unplugged();
    lock_host();
    const bool present = slots[port].joystick != NULL;
    unlock_host();
    return present;
}

bool recomp_input_host_pad_in_use(uint32_t port)
{
    if (port >= RECOMP_INPUT_PORT_COUNT) return false;
    if (port == 0u && test_unplug_file() != NULL) {
        if (test_unplugged()) return false;
        lock_host();
        const bool in_use = keyboard_port != 0u || !port_keyboard_used[0];
        unlock_host();
        return in_use;
    }
    lock_host();
    const bool in_use = slots[port].joystick != NULL && (port != keyboard_port || !port_keyboard_used[port]);
    unlock_host();
    return in_use;
}

bool recomp_input_host_pad_name(uint32_t port, char name[RECOMP_INPUT_PAD_NAME_MAX])
{
    name[0] = '\0';
    if (port >= RECOMP_INPUT_PORT_COUNT || (port == 0u && test_unplugged())) return false;
    lock_host();
    const bool present = slots[port].joystick != NULL;
    strcpy(name, present ? slots[port].name : "");
    unlock_host();
    return present;
}

int recomp_input_host_take_press(bool pad)
{
    static bool was[2][RECOMP_INPUT_KEY_COUNT];
    int found = -1;
    if (!pad_owner(false)) return -1; /* the edge state below is the owner's */
    const int count = pad ? RECOMP_INPUT_PAD_SOURCE_COUNT : RECOMP_INPUT_KEY_COUNT;
    const bool text_wanted = !pad && recomp_input_keyboard_text_wanted();
    const bool has_focus = !pad && sync_keyboard_focus();
    if (has_focus) sync_text_swallow(text_wanted, true);
    const bool keys = has_focus && !text_wanted;
    for (int source = 0; source < count; ++source) {
        bool down = false;
        if (!pad) down = keys && recomp_input_host_source_name(false, source) != NULL && pressed(source);
        for (uint32_t port = 0u; pad && port < RECOMP_INPUT_PORT_COUNT; ++port)
            down = down || (slots[port].joystick != NULL && source_value(&slots[port], source) > RECOMP_INPUT_ANALOG_DOWN);
        if (down && !was[pad][source] && found < 0) found = source;
        was[pad][source] = down;
    }
    return found;
}

int recomp_input_host_take_press_on(uint32_t port)
{
    static bool was[RECOMP_INPUT_PORT_COUNT][RECOMP_INPUT_PAD_SOURCE_COUNT];
    int found = -1;
    if (port >= RECOMP_INPUT_PORT_COUNT || !pad_owner(false)) return -1;
    for (int source = 0; source < RECOMP_INPUT_PAD_SOURCE_COUNT; ++source) {
        const bool down = slots[port].joystick != NULL && source_value(&slots[port], source) > RECOMP_INPUT_ANALOG_DOWN;
        if (down && !was[port][source] && found < 0) found = source;
        was[port][source] = down;
    }
    return found;
}

static int host_key_vk(RecompInputHostKey key)
{
    switch (key) {
    case RECOMP_INPUT_HOST_KEY_F1: return VK_F1;
    case RECOMP_INPUT_HOST_KEY_GRAVE: return VK_OEM_3;
    case RECOMP_INPUT_HOST_KEY_F12: return VK_F12;
    case RECOMP_INPUT_HOST_KEY_W: return 'W';
    case RECOMP_INPUT_HOST_KEY_A: return 'A';
    case RECOMP_INPUT_HOST_KEY_S: return 'S';
    case RECOMP_INPUT_HOST_KEY_D: return 'D';
    case RECOMP_INPUT_HOST_KEY_Q: return 'Q';
    case RECOMP_INPUT_HOST_KEY_E: return 'E';
    case RECOMP_INPUT_HOST_KEY_R: return 'R';
    case RECOMP_INPUT_HOST_KEY_Z: return 'Z';
    case RECOMP_INPUT_HOST_KEY_X: return 'X';
    case RECOMP_INPUT_HOST_KEY_C: return 'C';
    case RECOMP_INPUT_HOST_KEY_P: return 'P';
    case RECOMP_INPUT_HOST_KEY_H: return 'H';
    case RECOMP_INPUT_HOST_KEY_PERIOD: return VK_OEM_PERIOD;
    case RECOMP_INPUT_HOST_KEY_BACKSLASH: return VK_OEM_5;
    case RECOMP_INPUT_HOST_KEY_UP: return VK_UP;
    case RECOMP_INPUT_HOST_KEY_DOWN: return VK_DOWN;
    case RECOMP_INPUT_HOST_KEY_LEFT: return VK_LEFT;
    case RECOMP_INPUT_HOST_KEY_RIGHT: return VK_RIGHT;
    case RECOMP_INPUT_HOST_KEY_RETURN: return VK_RETURN;
    case RECOMP_INPUT_HOST_KEY_BACKSPACE: return VK_BACK;
    case RECOMP_INPUT_HOST_KEY_SHIFT: return VK_SHIFT;
    case RECOMP_INPUT_HOST_KEY_CONTROL: return VK_CONTROL;
    case RECOMP_INPUT_HOST_KEY_ALT: return VK_MENU;
    case RECOMP_INPUT_HOST_KEY_ESCAPE: return VK_ESCAPE;
    case RECOMP_INPUT_HOST_KEY_F3: return VK_F3;
    case RECOMP_INPUT_HOST_KEY_F4: return VK_F4;
    case RECOMP_INPUT_HOST_KEY_F5: return VK_F5;
    case RECOMP_INPUT_HOST_KEY_LEFT_BRACKET: return VK_OEM_4;
    case RECOMP_INPUT_HOST_KEY_RIGHT_BRACKET: return VK_OEM_6;
    case RECOMP_INPUT_HOST_KEY_MINUS: return VK_OEM_MINUS;
    case RECOMP_INPUT_HOST_KEY_EQUALS: return VK_OEM_PLUS;
    case RECOMP_INPUT_HOST_KEY_1: return '1';
    case RECOMP_INPUT_HOST_KEY_2: return '2';
    case RECOMP_INPUT_HOST_KEY_F6: return VK_F6;
    case RECOMP_INPUT_HOST_KEY_F: return 'F';
    case RECOMP_INPUT_HOST_KEY_G: return 'G';
    case RECOMP_INPUT_HOST_KEY_TAB: return VK_TAB;
    case RECOMP_INPUT_HOST_KEY_F2: return VK_F2;
    case RECOMP_INPUT_HOST_KEY_F9: return VK_F9;
    case RECOMP_INPUT_HOST_KEY_COUNT: break;
    }
    return -1;
}

bool recomp_input_host_key(RecompInputHostKey key)
{
    if (!sync_keyboard_focus()) return false;
    const bool text_wanted = recomp_input_keyboard_text_wanted();
    sync_text_swallow(text_wanted, true);
    if (text_wanted) return false;
    const int vk = host_key_vk(key);
    return vk >= 0 ? pressed_key(vk, true) : false;
}

bool recomp_input_host_key_bound(RecompInputHostKey key)
{
    return recomp_input_bindings_key_bound(host_key_vk(key));
}

bool recomp_input_host_mouse_drag(float *dx, float *dy)
{
    static bool dragging;
    static float last_x, last_y;
    float x = 0.0f, y = 0.0f;
    bool held = false;

    *dx = *dy = 0.0f;
    if (focused()) {
#ifdef _WIN32
        /* GetAsyncKeyState reads physical buttons; swapped buttons put the
           logical right one on the left. */
        const int right = GetSystemMetrics(SM_SWAPBUTTON) ? VK_LBUTTON : VK_RBUTTON;
        POINT point = {0, 0};
        held = (GetAsyncKeyState(right) & 0x8000) != 0 && GetCursorPos(&point);
        if (held && !dragging) {
            /* A drag starts only over the game's client area. */
            HWND window = GetForegroundWindow();
            POINT client = point;
            RECT area;
            held = ScreenToClient(window, &client) && GetClientRect(window, &area) &&
                PtInRect(&area, client);
        }
        x = (float)point.x;
        y = (float)point.y;
#else
        held = (SDL_GetMouseState(&x, &y) & SDL_BUTTON_RMASK) != 0u;
#endif
    }
    if (held && dragging) {
        *dx = x - last_x;
        *dy = y - last_y;
    }
    dragging = held;
    last_x = x;
    last_y = y;
    return held;
}
