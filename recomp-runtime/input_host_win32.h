#ifndef DOAXBV_RECOMP_INPUT_HOST_WIN32_H
#define DOAXBV_RECOMP_INPUT_HOST_WIN32_H

#include "input_model.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The first thread to sample owns the host pads: only it samples, rumbles or
   takes key or pad presses. Another thread's calls, and rumble or presses
   before the first sample, get no input (false, -1, no rumble). */
bool recomp_input_host_sample(uint32_t port, RecompInputGamepad *gamepad);
/* True while a host gamepad holds the port, as of the last sample. Safe from
   any thread. For tests, RECOMP_TEST_UNPLUG=<file> stands in a pad on port 0
   that is unplugged while the file exists. */
bool recomp_input_host_pad_connected(uint32_t port);
/* True while a host gamepad on `port` is connected and supplying that port's
   input (false when no pad is connected on `port`, or when the keyboard shares
   `port` and was pressed more recently than that pad). Safe from any thread. */
bool recomp_input_host_pad_in_use(uint32_t port);
/* Copies the host's name for the pad on a port as of the last sample (SDL's,
   as the system reports it; cut to fit) into name. False, leaving name empty,
   for no pad. Safe from any thread. */
enum { RECOMP_INPUT_PAD_NAME_MAX = 64 };
bool recomp_input_host_pad_name(uint32_t port, char name[RECOMP_INPUT_PAD_NAME_MAX]);
/* Optional hook on each pad sample. Called with gamepad == NULL when a port is
   disconnected so pad-local menu state can reset. While it is set the stick
   clicks (L3, R3) never reach the game; when it returns true (a combo or menu)
   the face buttons, shoulder buttons, triggers, d-pad, Start and sticks are
   kept from the game too. */
typedef bool (*RecompInputComboHook)(uint32_t port, const RecompInputGamepad *gamepad);
void recomp_input_host_set_combo_hook(RecompInputComboHook hook);
/* Sees every finished sample (pad and keyboard) and may change it: the free
   camera reads its controls here and hands the game a still pad. While it is
   set the right stick's click never reaches the game; stick_clicks holds it
   (and the left one) apart from the sample. */
typedef void (*RecompInputCaptureHook)(uint32_t port, RecompInputGamepad *gamepad, uint16_t stick_clicks);
void recomp_input_host_set_capture_hook(RecompInputCaptureHook hook);

/* The pad buttons the keyboard pressed in the last sample: the default
   keys' (A S Z X Q W E R, the arrows, Return, Backspace) or RECOMP_KEYMAP's.
   The free camera leaves them out while it flies. */
void recomp_input_host_keyboard_buttons(RecompInputGamepad *pressed_buttons);
/* The player port (0..3, default 0) that the keyboard drives. */
void recomp_input_host_set_keyboard_port(uint32_t port);
uint32_t recomp_input_host_keyboard_port(void);
/* Gives a port the next (or previous) device: each connected pad, the keyboard
   alone, then nothing. What the port had goes where that device was, so none is
   lost or on two ports. What is held then stays silent until released. Returns
   the keyboard's port, which a move can change. Call where pads are sampled. */
uint32_t recomp_input_host_step_port(uint32_t port, bool forward);

/* What opposite directions held together on one port's keyboard keys and D-pad
   send (private/launcher.json's "socd", in this order). */
typedef enum RecompInputSocd {
    RECOMP_INPUT_SOCD_NEUTRAL, /* neither */
    RECOMP_INPUT_SOCD_UP,      /* Up over Down; Left and Right send neither */
    RECOMP_INPUT_SOCD_LAST,    /* the one pressed last, the other again once it is released */
    RECOMP_INPUT_SOCD_OFF,     /* both */
    RECOMP_INPUT_SOCD_MODES
} RecompInputSocd;
void recomp_input_host_set_socd(unsigned mode);
/* Both sticks' radial deadzone, in percent of full deflection; 0 (the default) is off. */
void recomp_input_host_set_stick_deadzone(unsigned percent);
/* The deadzone itself: 0 inside it, then from 0 at its edge to full at full deflection. */
void recomp_input_host_apply_deadzone(unsigned percent, int16_t *x, int16_t *y);
/* An SDL mapping file (gamecontrollerdb.txt) to read when pads start, if it
   exists. Call before the first sample. */
void recomp_input_host_set_mapping_file(const char *path);

/* The pad buttons the keyboard and host pads press, in the Rebind screen's
   order. private/keyboard.json and private/controller.json replace the
   defaults (rebind.h loads them). The stick clicks stay fixed. Pad bindings
   come as one shared set and, for each controller model that has one, its own;
   a pad uses its model's set, or the shared one. */
typedef enum RecompInputBinding {
    RECOMP_INPUT_BIND_UP, RECOMP_INPUT_BIND_DOWN, RECOMP_INPUT_BIND_LEFT, RECOMP_INPUT_BIND_RIGHT,
    RECOMP_INPUT_BIND_START, RECOMP_INPUT_BIND_BACK, RECOMP_INPUT_BIND_A, RECOMP_INPUT_BIND_B,
    RECOMP_INPUT_BIND_X, RECOMP_INPUT_BIND_Y, RECOMP_INPUT_BIND_WHITE, RECOMP_INPUT_BIND_BLACK,
    RECOMP_INPUT_BIND_LTRIG, RECOMP_INPUT_BIND_RTRIG, RECOMP_INPUT_BIND_COUNT
} RecompInputBinding;
/* Its name in the JSON files: "up", "a", "ltrig"... */
const char *recomp_input_host_binding_name(unsigned binding);
/* What presses a binding: a virtual-key code, or a host pad button (an index
   for recomp_input_host_source_name) when pad; -1 for nothing. */
int recomp_input_host_bound(unsigned binding, bool pad);
/* Gives source (-1: the binding's default) to the binding; one that had
   source takes the binding's old one, so no button loses its key. Call where
   pads are sampled. */
void recomp_input_host_bind(unsigned binding, bool pad, int source);
/* A source's name as the JSON files spell it; NULL when it cannot be bound. */
const char *recomp_input_host_source_name(bool pad, int source);
/* A source's name on screen: the JSON name, or on a PlayStation pad Cross,
   Circle, Square, Triangle, L1, R1, L2, R2, Select/Share/Create and
   Start/Options. The files keep the JSON names. */
const char *recomp_input_host_source_label(bool pad, int source);
/* The same for the pad on one port, named by that pad's own type. */
const char *recomp_input_host_port_source_label(uint32_t port, int source);
/* The keyboard's menu keys: what confirms (presses A) and cancels (presses B)
   while the pad rebind predicate below says no fight is on. Then the keys
   bound to A and B press nothing, so a fight's F+P and Kick can sit on other
   keys than the menus' Confirm and Cancel; in fights the bindings apply. They
   default to Z and X, A's and B's keys. private/keyboard.json names them
   "confirm" and "cancel" (rebind.h). */
enum { RECOMP_INPUT_MENU_CONFIRM, RECOMP_INPUT_MENU_CANCEL, RECOMP_INPUT_MENU_COUNT };
/* Its name in the JSON file: "confirm" or "cancel"; NULL past the last. */
const char *recomp_input_host_menu_name(unsigned menu);
/* Its virtual-key code; -1 past the last. */
int recomp_input_host_menu_key(unsigned menu);
/* Gives key (-1: its default) to a menu key; the other menu key, if it had
   key, takes the old one. A key the bindings cannot take changes nothing. */
void recomp_input_host_bind_menu_key(unsigned menu, int key);
/* What presses a binding in menus on the active pad (always the default pad
   button, since controller rebinds apply only during fights); NULL if invalid. */
const char *recomp_input_host_binding_label(unsigned binding);
/* Predicate checked when sampling: while it returns false, host pad bindings
   fall back to the default 1:1 Xbox pad layout so menus stay navigable, and
   the keyboard's menu keys press A and B and override any other binding on
   the same key. NULL enables pad rebinds and the keyboard's fight bindings. */
typedef bool (*RecompInputPadRebindPredicate)(void);
void recomp_input_host_set_pad_rebind_predicate(RecompInputPadRebindPredicate predicate);
/* True when the pad the menus speak for (port 0's, else the first connected)
   is a PlayStation pad: SDL3's PS3, PS4 or PS5 type. */
bool recomp_input_host_playstation_pad(void);
/* True when the pad currently on `port` is a PlayStation pad. */
bool recomp_input_host_port_playstation_pad(uint32_t port);
/* Which device's button prompts the game should show: Keyboard when no pad is
   connected or the keyboard was pressed most recently, else PlayStation or
   Xbox for the active pad. */
typedef enum RecompInputPromptMode {
    RECOMP_INPUT_PROMPT_XBOX = 0,
    RECOMP_INPUT_PROMPT_PLAYSTATION = 1,
    RECOMP_INPUT_PROMPT_KEYBOARD = 2,
} RecompInputPromptMode;
RecompInputPromptMode recomp_input_host_prompt_mode(void);
/* The source a name stands for, in any case; -1 when it names none that can be bound. */
int recomp_input_host_source(bool pad, const char *name);
/* A bindings file's entries: each given binding takes its source (-1 for
   nothing), and a source given to one leaves the binding that had it by
   default. A keyboard file's A and B keys also become the menu keys, which
   its own "confirm" and "cancel" then override. Call before pads are sampled. */
void recomp_input_host_load_bindings(bool pad, const int sources[RECOMP_INPUT_BIND_COUNT],
    const bool given[RECOMP_INPUT_BIND_COUNT]);
/* The first bindable key, or host pad button on any pad, pressed since the
   last call; -1 for none. Call where pads are sampled. */
int recomp_input_host_take_press(bool pad);

/* A controller model's identity: SDL's vendor and product ids as "vvvv:pppp"
   (lower-case hex), or "guid:" and SDL's GUID for a pad that reports neither.
   Not the GUID alone: that also carries the driver and bus, so the same pad
   would lose its bindings when Windows hands it to another driver. Two pads of
   one model share an identity, and so a set. */
enum { RECOMP_INPUT_PAD_ID_MAX = 40 };
/* The identity of the pad on a port as of the last sample; false for no pad. */
bool recomp_input_host_pad_id(uint32_t port, char id[RECOMP_INPUT_PAD_ID_MAX]);
/* What presses a binding on a controller model: its own set's source, else the
   shared one's. */
int recomp_input_host_pad_bound(unsigned binding, const char *pad_id);
/* As recomp_input_host_bind for one controller model's set, made from the
   shared set the first time. False when the id is empty or too long, or there
   are too many sets. */
bool recomp_input_host_pad_bind(unsigned binding, const char *pad_id, int source);
/* Drops a model's own set; its pads use the shared one again. */
void recomp_input_host_pad_reset(const char *pad_id);
/* As recomp_input_host_load_bindings for one model's set, which starts as a
   copy of the shared one. False as recomp_input_host_pad_bind. */
bool recomp_input_host_pad_load(const char *pad_id, const int sources[RECOMP_INPUT_BIND_COUNT],
    const bool given[RECOMP_INPUT_BIND_COUNT]);
/* The models that have their own set, for saving; index from 0. */
bool recomp_input_host_pad_set_id(unsigned index, char id[RECOMP_INPUT_PAD_ID_MAX]);
/* The first host pad button pressed on one port since the last call; -1 for none. */
int recomp_input_host_take_press_on(uint32_t port);

/* Keys the runtime reads for itself. */
typedef enum RecompInputHostKey {
    RECOMP_INPUT_HOST_KEY_F1,
    RECOMP_INPUT_HOST_KEY_GRAVE,
    RECOMP_INPUT_HOST_KEY_F12,
    RECOMP_INPUT_HOST_KEY_W,
    RECOMP_INPUT_HOST_KEY_A,
    RECOMP_INPUT_HOST_KEY_S,
    RECOMP_INPUT_HOST_KEY_D,
    RECOMP_INPUT_HOST_KEY_Q,
    RECOMP_INPUT_HOST_KEY_E,
    RECOMP_INPUT_HOST_KEY_R,
    RECOMP_INPUT_HOST_KEY_Z,
    RECOMP_INPUT_HOST_KEY_X,
    RECOMP_INPUT_HOST_KEY_C,
    RECOMP_INPUT_HOST_KEY_P,
    RECOMP_INPUT_HOST_KEY_H,
    RECOMP_INPUT_HOST_KEY_PERIOD,
    RECOMP_INPUT_HOST_KEY_BACKSLASH,
    RECOMP_INPUT_HOST_KEY_UP,
    RECOMP_INPUT_HOST_KEY_DOWN,
    RECOMP_INPUT_HOST_KEY_LEFT,
    RECOMP_INPUT_HOST_KEY_RIGHT,
    RECOMP_INPUT_HOST_KEY_RETURN,
    RECOMP_INPUT_HOST_KEY_BACKSPACE,
    RECOMP_INPUT_HOST_KEY_SHIFT,
    RECOMP_INPUT_HOST_KEY_CONTROL,
    RECOMP_INPUT_HOST_KEY_ALT,
    RECOMP_INPUT_HOST_KEY_ESCAPE,
    RECOMP_INPUT_HOST_KEY_F3,
    RECOMP_INPUT_HOST_KEY_F4,
    RECOMP_INPUT_HOST_KEY_F5,
    RECOMP_INPUT_HOST_KEY_LEFT_BRACKET,
    RECOMP_INPUT_HOST_KEY_RIGHT_BRACKET,
    RECOMP_INPUT_HOST_KEY_MINUS,
    RECOMP_INPUT_HOST_KEY_EQUALS,
    /* Swimsuit overlay controls (costume_inject.c). */
    RECOMP_INPUT_HOST_KEY_1,
    RECOMP_INPUT_HOST_KEY_2,
    RECOMP_INPUT_HOST_KEY_F6,
    RECOMP_INPUT_HOST_KEY_F,
    RECOMP_INPUT_HOST_KEY_G,
    RECOMP_INPUT_HOST_KEY_TAB,
    /* Sparring dummy playback and record (sparring_record.c). */
    RECOMP_INPUT_HOST_KEY_F2,
    RECOMP_INPUT_HOST_KEY_F9,
    RECOMP_INPUT_HOST_KEY_COUNT
} RecompInputHostKey;

/* As of port 0's last sample; false while the game window does not have the
   keyboard. */
bool recomp_input_host_key(RecompInputHostKey key);
/* True when the virtual-key code for `key` is bound to a player game button. */
bool recomp_input_host_key_bound(RecompInputHostKey key);
/* True while a right-button drag that started over the game is held (it goes
   on outside the window), with the pointer's motion in pixels since the last
   call; zero on the call that starts a drag. */
bool recomp_input_host_mouse_drag(float *dx, float *dy);

void recomp_input_host_set_vibration(
    uint32_t port,
    uint16_t left_motor,
    uint16_t right_motor);
/* Stops every pad's motors and ignores later vibration, from any thread; for
   exit and the crash filter. When a stop is sent, waits 100 ms for SDL to flush it. */
void recomp_input_host_stop_vibration(void);

#ifdef __cplusplus
}
#endif

#endif
