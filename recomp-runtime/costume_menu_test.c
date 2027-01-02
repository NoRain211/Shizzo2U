/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Focused SDL3 + input host + overlay tests for costume_menu.c. */
#include "costume_menu.h"

#include "costume_accessory.h"
#include "costume_inject.h"
#include "free_camera_adapter.h"
#include "input_host_win32.h"
#include "input_keyboard_win32.h"
#include "input_pulse_source.h"
#include "overlay_text.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); return 1; } } while (0)

/* Minimal stubs for the DOAXBV pack/disc reader and free-camera query so
   costume_menu.c runs against real SDL3, input_host_win32.c and overlay_text.c. */
struct RecompSuitDisc { int unused; };
struct RecompSuitPack { int unused; };

#ifdef _WIN32
void recomp_input_host_test_set_async_keys(const uint8_t *keys);
#endif

static struct RecompSuitDisc stub_disc;
static struct RecompSuitPack stub_pack;
static const RecompSuitPackGirl stub_girls[] = {
    {"kasumi", 0.0f, 0.0f},
    {"ayane", 0.0f, 0.0f},
};
static const RecompSuitPackSuit stub_suits[] = {
    {0u, 40u, "Kasumi Suit A"},
    {0u, 41u, "Kasumi Suit B"},
    {1u, 158u, "Ayane Suit A"},
    {1u, 159u, "Ayane Suit B"},
    {0u, 42u, "Kasumi Suit C"},
    {0u, 43u, "Kasumi Suit D"},
};
enum { STUB_SUITS = sizeof stub_suits / sizeof stub_suits[0] };
static RecompCostumeAsset stub_assets[STUB_SUITS];
/* The accessory pack: two hats and glasses for Kasumi, a hat for Ayane, and an ID of no kind. */
static struct RecompSuitPack stub_accessory_pack;
static const RecompSuitPackSuit stub_accessories[] = {
    {0u, 2000u, "Headwear 1"},
    {1u, 2000u, "Headwear 1"},
    {0u, 2007u, "Headwear 2"},
    {0u, 2503u, "Glasses 1"},
    {0u, 4000u, "Later kind"},
};
enum { STUB_ACCESSORIES = sizeof stub_accessories / sizeof stub_accessories[0] };
static RecompCostumeAsset stub_accessory_assets[STUB_ACCESSORIES];
static bool free_camera_on, in_fight;
/* The stub cache: every suit starts built, so only section 6 uses the loader. */
static bool cached[STUB_SUITS] = {true, true, true, true, true, true};
static int sync_builds;
static bool sync_broken;
/* The loader thread's side: builds wait while `gate` is set. */
static SDL_AtomicInt gate, entered, broken, builds[STUB_SUITS];

/* Polls until `condition`, for up to five seconds. */
#define WAIT(condition) do { \
    for (int spin = 0; spin < 5000 && !(condition); ++spin) SDL_Delay(1u); \
    CHECK(condition); } while (0)

RecompSuitDisc *recomp_suit_disc_open(const char *directory)
{
    return (directory != NULL && *directory != '\0') ? &stub_disc : NULL;
}

static const char *opened_pack;
static const char *appended;

RecompSuitPack *recomp_suit_pack_open(const char *path)
{
    if (path == NULL || *path == '\0') return NULL;
    if (strcmp(path, "stub-accessories") == 0) return &stub_accessory_pack;
    opened_pack = path;
    return &stub_pack;
}

bool recomp_suit_pack_append(RecompSuitPack *pack, const char *path)
{
    (void)pack;
    appended = path;
    return true;
}

void recomp_suit_pack_close(RecompSuitPack *pack)
{
    (void)pack;
}

void recomp_suit_disc_close(RecompSuitDisc *disc)
{
    (void)disc;
}

uint32_t recomp_suit_pack_suit_count(const RecompSuitPack *pack)
{
    if (pack == &stub_accessory_pack) return STUB_ACCESSORIES;
    return pack == &stub_pack ? (uint32_t)(sizeof stub_suits / sizeof stub_suits[0]) : 0u;
}

const RecompSuitPackSuit *recomp_suit_pack_suit(const RecompSuitPack *pack, uint32_t index)
{
    if (pack == &stub_accessory_pack) return index < STUB_ACCESSORIES ? &stub_accessories[index] : NULL;
    return (pack == &stub_pack && index < sizeof stub_suits / sizeof stub_suits[0]) ? &stub_suits[index] : NULL;
}

const RecompSuitPackGirl *recomp_suit_pack_girl(const RecompSuitPack *pack, uint32_t index)
{
    return (pack && index < sizeof stub_girls / sizeof stub_girls[0]) ? &stub_girls[index] : NULL;
}

int recomp_suit_origin(uint32_t suit_id)
{
    return suit_id < 100u ? 0 : 1;
}

bool recomp_costume_asset_load(RecompSuitPack *pack, uint32_t pack_index,
    unsigned slot, RecompSuitDisc *disc, RecompCostumeAsset *out)
{
    (void)pack; (void)slot; (void)disc; (void)out;
    SDL_AddAtomicInt(&builds[pack_index], 1);
    SDL_SetAtomicInt(&entered, (int)pack_index + 1);
    while (SDL_GetAtomicInt(&gate)) SDL_Delay(1u);
    return (int)pack_index != SDL_GetAtomicInt(&broken);
}

void recomp_costume_asset_free(RecompCostumeAsset *asset)
{
    free(asset);
}

RecompCostumeAsset *recomp_costume_cache_find(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index)
{
    (void)cache; (void)pack; (void)disc;
    return index >= 0 && index < STUB_SUITS && cached[index] ? &stub_assets[index] : NULL;
}

RecompCostumeAsset *recomp_costume_cache_put(RecompCostumeCache *cache,
    const RecompSuitPack *pack, const RecompSuitDisc *disc, int index, RecompCostumeAsset *asset,
    RecompCostumeAsset *const *worn, unsigned worn_count)
{
    (void)cache; (void)pack; (void)disc; (void)worn; (void)worn_count;
    free(asset);
    cached[index] = true;
    return &stub_assets[index];
}

RecompCostumeAsset *recomp_costume_cache_get(RecompCostumeCache *cache,
    RecompSuitPack *pack, RecompSuitDisc *disc, int index, bool *failed,
    RecompCostumeAsset *const *worn, unsigned worn_count)
{
    (void)cache; (void)disc; (void)worn; (void)worn_count;
    if (pack == &stub_accessory_pack) return &stub_accessory_assets[index];
    ++sync_builds;
    if (sync_broken) {
        failed[index] = true;
        return NULL;
    }
    cached[index] = true;
    return &stub_assets[index];
}

bool recomp_game_in_fight(void) { return in_fight; }

bool recomp_free_camera_active(void) { return free_camera_on; }

static void set_env(const char *name, const char *value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

static void disable_physical_pads(void)
{
    const char *drivers[] = {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_JOYSTICK_RAWINPUT,
        SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_DIRECTINPUT,
        SDL_HINT_JOYSTICK_GAMEINPUT};
    for (size_t i = 0; i < sizeof drivers / sizeof drivers[0]; ++i) SDL_SetHint(drivers[i], "0");
}

static SDL_Joystick *attach_pad(const char *name, uint16_t vid, uint16_t pid, SDL_JoystickID *id)
{
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;
    desc.vendor_id = vid;
    desc.product_id = pid;
    *id = SDL_AttachVirtualJoystick(&desc);
    return *id != 0 ? SDL_OpenJoystick(*id) : NULL;
}

int main(void)
{
#ifdef _WIN32
    static const uint8_t no_keys[RECOMP_INPUT_KEY_COUNT];
    recomp_input_host_test_set_async_keys(no_keys); /* not what is typed on this PC */
#endif
    disable_physical_pads();
    SDL_SetAtomicInt(&broken, -1);
    const char *fav_path = "costume-menu-test-favorites.txt";
    remove(fav_path);
    set_env("RECOMP_DOAXBV_DISC", "stub-disc");
    set_env("RECOMP_COSTUME_PACK", "stub-pack");
    set_env("RECOMP_COSTUME_FAVORITES", fav_path);
    set_env("RECOMP_DOAX2_ACCESSORIES", "stub-accessories");
    set_env("RECOMP_TEST_FOCUSED", "1");

    /* Seed suit-favorites.txt with an unavailable catalog's favorite (tina 1005)
       before enabling the menu to verify it survives saving a new favorite. */
    {
        FILE *seed = fopen(fav_path, "w");
        CHECK(seed != NULL);
        fprintf(seed, "tina 1005\n");
        fclose(seed);
    }

    /* DOAXBV's accessory recipes follow the DOAX2 pack, or stand alone, and need a disc. */
    set_env("RECOMP_DOAXBV_ACCESSORIES", "stub-recipes");
    CHECK(recomp_accessory_open_pack(NULL) == &stub_accessory_pack && appended == NULL);
    CHECK(recomp_accessory_open_pack(&stub_disc) == &stub_accessory_pack && strcmp(appended, "stub-recipes") == 0);
    set_env("RECOMP_DOAX2_ACCESSORIES", "");
    CHECK(recomp_accessory_open_pack(NULL) == NULL);
    CHECK(recomp_accessory_open_pack(&stub_disc) == &stub_pack && strcmp(opened_pack, "stub-recipes") == 0);
    set_env("RECOMP_DOAX2_ACCESSORIES", "stub-accessories");
    set_env("RECOMP_DOAXBV_ACCESSORIES", "");
    appended = opened_pack = NULL;

    /* The DOAX2 pack follows the DOAXBV recipes, or stands alone without their disc. */
    RecompSuitPack *pack;
    RecompSuitDisc *disc;
    opened_pack = NULL;
    CHECK(recomp_costume_menu_open_source(&pack, &disc) && disc == &stub_disc && !appended &&
        opened_pack && strcmp(opened_pack, "stub-pack") == 0);
    set_env("RECOMP_DOAX2_PACK", "stub-doax2");
    opened_pack = NULL;
    CHECK(recomp_costume_menu_open_source(&pack, &disc) && disc == &stub_disc &&
        opened_pack && strcmp(opened_pack, "stub-pack") == 0 &&
        appended && strcmp(appended, "stub-doax2") == 0);
    appended = NULL;
    opened_pack = NULL;
    set_env("RECOMP_DOAXBV_DISC", "");
    CHECK(recomp_costume_menu_open_source(&pack, &disc) && pack == &stub_pack && !disc && !appended &&
        opened_pack && strcmp(opened_pack, "stub-doax2") == 0);
    opened_pack = NULL;
    set_env("RECOMP_DOAX2_PACK", "");
    CHECK(!recomp_costume_menu_open_source(&pack, &disc) && !pack && !disc && !opened_pack);
    set_env("RECOMP_DOAXBV_DISC", "stub-disc");

    CHECK(SDL_Init(SDL_INIT_GAMEPAD));
    CHECK(recomp_costume_menu_enabled());
    CHECK(!recomp_costume_inject_menu_open());

    RecompInputGamepad pad;
    RecompOverlayText overlay;
    uint32_t present = 1u;

    /* 1. Bare Tab and Alt+Tab must never open the legacy swimsuit menu or lock
          keyboard input (both before and after fighters are observed). */
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event(0x09u, true); /* Tab */
    recomp_input_keyboard_event('Z', true);   /* A */
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_overlay_take(&overlay);
    CHECK(recomp_overlay_empty(&overlay));

    recomp_input_keyboard_event(0x09u, false);
    recomp_input_keyboard_event(0x12u, true); /* Alt */
    recomp_input_keyboard_event(0x09u, true); /* Alt+Tab */
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_input_keyboard_reset();

    /* Register P1 = Kasumi (girl 3) and P2 = Ayane (girl 6) as active fighters. */
    CHECK(recomp_costume_menu_fighter_asset(0u, 0u, 0x05u, 3, false, present) == NULL);
    CHECK(recomp_costume_menu_fighter_asset(1u, 1u, 0x0du, 6, false, present) == NULL);

    /* 2. Real SDL3 virtual pad: L3 opens and closes the legacy swimsuit menu,
          consumes buttons/sticks while keeping Back free, leaves other ports
          unlocked, and publishes "Swimsuits (L3 closes)". */
    SDL_JoystickID pad0_id = 0, pad1_id = 0;
    SDL_Joystick *pad0 = attach_pad("Pad 0", 0x045e, 0x028e, &pad0_id);
    SDL_Joystick *pad1 = attach_pad("Pad 1", 0x054c, 0x0ce6, &pad1_id);
    CHECK(pad0 != NULL && pad1 != NULL);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_pad_connected(0u));
    CHECK(recomp_input_host_sample(1u, &pad) && recomp_input_host_pad_connected(1u));

    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_BACK, true);
    SDL_SetJoystickVirtualButton(pad1, SDL_GAMEPAD_BUTTON_SOUTH, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(recomp_costume_inject_menu_open());
    CHECK(pad.buttons == 0x0020u && pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    /* Port 1 stays unlocked while only port 0 opened the L3 menu. */
    CHECK(recomp_input_host_sample(1u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);

    recomp_costume_menu_poll(present++);
    recomp_overlay_take(&overlay);
    CHECK(strcmp(overlay.title, "Swimsuits (L3 closes)") == 0);

    /* Release L3 and press LB to scroll P1 suit while the L3 menu is open. */
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_WHITE] == 0u);
    recomp_costume_menu_poll(present++);
    CHECK(recomp_costume_inject_pending(0u));
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false);

    /* The D-Pad changes what LB steps through, and the game sees neither. */
#define TAP(button) do { \
        SDL_SetJoystickVirtualButton(pad0, button, true); \
        CHECK(recomp_input_host_sample(0u, &pad) && (pad.buttons & 3u) == 0u); \
        recomp_costume_menu_poll(present++); \
        recomp_overlay_take(&overlay); \
        SDL_SetJoystickVirtualButton(pad0, button, false); \
        CHECK(recomp_input_host_sample(0u, &pad)); \
        recomp_costume_menu_poll(present++); } while (0)
    char suit_before[RECOMP_OVERLAY_LINE_SIZE], suit_after[RECOMP_OVERLAY_LINE_SIZE];
    CHECK(recomp_costume_inject_describe(0u, suit_before, sizeof suit_before));
    TAP(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    CHECK(strcmp(overlay.title, "Headwear (L3 closes)") == 0 && strcmp(overlay.line[0], "P1  none") == 0);
    TAP(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(strcmp(overlay.line[0], "P1  1 / 2") == 0 && recomp_accessory_worn(0u, 3, RECOMP_ACCESSORY_HEAD) == 2000);
    CHECK(recomp_accessory_asset(0u, 3, RECOMP_ACCESSORY_HEAD) == &stub_accessory_assets[0]);
    CHECK(recomp_accessory_asset(1u, 3, RECOMP_ACCESSORY_HEAD) == NULL); /* the other team's Kasumi */
    TAP(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(recomp_accessory_worn(0u, 3, RECOMP_ACCESSORY_HEAD) == 2007);
    TAP(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(recomp_accessory_worn(0u, 3, RECOMP_ACCESSORY_HEAD) == 0); /* round to none */
    TAP(SDL_GAMEPAD_BUTTON_WEST); /* no favorites here */
    TAP(SDL_GAMEPAD_BUTTON_DPAD_UP);
    CHECK(strcmp(overlay.title, "Swimsuits (L3 closes)") == 0);
    TAP(SDL_GAMEPAD_BUTTON_DPAD_UP);
    CHECK(strcmp(overlay.title, "Footwear (L3 closes)") == 0 && strstr(overlay.line[0], "no accessories") != NULL);
    TAP(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(recomp_accessory_worn(0u, 3, RECOMP_ACCESSORY_FEET) == 0);
    CHECK(recomp_costume_inject_describe(0u, suit_after, sizeof suit_after) && strcmp(suit_before, suit_after) == 0);
#undef TAP

    /* Numbers from another player: one this pack lacks is kept, one of another kind is not. */
    recomp_accessory_wear(1u, 6, RECOMP_ACCESSORY_HEAD, 2000);
    CHECK(recomp_accessory_asset(3u, 6, RECOMP_ACCESSORY_HEAD) == &stub_accessory_assets[1]);
    recomp_accessory_wear(1u, 6, RECOMP_ACCESSORY_HEAD, 2007);
    CHECK(recomp_accessory_worn(1u, 6, RECOMP_ACCESSORY_HEAD) == 2007 && !recomp_accessory_asset(1u, 6, RECOMP_ACCESSORY_HEAD));
    recomp_accessory_wear(1u, 6, RECOMP_ACCESSORY_HEAD, 2503);
    CHECK(recomp_accessory_worn(1u, 6, RECOMP_ACCESSORY_HEAD) == 0);
    recomp_accessory_wear(1u, 6, RECOMP_ACCESSORY_FACE, -5);
    recomp_accessory_wear(9u, 6, RECOMP_ACCESSORY_FACE, 2503);
    recomp_accessory_wear(1u, 7, RECOMP_ACCESSORY_FACE, 2503);
    CHECK(recomp_accessory_worn(1u, 6, RECOMP_ACCESSORY_FACE) == 0 && recomp_accessory_worn(9u, 6, 0) == 0);
    recomp_accessory_wear(0u, 3, RECOMP_ACCESSORY_FACE, 2503);
    recomp_accessory_reset();
    CHECK(recomp_accessory_worn(0u, 3, RECOMP_ACCESSORY_FACE) == 0 && !recomp_accessory_asset(0u, 3, RECOMP_ACCESSORY_FACE));

    /* Free camera active does not prevent L3 from closing an already-open menu. */
    free_camera_on = true;
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad));

    /* While free camera is active, L3 must not open the swimsuit menu. */
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_costume_inject_menu_open());
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    free_camera_on = false;

    /* 3. Controller disconnect while L3 menu is open:
          Port 0 disconnect (sample still returns true for keyboard) must clear
          open state and restore keyboard input immediately. */
    SDL_SetJoystickVirtualButton(pad0, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_costume_inject_menu_open());
    recomp_costume_menu_poll(present++);
    SDL_CloseJoystick(pad0);
    CHECK(SDL_DetachVirtualJoystick(pad0_id));
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(!recomp_input_host_pad_connected(0u));
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_input_keyboard_event('Z', false);

    /* Port 1 disconnect (sample returns false and notifies combo_hook(1, NULL))
       must also clear open state. */
    SDL_SetJoystickVirtualButton(pad1, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(1u, &pad) && recomp_costume_inject_menu_open());
    recomp_costume_menu_poll(present++);
    SDL_CloseJoystick(pad1);
    CHECK(SDL_DetachVirtualJoystick(pad1_id));
    CHECK(!recomp_input_host_sample(1u, &pad));
    CHECK(!recomp_costume_inject_menu_open());

    /* 4. Direct keyboard shortcuts (1 / F5, 2 / F6, Shift back, F, G) work
          without locking input and respect picker_active. */
    recomp_costume_menu_reset_selection();
    char line[RECOMP_OVERLAY_LINE_SIZE];
    recomp_input_keyboard_reset();
    recomp_input_keyboard_event('1', true);
    recomp_input_keyboard_event('Z', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(recomp_costume_inject_describe(0u, line, sizeof line) && strstr(line, "Kasumi Suit A") != NULL);
    recomp_overlay_take(&overlay);
    CHECK(strcmp(overlay.title, "Swimsuit") == 0);
    recomp_input_keyboard_event('1', false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);

    /* Shift+1 steps back to stock. */
    recomp_input_keyboard_event(0x10u, true); /* Shift */
    recomp_input_keyboard_event('1', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(recomp_costume_inject_describe(0u, line, sizeof line) && strstr(line, "stock") != NULL);
    recomp_input_keyboard_event('1', false);
    recomp_input_keyboard_event(0x10u, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);

    /* Picker active blocks direct cycling for that team. */
    recomp_costume_menu_set_picker_active(0u, true);
    recomp_input_keyboard_event('1', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(recomp_costume_inject_describe(0u, line, sizeof line) && strstr(line, "stock") != NULL);
    recomp_costume_menu_set_picker_active(0u, false);
    recomp_input_keyboard_event('1', false);

    /* G toggles favorites-only mode without locking input. */
    recomp_input_keyboard_event('G', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(recomp_costume_inject_describe(0u, line, sizeof line) && strstr(line, "fav") != NULL);
    recomp_input_keyboard_event('G', false);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    /* Toggle favorites-only back off and verify P2 (2 / F6) and F favorite shortcut. */
    recomp_input_keyboard_event('G', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    recomp_input_keyboard_event('G', false);
    recomp_input_keyboard_event('2', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(recomp_costume_inject_describe(1u, line, sizeof line) && strstr(line, "Ayane Suit A") != NULL);
    recomp_input_keyboard_event('2', false);
    /* Wait past the 150 ms pending settle delay so choice commits, then star with Shift+F. */
    SDL_Delay(170u);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_pending(1u));
    recomp_input_keyboard_event(0x10u, true); /* Shift */
    recomp_input_keyboard_event('F', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(recomp_costume_inject_describe(1u, line, sizeof line) && strstr(line, "*") != NULL);
    /* Saving Ayane's favorite must preserve the unavailable catalog entry seeded earlier. */
    {
        FILE *saved = fopen(fav_path, "r");
        CHECK(saved != NULL);
        char contents[256] = {0};
        const size_t n = fread(contents, 1u, sizeof contents - 1u, saved);
        fclose(saved);
        CHECK(n > 0u && strstr(contents, "ayane 158\n") != NULL && strstr(contents, "tina 1005\n") != NULL);
    }
    recomp_input_keyboard_reset();

    /* 5. Online: the keys dress one team, and the other's suits come by number. */
    int16_t suits[RECOMP_COSTUME_GIRLS];
    recomp_costume_menu_reset_selection();
    CHECK(recomp_costume_menu_fighter_asset(0u, 0u, 0x05u, 3, false, present) == NULL);
    CHECK(recomp_costume_menu_fighter_asset(1u, 1u, 0x0du, 6, false, present) == NULL);
    recomp_costume_menu_set_editable(1);
    recomp_input_keyboard_event('1', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_pending(0u) && recomp_costume_inject_pending(1u));
    recomp_input_keyboard_event('1', false);
    recomp_costume_menu_set_editable(0); /* the sides change before the pick settles */
    CHECK(!recomp_costume_inject_pending(1u));
    recomp_costume_menu_set_editable(1);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    recomp_input_keyboard_event('1', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    recomp_input_keyboard_event('1', false);
    SDL_Delay(170u);
    recomp_costume_menu_poll(present++);
    recomp_costume_menu_get_suits(1u, suits);
    CHECK(suits[6] == 158 && suits[3] == RECOMP_COSTUME_UNSET);
    recomp_costume_menu_get_suits(0u, suits);
    CHECK(suits[3] == -1);
    suits[3] = 41;
    recomp_costume_menu_wear_suits(0u, suits);
    CHECK(recomp_costume_menu_fighter_asset(0u, 0u, 0x05u, 3, false, present) == &stub_assets[1]);
    suits[3] = 300; /* not in this player's pack */
    recomp_costume_menu_wear_suits(0u, suits);
    CHECK(recomp_costume_menu_fighter_asset(0u, 0u, 0x05u, 3, false, present) == NULL);
    recomp_costume_menu_set_editable(RECOMP_COSTUME_TEAMS); /* a spectator */
    recomp_input_keyboard_event('2', true);
    CHECK(recomp_input_host_sample(0u, &pad));
    recomp_costume_menu_poll(present++);
    CHECK(!recomp_costume_inject_pending(0u) && !recomp_costume_inject_pending(1u));
    recomp_input_keyboard_reset();

    /* Online L3 stick click: works on Character Select, auto-closes and stays
       disabled for fighters during online fights (never swallowing buttons),
       still opens for online spectators and offline fights. */
    SDL_JoystickID online_pad_id = 0;
    SDL_Joystick *online_pad = attach_pad("Online Pad", 0x045e, 0x028e, &online_pad_id);
    CHECK(online_pad != NULL);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_input_host_pad_connected(0u));
    recomp_costume_menu_set_editable(0);
    in_fight = false;
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_SOUTH, true);
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0u);
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_costume_inject_menu_open());
    recomp_costume_menu_poll(present++);
    /* Entering an online fight auto-closes the open menu and restores gameplay buttons. */
    in_fight = true;
    CHECK(!recomp_costume_inject_menu_open());
    CHECK(recomp_input_host_sample(0u, &pad));
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    recomp_costume_menu_poll(present++);
    /* Clicking L3 during an online fight must not open the menu or eat gameplay input. */
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && !recomp_costume_inject_menu_open());
    CHECK(pad.analog_buttons[RECOMP_INPUT_ANALOG_A] == 0xffu);
    /* Holding L3 across fight end must not spuriously trigger back in menus. */
    in_fight = false;
    CHECK(recomp_input_host_sample(0u, &pad) && !recomp_costume_inject_menu_open());
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    /* Spectators during an online fight can still open the read-only L3 overlay. */
    recomp_costume_menu_set_editable(RECOMP_COSTUME_TEAMS);
    in_fight = true;
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_costume_inject_menu_open());
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    /* Becoming an active fighter mid-fight closes the menu immediately. */
    recomp_costume_menu_set_editable(1);
    CHECK(!recomp_costume_inject_menu_open());
    /* Offline fights keep L3 enabled. */
    recomp_costume_menu_set_editable(-1);
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && recomp_costume_inject_menu_open());
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    CHECK(recomp_input_host_sample(0u, &pad));
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, true);
    CHECK(recomp_input_host_sample(0u, &pad) && !recomp_costume_inject_menu_open());
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_LEFT_STICK, false);
    SDL_SetJoystickVirtualButton(online_pad, SDL_GAMEPAD_BUTTON_SOUTH, false);
    SDL_CloseJoystick(online_pad);
    CHECK(SDL_DetachVirtualJoystick(online_pad_id));
    CHECK(recomp_input_host_sample(0u, &pad) && !recomp_input_host_pad_connected(0u));
    in_fight = false;
    recomp_costume_menu_set_editable(-1);

    /* 6. Suits not built yet load in the background. */
    recomp_costume_menu_reset_selection();
    memset(cached, 0, sizeof cached);
    for (unsigned g = 0; g < RECOMP_COSTUME_GIRLS; ++g) suits[g] = RECOMP_COSTUME_UNSET;
#define P1_DRAW() recomp_costume_menu_fighter_asset(0u, 0u, 0x05u, 3, false, present)
    CHECK(P1_DRAW() == NULL);
    /* The fighter keeps what it wears, and only the latest pick is built. */
    SDL_SetAtomicInt(&gate, 1);
    suits[3] = 40;
    recomp_costume_menu_wear_suits(0u, suits);
    CHECK(P1_DRAW() == NULL);
    WAIT(SDL_GetAtomicInt(&entered) == 0 + 1);
    suits[3] = 41;
    recomp_costume_menu_wear_suits(0u, suits);
    CHECK(P1_DRAW() == NULL);
    suits[3] = 42;
    recomp_costume_menu_wear_suits(0u, suits);
    CHECK(P1_DRAW() == NULL);
    SDL_SetAtomicInt(&gate, 0);
    WAIT(P1_DRAW() == &stub_assets[4]);
    CHECK(SDL_GetAtomicInt(&builds[1]) == 0 && SDL_GetAtomicInt(&builds[4]) == 1);
    CHECK(sync_builds == 0);
    SDL_SetAtomicInt(&gate, 1);
    CHECK(recomp_costume_menu_select(0u, 3, 5));
    CHECK(P1_DRAW() == &stub_assets[4]);
    WAIT(SDL_GetAtomicInt(&entered) == 5 + 1);
    /* A fight starting before the build is done builds on the spot... */
    in_fight = true;
    CHECK(P1_DRAW() == &stub_assets[5] && sync_builds == 1);
    /* ...and a change during the fight waits in the background. */
    cached[1] = false;
    CHECK(recomp_costume_menu_select(0u, 3, 1));
    CHECK(P1_DRAW() == &stub_assets[5] && sync_builds == 1);
    /* Re-selecting the same suit must not cancel its queued background build. */
    CHECK(recomp_costume_menu_select(0u, 3, 1));
    SDL_SetAtomicInt(&gate, 0);
    WAIT(SDL_GetAtomicInt(&builds[1]) == 1);
    WAIT(P1_DRAW() == &stub_assets[1]);
    CHECK(sync_builds == 1);
    in_fight = false;
    /* The L3 menu's pick stays pending until the build is done. */
    cached[0] = cached[4] = false;
    SDL_SetAtomicInt(&gate, 1);
    recomp_costume_inject_browse(0u, 1);
    CHECK(recomp_costume_inject_pending(0u));
    SDL_Delay(170u);
    recomp_costume_menu_poll(present++);
    CHECK(recomp_costume_inject_pending(0u));
    SDL_SetAtomicInt(&gate, 0);
    WAIT((recomp_costume_menu_poll(present++), !recomp_costume_inject_pending(0u)));
    CHECK(P1_DRAW() == &stub_assets[4] && sync_builds == 1);
    /* A failed build keeps the suit worn and rejects the pick from then on. */
    SDL_SetAtomicInt(&broken, 0);
    CHECK(recomp_costume_menu_select(0u, 3, 0));
    WAIT(P1_DRAW() == &stub_assets[4] && recomp_costume_menu_failed(0));
    CHECK(P1_DRAW() == &stub_assets[4] && !recomp_costume_menu_select(0u, 3, 0));
    recomp_costume_menu_get_suits(0u, suits);
    CHECK(suits[3] == 42);
    /* A fight that starts while the L3 menu's pick is building opens in that pick. */
    cached[5] = false;
    SDL_SetAtomicInt(&broken, 5);
    SDL_SetAtomicInt(&gate, 1);
    SDL_SetAtomicInt(&entered, 0);
    recomp_costume_inject_browse(0u, 1);
    SDL_Delay(170u);
    recomp_costume_menu_poll(present++);
    WAIT(SDL_GetAtomicInt(&entered) == 5 + 1);
    CHECK(P1_DRAW() == &stub_assets[4] && recomp_costume_inject_pending(0u));
    in_fight = true;
    CHECK(P1_DRAW() == &stub_assets[5] && sync_builds == 2 && !recomp_costume_inject_pending(0u));
    /* The background build of the same suit failing later does not take it back. */
    SDL_SetAtomicInt(&gate, 0);
    for (int i = 0; i < 100; ++i) {
        SDL_Delay(1u);
        CHECK(P1_DRAW() == &stub_assets[5] && !recomp_costume_menu_failed(5));
    }
    /* Nor does the fight's own failed build outlast a background one that worked. */
    in_fight = false;
    CHECK(P1_DRAW() == &stub_assets[5]);
    cached[1] = false;
    SDL_SetAtomicInt(&broken, -1);
    SDL_SetAtomicInt(&gate, 1);
    SDL_SetAtomicInt(&entered, 0);
    CHECK(recomp_costume_menu_select(0u, 3, 1));
    CHECK(P1_DRAW() == &stub_assets[5]);
    WAIT(SDL_GetAtomicInt(&entered) == 1 + 1);
    in_fight = sync_broken = true;
    CHECK(P1_DRAW() == &stub_assets[5] && recomp_costume_menu_failed(1));
    in_fight = sync_broken = false;
    SDL_SetAtomicInt(&gate, 0);
    WAIT((recomp_costume_menu_poll(present++), !recomp_costume_menu_failed(1)));
    CHECK(recomp_costume_menu_select(0u, 3, 1) && P1_DRAW() == &stub_assets[1]);
    /* A new selection drops a shortcut's pick that is still building. */
    cached[4] = false;
    SDL_SetAtomicInt(&gate, 1);
    recomp_costume_inject_browse(0u, 1);
    SDL_Delay(170u);
    recomp_costume_menu_poll(present++);
    CHECK(recomp_costume_inject_pending(0u) && recomp_costume_menu_select(0u, 3, 5));
    CHECK(!recomp_costume_inject_pending(0u));
    SDL_SetAtomicInt(&gate, 0);
    CHECK(P1_DRAW() == &stub_assets[5]);
#undef P1_DRAW

    remove(fav_path);
    puts("costume menu SDL test: ok");
    return 0;
}
