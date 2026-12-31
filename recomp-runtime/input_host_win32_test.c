#include "input_host_win32.h"
#include "input_bindings.h"
#include "input_pulse_source.h"
#include "input_keyboard_win32.h"
#include "rebind.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

/* A combo held with the left stick's click, as the swimsuit switch uses. */
static uint16_t combo_seen;
static uint32_t combo_disconnect_port = 99u;

static bool combo_on_left_thumb(uint32_t port, const RecompInputGamepad *gamepad)
{
    if (!gamepad) {
        combo_disconnect_port = port;
        return false;
    }
    combo_seen = gamepad->buttons;
    return (gamepad->buttons & 0x0040u) != 0;
}

static uint16_t captured_clicks;

/* A capture hook that takes the pad, as the free camera does while it flies. */
static void capture_all(uint32_t port, RecompInputGamepad *gamepad, uint16_t stick_clicks)
{
    (void)port;
    captured_clicks = stick_clicks;
    memset(gamepad, 0, sizeof *gamepad);
}

static int pad_source(const char *name)
{
    for (int i = 0; recomp_input_host_source_name(true, i) != NULL; ++i)
        if (strcmp(recomp_input_host_source_name(true, i), name) == 0) return i;
    return -1;
}

/* SDL's virtual pads carry no PS3/PS4/PS5 identity; input_host_win32.c reads
   this in its test build only. */
static void set_pad_type(const char *type)
{
#ifdef _WIN32
    _putenv_s("RECOMP_TEST_PAD_TYPE", type);
#else
    setenv("RECOMP_TEST_PAD_TYPE", type, 1);
#endif
}

static void set_test_focused(bool focused)
{
#ifdef _WIN32
    _putenv_s("RECOMP_TEST_FOCUSED", focused ? "1" : "0");
#else
    setenv("RECOMP_TEST_FOCUSED", focused ? "1" : "0", 1);
#endif
}

#ifdef _WIN32
extern void recomp_input_host_test_set_async_keys(const uint8_t *keys);
#endif

static uint32_t rumbled[2];

static bool SDLCALL record_rumble(void *userdata, Uint16 low, Uint16 high)
{
    rumbled[(uintptr_t)userdata] = (uint32_t)low << 16 | high;
    return true;
}

/* Another thread gets no input and cannot rumble, but reads the copied names. */
static int SDLCALL other_thread(void *unused)
{
    (void)unused;
    RecompInputGamepad pad;
    char name[RECOMP_INPUT_PAD_NAME_MAX];
    recomp_input_host_set_vibration(1u, 0x1111u, 0x2222u);
    return !recomp_input_host_sample(1u, &pad) && recomp_input_host_take_press_on(1u) < 0 &&
        recomp_input_host_pad_connected(1u) && recomp_input_host_pad_name(1u, name) &&
        strcmp(name, "Second Pad") == 0 && rumbled[1] == 0u;
}

static int SDLCALL stop_thread(void *unused)
{
    (void)unused;
    recomp_input_host_stop_vibration();
    return 0;
}

/* Before any sample, rumble and pad presses from a thread claim nothing. */
static int SDLCALL early_thread(void *unused)
{
    (void)unused;
    recomp_input_host_set_vibration(0u, 0x1111u, 0x2222u);
    return recomp_input_host_take_press(true) < 0 && recomp_input_host_take_press_on(0u) < 0;
}

static SDL_Joystick *attach(uintptr_t index, SDL_JoystickID *id)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.userdata = (void *)index;
    desc.name = index == 0u ? "First Pad" : "Second Pad";
    desc.vendor_id = index == 0u ? 0x045e : 0x054c; /* an Xbox pad, then a DualSense */
    desc.product_id = index == 0u ? 0x028e : 0x0ce6;
    desc.Rumble = record_rumble;
    *id = SDL_AttachVirtualJoystick(&desc);
    return *id != 0 ? SDL_OpenJoystick(*id) : NULL;
}

/* The settings files rebind.cpp loads, as Rebind or a player writes them.
   Space (in any case) is A, F5 is Start and S is X. The keys those had press
   nothing, and Y, which had S, has no key. "bogus" names no button and F10 and
   F11 cannot be bound, so they are skipped without losing the entries after them.
   The pad file gives B the right trigger, which leaves R Trigger with none;
   Start keeps its own button, as Nope names none. "" leaves Y with no button
   and keeps its default from coming back. */
static void load_settings_file(const char *variable, const char *path, const char *text)
{
    FILE *file = fopen(path, "wb");
    if (file != NULL) {
        fputs(text, file);
        fclose(file);
    }
#ifdef _WIN32
    _putenv_s(variable, path);
#else
    setenv(variable, path, 1);
#endif
}
static int keymap(void)
{
    RecompInputGamepad pad, keys;
    char typed[4];
    load_settings_file("RECOMP_KEYBOARD_SETTINGS", "input-host-test-keyboard.json",
        "{\"a\": \"space\", \"bogus\": \"Q\", \"start\": \"F5\", \"x\": \"S\", \"up\": \"F10\", \"down\": \"F11\"}");
    load_settings_file("RECOMP_CONTROLLER_SETTINGS", "input-host-test-controller.json",
        "{\"b\": \"RT\", \"start\": \"Nope\", \"y\": \"\"}");
    recomp_rebind_load();
    remove("input-host-test-keyboard.json");
    remove("input-host-test-controller.json");
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, false) == 0x20 &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_Y, false) == -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, true) == pad_source("RT") &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_RTRIG, true) == -1 &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_START, true) == pad_source("Start"));
    CHECK(pad_source("Y") >= 0 && recomp_input_host_bound(RECOMP_INPUT_BIND_Y, true) == -1);
    CHECK(strcmp(recomp_input_host_source_name(false, 0x74), "F5") == 0 &&
          strcmp(recomp_input_host_source_name(false, 'Q'), "Q") == 0 &&
          recomp_input_host_source_name(false, 0x79) == NULL); /* F10 */
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_UP, false) == 0x26 &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_DOWN, false) == 0x28);
    /* A key binding swaps with the key that had it; its default gives it back. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_B, false, 'Q');
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, false) == 'Q' &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_WHITE, false) == 'X');
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('Q', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu);
    CHECK(recomp_input_host_take_press(false) == 'Q' && recomp_input_host_take_press(false) == -1);
    recomp_input_host_bind(RECOMP_INPUT_BIND_B, false, -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, false) == 'X' &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_WHITE, false) == 'Q');
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event(0x0du, true);
    recomp_input_keyboard_event('S', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u && (pad.buttons & 0x0010u) == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    recomp_input_keyboard_event(0x20u, true);
    recomp_input_keyboard_event(0x74u, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu && (pad.buttons & 0x0010u) != 0u);
    /* What the free camera leaves out while it flies. */
    recomp_input_host_keyboard_buttons(&keys);
    CHECK(keys.buttons == 0x0010u && keys.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(keys.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && keys.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    CHECK(keys.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    /* Keyboard player port assignment: moving the keyboard to P2 drives port 1
       while port 0 still returns a zeroed successful sample without a host pad. */
    recomp_input_keyboard_reset();
    recomp_input_host_bind(RECOMP_INPUT_BIND_A, false, -1);
    recomp_input_host_set_keyboard_port(1u);
    CHECK(recomp_input_host_keyboard_port() == 1u);
    recomp_input_host_set_keyboard_port(99u);
    CHECK(recomp_input_host_keyboard_port() == 1u);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_KEYBOARD);
    /* Nonzero-first polling (as the free camera does) must not lag key transitions. */
    recomp_input_keyboard_event('Z', false);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    /* A key event between port 0 and kb_port is visible immediately on kb_port. */
    recomp_input_keyboard_event('Z', false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    /* A quick tap before port 0 is still delivered to kb_port in the same pass. */
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event('Z', false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_input_host_set_keyboard_port(0u);
    CHECK(recomp_input_host_sample(0u, &pad) &&
          recomp_input_host_sample(1u, &pad) == recomp_input_host_pad_connected(1u));
    /* Text capture (lobby chat) suppresses gamepad buttons, host hotkeys and
       rebind presses while typing, invalidates multi-port snapshots, and
       swallows still-held keys (such as Enter=Start on post) until release. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, false, -1); /* restore Enter */
    recomp_input_host_bind(RECOMP_INPUT_BIND_X, false, -1);     /* restore A */
    recomp_input_host_bind(RECOMP_INPUT_BIND_Y, false, -1);     /* restore S */
    recomp_input_keyboard_reset();
    recomp_input_keyboard_want_text(true);
    recomp_input_keyboard_event(0x0du, true); /* Enter = Start */
    recomp_input_keyboard_event('S', true);   /* S = Y */
    recomp_input_keyboard_event('P', true);   /* P = scene freeze host key */
    recomp_input_keyboard_event(0x72u, true); /* F3 = perf overlay host key */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    recomp_input_host_keyboard_buttons(&keys);
    CHECK(keys.buttons == 0u && keys.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_RETURN));
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_P));
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F3));
    CHECK(recomp_input_host_take_press(false) == -1);
    /* A tap completed before closing chat must not leak after text capture ends,
       and keys still held on Enter/Esc must stay swallowed until released. */
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event('Z', false);
    recomp_input_keyboard_want_text(false);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_RETURN));
    CHECK(recomp_input_host_take_press(false) == -1);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    /* Still held on a second frame after posting: still swallowed. */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_RETURN));
    /* Releasing Enter and pressing it again works normally. */
    recomp_input_keyboard_event(0x0du, false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u);
    recomp_input_keyboard_event(0x0du, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_RETURN));
    recomp_input_keyboard_reset();
    /* SDL delivers Enter's character with its key-down. If the guest ends
       text capture after reading the character, the Enter stays swallowed
       until release instead of reading as Start on the next sample. */
    recomp_input_keyboard_want_text(true);
    recomp_input_keyboard_event_char(0x0du, true, '\r');
    CHECK(recomp_input_keyboard_take_text(typed, sizeof typed) == 1u && typed[0] == '\r');
    recomp_input_keyboard_want_text(false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u);
    recomp_input_keyboard_event_char(0x0du, false, 0u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0u);
    recomp_input_keyboard_event_char(0x0du, true, 0u);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    recomp_input_keyboard_event_char(0x0du, false, 0u);
    recomp_input_keyboard_reset();
    /* A control character from an unmapped key (keypad Enter) must not leave
       main-Enter suppression behind for the next press. */
    recomp_input_keyboard_want_text(true);
    recomp_input_keyboard_event_char(RECOMP_INPUT_KEY_COUNT, true, '\r');
    CHECK(recomp_input_keyboard_take_text(typed, sizeof typed) == 1u && typed[0] == '\r');
    recomp_input_keyboard_want_text(false);
    recomp_input_keyboard_event_char(RECOMP_INPUT_KEY_COUNT, false, 0u);
    recomp_input_keyboard_event(0x0du, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    recomp_input_keyboard_event(0x0du, false);
    recomp_input_keyboard_reset();
    /* Alt+Tab must never register as Tab (host key, bound game button, or
       rebind press), including when Alt releases before Tab or on a sub-frame
       tap; a fresh bare Tab still reads normally. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, false, 0x09); /* Tab */
    (void)recomp_input_host_take_press(false);
    recomp_input_keyboard_event(0x12u, true); /* Alt (VK_MENU) */
    recomp_input_keyboard_event(0x09u, true); /* Tab (VK_TAB) */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK((pad.buttons & 0x0010u) == 0u);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
    CHECK(recomp_input_host_take_press(false) == -1);
    /* Lifting Alt while Tab is still held must not emit a spurious Tab edge. */
    recomp_input_keyboard_event(0x12u, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK((pad.buttons & 0x0010u) == 0u);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
    CHECK(recomp_input_host_take_press(false) == -1);
    /* Releasing Tab and pressing bare Tab works normally. */
    recomp_input_keyboard_event(0x09u, false);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u);
    recomp_input_keyboard_event(0x09u, true);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) != 0u);
    CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    CHECK(recomp_input_host_take_press(false) == 0x09);
    recomp_input_keyboard_event(0x09u, false);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u);
    /* Sub-frame Alt+Tab tap after Alt was already sampled must not leak Tab. */
    recomp_input_keyboard_event(0x12u, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
    recomp_input_keyboard_event(0x09u, true);
    recomp_input_keyboard_event(0x09u, false);
    recomp_input_keyboard_event(0x12u, false);
    CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 0x0010u) == 0u);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, false, -1); /* restore Enter */
    recomp_input_keyboard_reset();
    /* Focus loss via recomp_input_host_key() clears cached keys and buttons,
       drops events while unfocused, and restores normal presses on regain. */
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event(0x09u, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    set_test_focused(false);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    recomp_input_host_keyboard_buttons(&keys);
    CHECK(keys.buttons == 0u && keys.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(recomp_input_host_take_press(false) == -1);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    set_test_focused(true);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    /* Focus loss between port 0 and a nonzero kb_port clears cached state. */
    recomp_input_host_set_keyboard_port(1u);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    set_test_focused(false);
    CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_Z));
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    set_test_focused(true);
    recomp_input_keyboard_reset();
    recomp_input_host_set_keyboard_port(0u);
    /* Enabling text capture between port 0 and a nonzero kb_port must drop stale keys. */
    recomp_input_host_set_keyboard_port(1u);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_want_text(true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_want_text(false);
    recomp_input_keyboard_reset();
    recomp_input_host_set_keyboard_port(0u);
#ifdef _WIN32
    /* On focus regain in Win32, physical modifier keys stay visible to modifier
       guards (e.g. Alt+F5 when D3D11 did not forward WM_SYSKEYDOWN), while
       stale held action keys and bound modifier actions remain suppressed until
       released. */
    {
        uint8_t fake_async[RECOMP_INPUT_KEY_COUNT] = {0};
        recomp_input_host_bind(RECOMP_INPUT_BIND_X, false, 0x10); /* Shift */
        recomp_input_host_test_set_async_keys(fake_async);
        (void)recomp_input_host_take_press(false);
        set_test_focused(false);
        CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
        fake_async[0x12u] = 1u; /* VK_MENU (Alt) */
        fake_async[0x10u] = 1u; /* VK_SHIFT */
        fake_async[0x11u] = 1u; /* VK_CONTROL */
        fake_async[0x74u] = 1u; /* VK_F5 */
        fake_async[0x09u] = 1u; /* VK_TAB */
        fake_async['Z'] = 1u;
        set_test_focused(true);
        CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
        CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_SHIFT));
        CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_CONTROL));
        CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F5));
        CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_TAB));
        CHECK(recomp_input_host_sample(0u, &pad));
        CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
        CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
        CHECK(recomp_input_host_take_press(false) == -1);
        /* A fresh F5 press while Alt stays held sees both Alt and F5 so
           Alt+F5 modifier guards keep blocking F5. */
        fake_async[0x74u] = 0u;
        CHECK(!recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F5));
        fake_async[0x74u] = 1u;
        CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_ALT));
        CHECK(recomp_input_host_key(RECOMP_INPUT_HOST_KEY_F5));
        /* Releasing and re-pressing bound Shift works normally. */
        fake_async[0x10u] = 0u;
        CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
        fake_async[0x10u] = 1u;
        CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu);
        recomp_input_host_test_set_async_keys(NULL);
        recomp_input_host_bind(RECOMP_INPUT_BIND_X, false, -1);
        recomp_input_keyboard_reset();
    }
#endif
    puts("input host keymap: ok");
    return 0;
}

static char *read_whole(const char *path)
{
    static char text[4096];
    FILE *file = fopen(path, "rb");
    size_t n = file != NULL ? fread(text, 1u, sizeof text - 1u, file) : 0u;
    if (file != NULL) fclose(file);
    text[n] = '\0';
    return text;
}

/* Per-controller sets in private/controller.json: loading, falling back to the
   shared set, and saving what loads. */
static int pad_sets(void)
{
    char id[RECOMP_INPUT_PAD_ID_MAX];
    const char *keyboard = "input-host-test-keyboard.json", *controller = "input-host-test-controller.json";
    const int a = pad_source("A"), x = pad_source("X"), rt = pad_source("RT");
    /* An old file, with nothing for models, is the shared set alone. */
    load_settings_file("RECOMP_KEYBOARD_SETTINGS", keyboard, "{}");
    load_settings_file("RECOMP_CONTROLLER_SETTINGS", controller, "{\"b\": \"RT\"}");
    recomp_rebind_load();
    CHECK(!recomp_input_host_pad_set_id(0u, id) && id[0] == '\0');
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_B, true) == rt);
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_B, "054c:0ce6") == rt && recomp_input_host_pad_bound(RECOMP_INPUT_BIND_B, NULL) == rt);

    /* A model's set starts from the shared one; a button it gives takes its source from the button that had it. */
    load_settings_file("RECOMP_CONTROLLER_SETTINGS", controller,
        "{\"b\": \"RT\", \"controllers\": {\"054c:0ce6\": {\"a\": \"X\", \"start\": \"Nope\"}, \"1234:5678\": \"x\", \"\": {\"a\": \"Y\"}}}");
    recomp_rebind_load();
    CHECK(recomp_input_host_pad_set_id(0u, id) && strcmp(id, "054c:0ce6") == 0 && !recomp_input_host_pad_set_id(1u, id));
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "054c:0ce6") == x);
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_X, "054c:0ce6") == -1);
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_B, "054c:0ce6") == rt);
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_START, "054c:0ce6") == pad_source("Start"));
    /* Other models and the shared set keep theirs. */
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "045e:028e") == a && recomp_input_host_bound(RECOMP_INPUT_BIND_A, true) == a);

    /* Editing the shared set reaches a model with no set of its own, not one with its own. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, true, pad_source("LT"));
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_START, "045e:028e") == pad_source("LT") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_START, NULL) == pad_source("LT") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_START, "054c:0ce6") == pad_source("Start"));
    CHECK(strcmp(recomp_rebind_name(RECOMP_INPUT_BIND_START, RECOMP_REBIND_ALL), "LT") == 0 &&
          recomp_rebind_name(RECOMP_INPUT_BIND_START, 1u) == NULL); /* no pad on port 0 here */
    /* Default on All Controllers gives the shared set the built-in defaults; a model's own set stays. */
    recomp_rebind_reset(RECOMP_REBIND_ALL);
    RecompInputGamepad idle = {0};
    recomp_rebind_filter(0u, &idle);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_START, true) == pad_source("Start") &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_B, true) == pad_source("B") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_START, "045e:028e") == pad_source("Start") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "054c:0ce6") == x);

    /* Binding on a model edits its own set, and swaps as the shared one does. */
    CHECK(recomp_input_host_pad_bind(RECOMP_INPUT_BIND_Y, "045e:028e", pad_source("LB")));
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_Y, "045e:028e") == pad_source("LB") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_WHITE, "045e:028e") == pad_source("Y") &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_Y, true) == pad_source("Y"));
    CHECK(!recomp_input_host_pad_bind(RECOMP_INPUT_BIND_Y, "", pad_source("LB")));
    /* A source nothing is named for binds nothing and makes no set. */
    CHECK(!recomp_input_host_pad_bind(RECOMP_INPUT_BIND_Y, "1111:2222", 9999) && recomp_input_host_pad_bound(RECOMP_INPUT_BIND_Y, "1111:2222") == pad_source("Y"));
    for (unsigned i = 0u; recomp_input_host_pad_set_id(i, id); ++i) CHECK(strcmp(id, "1111:2222") != 0);

    /* Default saves as it applies: the shared set, then each model. Loading that back after a reset gives the same sets. */
    recomp_rebind_reset(0u);
    RecompInputGamepad pad;
    recomp_rebind_filter(0u, &pad);
    const char *saved = read_whole(controller);
    CHECK(strstr(saved, "\"controllers\": {") != NULL && strstr(saved, "\"045e:028e\": {") != NULL &&
          strstr(saved, "\"054c:0ce6\": {") != NULL);
    recomp_input_host_pad_reset("054c:0ce6");
    recomp_input_host_pad_reset("045e:028e");
    CHECK(!recomp_input_host_pad_set_id(0u, id));
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "054c:0ce6") == a);
    recomp_rebind_load();
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "054c:0ce6") == x &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_X, "054c:0ce6") == -1 &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_Y, "045e:028e") == pad_source("LB") &&
          recomp_input_host_pad_bound(RECOMP_INPUT_BIND_WHITE, "045e:028e") == pad_source("Y"));
    /* More models than a fixed table would hold each keep their own set. */
    for (unsigned i = 0u; i < 40u; ++i) {
        char model[RECOMP_INPUT_PAD_ID_MAX];
        snprintf(model, sizeof model, "9999:%04u", i);
        CHECK(recomp_input_host_pad_bind(RECOMP_INPUT_BIND_A, model, pad_source("LT")));
    }
    CHECK(recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "9999:0039") == pad_source("LT"));
    for (unsigned i = 0u; i < 40u; ++i) {
        char model[RECOMP_INPUT_PAD_ID_MAX];
        snprintf(model, sizeof model, "9999:%04u", i);
        recomp_input_host_pad_reset(model);
    }
    /* A model with no set saves none: the file is the old shape again. */
    recomp_input_host_pad_reset("054c:0ce6");
    recomp_input_host_pad_reset("045e:028e");
    recomp_rebind_reset(0u);
    recomp_rebind_filter(0u, &pad);
    CHECK(strstr(read_whole(controller), "controllers") == NULL);
    remove(keyboard);
    remove(controller);
    puts("input host pad sets: ok");
    return 0;
}

static bool fight_rebind_flag = true;
static bool fight_rebind_predicate(void) { return fight_rebind_flag; }

/* The keyboard's menu keys: A and B outside fights, from the file or from A's and B's keys. */
static int menu_keys(void)
{
    RecompInputGamepad pad;
    const char *keyboard = "input-host-menus-keyboard.json", *controller = "input-host-menus-controller.json";
    load_settings_file("RECOMP_CONTROLLER_SETTINGS", controller, "{}");
    /* A file from before the menu keys gives them A's and B's keys. */
    load_settings_file("RECOMP_KEYBOARD_SETTINGS", keyboard, "{\"a\": \"D\"}");
    recomp_rebind_load();
    CHECK(recomp_input_host_menu_key(RECOMP_INPUT_MENU_CONFIRM) == 'D' &&
          recomp_input_host_menu_key(RECOMP_INPUT_MENU_CANCEL) == 'X');
    /* A newer file names them; the menus' Confirm may be a fight's Kick. */
    load_settings_file("RECOMP_KEYBOARD_SETTINGS", keyboard, "{\"a\": \"D\", \"confirm\": \"X\", \"cancel\": \"Esc\"}");
    recomp_rebind_load();
    CHECK(recomp_input_host_menu_key(RECOMP_INPUT_MENU_CONFIRM) == 'X' &&
          recomp_input_host_menu_key(RECOMP_INPUT_MENU_CANCEL) == 0x1b &&
          recomp_input_host_bound(RECOMP_INPUT_BIND_B, false) == 'X' && recomp_input_bindings_key_bound(0x1b));
    recomp_input_host_set_pad_rebind_predicate(fight_rebind_predicate);
    /* In menus A's key D does nothing; X confirms and Esc cancels. */
    fight_rebind_flag = false;
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('D', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_input_keyboard_event('X', true);
    recomp_input_keyboard_event(0x1b, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu);
    /* In a fight the bindings apply: D is F+P (A) and X is Kick (B); X, held across the
       change, presses nothing until released. */
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('X', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    fight_rebind_flag = true;
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    recomp_input_keyboard_event('D', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    recomp_input_keyboard_event('X', false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    recomp_input_keyboard_event('X', true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu);
    /* The keyboard's Default gives them Z and X again, and saves without the screen closing. */
    recomp_rebind_reset(0u);
    recomp_rebind_filter(0u, &pad);
    CHECK(recomp_input_host_menu_key(RECOMP_INPUT_MENU_CONFIRM) == 'Z' &&
          recomp_input_host_menu_key(RECOMP_INPUT_MENU_CANCEL) == 'X');
    CHECK(strstr(read_whole(keyboard), "\"confirm\": \"Z\"") != NULL &&
          strstr(read_whole(keyboard), "\"cancel\": \"X\"") != NULL);
    /* A new key saves as it is pressed, so quitting from the Rebind screen keeps it. */
    recomp_input_keyboard_reset();
    recomp_rebind_listen(RECOMP_INPUT_BIND_Y, 0u);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad); /* the call that arms it */
    recomp_input_keyboard_event('P', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    CHECK(!recomp_rebind_listening() && strstr(read_whole(keyboard), "\"y\": \"P\"") != NULL);
    /* Its key, still held, presses nothing until released: the new binding is no new press. */
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0xffu);
    recomp_rebind_filter(0u, &pad);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0u);
    recomp_input_keyboard_event('P', false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    recomp_input_host_bind(RECOMP_INPUT_BIND_Y, false, -1);
    /* Enter and A normally press Start and X. In a menu those would
       also start or refresh while trying to confirm or cancel. */
    recomp_input_host_bind_menu_key(RECOMP_INPUT_MENU_CONFIRM, 0x0d);
    recomp_input_host_bind_menu_key(RECOMP_INPUT_MENU_CANCEL, 'A');
    recomp_input_keyboard_reset();
    fight_rebind_flag = false;
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_input_keyboard_event('A', true);
    recomp_input_keyboard_event(0x0d, true);
    recomp_input_keyboard_event('S', true); /* unrelated Y stays live */
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0xffu && (pad.buttons & 0x0010u) == 0u);
    fight_rebind_flag = true;
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0xffu && (pad.buttons & 0x0010u) == 0u);
    recomp_input_keyboard_event('A', false);
    recomp_input_keyboard_event(0x0d, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_input_keyboard_event('A', true);
    recomp_input_keyboard_event(0x0d, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu &&
          (pad.buttons & 0x0010u) != 0u);
    fight_rebind_flag = false;
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u &&
          pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0xffu);
    /* Pads have no menu keys to listen for. */
    recomp_rebind_listen(RECOMP_REBIND_MENU, 1u);
    CHECK(recomp_rebind_name(RECOMP_REBIND_MENU, 1u) == NULL);
    recomp_input_host_set_pad_rebind_predicate(NULL);
    recomp_input_keyboard_reset();
    remove(keyboard);
    remove(controller);
    puts("input host menu keys: ok");
    return 0;
}

static void disable_physical_pads(void)
{
    /* Only virtual gamepads may be visible to the tests. */
    const char *drivers[] = {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT,
        SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_DIRECTINPUT,
        SDL_HINT_JOYSTICK_GAMEINPUT};
    for (size_t i = 0; i < sizeof drivers / sizeof drivers[0]; ++i) SDL_SetHint(drivers[i], "0");
}

/* Opposite directions, held in each order, under each mode. */
static int socd(void)
{
    enum { UP = 1u, DOWN = 2u, LEFT = 4u, RIGHT = 8u, START = 0x10u };
    RecompInputSocdState state = {0};
#define CLEAN(mode, buttons) recomp_input_bindings_socd(&state, RECOMP_INPUT_SOCD_##mode, (buttons))
    CHECK(CLEAN(NEUTRAL, LEFT | START) == (LEFT | START) && CLEAN(NEUTRAL, UP | RIGHT) == (UP | RIGHT));
    CHECK(CLEAN(NEUTRAL, LEFT | RIGHT | UP | START) == (UP | START) && CLEAN(NEUTRAL, UP | DOWN | LEFT) == LEFT);
    CHECK(CLEAN(UP, UP | DOWN) == UP && CLEAN(UP, LEFT | RIGHT | DOWN) == DOWN &&
          CLEAN(UP, UP | DOWN | LEFT | RIGHT) == UP);
    CHECK(CLEAN(OFF, UP | DOWN | LEFT | RIGHT) == (UP | DOWN | LEFT | RIGHT));
    /* Last: the newer press wins while both are held, and the older one is back on its release. */
    CHECK(CLEAN(LAST, 0u) == 0u && CLEAN(LAST, LEFT) == LEFT);
    CHECK(CLEAN(LAST, LEFT | RIGHT) == RIGHT && CLEAN(LAST, LEFT | RIGHT) == RIGHT);
    CHECK(CLEAN(LAST, LEFT) == LEFT && CLEAN(LAST, LEFT | RIGHT) == RIGHT);
    CHECK(CLEAN(LAST, RIGHT) == RIGHT && CLEAN(LAST, LEFT | RIGHT) == LEFT);
    /* Each axis keeps its own order. */
    CHECK(CLEAN(LAST, LEFT | RIGHT | DOWN) == (LEFT | DOWN) && CLEAN(LAST, LEFT | RIGHT | DOWN | UP) == (LEFT | UP));
    CHECK(CLEAN(LAST, 0u) == 0u);
    /* Both in one sample have no order, so neither wins until one is let go. */
    CHECK(CLEAN(LAST, UP | DOWN) == 0u && CLEAN(LAST, DOWN) == DOWN && CLEAN(LAST, UP | DOWN) == UP);
#undef CLEAN
    return 0;
}

static int deadzone(void)
{
    int16_t x, y;
#define ZONE(percent, from_x, from_y) (x = (from_x), y = (from_y), recomp_input_host_apply_deadzone((percent), &x, &y))
    ZONE(0u, 123, INT16_MIN);
    CHECK(x == 123 && y == INT16_MIN);
    ZONE(20u, 6553, 0);
    CHECK(x == 0 && y == 0);
    ZONE(20u, 4500, -4500); /* 6364 from the centre: inside, though a square zone of 4000 would pass it */
    CHECK(x == 0 && y == 0);
    ZONE(20u, 6600, 0); /* just past the edge starts near 0 */
    CHECK(x > 0 && x < 100 && y == 0);
    ZONE(20u, 0, -19660); /* halfway from the edge to full */
    CHECK(x == 0 && y < -16300 && y > -16450);
    ZONE(20u, 9000, 12000); /* the angle stays */
    CHECK(x * 4 - y * 3 >= -4 && x * 4 - y * 3 <= 4 && x > 0);
    for (unsigned percent = 10u; percent <= 30u; percent += 5u) {
        ZONE(percent, INT16_MAX, 0);
        CHECK(x >= INT16_MAX - 1 && y == 0);
        ZONE(percent, 0, INT16_MIN);
        CHECK(x == 0 && y <= -INT16_MAX);
        ZONE(percent, INT16_MAX, INT16_MIN); /* a square gate's corner must not wrap */
        CHECK(x >= INT16_MAX - 1 && y <= -INT16_MAX);
        /* Asymmetric square-gate inputs beyond full scale keep their direction without clipping distortion. */
        ZONE(percent, INT16_MAX, 16000);
        CHECK(x == INT16_MAX && y == 16000);
        ZONE(percent, INT16_MIN, 16000);
        CHECK(x == INT16_MIN && y == 16000);
        int16_t before = 0;
        for (int from = 0; from <= INT16_MAX; from += 97) {
            ZONE(percent, (int16_t)from, 0);
            CHECK(x >= before && x - before < 200);
            before = x;
        }
    }
#undef ZONE
    return 0;
}

static SDL_Joystick *attach_as(const char *name, SDL_JoystickType type, uint16_t product, uint16_t hats, SDL_JoystickID *id)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = (Uint16)type;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.nhats = hats;
    desc.name = name;
    desc.vendor_id = 0x1209;
    desc.product_id = product;
    *id = SDL_AttachVirtualJoystick(&desc);
    return *id != 0 ? SDL_OpenJoystick(*id) : NULL;
}

/* What each port shows: a pad's first letter, K for the keyboard, - for nothing. */
static const char *layout(void)
{
    static char text[RECOMP_INPUT_PORT_COUNT + 1];
    char name[RECOMP_INPUT_PAD_NAME_MAX];
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port)
        text[port] = recomp_input_host_pad_name(port, name) ? name[0]
            : recomp_input_host_keyboard_port() == port ? 'K' : '-';
    return text;
}

static bool layout_is(const char *want)
{
    const char *now = layout();
    if (strcmp(now, want) != 0) fprintf(stderr, "ports are %s, not %s\n", now, want);
    return strcmp(now, want) == 0;
}

/* PC SETTINGS' P1-P4 rows, unmapped joysticks, and the settings on real samples. */
static int ports(void)
{
    RecompInputGamepad pad;
    char id[RECOMP_INPUT_PAD_ID_MAX];
    if (socd() != 0 || deadzone() != 0) return 1;
    set_test_focused(true);
#ifdef _WIN32
    static const uint8_t no_keys[RECOMP_INPUT_KEY_COUNT];
    recomp_input_host_test_set_async_keys(no_keys);
#endif
    recomp_input_keyboard_reset();
    CHECK(recomp_input_host_step_port(0u, true) == 0u); /* before a sample nothing moves */

    CHECK(SDL_Init(SDL_INIT_GAMEPAD));
    SDL_JoystickID stick_id, wheel_id, mapped_id, a_id, b_id;
    /* The joystick is there first, but a gamepad found with it goes before it. */
    SDL_Joystick *stick = attach_as("Stick", SDL_JOYSTICK_TYPE_ARCADE_STICK, 0x0001, 1u, &stick_id);
    SDL_Joystick *wheel = attach_as("Wheel", SDL_JOYSTICK_TYPE_WHEEL, 0x0002, 1u, &wheel_id);
    SDL_Joystick *a = attach_as("A pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0003, 0u, &a_id);
    SDL_Joystick *mapped = attach_as("Mapped", SDL_JOYSTICK_TYPE_ARCADE_STICK, 0x0004, 1u, &mapped_id);
    CHECK(stick != NULL && wheel != NULL && a != NULL && mapped != NULL);
    CHECK(!SDL_IsGamepad(stick_id));
    /* A player's gamecontrollerdb.txt, beside controller.json, makes the other one a gamepad: button 5 is A. */
    char guid[33], line[256];
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(mapped_id), guid, sizeof guid);
    snprintf(line, sizeof line, "%s,My Stick,a:b5,dpup:h0.1,platform:%s,\n", guid, SDL_GetPlatform());
    load_settings_file("RECOMP_CONTROLLER_SETTINGS", "input-host-ports-controller.json", "{}");
    FILE *db = fopen("gamecontrollerdb.txt", "wb");
    CHECK(db != NULL);
    fputs(line, db);
    fclose(db);
    recomp_rebind_load();
    CHECK(recomp_input_host_sample(0u, &pad));
    remove("gamecontrollerdb.txt");
    remove("input-host-ports-controller.json");
    CHECK(layout_is("AMS-")); /* and the wheel takes no port */
    SDL_SetJoystickVirtualButton(mapped, 5, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    SDL_CloseJoystick(mapped);
    SDL_CloseJoystick(wheel);
    CHECK(SDL_DetachVirtualJoystick(mapped_id) && SDL_DetachVirtualJoystick(wheel_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("A-S-"));

    /* The unmapped joystick: its hat is the D-pad, its first axes the left stick, its buttons
       A, B, X, Y, LB, RB, LT, RT, Back, Start, L3, R3; later axes are left alone. */
    CHECK(recomp_input_host_pad_id(2u, id) && strcmp(id, "1209:0001") == 0);
    CHECK(!recomp_input_host_port_playstation_pad(2u));
    SDL_SetJoystickVirtualHat(stick, 0, SDL_HAT_LEFTUP);
    SDL_SetJoystickVirtualAxis(stick, 0, 20000);
    SDL_SetJoystickVirtualAxis(stick, 1, -30000);
    SDL_SetJoystickVirtualAxis(stick, 2, -32768);
    CHECK(recomp_input_host_sample(2u, &pad));
    CHECK(pad.buttons == 0x0005u && pad.thumb_lx == 20000 && pad.thumb_ly == 30000 && pad.thumb_rx == 0 && pad.thumb_ry == 0);
    SDL_SetJoystickVirtualHat(stick, 0, SDL_HAT_CENTERED);
    SDL_SetJoystickVirtualAxis(stick, 0, 0);
    SDL_SetJoystickVirtualAxis(stick, 1, 0);
    static const uint8_t analogs[8] = {RECOMP_INPUT_ANALOG_A, RECOMP_INPUT_ANALOG_B, RECOMP_INPUT_ANALOG_X, RECOMP_INPUT_ANALOG_Y,
        RECOMP_INPUT_ANALOG_WHITE, RECOMP_INPUT_ANALOG_BLACK, RECOMP_INPUT_ANALOG_LTRIG, RECOMP_INPUT_ANALOG_RTRIG};
    static const uint16_t digitals[4] = {0x0020u, 0x0010u, 0x0040u, 0x0080u};
    for (int button = 0; button < 12; ++button) {
        SDL_SetJoystickVirtualButton(stick, button, true);
        CHECK(recomp_input_host_sample(2u, &pad));
        for (int i = 0; i < 8; ++i) CHECK(pad.analog_buttons[analogs[i]] == (i == button ? 0xffu : 0u));
        CHECK(pad.buttons == (button >= 8 ? digitals[button - 8] : 0u));
        SDL_SetJoystickVirtualButton(stick, button, false);
    }
    /* Rebinding hears it and gives its model a set of its own. */
    CHECK(recomp_input_host_sample(2u, &pad));
    (void)recomp_input_host_take_press_on(2u);
    SDL_SetJoystickVirtualButton(stick, 7, true);
    CHECK(recomp_input_host_sample(2u, &pad) && recomp_input_host_take_press_on(2u) == pad_source("RT"));
    CHECK(recomp_input_host_pad_bind(RECOMP_INPUT_BIND_A, id, pad_source("RT")));
    CHECK(recomp_input_host_sample(2u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_input_host_pad_reset(id);
    SDL_SetJoystickVirtualButton(stick, 7, false);
    /* An encoder with no hat reports its lever as two axes: the D-pad too. */
    SDL_JoystickID lever_id;
    SDL_Joystick *lever = attach_as("Lever", SDL_JOYSTICK_TYPE_UNKNOWN, 0x0005, 0u, &lever_id);
    CHECK(lever != NULL && recomp_input_host_sample(0u, &pad) && layout_is("ALS-"));
    SDL_SetJoystickVirtualAxis(lever, 0, 32767);
    SDL_SetJoystickVirtualAxis(lever, 1, 32767);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x000au && pad.thumb_lx == 32767 && pad.thumb_ly == -32767);
    SDL_CloseJoystick(lever);
    CHECK(SDL_DetachVirtualJoystick(lever_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("A-S-"));
    SDL_CloseJoystick(stick);
    CHECK(SDL_DetachVirtualJoystick(stick_id));

    /* P1-P4: the first pad shares P1 with the keyboard, as always. */
    SDL_Joystick *b = attach_as("B pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0006, 0u, &b_id);
    CHECK(b != NULL && recomp_input_host_sample(0u, &pad) && layout_is("AB--"));
    /* Right on P1: B (a swap), the keyboard alone, nothing, then A again; none is lost on the way. */
    CHECK(recomp_input_host_step_port(0u, true) == 0u && layout_is("BA--"));
    CHECK(recomp_input_host_step_port(0u, true) == 0u && layout_is("KAB-"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("-ABK"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("A-BK"));
    /* Left goes back the same way. */
    CHECK(recomp_input_host_step_port(0u, false) == 3u && layout_is("-ABK"));
    CHECK(recomp_input_host_step_port(0u, false) == 0u && layout_is("KAB-"));
    /* The same from P2, to the keyboard and past it. */
    CHECK(recomp_input_host_step_port(1u, false) == 0u && layout_is("K-BA"));
    CHECK(recomp_input_host_step_port(1u, false) == 1u && layout_is("-KBA"));
    CHECK(recomp_input_host_step_port(1u, false) == 2u && layout_is("-BKA"));
    CHECK(recomp_input_host_step_port(0u, true) == 2u && layout_is("ABK-"));
    CHECK(recomp_input_host_step_port(0u, true) == 2u && layout_is("BAK-"));
    CHECK(recomp_input_host_step_port(1u, false) == 2u && layout_is("B-KA"));
    CHECK(recomp_input_host_step_port(1u, false) == 1u && layout_is("BK-A"));
    CHECK(recomp_input_host_step_port(RECOMP_INPUT_PORT_COUNT, true) == 1u && layout_is("BK-A"));

    /* The press that moved a pad is silent on its new port until released; then each device drives its port. */
    for (uint32_t port = 0u; port < RECOMP_INPUT_PORT_COUNT; ++port) (void)recomp_input_host_sample(port, &pad);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.buttons == 0x0008u);
    CHECK(recomp_input_host_step_port(0u, false) == 1u && layout_is("AK-B"));
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u && recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0008u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
    /* A pad that comes back takes the port it left, not a lower free one. */
    SDL_CloseJoystick(a);
    CHECK(SDL_DetachVirtualJoystick(a_id));
    SDL_CloseJoystick(b);
    CHECK(SDL_DetachVirtualJoystick(b_id));
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("-K--"));
    b = attach_as("B pad", SDL_JOYSTICK_TYPE_GAMEPAD, 0x0006, 0u, &b_id);
    CHECK(b != NULL && recomp_input_host_sample(0u, &pad) && layout_is("-K-B"));

    /* SOCD on samples: keys on P2, then the D-pad, then a key against a pad on one port. */
    CHECK(recomp_input_host_sample(1u, &pad));
    recomp_input_keyboard_event(0x25, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x0004u);
    recomp_input_keyboard_event(0x27, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0u); /* neutral by default */
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_LAST);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x0008u);
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_OFF);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x000cu);
    recomp_input_host_set_socd(RECOMP_INPUT_SOCD_UP);
    recomp_input_keyboard_event(0x25, false);
    recomp_input_keyboard_event(0x27, false);
    CHECK(recomp_input_host_sample(3u, &pad));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_DOWN, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0001u);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_UP, false);
    recomp_input_host_set_keyboard_port(3u);
    recomp_input_keyboard_event(0x26, true);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0x0001u);
    recomp_input_host_set_socd(99u); /* unknown is neutral */
    CHECK(recomp_input_host_sample(3u, &pad) && pad.buttons == 0u);

    /* The deadzone reaches both sticks of a sample. */
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_LEFTX, 6000);
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_RIGHTY, -6000);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.thumb_lx == 6000 && pad.thumb_ry == 6000);
    recomp_input_host_set_stick_deadzone(20u);
    CHECK(recomp_input_host_sample(3u, &pad) && pad.thumb_lx == 0 && pad.thumb_ry == 0);

    /* A pad taken from the port it shares with the keyboard leaves the keyboard there. */
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("B--K"));

    /* Per-port pad_in_use tracks the local port's input source, not global prompt mode. */
    recomp_input_keyboard_reset();
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_LEFTX, 0);
    SDL_SetJoystickVirtualAxis(b, SDL_GAMEPAD_AXIS_RIGHTY, 0);
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_DPAD_DOWN, false);
    recomp_input_host_set_keyboard_port(1u);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_in_use(0u) && !recomp_input_host_pad_in_use(1u));
    /* Holding a button on port 0's pad and a keyboard gameplay binding on port 1 keeps port 0's pad in use. */
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_in_use(0u));
    /* When keyboard shares port 0, pressing keyboard marks the idle pad unused until the pad is pressed. */
    recomp_input_host_set_keyboard_port(0u);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_input_host_pad_in_use(0u));
    SDL_SetJoystickVirtualButton(b, SDL_GAMEPAD_BUTTON_SOUTH, false);
    recomp_input_keyboard_event('Z', false);
    recomp_input_keyboard_reset();
    recomp_input_host_set_keyboard_port(3u);
    CHECK(layout_is("B--K"));
    /* With four pads no port is free for the keyboard alone or for nothing, so stepping skips both. */
    SDL_JoystickID more_ids[3];
    SDL_Joystick *more[3];
    static const char *const names[3] = {"C pad", "D pad", "E pad"};
    for (int i = 0; i < 3; ++i)
        CHECK((more[i] = attach_as(names[i], SDL_JOYSTICK_TYPE_GAMEPAD, (uint16_t)(0x10 + i), 0u, &more_ids[i])) != NULL);
    CHECK(recomp_input_host_sample(0u, &pad) && layout_is("BCDE"));
    CHECK(recomp_input_host_step_port(0u, false) == 3u && layout_is("ECDB"));
    CHECK(recomp_input_host_step_port(0u, true) == 3u && layout_is("BCDE"));
    for (int i = 0; i < 3; ++i) {
        SDL_CloseJoystick(more[i]);
        CHECK(SDL_DetachVirtualJoystick(more_ids[i]));
    }
    SDL_CloseJoystick(b);
    CHECK(SDL_DetachVirtualJoystick(b_id));
    puts("input host ports: ok");
    return 0;
}

int main(int argc, char **argv)
{
    disable_physical_pads();
    if (argc > 1) return strcmp(argv[1], "ports") == 0 ? ports() : strcmp(argv[1], "sets") == 0 ? pad_sets() : strcmp(argv[1], "menus") == 0 ? menu_keys() : keymap();
    uint8_t keys[RECOMP_INPUT_KEY_COUNT];
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event('Z', false);
    recomp_input_keyboard_sample(keys);
    CHECK(keys['Z'] == 1u); /* A tap completed between guest polls. */
    recomp_input_keyboard_sample(keys);
    CHECK(keys['Z'] == 0u);
    recomp_input_keyboard_event('A', true);
    recomp_input_keyboard_event('S', true);
    recomp_input_keyboard_sample(keys);
    CHECK(keys['A'] && keys['S']);
    recomp_input_keyboard_sample(keys);
    CHECK(keys['A'] && keys['S']);
    recomp_input_keyboard_event('A', true); /* Typematic is not another press. */
    recomp_input_keyboard_event('A', false);
    recomp_input_keyboard_sample(keys);
    CHECK(!keys['A'] && keys['S']);
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event('Z', false);
    recomp_input_keyboard_reset(); /* Focus loss cancels held and pending keys. */
    recomp_input_keyboard_event(RECOMP_INPUT_KEY_COUNT, true);
    recomp_input_keyboard_sample(keys);
    for (uint32_t i = 0; i < RECOMP_INPUT_KEY_COUNT; ++i) CHECK(!keys[i]);

    /* Text capture hides keys from gamepad sampling while preserving poll_key()
       for chat/voice hotkeys, and swallows held keys on exit until release. */
    const uint32_t gen_before = recomp_input_keyboard_generation();
    recomp_input_keyboard_want_text(true);
    CHECK(recomp_input_keyboard_generation() != gen_before);
    recomp_input_keyboard_event(0x0du, true);
    recomp_input_keyboard_event(0x77u, true);
    recomp_input_keyboard_sample(keys);
    CHECK(!keys[0x0du] && !keys[0x77u]);
    CHECK(recomp_input_keyboard_poll_key(0x0du) && recomp_input_keyboard_poll_key(0x77u));
    recomp_input_keyboard_event('Z', true);
    recomp_input_keyboard_event('Z', false);
    const uint32_t gen_during = recomp_input_keyboard_generation();
    recomp_input_keyboard_want_text(false);
    CHECK(recomp_input_keyboard_generation() != gen_during);
    recomp_input_keyboard_sample(keys);
    CHECK(!keys[0x0du] && !keys[0x77u] && !keys['Z']);
    CHECK(recomp_input_keyboard_poll_key(0x0du) && recomp_input_keyboard_poll_key(0x77u));
    recomp_input_keyboard_event(0x0du, false);
    recomp_input_keyboard_event(0x0du, true);
    recomp_input_keyboard_sample(keys);
    CHECK(keys[0x0du] == 1u && !keys[0x77u]);
    recomp_input_keyboard_reset();
    /* Independent hotkey polling must observe both held keys and <1-frame taps
       even when sample_keyboard() never ran (controller on a nonzero port). */
    recomp_input_keyboard_event('T', true);
    CHECK(recomp_input_keyboard_poll_key('T'));
    recomp_input_keyboard_event('T', false);
    CHECK(!recomp_input_keyboard_poll_key('T'));
    recomp_input_keyboard_event('T', true);
    recomp_input_keyboard_event('T', false);
    CHECK(recomp_input_keyboard_poll_key('T'));
    CHECK(!recomp_input_keyboard_poll_key('T'));
    /* Tapping a hotkey during text capture must not linger after text capture ends. */
    recomp_input_keyboard_want_text(true);
    recomp_input_keyboard_event(0x76u, true);
    recomp_input_keyboard_event(0x76u, false);
    recomp_input_keyboard_want_text(false);
    CHECK(!recomp_input_keyboard_poll_key(0x76u));
    recomp_input_keyboard_event('T', true);
    recomp_input_keyboard_sample(keys);
    recomp_input_keyboard_reset();
    CHECK(!recomp_input_keyboard_poll_key('T'));

    CHECK(SDL_Init(SDL_INIT_GAMEPAD));

    SDL_JoystickID first_id, second_id;
    SDL_Joystick *first = attach(0u, &first_id);
    CHECK(first != NULL);

    SDL_Thread *early = SDL_CreateThread(early_thread, "early", NULL);
    int early_ok = 0;
    CHECK(early != NULL);
    SDL_WaitThread(early, &early_ok);
    CHECK(early_ok);
    RecompInputGamepad pad;
    /* SDL discards the first jump of an axis that starts at an extreme (triggers).
       This first sample claims the pads, whatever the thread above asked. */
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_input_host_sample(1u, &pad));
    CHECK(recomp_input_host_pad_connected(0u) && !recomp_input_host_pad_connected(1u));
    char name[RECOMP_INPUT_PAD_NAME_MAX];
    CHECK(recomp_input_host_pad_name(0u, name) && strcmp(name, "First Pad") == 0);
    CHECK(!recomp_input_host_pad_name(1u, name) && name[0] == '\0');
    CHECK(!recomp_input_host_pad_name(RECOMP_INPUT_PORT_COUNT, name));
    char id[RECOMP_INPUT_PAD_ID_MAX];
    CHECK(recomp_input_host_pad_id(0u, id) && strcmp(id, "045e:028e") == 0 && !recomp_input_host_pad_id(1u, id));

    /* A PlayStation pad shows its own button names; the settings files and
       the binding calls keep the Xbox ones. */
    set_pad_type("xbox");
    CHECK(!recomp_input_host_playstation_pad());
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("A")), "A") == 0);
    set_pad_type("ps3");
    CHECK(recomp_input_host_playstation_pad());
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("Back")), "Select") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("Start")), "Start") == 0);
    set_pad_type("ps4");
    CHECK(recomp_input_host_playstation_pad());
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("A")), "Cross") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("B")), "Circle") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("X")), "Square") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("Y")), "Triangle") == 0);
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("LB")), "L1") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("RB")), "R1") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("LT")), "L2") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("RT")), "R2") == 0);
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("Back")), "Share") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("Start")), "Options") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("LS")), "L3") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("RS")), "R3") == 0);
    CHECK(strcmp(recomp_input_host_binding_label(RECOMP_INPUT_BIND_A), "Cross") == 0);
    /* A port names buttons by its own pad: port 1 has none, so it keeps A. */
    CHECK(strcmp(recomp_input_host_port_source_label(0u, pad_source("A")), "Cross") == 0 &&
        strcmp(recomp_input_host_port_source_label(1u, pad_source("A")), "A") == 0 &&
        strcmp(recomp_input_host_port_source_label(RECOMP_INPUT_PORT_COUNT, pad_source("A")), "A") == 0);
    CHECK(recomp_input_host_source(true, "Cross") == -1 &&
        recomp_input_host_source(true, "A") == pad_source("A"));
    set_pad_type("ps5");
    CHECK(strcmp(recomp_input_host_source_label(true, pad_source("Back")), "Create") == 0 &&
        strcmp(recomp_input_host_source_label(true, pad_source("Start")), "Options") == 0);
    set_pad_type("xbox");
    CHECK(strcmp(recomp_input_host_binding_label(RECOMP_INPUT_BIND_A), "A") == 0);

    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_NORTH, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_START, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_LEFTY, SDL_JOYSTICK_AXIS_MIN);
    SDL_SetJoystickVirtualAxis(first, SDL_GAMEPAD_AXIS_RIGHTX, 1000);

    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0x0014u); /* START | DPAD_LEFT */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_Y] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_RTRIG] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0u);
    CHECK(pad.thumb_ly == 32767); /* stick up is positive, as in XInput */
    CHECK(pad.thumb_rx == 1000);
    CHECK(pad.thumb_ry == 0);

    /* A second pad takes port 1 and gets its own input and rumble. It covers
       the mappings the first pad leaves unpressed. */
    SDL_Joystick *second = attach(1u, &second_id);
    CHECK(second != NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_BACK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_LEFTX, -1000);
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_RIGHTY, 2000);
    CHECK(recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualAxis(second, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MAX);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0060u); /* BACK | LEFT_THUMB */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0xffu);
    CHECK(pad.thumb_lx == -1000 && pad.thumb_ry == -2000);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x00a0u); /* BACK | RIGHT_THUMB */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);

    /* The Rebind screen hears a fresh press on any pad, once. */
    (void)recomp_input_host_take_press(true); /* what is already held */
    CHECK(recomp_input_host_take_press(true) == -1);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(recomp_input_host_take_press(true) == -1);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(recomp_input_host_take_press(true) == pad_source("RB"));
    CHECK(recomp_input_host_take_press(true) == -1);
    /* B takes RB, and Black, which had RB, takes B's old East. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_B, true, pad_source("RB"));
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_BLACK, true) == pad_source("B"));
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0xffu);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0u);
    recomp_input_host_bind(RECOMP_INPUT_BIND_B, true, -1); /* the default again */
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_BLACK] == 0xffu);
    /* A trigger pulled past halfway presses a digital button. */
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, true, pad_source("LT"));
    CHECK(recomp_input_host_sample(1u, &pad) && (pad.buttons & 0x0010u) != 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0u);
    recomp_input_host_bind(RECOMP_INPUT_BIND_START, true, -1);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_LTRIG, true) == pad_source("LT"));
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x00a0u);

    recomp_input_host_set_vibration(1u, 0x1234u, 0x5678u);
    CHECK(rumbled[1] == 0x12345678u && rumbled[0] == 0u);
    recomp_input_host_set_vibration(1u, 0u, 0u);
    CHECK(rumbled[1] == 0u);

    /* With a combo hook set the stick clicks never reach the game; while the
       hook reports its combo held, the other buttons and the sticks do not
       either. Back stays the game's. */
    recomp_input_host_set_combo_hook(combo_on_left_thumb);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0020u); /* BACK; RIGHT_THUMB withheld */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0xffu);
    CHECK(combo_seen == 0x00a0u);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_UP, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.buttons == 0x0020u); /* BACK only */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0u);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] == 0u);
    CHECK(pad.thumb_lx == 0 && pad.thumb_ry == 0);
    CHECK(combo_seen == 0x00e1u);
    /* A capture hook still sees the stick clicks the combo hook withholds,
       and what it leaves is what the game gets. */
    recomp_input_host_set_capture_hook(capture_all);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(captured_clicks == 0x00c0u);
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_B] == 0u);
    recomp_input_host_set_capture_hook(NULL);
    /* Disconnected port notifies combo_hook with NULL so menu state resets. */
    CHECK(!recomp_input_host_sample(2u, &pad));
    CHECK(combo_disconnect_port == 2u);
    recomp_input_host_set_combo_hook(NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_UP, false);

    SDL_Thread *thread = SDL_CreateThread(other_thread, "other", NULL);
    int other_ok = 0;
    CHECK(thread != NULL);
    SDL_WaitThread(thread, &other_ok);
    CHECK(other_ok);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x00a0u); /* the owner still samples */
    /* Exit or the crash filter stops every pad from another thread, and the game's
       rumble after that is ignored. */
    recomp_input_host_set_vibration(0u, 0x0102u, 0x0304u);
    recomp_input_host_set_vibration(1u, 0x1234u, 0x5678u);
    CHECK(rumbled[0] == 0x01020304u && rumbled[1] == 0x12345678u);
    thread = SDL_CreateThread(stop_thread, "stop", NULL);
    CHECK(thread != NULL);
    SDL_WaitThread(thread, NULL);
    CHECK(rumbled[0] == 0u && rumbled[1] == 0u);
    recomp_input_host_set_vibration(0u, 0x0102u, 0x0304u);
    recomp_input_host_set_vibration(1u, 0x1234u, 0x5678u);
    CHECK(rumbled[0] == 0u && rumbled[1] == 0u);

    /* Each pad uses its model's set, or the shared one. West is X on both pads;
       the second pad's model (a DualSense) gives it to A, and the first's model
       has no set. The press is the same, so only the set differs. */
    CHECK(recomp_input_host_pad_id(1u, id) && strcmp(id, "054c:0ce6") == 0);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_WEST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu);
    CHECK(recomp_input_host_pad_bind(RECOMP_INPUT_BIND_A, "054c:0ce6", pad_source("X")));
    CHECK(recomp_input_host_sample(0u, &pad)); /* the first pad still has South down: A */
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, true) == pad_source("A")); /* the shared set is untouched */
    /* Menu labels always show the default pad confirm/start button, even when rebound in fights. */
    set_pad_type("ps4");
    recomp_input_host_bind(RECOMP_INPUT_BIND_A, true, pad_source("X"));
    CHECK(strcmp(recomp_input_host_binding_label(RECOMP_INPUT_BIND_A), "Cross") == 0);
    set_pad_type("xbox");
    CHECK(strcmp(recomp_input_host_binding_label(RECOMP_INPUT_BIND_A), "A") == 0);
    recomp_input_host_bind(RECOMP_INPUT_BIND_A, true, -1);

    /* Fight-scoped pad rebind predicate: outside fights both shared and per-model pad
       rebinds fall back to default 1:1 Xbox buttons, while held rebound buttons are
       masked across the transition until released so pausing/unpausing never fires a
       spurious press under the other mapping. Unrebound buttons stay live. */
    recomp_input_host_set_pad_rebind_predicate(fight_rebind_predicate);
    fight_rebind_flag = false;
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_WEST, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_sample(1u, &pad));
    /* Port 1 ("054c:0ce6") has A <- X (and X <- A) in its model set. Outside a fight,
       West still sends X and South still sends A. */
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK((pad.buttons & 0x0004u) != 0u);
    /* Entering a fight while West (rebound) and D-pad Left (unrebound) are held masks
       West until released, while D-pad Left stays active. */
    fight_rebind_flag = true;
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    CHECK((pad.buttons & 0x0004u) != 0u);
    /* Releasing West unmasks it; pressing West again in the fight sends A (its fight rebind). */
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    /* Leaving the fight (e.g. pause menu) while West is held masks West until released,
       preventing a spurious X press in menus. */
    fight_rebind_flag = false;
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0u);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    /* Restore predicate and buttons for the rest of the test. */
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_DPAD_LEFT, false);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_WEST, true);
    recomp_input_host_set_pad_rebind_predicate(NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    /* Unplugged and plugged in again, the pad finds its set at once. */
    SDL_CloseJoystick(second);
    CHECK(SDL_DetachVirtualJoystick(second_id));
    CHECK(!recomp_input_host_sample(1u, &pad) && !recomp_input_host_pad_id(1u, id));
    second = attach(1u, &second_id);
    CHECK(second != NULL);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    /* Default drops the set: the shared one answers. */
    recomp_input_host_pad_reset("054c:0ce6");
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_X] == 0xffu && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_WEST, false);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_WEST, false);
    /* All Controllers: listening takes a press on any pad into the shared set, which the first pad
       (a model with no set) follows at once; Default puts the defaults back. */
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, false);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    recomp_rebind_listen(RECOMP_INPUT_BIND_A, RECOMP_REBIND_ALL);
    CHECK(recomp_rebind_listening());
    recomp_rebind_filter(0u, &pad); /* the call that arms it */
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_MISC1, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    CHECK(!recomp_rebind_listening() && recomp_input_host_bound(RECOMP_INPUT_BIND_A, true) == pad_source("Misc"));
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_MISC1, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad); /* settled */
    recomp_rebind_reset(RECOMP_REBIND_ALL);
    recomp_rebind_filter(0u, &pad);
    CHECK(recomp_input_host_bound(RECOMP_INPUT_BIND_A, true) == pad_source("A"));
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_MISC1, true);
    CHECK(recomp_input_host_sample(0u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_MISC1, false);
    /* Player 2's own pad: the next sample has the new binding, with no restart or replug, but the
       press that gave it stays off the game until released. */
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    CHECK(recomp_input_host_sample(1u, &pad));
    recomp_rebind_filter(1u, &pad);
    recomp_rebind_listen(RECOMP_INPUT_BIND_A, 2u);
    recomp_rebind_filter(0u, &pad); /* the call that arms it */
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    CHECK(!recomp_rebind_listening() && recomp_input_host_pad_bound(RECOMP_INPUT_BIND_A, "054c:0ce6") == pad_source("B"));
    for (unsigned held = 0u; held < 2u; ++held) {
        CHECK(recomp_input_host_sample(1u, &pad) && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
        recomp_rebind_filter(1u, &pad);
        CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    }
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, false);
    CHECK(recomp_input_host_sample(1u, &pad));
    recomp_rebind_filter(1u, &pad);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);
    CHECK(recomp_input_host_sample(1u, &pad));
    recomp_rebind_filter(1u, &pad);
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, false);
    recomp_input_host_pad_reset("054c:0ce6");
    /* A port with no pad cannot be pressed: listening for it ends. */
    recomp_rebind_listen(RECOMP_INPUT_BIND_A, 3u);
    recomp_rebind_filter(0u, &pad);
    recomp_rebind_filter(0u, &pad);
    CHECK(!recomp_rebind_listening());
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_rebind_filter(0u, &pad);
    SDL_SetJoystickVirtualButton(first, SDL_GAMEPAD_BUTTON_SOUTH, true);
    /* The replugged pad starts with nothing pressed; give it what the rest of the test left on the second. */
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_BACK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_RIGHT_STICK, true);
    SDL_SetJoystickVirtualButton(second, SDL_GAMEPAD_BUTTON_EAST, true);

    /* Removing port 0's pad leaves port 1 in place. Port 0 still answers, neutral,
       even when the keyboard is assigned to another port, so stale buttons never linger. */
    recomp_input_host_set_keyboard_port(1u);
    SDL_CloseJoystick(first);
    CHECK(SDL_DetachVirtualJoystick(first_id));
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.buttons == 0u && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    CHECK(pad.thumb_ly == 0 && pad.analog_buttons[RECOMP_INPUT_ANALOG_RTRIG] == 0u);
    CHECK(!recomp_input_host_pad_connected(0u) && recomp_input_host_pad_connected(1u));
    CHECK(!recomp_input_host_pad_name(0u, name) && recomp_input_host_pad_name(1u, name) && strcmp(name, "Second Pad") == 0);
    CHECK(recomp_input_host_sample(1u, &pad) && pad.buttons == 0x00a0u);
    recomp_input_host_set_keyboard_port(0u);

    SDL_CloseJoystick(second);
    CHECK(SDL_DetachVirtualJoystick(second_id));
    CHECK(!recomp_input_host_sample(1u, &pad));
    puts("input host SDL mapping: ok");
    return 0;
}
