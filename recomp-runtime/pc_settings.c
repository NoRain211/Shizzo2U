/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "pc_settings.h"
#include "pc_settings_text.h"
#include "button_config.h"
#include "combo_hud.h"
#include "controller_names.h"
#include "input_host_win32.h"
#include "input_model.h"
#include "kernel_abi.h"
#include "runner_assets.h"
#include "jukebox.h"
#include "utf8_text.h"
#include "vs_cpu.h"

#include <stdio.h>
#include <string.h>

/* The game's Options menu (frontend_options_menu_update, 0x11cfc0) keeps a
   cursor per depth at 0xdf4ac8, the depth at 0xdf4ad4 and the page at 0xdf4ad8.
   Page 0 is the top list: Game Settings, Audio, Language, Controller, Video,
   Warning and Exit, each a sprite of group 3 (spOption) drawn by 0x95a70 at
   x 0xf0, the selected one also as a glow sprite at x 0xf6. 0x11ac90 gives
   each page's row count. The other pages are drawn from per-page tables
   indexed by page (0x67af00/0x67af50 reset a page's layout on enter/leave,
   0x67afa0 draws it entering, 0x67aff0 draws it leaving, 0x67b040 draws it
   shown) through 0x91440 (labels), 0x93270 (values) and 0x90f00
   (cursor), which read the page's layout records (0x90ad0), labels and value
   text (0x910a0 and 0x91370) and row count.

   PC SETTINGS is page 19, which no table uses. The main menu's PC SETTINGS
   entry (menu_quit.c) enters Options (its mode, 0xa) and asks for it; the
   first update then opens page 19 without the top list, and leaving it
   leaves Options for the main menu as the top list's back does. Its settings
   are grouped in categories: a list of them on the left, where the top list
   would be, and the chosen one's settings on the right. The game's labels
   (0x91440) draw at one x, so the category list's text moves left as it is
   drawn (0x978e0). Its text is runner text (runner_assets.c). The Controller page's Rebind row and the Button
   Config screen it opens are button_config.c.

   The Jukebox (jukebox.c) is page 19 too: the per-page tables hold 20 pages,
   so there is no page 20. The main menu's JUKEBOX entry opens it the same
   way. It is a deck showing the shown album's chosen track (what plays, how
   far, and its levels) over the music slots as cards, drawn with the game's
   text (0xb20b0), its rectangles (0x976f0) and one row plate. Its status
   line and button legend go to the game's help bar (0xa0920). */
enum {
    PC_PAGE = 19,
    PC_ROWS = RECOMP_PC_SETTING_COUNT,
    CATEGORIES = RECOMP_PC_CATEGORIES,
    CONTROLLERS = CATEGORIES - 1,  /* the category of the controller rows */
    PORTS = RECOMP_INPUT_PORT_COUNT,
    PORT_ROW = PC_ROWS,            /* the controller rows stand in the setting list after the settings */
    REBIND_ROW_PC = PORT_ROW + PORTS, /* opens Button Config from PC SETTINGS -> Controllers */
    IMPORT_ROW_PC,                 /* Gameplay: costumes and Christie from a disc */
    SHORTCUTS_ROW_PC,              /* Controllers: opens the shortcut list */
    SHORTCUT_PC,                   /* the list's rows, one after another */
    SHORTCUTS_VIEW = CATEGORIES,   /* the list's settings column; the category list does not hold it */
    PORT_TEXT = 32,                /* UTF-16 units per controller row label or value buffer */
    DEVICE_TEXTS = 2 * PORTS + 1,  /* those buffers, then the microphone's name */
    SHOWN = 10,                    /* the most settings a category holds */
    CATEGORY_X = 0x24,             /* the category bars' x; the settings' are at 0x10a */
    LABEL_X = 0x1d4,               /* where 0x91440 right-aligns a label, 0xca past its bar */
    NO_CURSOR = 0xffffu,           /* a cursor no row matches: the list is not in use */
    VALUE_KIND = 0x7e00,           /* 0x910a0 keys for each row's values, outside its 1-28 */

    CURSORS = 0x00df4ac8u,
    MENU_STATE = 0x00df4ad0u,
    DEPTH = 0x00df4ad4u,
    PAGE = 0x00df4ad8u,
    PAGE_RESET_ENTER = 0x0067af00u, /* options_draw (0x95a70) enter reset */
    PAGE_RESET_LEAVE = 0x0067af50u, /* options_draw leave reset (same reset fn) */
    PAGE_DRAW_ENTER = 0x0067afa0u,  /* options_draw enter draw (flag 0) */
    PAGE_DRAW_LEAVE = 0x0067aff0u,  /* options_draw leave draw (flag 1) */
    PAGE_DRAW_SHOWN = 0x0067b040u,  /* options_draw steady shown draw (flag 0) */
    LAYOUT_TEMPLATE = 0x0067a540u, /* page 8's layout */

    OPTIONS_INIT = 0x0011afd0u,
    OPTIONS_UPDATE = 0x0011cfc0u,
    ROW_COUNT = 0x0011ac90u,
    ROW_COUNT_ALIAS = 0x0011ad10u,
    OPTIONS_DRAW = 0x00095a70u,
    SPRITE = 0x00097830u,
    HELP = 0x00091560u,
    PAGE_LAYOUT = 0x00090ad0u,
    PAGE_TEXT = 0x000910a0u,
    VALUE_TEXT = 0x00091370u,
    PAGE_CURSOR = 0x00090f00u,
    TEXT_DRAW = 0x000978e0u,       /* (text, x, y, layer, fade, brightness, align, scale) */
    RECT_DRAW = 0x000976f0u,

    /* Page 19's entries: lookup keys, never read as memory. */
    PC_RESET = 0x03fffff0u,
    PC_DRAW_LEAVE = 0x03fffff4u,
    PC_DRAW = 0x03fffff8u,

    /* The Jukebox page, in the menus' 720x480: the albums on a line; the
       deck, with the chosen track, its meter and the tracks beside it; the
       music slots as three cards, the chosen one open in the middle; then
       the play mode and the import. Up and down go between the deck and the
       cards. */
    JB_HELP = 160,                 /* UTF-16 units of the status line or the legend */
    JB_LINE = 128,                 /* UTF-16 units of a drawn line */
    JB_QUADS = 512,                /* a frame's rectangles: each keeps its own four corners */
    JB_LEFT = 14, JB_RIGHT = 706,
    JB_TABS_Y = 92, JB_TABS = 7,   /* the albums the line has room for */
    JB_DECK_Y = 108, JB_DECK_H = 122,
    JB_TITLE_CHARS = 30,           /* a longer track name draws smaller */
    JB_TITLE_W = 520,
    JB_METER_BANDS = 12, JB_METER_ROWS = 10,
    JB_METER_X = 556, JB_METER_Y = JB_DECK_Y + 10, JB_METER_W = 140, JB_METER_H = 68,
    JB_BAR_X = 68, JB_BAR_W = 362, JB_BAR_Y = JB_DECK_Y + 78,
    JB_ROW_Y = JB_DECK_Y + 95,     /* the track row's plate; its text is 3 below */
    JB_ROW_X = 258,                /* a plate is 205 wide: centred */
    JB_SIDE_CHARS = 26, JB_SIDE_W = 196, /* the tracks either side of the chosen one */
    JB_CARDS_Y = 238,              /* their heading; the cards are below */
    JB_CARD_W = 176, JB_CARD_GAP = 6, JB_CARD_H = 72, JB_CARD_RISE = 8, /* the open one is taller and takes the rest */
    JB_CARD_CHARS = 22,
    JB_OPTS_Y = JB_CARDS_Y + 16 + JB_CARD_RISE + JB_CARD_H + 8,
    JB_FOOT_Y = JB_OPTS_Y + 18,
    JB_OPEN_CHARS = 29,            /* a longer slot name draws smaller */
    JB_PLAY_DELAY = 15,            /* frames the deck rests on a track before it plays */
    JB_FOCUS_DECK = 0, JB_FOCUS_CARDS = 1, JB_FOCUS_VERSUS = 2, JB_FOCUS_STAGES = 3, JB_FOCUS_COUNT = 4,
    /* 0x976f0 (x, y, w, h, colours, layer, mode): lower layers are in front,
       and the text is on 3. */
    LAYER_PANEL = 7, LAYER_EDGE = 6, LAYER_LIGHT = 5,
    SHADE = 0x90000000u, PANEL = 0xc8050a14u, PANEL_OPEN = 0xd80a1428u, EDGE_ON = 0xff4a8ce0u, EDGE_OFF = 0x90506078u,
    WELL = 0xff141c28u, BLUE = 0xff3a7ce8u, GREEN = 0xff46e078u, YELLOW = 0xffffd040u,
    /* options_draw's (0x95a70) dark bands behind the top list's seven rows,
       the line beside them, and the lines it rules across the screen every
       ten pixels, in two halves: the Jukebox does without them all. */
    BAND_W = 0x21e, BAND_H = 0x16, LINE_X = 0xfd, SCAN_W = 0x168,
    BRIGHT = 0xffffffu,            /* text: the game's chosen row */
    SHADED = 0x999999u,
    DIMMED = 0x4d4d4du,            /* the game's other rows */

    /* What the frontend's pads pressed (0x87d268, 0x30 a pad, through the
       pad slots at 0x6e2264), as 0x11bda0 reads A and Start, and the game's
       button bits there (input_update_pad_state, 0xfa760). */
    PAD_SLOTS = 0x006e2264u,
    PAD_PRESSED = 0x0087d268u,
    PAD_STRIDE = 0x30u,
    BTN_LEFT = 0x40004u, BTN_RIGHT = 0x80008u, BTN_START = 0x10u, BTN_A = 0x100u,
    BTN_X = 0x400u, BTN_Y = 0x800u, BTN_BLACK = 0x1000u, BTN_WHITE = 0x2000u, BTN_LT = 0x4000u, BTN_RT = 0x8000u,
    SOUND_MOVE = 0x23u, SOUND_CONFIRM = 0x24u,
    HELP_SHOWN = 0x00884760u,      /* 0x91560 draws the help bar while this is 0 */
    HELP_MODE = 0x008840bcu,       /* ... and this u16 is 2 */
    PC_HELP = 160,                 /* UTF-16 units of a setting's help line */

    SCREEN_WIDTH = 0x008783b8u,    /* u16, the menus' width */
};

/* A page layout is a record per row (x 0x10a), then one per row with a value
   (x 0x1e0), then a zero word; the cursor (0x90f00) walks and animates all of
   them. */
enum { LAYOUT_RECORDS = 2u * SHOWN };

extern void sub_0011AFD0(void);
extern void sub_0011CFC0(void);
extern void sub_0011AC90(void);
extern void sub_0011AD10(void);
extern void sub_0011B8D0(void);
extern void sub_0011BCA0(void);
extern void sub_0011BDA0(void);
extern void sub_0011B9F0(void);
extern void sub_00134950(void);
extern void sub_00020A70(void);
extern void sub_000212E0(void);
extern void sub_00095A70(void);
extern void sub_00097830(void);
extern void sub_00091560(void);
extern void sub_00090AD0(void);
extern void sub_000910A0(void);
extern void sub_00091370(void);
extern void sub_00091440(void);
extern void sub_00093270(void);
extern void sub_00090F00(void);
extern void sub_000978E0(void);
extern void sub_000B20B0(void);
extern void sub_000976F0(void);
extern void sub_00134840(void);
extern void sub_00091E20(void);
extern void sub_0009B7B0(void);
extern void sub_000A0920(void);
extern void sub_000FE450(void);

/* ---- Text ------------------------------------------------------------ */

#define COUNT(list) (sizeof (list) / sizeof (list)[0])
static const uint8_t CHOICES[PC_ROWS] = {COUNT(RECOMP_PC_HEIGHTS), COUNT(RECOMP_PC_SAMPLES), 2u,
    COUNT(RECOMP_PC_SHARPNESS), 2u, 2u, COUNT(RECOMP_PC_SCREENS), 3u, 2u, 2u, 2u, 2u, 2u, 2u, 2u, 18u, 4u, 4u, 2u, 3u,
    101u, 101u, 101u, 2u, RECOMP_PC_HUD_SCOPES, RECOMP_PC_HUD_SCOPES, 2u, 10u, 2u, 4u, COUNT(RECOMP_PC_FPS_VALUES), 3u, 4u, 2u, 2u,
    RECOMP_VS_CPU_LEVEL_CHOICES, 2u, RECOMP_PC_CHAT_VOLUMES, 1u, /* the microphone's Default; choices_of counts the devices */
    RECOMP_INPUT_SOCD_MODES, COUNT(RECOMP_PC_DEADZONES)};
static const bool ALWAYS_LIVE[PC_ROWS] = {
    [RECOMP_PC_UNLOCKS] = true, [RECOMP_PC_CPU_COSTUMES] = true, [RECOMP_PC_FREE_CAMERA] = true,
    [RECOMP_PC_DEDICATION] = true, [RECOMP_PC_LIFE_BAR] = true, [RECOMP_PC_FIGHT_HUD] = true,
    [RECOMP_PC_HIT_VOICES] = true, [RECOMP_PC_KO_REPLAY] = true, [RECOMP_PC_LIGHTING] = true,
    [RECOMP_PC_MUSIC_VOLUME] = true, [RECOMP_PC_EFFECTS_VOLUME] = true, [RECOMP_PC_VOICE_VOLUME] = true,
    [RECOMP_PC_NETPLAY_STATS] = true,
    [RECOMP_PC_FRAME_DATA] = true,
    [RECOMP_PC_HOLD_FEEDBACK] = true,
    [RECOMP_PC_JUKEBOX_TOAST] = true,
    [RECOMP_PC_NETPLAY_DELAY] = true,
    [RECOMP_PC_REMEMBER_PICKS] = true,
    [RECOMP_PC_KEYBOARD_PORT] = true,
    [RECOMP_PC_FPS] = true,
    [RECOMP_PC_VOICE_CHAT] = true,
    [RECOMP_PC_TEXT_CHAT] = true,
    [RECOMP_PC_SPARRING_DUMMY] = true,
    [RECOMP_PC_STAGE_SELECT] = true,
    [RECOMP_PC_VERSUS_CPU] = true,
    [RECOMP_PC_DUMMY_PLAYBACK] = true,
    [RECOMP_PC_CHAT_VOLUME] = true,
    [RECOMP_PC_MICROPHONE] = true,
    [RECOMP_PC_SOCD] = true,
    [RECOMP_PC_STICK_DEADZONE] = true,
};
/* Each category's settings, in the order shown; -1 ends a short one. */
static const int8_t CATEGORY_SETTINGS[CATEGORIES + 1][SHOWN] = {
    {RECOMP_PC_DISPLAY_MODE, RECOMP_PC_RESOLUTION, RECOMP_PC_SCREEN, RECOMP_PC_RENDERER, RECOMP_PC_VRR,
     RECOMP_PC_FPS, -1, -1, -1, -1},
    {RECOMP_PC_MSAA, RECOMP_PC_SMAA, RECOMP_PC_SHARPEN, RECOMP_PC_AO, RECOMP_PC_LIGHTING, -1, -1, -1, -1, -1},
    {RECOMP_PC_AUDIO, RECOMP_PC_MUSIC_VOLUME, RECOMP_PC_EFFECTS_VOLUME, RECOMP_PC_VOICE_VOLUME,
     RECOMP_PC_HIT_VOICES, RECOMP_PC_JUKEBOX_TOAST, RECOMP_PC_VOICE_CHAT, RECOMP_PC_CHAT_VOLUME,
     RECOMP_PC_MICROPHONE, -1},
    {RECOMP_PC_UNLOCKS, RECOMP_PC_CPU_COSTUMES, RECOMP_PC_FREE_CAMERA, RECOMP_PC_KO_REPLAY, RECOMP_PC_INTRO,
     RECOMP_PC_DEDICATION, RECOMP_PC_REMEMBER_PICKS, RECOMP_PC_STAGE_SELECT, RECOMP_PC_VERSUS_CPU, IMPORT_ROW_PC},
    {RECOMP_PC_LIFE_BAR, RECOMP_PC_FIGHT_HUD, RECOMP_PC_NETPLAY_STATS, RECOMP_PC_FRAME_DATA,
     RECOMP_PC_HOLD_FEEDBACK, RECOMP_PC_NETPLAY_DELAY, RECOMP_PC_TEXT_CHAT, RECOMP_PC_SPARRING_DUMMY,
     RECOMP_PC_DUMMY_PLAYBACK, -1},
    {PORT_ROW, PORT_ROW + 1, PORT_ROW + 2, PORT_ROW + 3, RECOMP_PC_KEYBOARD_PORT, RECOMP_PC_SOCD,
     RECOMP_PC_STICK_DEADZONE, REBIND_ROW_PC, SHORTCUTS_ROW_PC, -1},
    {SHORTCUT_PC, SHORTCUT_PC + 1, SHORTCUT_PC + 2, SHORTCUT_PC + 3, SHORTCUT_PC + 4, SHORTCUT_PC + 5,
     SHORTCUT_PC + 6, SHORTCUT_PC + 7, SHORTCUT_PC + 8, SHORTCUT_PC + 9},
};
/* The hotkeys the port adds, as docs/features.md lists them, beside their names (pc_settings_text.c). */
static const char *const SHORTCUT_KEYS[RECOMP_PC_SHORTCUTS] = {"F11 / Alt+Enter", "F1 / ~", "F3", "F4 / F5",
    "F7", "F8", "F12", "T", "Back (2 s)", "Start+Back+LT+RT"};
/* Where the Controllers row is in its category, to return to. */
enum { SHORTCUTS_AT = 8 };
static bool live[PC_ROWS], after_online[PC_ROWS];

/* Message numbers from RECOMP_RUNNER_TEXT_PC: rows, then each row's values
   one after another, then the categories and their help, what a controller
   row shows when it has no name, and the selected setting's help line, which
   format_setting_help writes into a guest buffer. */
enum {
    VALUE_COUNT = 5 + 4 + 2 + 4 + 2 + 2 + 5 + 3 + 2 + 2 + 2 + 2 + 2 + 2 + 2 + 18 + 4 + 4 + 2 + 3 + 2 + 3 + 3 + 2 + 10 + 2 + 4 + COUNT(RECOMP_PC_FPS_VALUES) + 3 + 4 + 2 + 2 + RECOMP_VS_CPU_LEVEL_CHOICES + 2 + RECOMP_PC_CHAT_VOLUMES + 1 + RECOMP_INPUT_SOCD_MODES + COUNT(RECOMP_PC_DEADZONES),
        /* CHOICES' sum, less the game's volumes, which have no messages */
    MSG_ROWS = 0, MSG_VALUES = PC_ROWS, MSG_CATEGORIES = MSG_VALUES + VALUE_COUNT,
    MSG_CATEGORY_HELP = MSG_CATEGORIES + CATEGORIES,
    MSG_DEVICES = MSG_CATEGORY_HELP + CATEGORIES, MSG_IMPORT = MSG_DEVICES + 3, MSG_COUNT = MSG_IMPORT + 2,
    MSG_SETTING_HELP = MSG_COUNT
};
_Static_assert(RECOMP_RUNNER_TEXT_PC + MSG_SETTING_HELP < RECOMP_RUNNER_TEXT_BUTTON_CONFIG, "PC text stays below the next module's");

/* Music, S.E. and Voice are the game's own Options > Sound volumes: bytes of
   0 to 100 in the profile (g_profile_data + 0x1a, 0x1b, 0x1c), stepped by 1
   without wrapping and applied by game_music_volume_set (0xfd5d0),
   game_sfx_volume_set (0xfe8b0) and game_voice_volume_set (0xfe900), as
   frontend_options_sound_update (0x11bfc0) does. The page reads them each
   time, so it and the game's page always agree, and the profile saves them. */
enum { PROFILE = 0x0087cfa8u, PROFILE_VOLUMES = 0x1au, VOLUME_MAX = 100u, VOLUME_TEXT = 4u };
extern void sub_000FD5D0(void);
extern void sub_000FE8B0(void);
extern void sub_000FE900(void);

/* Which of the game's volumes a setting is (0 Music, 1 S.E., 2 Voice), or -1. */
static int game_volume(unsigned setting)
{
    switch (setting) {
    case RECOMP_PC_MUSIC_VOLUME: return 0;
    case RECOMP_PC_EFFECTS_VOLUME: return 1;
    case RECOMP_PC_VOICE_VOLUME: return 2;
    default: return -1;
    }
}

/* A setting's first value message. */
static unsigned value_message(unsigned setting)
{
    unsigned message = MSG_VALUES;
    for (unsigned i = 0u; i < setting; ++i) message += game_volume(i) >= 0 ? 0u : CHOICES[i];
    return message;
}

static const recomp_utf16 *message_text(const RecompPcLanguage *text, unsigned message)
{
    if (message < MSG_VALUES) return text->rows[message - MSG_ROWS];
    if (message < MSG_CATEGORIES) {
        unsigned setting = 0u;
        while (setting + 1u < PC_ROWS && message >= value_message(setting + 1u)) ++setting;
        return text->values[setting][message - value_message(setting)];
    }
    if (message < MSG_CATEGORY_HELP) return text->categories[message - MSG_CATEGORIES];
    if (message < MSG_DEVICES) return text->category_help[message - MSG_CATEGORY_HELP];
    if (message < MSG_IMPORT) return text->devices[message - MSG_DEVICES];
    return text->import_row[message - MSG_IMPORT];
}

/* ---- State -------------------------------------------------------- */

static RecompPcSettingsHost host;
static uint32_t values;          /* guest u16 per setting: the choices */
static uint32_t shown;           /* guest u16 per shown row: its setting's choice */
static unsigned category;        /* the category whose settings page 19 shows */
static bool on_categories;       /* the cursor is in the category list, not the settings */
static bool drawing_categories;  /* 0x91440 is drawing the category list */
static uint32_t layout;          /* guest page layout: up to LAYOUT_RECORDS of 28 bytes, then 0 */
static uint32_t category_layout; /* the category list's row records, then 0 */
static uint32_t volume_text;     /* guest UTF-16 buffers: the game's three volumes */
static uint32_t probe;           /* a guest u16 that tells left from right */
static uint32_t empty_text;      /* guest UTF-16 NUL for action rows with no value */
static bool drawing_top;
static bool drawing_pc;          /* page 19's own draw is running */
static bool pc_requested;        /* the main menu's PC SETTINGS asked for page 19 */
static bool jukebox_mode;        /* page 19 shows the Jukebox, not PC Settings */
static bool titles_swapped;      /* Options' SETTINGS titles read JUKEBOX (jukebox_titles) */
static bool from_menu;           /* page 19 opened by the main menu: back leaves Options */
static bool quick;               /* page 19 shows over the paused fight */
static bool quick_dirty;         /* its rows changed: save on close */
static uint32_t jb_layout;       /* guest layout: the track row's plate */
static uint32_t jb_line, jb_help, jb_legend; /* guest UTF-16 buffers */
static uint32_t jb_text;         /* guest text description (JukeboxText) */
static uint32_t jb_colours;      /* guest ARGB corners of a frame's rectangles */
static unsigned jb_quads;        /* ... and how many the frame has drawn */
static float jb_shown;           /* the page's fade as the draw got it: 1 is shown */
static unsigned jb_focus;        /* 0 deck, 1 cards, 2 Versus Music, 3 Stage Music */
static unsigned jb_play_in;      /* frames until what plays follows the deck; 0 for never */
static uint32_t port_text;       /* guest UTF-16 buffers: PORTS labels, PORTS values, then the microphone's name */
static uint32_t pc_help;         /* guest UTF-16 buffer: the selected setting's help line */
static uint32_t shortcut_text;   /* guest UTF-16 buffers: the list's names, its keys, then Controllers' row */

/* ---- Guest helpers -------------------------------------------------- */

static void set_arg(unsigned i, uint32_t value) { *recomp_memory_u32(recomp_runtime.registers.esp + 4u * i) = value; }
static uint16_t u16(uint32_t address) { return *recomp_memory_u16(address); }
static void set_u16(uint32_t address, uint16_t v) { *recomp_memory_u16(address) = v; }
static void set_u32(uint32_t address, uint32_t v) { *recomp_memory_u32(address) = v; }
static uint32_t call1(RecompFunction function, uint32_t a) { return kernel_call_lifted(function, &a, 1u); }
static void jukebox_titles(bool on);

static unsigned game_language(void) { return kernel_call_lifted(sub_000212E0, NULL, 0u) & 0xffu; }

/* A message's text in a language, and in the game's. */
static uint32_t text_in(unsigned language, unsigned message)
{
    uint32_t text = 0u;
    recomp_runner_text_lookup(RECOMP_RUNNER_TEXT_PC + message, language, &text);
    return text;
}
static uint32_t text_for(unsigned message) { return text_in(game_language(), message); }

static uint32_t put_text(uint32_t buffer, unsigned size, const char *text);
static uint32_t put_cut(uint32_t buffer, unsigned max, const char *text);

/* The profile byte behind one of the game's volumes, or 0 before a profile. */
static uint32_t volume_byte(int which)
{
    const uint32_t profile = *recomp_memory_u32(PROFILE);
    return profile != 0u ? profile + PROFILE_VOLUMES + (uint32_t)which : 0u;
}

/* The game's volumes into the page's choices. */
static void sync_volumes(void)
{
    for (unsigned setting = 0u; setting < PC_ROWS; ++setting) {
        const int which = game_volume(setting);
        const uint32_t at = which >= 0 ? volume_byte(which) : 0u;
        if (at == 0u) continue;
        const uint8_t level = *recomp_memory(at, 1u);
        set_u16(values + 2u * setting, level < VOLUME_MAX ? level : VOLUME_MAX);
    }
}

/* A changed choice: one of the game's volumes goes to its profile byte and
   its setter, as the game's page does; then the host hears of it. */
static void change(unsigned setting, uint16_t choice)
{
    const int which = game_volume(setting);
    const uint32_t at = which >= 0 ? volume_byte(which) : 0u;
    if (at != 0u) {
        static const RecompFunction SETTERS[3] = {sub_000FD5D0, sub_000FE8B0, sub_000FE900};
        *recomp_memory(at, 1u) = (uint8_t)choice;
        call1(SETTERS[which], choice);
    }
    if (host.changed != NULL) host.changed(setting, choice, host.context);
}

/* The choices a setting has now. */
static unsigned choices_of(unsigned setting)
{
    unsigned count = CHOICES[setting];
    if (setting == RECOMP_PC_MICROPHONE && host.microphone != NULL)
        while (count < UINT8_MAX && host.microphone(count - 1u, host.context) != NULL) ++count;
    return count;
}

/* A row's value text: a volume's number, a microphone's name, or the choice's message. */
static uint32_t value_for(unsigned language, unsigned setting, unsigned choice)
{
    const int which = game_volume(setting);
    if (which >= 0) {
        char number[VOLUME_TEXT];
        snprintf(number, sizeof number, "%u", choice < VOLUME_MAX ? choice : VOLUME_MAX);
        return put_text(volume_text + 2u * VOLUME_TEXT * (unsigned)which, VOLUME_TEXT, number);
    }
    if (setting == RECOMP_PC_MICROPHONE && choice != 0u && choice < choices_of(setting)) {
        char name[RECOMP_CONTROLLER_NAME_MAX + 1];
        if (!recomp_controller_name(host.microphone(choice - 1u, host.context), name))
            snprintf(name, sizeof name, "Mic %u", choice); /* the game's font has none of its letters */
        return put_text(port_text + 2u * PORT_TEXT * 2u * PORTS, PORT_TEXT, name);
    }
    return text_in(language, value_message(setting) + (choice < CHOICES[setting] ? choice : 0u));
}

/* A setting's help line, written into pc_help: what it does, then when a
   change takes effect unless that is at once. A controller row tells what it
   shows, and the import row how its last import went. Returns 0 for the rest. */
static uint32_t format_setting_help(unsigned language, int setting)
{
    if (setting == IMPORT_ROW_PC) {
        const char *status = host.import_status != NULL ? host.import_status() : "";
        if (*status != '\0') return put_cut(pc_help, PC_HELP - 1u, status);
    } else if (setting < 0 || (setting >= PORT_ROW + PORTS && setting < SHORTCUTS_ROW_PC)) {
        return 0u;
    }
    const RecompPcLanguage *text = recomp_pc_settings_language(language);
    const recomp_utf16 *parts[2] = {NULL, NULL};
    if (setting == IMPORT_ROW_PC) {
        parts[0] = text->import_help;
    } else if (setting >= SHORTCUTS_ROW_PC) {
        parts[0] = text->shortcut_help;
    } else if (setting >= PORT_ROW) {
        parts[0] = text->port_help;
    } else {
        parts[0] = setting == RECOMP_PC_LIFE_BAR && recomp_pc_settings_choice(RECOMP_PC_LIFE_BAR) == RECOMP_LIFE_BAR_CUSTOM
            ? text->life_bar_custom_help : text->row_help[setting];
        if (!live[setting]) parts[1] = text->timing[after_online[setting] ? 1 : 0];
    }
    unsigned n = 0u;
    for (unsigned part = 0u; part < 2u; ++part)
        for (const recomp_utf16 *c = parts[part]; c != NULL && *c != 0u && n + 1u < PC_HELP; ++c)
            set_u16(pc_help + 2u * n++, (uint16_t)*c);
    set_u16(pc_help + 2u * n, 0u);
    return pc_help;
}

/* ---- Install -------------------------------------------------------- */

unsigned recomp_pc_settings_choices(unsigned setting) { return setting < PC_ROWS ? choices_of(setting) : 0u; }
bool recomp_pc_settings_applies_now(unsigned setting) { return setting < PC_ROWS && live[setting]; }
void recomp_pc_settings_set_live(unsigned setting, bool on) { if (setting < PC_ROWS) live[setting] = on; }
void recomp_pc_settings_set_after_online(unsigned setting, bool on) { if (setting < PC_ROWS) after_online[setting] = on; }
uint8_t recomp_pc_settings_choice(unsigned setting)
{
    return setting < PC_ROWS && values != 0u ? (uint8_t)u16(values + 2u * setting) : 0u;
}

/* The settings a category holds. */
static unsigned category_rows(unsigned which)
{
    unsigned rows = 0u;
    while (rows < SHOWN && CATEGORY_SETTINGS[which][rows] >= 0) {
        if (quick && CATEGORY_SETTINGS[which][rows] > REBIND_ROW_PC) break; /* the import and the shortcut list */
        ++rows;
    }
    return rows;
}

/* The rows 0x91440 and the others ask about: the list being drawn. */
static unsigned page_rows(void)
{
    return jukebox_mode ? JB_FOCUS_COUNT : drawing_categories ? CATEGORIES : category_rows(category); /* the Jukebox's deck, cards, Versus and Stages */
}

/* The setting a shown row stands for, or -1. */
static int setting_at(unsigned row)
{
    return row < category_rows(category) ? CATEGORY_SETTINGS[category][row] : -1;
}

static void refresh_shown(void)
{
    sync_volumes();
    for (unsigned row = 0u; row < category_rows(category); ++row) {
        const int setting = setting_at(row);
        set_u16(shown + 2u * row, setting < PC_ROWS ? u16(values + 2u * (unsigned)setting) : 0u);
    }
}

/* The category's records, 26 apart, then the end word; also restarts the
   category list's slide. */
static void reset_layout(void)
{
    const unsigned rows = category_rows(category);
    for (unsigned record = 0u; record < 2u * rows; ++record) {
        const unsigned row = record % rows;
        const bool value = record >= rows;
        const uint32_t to = layout + 28u * record, at = (0x5du + 26u * row) << 16 | (value ? 0x1e0u : 0x10au);
        memcpy(recomp_memory(to, 28u), recomp_memory(LAYOUT_TEMPLATE + 28u * (value ? 4u : 0u), 28u), 28u);
        set_u32(to, at);
        set_u32(to + 4u, at);
        set_u32(to + 0xcu, 0u);
    }
    set_u32(layout + 28u * rows * 2u, 0u);
}

static void reset_category_layout(void)
{
    for (unsigned row = 0u; row < CATEGORIES; ++row) {
        const uint32_t to = category_layout + 28u * row, at = (0x5du + 26u * row) << 16 | CATEGORY_X;
        memcpy(recomp_memory(to, 28u), recomp_memory(LAYOUT_TEMPLATE, 28u), 28u);
        set_u32(to, at);
        set_u32(to + 4u, at);
        set_u32(to + 0xcu, 0u);
    }
    set_u32(category_layout + 28u * CATEGORIES, 0u);
}

/* The track row's plate, a label's record, and its end word. Also restarts its slide. */
static void reset_jb_layout(void)
{
    const uint32_t at = (uint32_t)JB_ROW_Y << 16 | JB_ROW_X;
    memcpy(recomp_memory(jb_layout, 28u), recomp_memory(LAYOUT_TEMPLATE, 28u), 28u);
    set_u32(jb_layout, at);
    set_u32(jb_layout + 4u, at);
    set_u32(jb_layout + 0xcu, 0u);
    set_u32(jb_layout + 28u, 0u);
}

/* UTF-8 into a guest UTF-16 buffer of size units; returns it. */
static uint32_t put_text(uint32_t buffer, unsigned size, const char *text)
{
    unsigned n = 0u;
    while (*text != '\0' && n + 1u < size) {
        uint32_t value = recomp_utf8_next(&text);
        if (value > 0xffffu) {
            if (n + 2u >= size) break;
            value -= 0x10000u;
            set_u16(buffer + 2u * n++, (uint16_t)(0xd800u + (value >> 10)));
            value = 0xdc00u + (value & 0x3ffu);
        }
        set_u16(buffer + 2u * n++, (uint16_t)value);
    }
    set_u16(buffer + 2u * n, 0u);
    return buffer;
}

/* As put_text, cut to max characters (max of at least 4), the cut ending in "...". */
static uint32_t put_cut(uint32_t buffer, unsigned max, const char *text)
{
    unsigned chars = 0u;
    for (const char *at = text; *at != '\0'; ++chars) recomp_utf8_next(&at);
    if (chars <= max || max < 4u) return put_text(buffer, max + 1u, text);
    put_text(buffer, max - 2u, text);
    unsigned n = 0u;
    while (u16(buffer + 2u * n) != 0u) ++n;
    for (unsigned dot = 0u; dot < 3u; ++dot) set_u16(buffer + 2u * n++, '.');
    set_u16(buffer + 2u * n, 0u);
    return buffer;
}

/* The controller rows: a player's label, and the name of what plays it. The
   game reads the text as it draws, and the buffers are cleared after, so
   the host's controllers never rest in guest memory. */
static uint32_t port_label(unsigned port)
{
    const char label[3] = {'P', (char)('1' + port), 0};
    return put_text(port_text + 2u * PORT_TEXT * port, PORT_TEXT, label);
}

static uint32_t port_value(unsigned port)
{
    char name[RECOMP_CONTROLLER_NAME_MAX + 1];
    const char *pad = host.pad_name != NULL ? host.pad_name(port, host.context) : NULL;
    if (pad != NULL && recomp_controller_name(pad, name))
        return put_text(port_text + 2u * PORT_TEXT * (PORTS + port), PORT_TEXT, name);
    const unsigned kb_port = values != 0u ? u16(values + 2u * RECOMP_PC_KEYBOARD_PORT) : 0u;
    return text_for(MSG_DEVICES + (pad != NULL ? 2u : port == kb_port ? 0u : 1u));
}

/* A shortcut row's text in its own buffer: the runner's message table has little room. */
static uint32_t shortcut_line(unsigned slot, const recomp_utf16 *text)
{
    const uint32_t buffer = shortcut_text + 2u * PORT_TEXT * slot;
    unsigned n = 0u;
    for (; text[n] != 0u && n + 1u < PORT_TEXT; ++n) set_u16(buffer + 2u * n, (uint16_t)text[n]);
    set_u16(buffer + 2u * n, 0u);
    return buffer;
}

void recomp_pc_settings_request_page(void) { pc_requested = true; }

/* ---- QUICK SETTINGS over the paused fight ----------------------------- */

static void play_sound(unsigned id)
{
    if (host.sound != NULL) host.sound(id);
}

bool recomp_pc_settings_quick_active(void) { return quick; }
void recomp_pc_settings_quick_close(void)
{
    if (quick && quick_dirty && host.closed != NULL) host.closed(host.context);
    recomp_button_config_quick_close();
    quick = false;
    quick_dirty = false;
}

bool recomp_pc_settings_quick_open(void)
{
    if (values == 0u) return false;
    /* The main menu's Jukebox, left with Back, leaves the flag up until
       Options starts again; a fight can come first. */
    jukebox_mode = false;
    jukebox_titles(false);
    recomp_button_config_quick_close();
    quick = true;
    quick_dirty = false;
    category = 0u;
    on_categories = true;
    set_u16(CURSORS + 2u, 0u);
    reset_layout();
    reset_category_layout();
    refresh_shown();
    fprintf(stderr, "recomp pc settings: quick page open\n");
    return true;
}

/* The page's input, as pc_input and category_input read the game's: up and
   down move (wrapping), right or confirm goes into a category, left and right
   step a setting (wrapping, but a volume stops at 0 and 100), and back goes out a level. The host's buttons are
   the pause menu's, from the pad of whoever paused, with the game's hold-repeat. */
void recomp_pc_settings_quick_input(void)
{
    if (!quick || host.buttons == NULL) return;
    const uint32_t pressed = host.buttons();
    if (recomp_button_config_quick_active()) {
        recomp_button_config_quick_input(pressed, play_sound);
        return;
    }
    uint16_t *cursor = recomp_memory_u16(CURSORS + 2u);
    const unsigned rows = on_categories ? CATEGORIES : category_rows(category);
    if (rows == 0u) return;
    if ((pressed & 0x10001u) != 0u) {
        *cursor = (uint16_t)((*cursor + rows - 1u) % rows);
        play_sound(0x23u);
    } else if ((pressed & 0x20002u) != 0u) {
        *cursor = (uint16_t)((*cursor + 1u) % rows);
        play_sound(0x23u);
    }
    if (*cursor >= rows) *cursor = 0u;
    if (on_categories) {
        if (*cursor != category) {
            category = *cursor;
            reset_layout();
            refresh_shown();
        }
        if ((pressed & 0x220u) != 0u) {
            if (host.closed != NULL && quick_dirty) host.closed(host.context);
            quick = false;
            quick_dirty = false;
            play_sound(0x29u);
        } else if ((pressed & 0x80008u) != 0u) {
            on_categories = false;
            *cursor = 0u;
            play_sound(0x23u);
        } else if ((pressed & 0x110u) != 0u) {
            on_categories = false;
            *cursor = 0u;
            play_sound(0x24u);
        }
        return;
    }
    if ((pressed & 0x220u) != 0u) {
        on_categories = true;
        *cursor = (uint16_t)category;
        play_sound(0x29u);
        return;
    }
    const int setting = setting_at(*cursor);
    if (setting == REBIND_ROW_PC && (pressed & 0x110u) != 0u && recomp_button_config_quick_open()) play_sound(0x24u);
    if (setting < 0 || setting >= PC_ROWS) return; /* the controller rows only show: a swap could take the paused player's pad */
    uint16_t *value = recomp_memory_u16(values + 2u * (unsigned)setting);
    const uint16_t before = *value;
    const bool volume = game_volume((unsigned)setting) >= 0; /* stops at 0 and 100, as the game's page does */
    const unsigned count = choices_of((unsigned)setting);
    if ((pressed & 0x40004u) != 0u)
        *value = volume ? (uint16_t)(*value > 0u ? *value - 1u : 0u)
                        : (uint16_t)((*value + count - 1u) % count);
    else if ((pressed & 0x80008u) != 0u)
        *value = volume ? (uint16_t)(*value < VOLUME_MAX ? *value + 1u : VOLUME_MAX)
                        : (uint16_t)((*value + 1u) % count);
    if (*value != before) {
        play_sound(0x23u);
        quick_dirty = true;
        change((unsigned)setting, *value);
    }
}

/* The page drawn with the pause menu's own plates and text (fight_menu.c), so
   it keeps the game's look over the frozen fight: a title over two columns. */
enum {
    CAT_W = 0xC80,        /* the category column's plate, 200 px */
    ROW_W = 0x17C0,       /* the settings column's plate, 380 px */
    GAP = 0x180,          /* between the columns, 24 px */
    ROW_H = 0x1a0,        /* its row height, 26 px */
    BAR_Y = 0xa90,
    TEXT_Y = 0xae0,
    TITLE_Y = 0x8f0,      /* the PAUSED plate */
    LEFT_TEXT = 0x640,    /* the category plate's middle */
    RIGHT_LABEL = 0x100,   /* a label starts 16 px in, and a value ends 16 px before the edge */
};

static void quick_help(uint32_t string) { host.draw_description(string); }

static int quick_left_x(void) { return (((int)u16(SCREEN_WIDTH) >> 1) << 4) - (CAT_W + ROW_W + GAP) / 2; }

static void quick_title(uint32_t string) { host.draw_title(quick_left_x() + 0x10, TITLE_Y, CAT_W + GAP + ROW_W, string); }

static void quick_left_row(unsigned row, uint32_t label, bool chosen, bool current)
{
    const int x = quick_left_x();
    host.draw_plate(x, BAR_Y + (int)row * ROW_H, CAT_W, chosen);
    if (label != 0u) host.draw_text(label, x + LEFT_TEXT, TEXT_Y + (int)row * ROW_H, current, 1u);
}

static void quick_right_row(unsigned row, uint32_t label, uint32_t value, bool chosen)
{
    const int x = quick_left_x() + CAT_W + GAP;
    host.draw_plate(x, BAR_Y + (int)row * ROW_H, ROW_W, chosen);
    if (label != 0u) host.draw_text(label, x + RIGHT_LABEL, TEXT_Y + (int)row * ROW_H, chosen, 0u);
    if (value != 0u) host.draw_text(value, x + ROW_W - RIGHT_LABEL, TEXT_Y + (int)row * ROW_H, chosen, 2u);
}

void recomp_pc_settings_quick_draw(void)
{
    if (!quick) return;
    if (host.draw_plate == NULL || host.draw_title == NULL || host.draw_text == NULL ||
        host.draw_description == NULL)
        return;
    if (recomp_button_config_quick_active()) {
        static const RecompButtonConfigCanvas canvas = {quick_title, quick_left_row, quick_right_row, quick_help};
        recomp_button_config_quick_draw(&canvas);
        return;
    }
    const unsigned language = game_language();
    uint32_t string = 0u;
    if (recomp_runner_text_lookup(RECOMP_RUNNER_TEXT_FIGHT_QUICK, language, &string)) quick_title(string);

    drawing_pc = true;
    drawing_categories = true;
    for (unsigned row = 0u; row < CATEGORIES; ++row)
        quick_left_row(row, text_in(language, MSG_CATEGORIES + row), on_categories && row == category,
            row == category);
    drawing_categories = false;
    const unsigned rows = page_rows();
    const uint16_t cursor = u16(CURSORS + 2u);
    for (unsigned row = 0u; row < rows; ++row) {
        const int setting = setting_at(row);
        uint32_t label = 0u, value = 0u;
        if (setting >= PORT_ROW && setting < PORT_ROW + PORTS) {
            const unsigned port = (unsigned)(setting - PORT_ROW);
            label = port_label(port);
            value = port_value(port);
        } else if (setting == REBIND_ROW_PC) {
            label = recomp_button_config_label();
        } else if (setting >= 0 && setting < PC_ROWS) {
            const uint16_t choice = u16(values + 2u * (unsigned)setting);
            label = text_in(language, MSG_ROWS + (unsigned)setting);
            value = value_for(language, (unsigned)setting, choice);
        }
        quick_right_row(row, label, value, !on_categories && row == cursor);
    }
    drawing_pc = false;
    memset(recomp_memory(port_text, 2u * PORT_TEXT * DEVICE_TEXTS), 0, 2u * PORT_TEXT * DEVICE_TEXTS);

    const int setting = on_categories ? -1 : setting_at(cursor);
    const uint32_t formatted = format_setting_help(language, setting);
    const uint32_t help = formatted != 0u ? formatted : text_in(language, MSG_CATEGORY_HELP + category);
    if (help != 0u) host.draw_description(help);
}

void recomp_pc_settings_install(const RecompPcSettingsHost *with, const uint8_t choices[RECOMP_PC_SETTING_COUNT])
{
    host = with != NULL ? *with : (RecompPcSettingsHost){0};
    drawing_top = false;
    drawing_pc = false;
    pc_requested = false;
    jukebox_mode = from_menu = false;
    titles_swapped = false; /* each boot loads the game's nodes afresh */
    memcpy(live, ALWAYS_LIVE, sizeof live);
    category = 0u;
    on_categories = true;
    drawing_categories = false;
    values = recomp_runner_alloc(2u * PC_ROWS, 4u);
    volume_text = recomp_runner_alloc(2u * VOLUME_TEXT * 3u, 4u);
    shown = recomp_runner_alloc(2u * SHOWN, 4u);
    layout = recomp_runner_alloc(28u * LAYOUT_RECORDS + 4u, 4u);
    category_layout = recomp_runner_alloc(28u * CATEGORIES + 4u, 4u);
    probe = recomp_runner_alloc(4u, 4u);
    empty_text = recomp_runner_alloc(2u, 2u);
    quick = false;
    port_text = recomp_runner_alloc(2u * PORT_TEXT * DEVICE_TEXTS, 4u);
    pc_help = recomp_runner_alloc(2u * PC_HELP, 4u);
    shortcut_text = recomp_runner_alloc(2u * PORT_TEXT * (2u * RECOMP_PC_SHORTCUTS + 1u), 4u);
    for (unsigned row = 0u; row < PC_ROWS; ++row)
        set_u16(values + 2u * row, choices[row] < choices_of(row) ? choices[row] : 0u);

    /* Page 8's row record (0) and value record (4), 26 apart, then the end. */
    reset_layout();
    reset_category_layout();

    for (unsigned m = 0u; m < MSG_COUNT; ++m) {
        const recomp_utf16 *text[6];
        for (unsigned l = 0u; l < 6u; ++l) text[l] = message_text(recomp_pc_settings_language(l), m);
        recomp_runner_text_set(RECOMP_RUNNER_TEXT_PC + m, text);
    }

    /* As page 8: start and enter reset the layout, draw shows the page, and
       in and leave draw it sliding. 0x95a70 waits on a null entry forever. */
    /* The Jukebox's plates and text. */
    jb_layout = recomp_runner_alloc(28u * 2u, 4u);
    jb_line = recomp_runner_alloc(2u * JB_LINE, 4u);
    jb_text = recomp_runner_alloc(0x20u, 4u);
    jb_help = recomp_runner_alloc(2u * JB_HELP, 4u);
    jb_legend = recomp_runner_alloc(2u * JB_HELP, 4u);
    jb_colours = recomp_runner_alloc(16u * JB_QUADS, 4u);
    reset_jb_layout();
    recomp_runner_text_set_address(RECOMP_RUNNER_TEXT_PC + MSG_SETTING_HELP, pc_help);

    set_u32(PAGE_RESET_ENTER + 4u * PC_PAGE, PC_RESET);
    set_u32(PAGE_RESET_LEAVE + 4u * PC_PAGE, PC_RESET);
    set_u32(PAGE_DRAW_ENTER + 4u * PC_PAGE, PC_DRAW);
    set_u32(PAGE_DRAW_LEAVE + 4u * PC_PAGE, PC_DRAW_LEAVE);
    set_u32(PAGE_DRAW_SHOWN + 4u * PC_PAGE, PC_DRAW);
}

/* ---- Input ---------------------------------------------------------- */

/* As the top list's back: out of Options to the main menu. Page 19 stays in
   charge (nothing drawn, no input) while Options fades out; entering Options
   again clears it. */
static void leave_options(void)
{
    call1(sub_00134950, 1u);
    kernel_call_lifted(sub_00020A70, NULL, 0u);
}

static void open_page(void)
{
    from_menu = true;
    set_u16(DEPTH, 1u);
    set_u16(CURSORS + 2u, 0u);
    set_u16(PAGE, PC_PAGE);
}

/* The category list: up and down choose, and its settings show beside it;
   confirm or right goes into them. */
static void category_input(void)
{
    const uint32_t navigate[2] = {CURSORS + 2u, CATEGORIES};
    kernel_call_lifted(sub_0011B8D0, navigate, 2u);
    const uint16_t row = u16(CURSORS + 2u);
    const uint32_t back[2] = {row, CATEGORIES};
    if ((kernel_call_lifted(sub_0011BCA0, back, 2u) & 0xffu) != 0u) {
        set_u16(DEPTH, 0u);
        set_u16(PAGE, 0u);
        if (host.closed != NULL) host.closed(host.context);
        leave_options();
        return;
    }
    if (row >= CATEGORIES) return;
    if (row != category) {
        category = row;
        reset_layout();
    }
    set_u16(probe, 1u);
    const uint32_t step[4] = {probe, 3u, 1u, 0u};
    kernel_call_lifted(sub_0011B9F0, step, 4u);
    if (u16(probe) == 2u || (call1(sub_0011BDA0, 1u) & 0xffu) != 0u) {
        on_categories = false;
        set_u16(CURSORS + 2u, 0u);
    }
}

/* A controller row: left and right step the device on its port. */
static void port_input(unsigned port)
{
    set_u16(probe, 1u);
    const uint32_t step[4] = {probe, 3u, 1u, 0u};
    kernel_call_lifted(sub_0011B9F0, step, 4u);
    if (u16(probe) == 1u) return;
    set_u16(values + 2u * RECOMP_PC_KEYBOARD_PORT, (uint16_t)host.step_port(port, u16(probe) == 2u));
}

/* The settings: left and right step the selected one; back returns to the categories. */
static void pc_input(void)
{
    if (on_categories) {
        category_input();
        return;
    }
    const uint32_t count = category_rows(category);
    const uint32_t navigate[2] = {CURSORS + 2u, count};
    kernel_call_lifted(sub_0011B8D0, navigate, 2u);
    const uint16_t row = u16(CURSORS + 2u);
    const uint32_t back[2] = {row, count};
    if ((kernel_call_lifted(sub_0011BCA0, back, 2u) & 0xffu) != 0u) {
        if (category == SHORTCUTS_VIEW) {
            category = CONTROLLERS;
            set_u16(CURSORS + 2u, SHORTCUTS_AT);
            reset_layout();
            return;
        }
        on_categories = true;
        set_u16(CURSORS + 2u, (uint16_t)category);
        return;
    }
    const int setting = setting_at(row);
    if (setting == REBIND_ROW_PC) {
        if ((call1(sub_0011BDA0, 1u) & 0xffu) != 0u) recomp_button_config_open_from_pc();
        return;
    }
    if (setting == SHORTCUTS_ROW_PC) {
        if ((call1(sub_0011BDA0, 1u) & 0xffu) != 0u) {
            category = SHORTCUTS_VIEW;
            set_u16(CURSORS + 2u, 0u);
            reset_layout();
        }
        return;
    }
    if (setting == IMPORT_ROW_PC && host.import_extras != NULL && (call1(sub_0011BDA0, 1u) & 0xffu) != 0u)
        host.import_extras();
    if (setting >= PORT_ROW && setting < PORT_ROW + PORTS && host.step_port != NULL)
        port_input((unsigned)(setting - PORT_ROW));
    if (setting < 0 || setting >= PC_ROWS) return;
    sync_volumes();
    const uint32_t value = values + 2u * (unsigned)setting;
    const uint16_t before = u16(value);
    const bool volume = game_volume((unsigned)setting) >= 0; /* stops at 0 and 100, as the game's page does */
    const uint32_t step[4] = {value, volume ? VOLUME_MAX : choices_of((unsigned)setting), volume ? 0u : 1u, 0u};
    kernel_call_lifted(sub_0011B9F0, step, 4u);
    const uint16_t after = u16(value);
    if (after != before) change((unsigned)setting, after);
}

static void play_game_sound(uint32_t id)
{
    const uint32_t args[2] = {id, 0u};
    kernel_call_lifted(sub_000FE450, args, 2u);
}

/* The buttons the frontend's four pad slots pressed this frame, behind the
   same checks as its confirm (0x11bda0); 0 while the menu does not take input. */
static uint32_t frontend_pressed(void)
{
    if (kernel_call_lifted(sub_00134840, NULL, 0u) == 3u || kernel_call_lifted(sub_00091E20, NULL, 0u) == 0u ||
        kernel_call_lifted(sub_0009B7B0, NULL, 0u) != 0u)
        return 0u;
    uint32_t pressed = 0u;
    for (unsigned slot = 0u; slot < PORTS; ++slot)
        pressed |= *recomp_memory_u32(PAD_PRESSED + PAD_STRIDE * *recomp_memory(PAD_SLOTS + 8u * slot, 1u));
    return pressed;
}

/* A row's choice one step forward or back, wrapping. */
static void jukebox_step(unsigned row, bool forward)
{
    const unsigned count = recomp_jukebox_choices(row), now = recomp_jukebox_choice(row);
    recomp_jukebox_choose(row, (now + (forward ? 1u : count - 1u)) % count);
    play_game_sound(SOUND_MOVE);
}

/* The Jukebox: up and down go between the deck, the cards, Versus Music and
   Stage Music, where left and right step the focused item as the game steps a
   value (0x11b9f0). A gives the slot the deck's track, Y plays or stops it, X
   gives the slot its own music back, LB and RB step the album, LT and RT the
   play mode, and Start imports a disc. While music plays it follows the deck,
   once the deck rests on a track, so holding a direction loads none on the way. */
static void jukebox_input(void)
{
    static const unsigned FOCUS_ROW[JB_FOCUS_COUNT] = {
        RECOMP_JUKEBOX_TRACK, RECOMP_JUKEBOX_SLOT, RECOMP_JUKEBOX_VERSUS, RECOMP_JUKEBOX_STAGES
    };
    set_u16(CURSORS + 2u, (uint16_t)jb_focus);
    const uint32_t navigate[2] = {CURSORS + 2u, JB_FOCUS_COUNT};
    kernel_call_lifted(sub_0011B8D0, navigate, 2u);
    jb_focus = u16(CURSORS + 2u) % JB_FOCUS_COUNT;
    const uint32_t back[2] = {u16(CURSORS + 2u), JB_FOCUS_COUNT};
    if ((kernel_call_lifted(sub_0011BCA0, back, 2u) & 0xffu) != 0u) {
        recomp_jukebox_page_closed();
        set_u16(DEPTH, 0u);
        set_u16(PAGE, 0u);
        leave_options();
        return;
    }
    unsigned seconds, length, loops;
    const bool playing = recomp_jukebox_progress(&seconds, &length, &loops);
    const unsigned row = FOCUS_ROW[jb_focus], before = recomp_jukebox_choice(row);
    set_u16(probe, (uint16_t)before);
    const uint32_t step[4] = {probe, recomp_jukebox_choices(row), 1u, 0u};
    kernel_call_lifted(sub_0011B9F0, step, 4u);
    bool moved = false;
    if (u16(probe) != before) {
        recomp_jukebox_choose(row, u16(probe));
        moved = jb_focus == JB_FOCUS_DECK;
    }
    const uint32_t pressed = frontend_pressed();
    if ((pressed & (BTN_WHITE | BTN_BLACK)) != 0u) {
        jukebox_step(RECOMP_JUKEBOX_ALBUM, (pressed & BTN_BLACK) != 0u);
        moved = true;
    }
    if ((pressed & (BTN_LT | BTN_RT)) != 0u) jukebox_step(RECOMP_JUKEBOX_MODE, (pressed & BTN_RT) != 0u);
    const uint32_t acts[4][2] = {{BTN_START, RECOMP_JUKEBOX_IMPORT}, {BTN_X, RECOMP_JUKEBOX_DEFAULT},
        {BTN_Y, RECOMP_JUKEBOX_TRACK}, {BTN_A, RECOMP_JUKEBOX_SLOT}};
    for (unsigned i = 0u; i < 4u; ++i) {
        if ((pressed & acts[i][0]) == 0u) continue;
        recomp_jukebox_confirm(acts[i][1]);
        play_game_sound(SOUND_CONFIRM);
    }
    if ((pressed & BTN_Y) != 0u || !playing) jb_play_in = 0u;
    else if (moved) jb_play_in = JB_PLAY_DELAY;
    else if (jb_play_in > 0u && --jb_play_in == 0u &&
        !recomp_jukebox_previewing(recomp_jukebox_choice(RECOMP_JUKEBOX_TRACK)))
        recomp_jukebox_confirm(RECOMP_JUKEBOX_TRACK);
}

/* Options' two SETTINGS titles are static layout nodes of group 7 (0x688130
   lists each group's nodes; 0xb29c0 draws a 0x101 node with 0xb1060: +4 the
   sprite, +0xc/+0xe x and y in 1/16 px, +0x11 the anchor, bits 0-1 1 to
   centre on its own width, +0x14/+0x18 the scales). Node 0x18, a child of
   Options' banner (0x70028, drawn by 0xa3ee0 for frontend mode 0xa), is the
   label at the top left: sprite 0x70009, the main menu's SETTINGS word
   (96x24). Node 9, which only 0x95a70 draws, is the large title: sprite
   0x7001f (179x37, x 0x1a00). While the Jukebox shows, both draw its main
   menu label, cut from the same 24-row words; the large one scaled to 37 rows
   and centred where SETTINGS was. The nodes are put back when it closes. */
enum {
    LAYOUT_GROUPS = 0x00688130u,
    TITLE_GROUP = 7u,
    SMALL_TITLE = 0x18u,
    LARGE_TITLE = 9u,
    NODE_SIZE = 0x20u,
    SETTINGS_WORD = 0x70009u,
    SETTINGS_TITLE = 0x7001fu,
    LARGE_TITLE_W = 179,
    LARGE_TITLE_H = 37,
    WORD_ROWS = 24,
};
static uint8_t title_nodes[2][NODE_SIZE]; /* the game's own, while swapped */

static uint32_t title_node(uint32_t index)
{
    const uint32_t nodes = *recomp_memory_u32(LAYOUT_GROUPS + 4u * TITLE_GROUP);
    return nodes != 0u ? *recomp_memory_u32(nodes + 4u * index) : 0u;
}

static void jukebox_titles(bool on)
{
    if (on == titles_swapped) return;
    const uint32_t label = recomp_runner_sprite_id(RECOMP_RUNNER_SPRITE_JUKEBOX_LABEL);
    const uint32_t nodes[2] = {title_node(SMALL_TITLE), title_node(LARGE_TITLE)};
    if (!on) {
        for (unsigned i = 0u; i < 2u; ++i)
            if (nodes[i] != 0u && *recomp_memory_u32(nodes[i] + 4u) == label)
                memcpy(recomp_memory(nodes[i], NODE_SIZE), title_nodes[i], NODE_SIZE);
        titles_swapped = false;
        return;
    }
    if (recomp_runner_sprite_texels(RECOMP_RUNNER_SPRITE_JUKEBOX_LABEL) == 0u ||
        nodes[0] == 0u || nodes[1] == 0u ||
        *recomp_memory_u32(nodes[0] + 4u) != SETTINGS_WORD ||
        *recomp_memory_u32(nodes[1] + 4u) != SETTINGS_TITLE)
        return;
    for (unsigned i = 0u; i < 2u; ++i) memcpy(title_nodes[i], recomp_memory(nodes[i], NODE_SIZE), NODE_SIZE);
    const float scale = (float)LARGE_TITLE_H / (float)WORD_ROWS;
    set_u32(nodes[0] + 4u, label);
    set_u32(nodes[1] + 4u, label);
    set_u16(nodes[1] + 0xcu, (uint16_t)(u16(nodes[1] + 0xcu) + LARGE_TITLE_W * 16 / 2));
    uint8_t *anchor = recomp_memory(nodes[1] + 0x11u, 1u);
    *anchor = (uint8_t)((*anchor & ~3u) | 1u);
    memcpy(recomp_memory(nodes[1] + 0x14u, 4u), &scale, 4u);
    memcpy(recomp_memory(nodes[1] + 0x18u, 4u), &scale, 4u);
    titles_swapped = true;
}

static void options_update(void)
{
    if (recomp_jukebox_take_request()) {
        /* The main menu's JUKEBOX: straight into its page. */
        jukebox_mode = true;
        jukebox_titles(true);
        recomp_jukebox_page_opened();
        reset_jb_layout();
        jb_focus = JB_FOCUS_DECK;
        jb_play_in = 0u;
        open_page();
    } else if (pc_requested) {
        /* The main menu's PC SETTINGS: straight into its category list. */
        pc_requested = jukebox_mode = false;
        category = 0u;
        on_categories = true;
        reset_layout();
        reset_category_layout();
        open_page();
    }
    if (from_menu && u16(DEPTH) == 0u) {
        /* Leaving for the main menu: the Options list never shows. */
        kernel_return_caller_cleanup(1u);
        return;
    }
    if (u16(DEPTH) != 0u && u16(PAGE) == PC_PAGE) {
        if (jukebox_mode) jukebox_input();
        else pc_input();
        kernel_return_caller_cleanup(1u);
    } else if (recomp_button_config_input()) {
        kernel_return_caller_cleanup(1u);
    } else {
        sub_0011CFC0();
    }
}

static void row_count(void (*original)(void))
{
    const uint16_t page = (uint16_t)kernel_arg(1u);
    uint32_t rows;
    if (page == PC_PAGE) kernel_return_caller_cleanup(page_rows());
    else if (recomp_button_config_rows(page, &rows)) kernel_return_caller_cleanup(rows);
    else original();
}
static void row_count_main(void) { row_count(sub_0011AC90); }
static void row_count_alias(void) { row_count(sub_0011AD10); }

/* Options starts: whatever page 19 left behind is over. */
static void options_init(void)
{
    if (jukebox_mode) recomp_jukebox_page_closed(); /* releases its mute */
    jukebox_mode = from_menu = quick = false;
    jukebox_titles(false);
    sub_0011AFD0();
}

static void options_draw(void)
{
    if (from_menu && u16(DEPTH) == 0u) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    drawing_top = true;
    sub_00095A70();
    drawing_top = false;
}

/* 0x976f0 (x, y, w, h, colours, layer, mode): the Jukebox's deck stands
   where the top list's bands and line would be, and shows the scene without
   Options' lines across it. */
static void rect_draw(void)
{
    const uint32_t x = kernel_arg(1u), w = kernel_arg(3u), h = kernel_arg(4u);
    if (jukebox_mode && drawing_top &&
        ((x == 0u && w == BAND_W && h == BAND_H) || (x == LINE_X && w == 2u) || (w == SCAN_W && h == 1u))) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_000976F0();
}

/* 0x97830 (sprite, x, y, layer, fade, colour, scale, mode, flags) */
static void sprite(void)
{
    /* Page 19 stands alone: no top list beside it. */
    if (drawing_top && from_menu && (kernel_arg(2u) == 0xf0u || kernel_arg(2u) == 0xf6u)) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_00097830();
}

/* 0x978e0: the category list's labels draw left of the settings'. Button
   Config's hook (button_config.c) still sees every text. */
static void text_draw(void)
{
    if (drawing_categories && kernel_arg(2u) == LABEL_X) set_arg(2u, LABEL_X - 0x10au + CATEGORY_X);
    const RecompFunction next = recomp_button_config_lookup_manual(TEXT_DRAW);
    if (next != NULL) next();
    else sub_000978E0();
}

/* 0x91560 (page, cursor, fade): the help line. */
static void help(void)
{
    const uint16_t page = (uint16_t)kernel_arg(1u), row = (uint16_t)kernel_arg(2u);
    uint32_t args[3] = {kernel_arg(1u), kernel_arg(2u), kernel_arg(3u)};
    unsigned message = 0u; /* the game's own */
    if (page == PC_PAGE && jukebox_mode) {
        /* As 0x91560 shows a page's line: the status, and the page's buttons. */
        put_cut(jb_help, JB_HELP - 1u, recomp_jukebox_status());
        put_text(jb_legend, JB_HELP, "@A@s+1Set song  @Y@s+1Play/Stop  @X@s+1Default  @B@s+1Back");
        if (*recomp_memory_u32(HELP_SHOWN) == 0u && u16(HELP_MODE) == 2u) {
            const uint32_t show[6] = {0u, 1u, jb_help, jb_legend, 0u, 0u};
            kernel_call_lifted(sub_000A0920, show, 6u);
        }
        kernel_return_caller_cleanup(0u);
        return;
    } else if (page == PC_PAGE) {
        args[0] = 0u;
        args[1] = 0u;
        const int setting = setting_at(row);
        if (!on_categories && setting == REBIND_ROW_PC) {
            message = RECOMP_RUNNER_TEXT_BUTTON_CONFIG + 1u;
        } else if (!on_categories && format_setting_help(game_language(), setting) != 0u) {
            message = RECOMP_RUNNER_TEXT_PC + MSG_SETTING_HELP;
        } else {
            message = RECOMP_RUNNER_TEXT_PC + MSG_CATEGORY_HELP + category;
        }
    } else {
        message = recomp_button_config_help(page, row, args);
    }
    /* The help line draws message 0xc4 for the row passed. */
    if (message != 0u) recomp_runner_text_redirect(0xc4u, message);
    const uint32_t eax = kernel_call_lifted(sub_00091560, args, 3u);
    recomp_runner_text_redirect(0u, 0u);
    kernel_return_caller_cleanup(eax);
}

/* ---- Page 19 ----------------------------------------------------------- */

static void page_layout(void)
{
    const uint16_t page = (uint16_t)kernel_arg(1u);
    const uint32_t own = recomp_button_config_layout(page);
    if (page == PC_PAGE) kernel_return_caller_cleanup(jukebox_mode ? jb_layout : drawing_categories ? category_layout : layout);
    else if (own != 0u) kernel_return_caller_cleanup(own);
    else sub_00090AD0();
}

/* 0x90f00 (context, layout, value mask, cursor, rows, leaving). */
static void page_cursor(void)
{
    const uint32_t own = recomp_button_config_cursor(kernel_arg(2u));
    if (own != 0u) set_arg(2u, own);
    sub_00090F00();
}

/* 0x910a0 (page, row) for labels; for values 0x93270 asks 0x91370 (page,
   value row) for a kind and then 0x910a0 (kind, choice) for the text. */
static void page_text(void)
{
    if (recomp_button_config_text()) return;
    if (drawing_pc) {
        const uint16_t key = (uint16_t)kernel_arg(1u);
        if (key == PC_PAGE && drawing_categories && kernel_arg(2u) < CATEGORIES) {
            kernel_return_caller_cleanup(text_for(MSG_CATEGORIES + kernel_arg(2u)));
            return;
        }
        const int setting = setting_at(key == PC_PAGE ? kernel_arg(2u) : key - VALUE_KIND);
        if (setting == REBIND_ROW_PC && (key == PC_PAGE || (key >= VALUE_KIND && key < VALUE_KIND + SHOWN))) {
            uint32_t text = empty_text;
            if (key == PC_PAGE)
                recomp_runner_text_lookup(RECOMP_RUNNER_TEXT_BUTTON_CONFIG, game_language(), &text);
            kernel_return_caller_cleanup(text);
            return;
        }
        if (setting == IMPORT_ROW_PC && (key == PC_PAGE || (key >= VALUE_KIND && key < VALUE_KIND + SHOWN))) {
            kernel_return_caller_cleanup(text_for(MSG_IMPORT + (key == PC_PAGE ? 0u : 1u)));
            return;
        }
        if (setting >= SHORTCUTS_ROW_PC && (key == PC_PAGE || (key >= VALUE_KIND && key < VALUE_KIND + SHOWN))) {
            const RecompPcLanguage *text = recomp_pc_settings_language(game_language());
            const unsigned n = (unsigned)(setting - SHORTCUT_PC);
            uint32_t line = empty_text; /* the Controllers row has no value */
            if (setting == SHORTCUTS_ROW_PC) {
                if (key == PC_PAGE) line = shortcut_line(2u * RECOMP_PC_SHORTCUTS, text->shortcut_row);
            } else if (key == PC_PAGE) {
                line = shortcut_line(n, text->shortcut_names[n]);
            } else {
                line = put_text(shortcut_text + 2u * PORT_TEXT * (RECOMP_PC_SHORTCUTS + n), PORT_TEXT, SHORTCUT_KEYS[n]);
            }
            kernel_return_caller_cleanup(line);
            return;
        }
        if (setting >= PORT_ROW && setting < PORT_ROW + PORTS && (key == PC_PAGE || (key >= VALUE_KIND && key < VALUE_KIND + SHOWN))) {
            const unsigned port = (unsigned)setting - PORT_ROW;
            kernel_return_caller_cleanup(key == PC_PAGE ? port_label(port) : port_value(port));
            return;
        }
        if (key == PC_PAGE && setting >= 0) {
            kernel_return_caller_cleanup(text_for(MSG_ROWS + (unsigned)setting));
            return;
        }
        if (key >= VALUE_KIND && key < VALUE_KIND + SHOWN && setting >= 0) {
            const uint32_t choice = kernel_arg(2u) & 0xffffu;
            kernel_return_caller_cleanup(value_for(game_language(), (unsigned)setting, choice));
            return;
        }
    }
    sub_000910A0();
}

/* Every shown row has a value, so the value row is the row. */
static void value_text(void)
{
    if ((uint16_t)kernel_arg(1u) == PC_PAGE && kernel_arg(2u) < page_rows())
        kernel_return_caller_cleanup(VALUE_KIND + kernel_arg(2u));
    else sub_00091370();
}

static void pc_reset(void)
{
    if (jukebox_mode) {
        reset_jb_layout();
    } else {
        reset_layout();
        reset_category_layout();
    }
    kernel_return_caller_cleanup(0u);
}

/* ui_draw_text's (0xb20b0) description of a line, as 0x978e0 fills one for a
   menu's text (0x6a590 starts it): 0x978e0 itself squeezes every line to
   0x88 pixels, a row plate's room. */
typedef struct JukeboxText {
    uint16_t type, font;
    uint32_t text;
    int16_t x, y;               /* 1/16 pixel */
    uint32_t colour, flags;     /* flags: the layer in bits 16-23, the alignment in 0-1 */
    uint16_t width;             /* wider text is squeezed to this */
    uint8_t indent, height;
    float scale_x, scale_y;
} JukeboxText;
_Static_assert(sizeof (JukeboxText) == 0x20u, "the text engine's description");

/* One line of the Jukebox page in a colour, cut to max characters and then
   squeezed to width; align 0 starts at x, 1 centres on it, 2 ends at it. The
   text engine's "@cG" colours what follows until ']' (ui_text_parse_escape,
   0xacea0) and skips the character after it. */
static void jukebox_text(const char *text, unsigned max, int x, int y, uint32_t rgb, uint32_t align, float scale, unsigned width)
{
    if (text == NULL || *text == '\0') return;
    if (max > JB_LINE - 1u) max = JB_LINE - 1u;
    const JukeboxText line = {0x20u, 0x108u, put_cut(jb_line, max, text), (int16_t)(x * 16), (int16_t)(y * 16),
        (uint32_t)(jb_shown * 255.0f) << 24 | rgb, 0x10031100u | align, (uint16_t)width, 0x40u, 0x30u, scale, scale};
    memcpy(recomp_memory(jb_text, sizeof line), &line, sizeof line);
    const uint32_t args[2] = {jb_text, 0u};
    kernel_call_lifted(sub_000B20B0, args, 2u);
}

/* A rectangle of the page, one colour or two from left to right, fading with it. */
static void jukebox_rect(int x, int y, int w, int h, uint32_t left, uint32_t right, uint32_t layer)
{
    if (jb_quads >= JB_QUADS || w <= 0 || h <= 0) return;
    const uint32_t at = jb_colours + 16u * jb_quads++;
    const uint32_t ends[2] = {left, right};
    uint32_t corners[4];
    for (unsigned i = 0u; i < 4u; ++i)
        corners[i] = (ends[i & 1u] & 0xffffffu) | (uint32_t)((float)(ends[i & 1u] >> 24) * jb_shown) << 24;
    memcpy(recomp_memory(at, sizeof corners), corners, sizeof corners);
    const uint32_t args[7] = {(uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, at, layer, 0u};
    kernel_call_lifted(sub_000976F0, args, 7u);
}

/* A panel and its one-pixel frame; a top of its own colour for the open card. */
static void jukebox_box(int x, int y, int w, int h, uint32_t fill, uint32_t edge, uint32_t top)
{
    jukebox_rect(x, y, w, h, fill, fill, LAYER_PANEL);
    jukebox_rect(x, y, w, top != edge ? 2 : 1, top, top, LAYER_EDGE);
    jukebox_rect(x, y + h - 1, w, 1, edge, edge, LAYER_EDGE);
    jukebox_rect(x, y, 1, h, edge, edge, LAYER_EDGE);
    jukebox_rect(x + w - 1, y, 1, h, edge, edge, LAYER_EDGE);
}

static unsigned utf8_chars(const char *text)
{
    unsigned chars = 0u;
    while (*text != '\0') { recomp_utf8_next(&text); ++chars; }
    return chars;
}

/* snprintf onto the end of a line. */
static void jukebox_add(char *line, size_t size, const char *format, const char *text)
{
    const size_t used = strlen(line);
    snprintf(line + used, size - used, format, text);
}

/* The line over the deck: the albums between their buttons, the shown one
   yellow and an empty one red. Under the cards: the play mode and the import. */
static void jukebox_tabs(unsigned album)
{
    const char *start = recomp_input_host_binding_label(RECOMP_INPUT_BIND_START);
    const char *lb = recomp_input_host_binding_label(RECOMP_INPUT_BIND_WHITE);
    const char *rb = recomp_input_host_binding_label(RECOMP_INPUT_BIND_BLACK);
    const char *lt = recomp_input_host_binding_label(RECOMP_INPUT_BIND_LTRIG);
    const char *rt = recomp_input_host_binding_label(RECOMP_INPUT_BIND_RTRIG);
    char line[240] = "";
    jukebox_add(line, sizeof line, "%s   ", lb != NULL ? lb : "LB");
    /* shortcut: JB_TABS albums fit, so more scroll with the shown one last;
       measure the names if a player's own albums crowd the line. */
    for (unsigned a = album >= JB_TABS ? album - (JB_TABS - 1u) : 0u, shown = 0u; shown < JB_TABS; ++a, ++shown) {
        unsigned tracks;
        const char *name = recomp_jukebox_album_name(a, &tracks);
        if (name == NULL) break;
        jukebox_add(line, sizeof line, a == album ? "@cY %s]   " : tracks == 0u ? "@cR %s]   " : "%s   ", name);
    }
    jukebox_add(line, sizeof line, "%s", rb != NULL ? rb : "RB");
    jukebox_text(line, JB_LINE - 1u, JB_LEFT + 2, JB_TABS_Y, SHADED, 0u, 0.75f, JB_RIGHT - JB_LEFT - 4);
    const char *versus = recomp_jukebox_value(RECOMP_JUKEBOX_VERSUS);
    const char *stages = recomp_jukebox_value(RECOMP_JUKEBOX_STAGES);
    const bool versus_on = recomp_jukebox_choice(RECOMP_JUKEBOX_VERSUS) != 0u;
    const bool stages_on = recomp_jukebox_choice(RECOMP_JUKEBOX_STAGES) != 0u;
    line[0] = '\0';
    jukebox_add(line, sizeof line, jb_focus == JB_FOCUS_VERSUS ? "@cY < Versus: %s >]      "
        : versus_on ? "Versus: @cG %s]      " : "Versus: %s      ", versus);
    jukebox_add(line, sizeof line, jb_focus == JB_FOCUS_STAGES ? "@cY < Stages: %s >]"
        : stages_on ? "Stages: @cG %s]" : "Stages: %s", stages);
    jukebox_text(line, JB_LINE - 1u, JB_LEFT + 2, JB_OPTS_Y,
        jb_focus >= JB_FOCUS_VERSUS ? BRIGHT : SHADED, 0u, 0.75f, 500u);
    snprintf(line, sizeof line, "%s/%s  %s        %s  %s", lt != NULL ? lt : "LT", rt != NULL ? rt : "RT",
        recomp_jukebox_value(RECOMP_JUKEBOX_MODE), start != NULL ? start : "Start",
        recomp_jukebox_value(RECOMP_JUKEBOX_IMPORT));
    jukebox_text(line, JB_LINE - 1u, JB_LEFT + 2, JB_FOOT_Y, SHADED, 0u, 0.75f, 500u); /* the game's run time is right of it */
}

/* The deck's meter: a column of lights a band, lit to its level, blue then
   green then yellow at the top. */
static void jukebox_meter(void)
{
    enum { PITCH_X = 11, LIGHT_W = 9, PITCH_Y = 6, LIGHT_H = 4 };
    float levels[JB_METER_BANDS];
    recomp_jukebox_levels(levels, JB_METER_BANDS);
    jukebox_rect(JB_METER_X, JB_METER_Y, JB_METER_W, JB_METER_H, 0xa0000000u, 0xa0000000u, LAYER_EDGE);
    for (int band = 0; band < JB_METER_BANDS; ++band) {
        const int lit = (int)(levels[band] * JB_METER_ROWS + 0.5f);
        for (int row = 0; row < JB_METER_ROWS; ++row) {
            const uint32_t colour = row >= lit ? WELL : row >= JB_METER_ROWS - 2 ? YELLOW : row >= 4 ? GREEN : BLUE;
            jukebox_rect(JB_METER_X + 5 + PITCH_X * band, JB_METER_Y + JB_METER_H - 9 - PITCH_Y * row, LIGHT_W, LIGHT_H,
                colour, colour, LAYER_LIGHT);
        }
    }
}

/* The Jukebox page: the track row's plate, then the line of albums, the deck
   and the cards. A slot whose music was changed shows its song in green. */
static uint32_t jukebox_draw(uint32_t context, uint32_t fade, uint32_t leaving)
{
    memcpy(&jb_shown, &fade, sizeof jb_shown);
    jb_quads = 0u;
    const unsigned album = recomp_jukebox_choice(RECOMP_JUKEBOX_ALBUM), track = recomp_jukebox_choice(RECOMP_JUKEBOX_TRACK);
    const unsigned slot = recomp_jukebox_choice(RECOMP_JUKEBOX_SLOT), slots = recomp_jukebox_choices(RECOMP_JUKEBOX_SLOT);
    unsigned tracks = 0u, seconds = 0u, length = 0u, loops = 0u;
    const char *tab = recomp_jukebox_album_name(album, &tracks);
    /* Music can play that the deck does not show: for a moment after the
       deck moves, and while it shows an album with no tracks. */
    const bool sounding = recomp_jukebox_progress(&seconds, &length, &loops);
    const bool playing = sounding && recomp_jukebox_previewing(track);
    const bool on_deck = jb_focus == JB_FOCUS_DECK, on_cards = jb_focus == JB_FOCUS_CARDS;
    const uint32_t deck = on_deck ? BRIGHT : SHADED, cards = on_cards ? BRIGHT : SHADED;
    char line[240];

    /* The plate before any text: text drawn before it comes out in another face. */
    const uint32_t mark[6] = {context, jb_layout, 0u, on_deck ? 0u : NO_CURSOR, 1u, leaving};
    const uint32_t done = kernel_call_lifted(sub_00090F00, mark, 6u);
    /* The lines outside the panels keep a shade behind them: the scene moves. */
    jukebox_rect(JB_LEFT, JB_TABS_Y - 3, JB_RIGHT - JB_LEFT, 17, SHADE, 0u, LAYER_PANEL);
    jukebox_rect(JB_LEFT, JB_CARDS_Y - 3, JB_RIGHT - JB_LEFT, 17, SHADE, SHADE, LAYER_PANEL);
    jukebox_rect(JB_LEFT, JB_OPTS_Y - 3, 440, 17, SHADE, 0u, LAYER_PANEL);
    jukebox_rect(JB_LEFT, JB_FOOT_Y - 3, 440, 17, SHADE, 0u, LAYER_PANEL);
    jukebox_tabs(album);

    /* The deck: what it shows, large; the slots that play it; how far it is. */
    jukebox_box(JB_LEFT, JB_DECK_Y, JB_RIGHT - JB_LEFT, JB_DECK_H, PANEL, on_deck ? EDGE_ON : EDGE_OFF,
        on_deck ? EDGE_ON : EDGE_OFF);
    if (sounding && !playing) snprintf(line, sizeof line, "@cY > Playing %s]", recomp_jukebox_playing());
    else snprintf(line, sizeof line, playing ? "@cY > Now Playing]   %s" : "Stopped   %s", tab != NULL ? tab : "");
    jukebox_text(line, JB_LINE - 1u, JB_LEFT + 10, JB_DECK_Y + 6, deck, 0u, 0.75f, JB_TITLE_W);
    const char *name = recomp_jukebox_track_name(track);
    const bool title_fits = name != NULL && utf8_chars(name) <= JB_TITLE_CHARS;
    jukebox_text(name, 48u, JB_LEFT + 10, JB_DECK_Y + 22, deck, 0u, title_fits ? 1.5f : 1.0f, JB_TITLE_W);
    line[0] = '\0';
    for (unsigned s = 0u; s < slots && tracks > 0u; ++s) {
        unsigned a, t;
        recomp_jukebox_slot_song(s, &a, &t);
        const char *slot_name = recomp_jukebox_slot_name(s);
        if (a == album && t == track && slot_name != NULL)
            jukebox_add(line, sizeof line, line[0] == '\0' ? ">> Plays for: %s" : ", %s", slot_name);
    }
    jukebox_text(line, 64u, JB_LEFT + 10, JB_DECK_Y + 56, GREEN & 0xffffffu, 0u, 0.75f, JB_TITLE_W);
    jukebox_rect(JB_BAR_X, JB_BAR_Y, JB_BAR_W, 5, WELL, WELL, LAYER_EDGE);
    if (sounding) {
        snprintf(line, sizeof line, "%02u:%02u", seconds / 60u, seconds % 60u);
        jukebox_text(line, 8u, JB_LEFT + 10, JB_BAR_Y - 5, deck, 0u, 0.75f, 50u);
        if (loops > 0u) snprintf(line, sizeof line, "%02u:%02u   Loop %u", length / 60u, length % 60u, loops);
        else snprintf(line, sizeof line, "%02u:%02u", length / 60u, length % 60u);
        jukebox_text(line, 24u, JB_BAR_X + JB_BAR_W + 8, JB_BAR_Y - 5, deck, 0u, 0.75f, 100u);
        const unsigned done_w = length > 0u ? JB_BAR_W * (seconds < length ? seconds : length) / length : 0u;
        jukebox_rect(JB_BAR_X, JB_BAR_Y, (int)done_w, 5, BLUE, GREEN, LAYER_LIGHT);
    }
    jukebox_meter();
    /* The track row: the chosen one's number on the plate, its neighbours beside it. */
    snprintf(line, sizeof line, "%u / %u", tracks > 0u ? track + 1u : 0u, tracks);
    jukebox_text(line, 16u, JB_ROW_X + 102, JB_ROW_Y + 3, deck, 1u, 0.75f, 180u);
    if (tracks > 1u) {
        const uint32_t beside = on_deck ? SHADED : DIMMED;
        jukebox_text("<", 1u, JB_LEFT + 10, JB_ROW_Y + 3, beside, 0u, 0.75f, 12u);
        jukebox_text(recomp_jukebox_track_name((track + tracks - 1u) % tracks), JB_SIDE_CHARS, JB_LEFT + 26, JB_ROW_Y + 3,
            beside, 0u, 0.75f, JB_SIDE_W);
        jukebox_text(recomp_jukebox_track_name((track + 1u) % tracks), JB_SIDE_CHARS, JB_RIGHT - 26, JB_ROW_Y + 3,
            beside, 2u, 0.75f, JB_SIDE_W);
        jukebox_text(">", 1u, JB_RIGHT - 10, JB_ROW_Y + 3, beside, 2u, 0.75f, 12u);
    }

    /* The cards: the slot before, the chosen one open, the slot after. */
    jukebox_text("Music slots", 16u, JB_LEFT + 2, JB_CARDS_Y, cards, 0u, 0.75f, 200u);
    snprintf(line, sizeof line, "%u / %u", slot + 1u, slots);
    jukebox_text(line, 16u, JB_RIGHT - 2, JB_CARDS_Y, cards, 2u, 0.75f, 100u);
    const int top = JB_CARDS_Y + 16, open_x = JB_LEFT + JB_CARD_W + JB_CARD_GAP;
    const int open_w = JB_RIGHT - JB_LEFT - 2 * (JB_CARD_W + JB_CARD_GAP);
    for (int side = -1; side <= 1; ++side) {
        if (side != 0 && slots < 2u) continue;
        const unsigned s = (slot + slots + (unsigned)side) % slots;
        const int x = side < 0 ? JB_LEFT : side > 0 ? JB_RIGHT - JB_CARD_W : open_x, y = side != 0 ? top + JB_CARD_RISE : top;
        const int w = side != 0 ? JB_CARD_W : open_w;
        const uint32_t edge = side == 0 && on_cards ? EDGE_ON : EDGE_OFF;
        jukebox_box(x, y, w, JB_CARD_H + (side != 0 ? 0 : JB_CARD_RISE), side != 0 ? PANEL : PANEL_OPEN, edge,
            side == 0 && on_cards ? YELLOW : edge);
        const char *slot_name = recomp_jukebox_slot_name(s), *song = recomp_jukebox_slot_text(s);
        const uint32_t shade = side == 0 ? cards : on_cards ? SHADED : DIMMED;
        /* A song of the slot's own in green, dimmed as its card is. */
        const uint32_t green = side == 0 && on_cards ? GREEN & 0xffffffu : 0x2a8648u;
        const bool large = side == 0 && slot_name != NULL && utf8_chars(slot_name) <= JB_OPEN_CHARS;
        jukebox_text(slot_name, side != 0 ? JB_CARD_CHARS : 40u, x + 10, y + 10, shade, 0u, large ? 1.0f : 0.75f, (unsigned)w - 20u);
        jukebox_text(song != NULL ? song : "Default", side != 0 ? JB_CARD_CHARS : 42u, x + 10, top + JB_CARD_RISE + JB_CARD_H - 24,
            song != NULL ? green : shade, 0u, 0.75f, (unsigned)w - 20u);
    }
    return done;
}

/* As page 8's 0x93df0 and 0x93e90: rows, values, then the cursor. PC
   Settings draws its category list first the same way, without values; the
   list the cursor is not in shows no cursor. */
static void pc_page_draw(uint32_t leaving)
{
    const uint32_t context = kernel_arg(1u), fade = *recomp_memory_u32(context + 0x10u);
    const uint32_t cursor = u16(CURSORS + 2u);
    static unsigned reported;
    if (reported < 2u) {
        fprintf(stderr, "recomp pc settings: page draws, leaving %u, cursor %u\n", leaving, cursor);
        ++reported;
    }
    if (jukebox_mode) {
        kernel_return_caller_cleanup(jukebox_draw(context, fade, leaving));
        return;
    }
    drawing_pc = true;
    drawing_categories = true;
    const unsigned listed = category < CATEGORIES ? category : CONTROLLERS;
    const uint32_t labels[4] = {PC_PAGE, listed, fade, leaving};
    kernel_call_lifted(sub_00091440, labels, 4u);
    const uint32_t category_mark[6] = {context, category_layout, 0u, on_categories ? category : NO_CURSOR, CATEGORIES, leaving};
    kernel_call_lifted(sub_00090F00, category_mark, 6u);
    drawing_categories = false;
    refresh_shown();
    const unsigned rows_shown = page_rows();
    const uint32_t row_cursor = !on_categories ? cursor : NO_CURSOR, mask = (1u << rows_shown) - 1u;
    const uint32_t rows[4] = {PC_PAGE, row_cursor, fade, leaving};
    kernel_call_lifted(sub_00091440, rows, 4u);
    const int cursor_setting = !on_categories ? setting_at(cursor) : -1;
    const uint32_t value_cursor = category >= CONTROLLERS &&
        (cursor_setting < 0 || cursor_setting >= REBIND_ROW_PC) ? NO_CURSOR : row_cursor;
    const uint32_t value_args[6] = {PC_PAGE, value_cursor, fade, mask, shown, leaving};
    kernel_call_lifted(sub_00093270, value_args, 6u);
    /* (context, layout, value mask, cursor, rows, leaving): 0 enters/shows
       the bars and cursor, 1 fades/slides them out while leaving. */
    const uint32_t mark[6] = {context, layout, mask, row_cursor, rows_shown, leaving};
    const uint32_t eax = kernel_call_lifted(sub_00090F00, mark, 6u);
    drawing_pc = false;
    memset(recomp_memory(port_text, 2u * PORT_TEXT * DEVICE_TEXTS), 0, 2u * PORT_TEXT * DEVICE_TEXTS);
    kernel_return_caller_cleanup(eax);
}
static void pc_draw(void) { pc_page_draw(0u); }
static void pc_draw_leave(void) { pc_page_draw(1u); }

RecompFunction recomp_pc_settings_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case OPTIONS_INIT: return options_init;
    case OPTIONS_UPDATE: return options_update;
    case ROW_COUNT: return row_count_main;
    case ROW_COUNT_ALIAS: return row_count_alias;
    case OPTIONS_DRAW: return options_draw;
    case SPRITE: return sprite;
    case TEXT_DRAW: return text_draw;
    case RECT_DRAW: return rect_draw;
    case HELP: return help;
    case PAGE_LAYOUT: return page_layout;
    case PAGE_TEXT: return page_text;
    case VALUE_TEXT: return value_text;
    case PAGE_CURSOR: return page_cursor;
    case PC_RESET: return pc_reset;
    case PC_DRAW: return pc_draw;
    case PC_DRAW_LEAVE: return pc_draw_leave;
    default: return recomp_button_config_lookup_manual(guest_address);
    }
}

