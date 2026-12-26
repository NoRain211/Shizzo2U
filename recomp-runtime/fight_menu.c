/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "fight_menu.h"
#include "kernel_abi.h"
#include "runner_assets.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* DOA2U's fight pause menu is one hardcoded list per mode and a hand-drawn
   page, not the frontend's page tables. pause_menu_begin (0xdb2f0) points
   g_pause_menu_list at the list for the mode and stores its length in
   g_pause_menu_count; pause_menu_page_update (0xdb400) moves a position in
   g_pause_menu_position and switches on the list entry's id; pause_menu_draw
   (0xb9900) draws PAUSED, one label per entry and a small bar per entry;
   pause_menu_close (0xdb280) resumes the fight. The list's ids are actions:
   0 CONTINUE, 1 SAVE REPLAY, 2 CHARACTER SELECT, 3 QUIT, 4 CAMERA TYPE,
   5 QUIT to the mode menu, and the online ids 6 to 0xc.

   The runner adds two ids the switch ignores, 0xd PHOTO MODE and 0xe QUICK
   SETTINGS, to an offline list, before its last entry (QUIT). The game's draw
   lays out its labels and bars by position, not from the list, so while it
   draws, the wrapper holds back its last row's label and bars, then draws the
   runner's rows and that last row below them, in the same font and layout.
   Its update wrapper acts on a confirm on either id. Online the game never
   pauses, so the list is left exactly as the game built it.

   The page's update only runs while g_pause_menu_open is 1; the draw runs
   with the fight's other draws through the pause menu's task.

   Sparring (battle modes 9 and 10) has its own menu instead: pause_menu_open
   returns before pause_menu_begin, and the pause frame calls
   sparring_menu_frame (0x2928c0) in place of the page update. Its rows 0 to 8
   (CONTINUE first, CHARACTER SELECT and QUIT last) are hardcoded in its
   navigation (0x292730), input (0x292050) and both draws (0x2905f0 actions,
   0x28fc50 rows, reached by tail jump from 0x291900), so the runner's rows
   stay as rows 9 and 10 in guest memory, navigated and drawn between
   CHARACTER SELECT (row 7) and QUIT (row 8). To fit all eleven rows above
   the footer, the header, left rows and idle value boxes shift up by
   SPARRING_ROW_SHIFT while either runner row is present. The frame's answer
   closes the pause: 1 continue, 2 character select, 3 quit. */
enum {
    PAUSE_BEGIN = 0xdb2f0u,
    PAUSE_UPDATE = 0xdb400u,
    PAUSE_CLOSE = 0xdb280u,
    PAUSE_OPEN = 0xdbb50u,
    PAUSE_DRAW = 0xb9900u,
    PAUSE_HELP_LINE = 0xb7840u,
    PAUSE_HUD = 0xba120u,
    UI_TEXT = 0xb20b0u,            /* ui_draw_text(desc, continuation) */
    UI_SPRITE = 0xb1060u,          /* ui_draw_sprite(desc) */
    UI_SPRITE_PACKED = 0x75a50u,   /* ui_sprite_draw_packed(pair) */
    UI_RECT = 0xb13a0u,            /* ui_draw_rect(desc, type, viewport) */

    PAUSE_STATE = 0x008a6189u,     /* its state */
    PAUSE_POSITION = 0x008a618bu,  /* the selected list position */
    PAUSE_COUNT = 0x008a6196u,     /* u8: the list's length */
    PAUSE_LIST = 0x008a6198u,      /* the list of ids, one byte each */
    PAUSE_CONTINUE = 0x008a61acu,  /* set: the next update closes the menu */
    PAUSE_OPEN_FLAG = 0x0087ae02u,
    PAUSE_PLAYER = 0x00878390u,    /* u8: who paused */
    PLAYER_PAD = 0x008a56c0u,      /* u8 per player: the pad the pause menu reads */
    PLAYER_COLOURS = 0x006e1a74u,
    PLAYER_COLOURS_ALT = 0x006e1a84u,
    PAD_STATE = 0x00a94a70u,       /* u32 per pad, 0x30 bytes apart: held */
    PAD_PRESSED = 0x00a94a78u,     /* pressed this frame */
    PAD_REPEAT = 0x00a94a80u,      /* pressed, or a held direction repeating (0x14 frames in, then every 5) */
    PAD_STRIDE = 0x30u,

    SCREEN_WIDTH = 0x008783b8u,    /* u16 */

    SPARRING_FRAME = 0x002928c0u,
    SPARRING_HUD = 0x00291900u,    /* sparring_hud_update: tail-jumps to the actions or rows draw */
    SPARRING_PLATE = 0x0028ec10u,  /* cdecl (x, y, width, state) */
    SPARRING_INPUT_DRAW = 0x002903b0u, /* command_list_draw_input */
    SPARRING_ROWS_FLAG = 0x00eb8681u, /* u8: 0 draws the actions (0x2905f0), else the rows (0x28fc50) */
    BATTLE_MODE = 0x0087cfa0u,     /* u8: 9 and 10 are Sparring */
    TAG_MATCH = 0x0087d49du,       /* u8: the actions draw leaves out row 4 */
    SPARRING_PAD = 0x00eb8656u,    /* u8: the one pad its menu reads */
    SPARRING_ROW = 0x00eb865cu,
    SPARRING_CLOSING = 0x00eb865au, /* set: the toggle starts closing */
    SPARRING_POPUP = 0x00eb866au,  /* depth of a row's open popup, 0 in the list */
    SPARRING_PROMPT = 0x00eb866bu, /* 0: its draws add the row's help line */
    SPARRING_OPEN = 0x00eb8672u,
    SPARRING_COMMANDS = 0x00eb8673u, /* the command list drawn in its place */
    SPARRING_INPUT_X = 0x00eb85d0u, /* u16: command_list_draw_input origin (1/16 px) */
    SPARRING_INPUT_Y = 0x00eb85d2u,
    HUD_TEXT_SCALE = 0x003c2d6cu,  /* 0.9 */
    SPARRING_BEFORE_EXTRAS = 7u,   /* CHARACTER SELECT */
    SPARRING_LAST = 8u,            /* QUIT */
    SPARRING_PHOTO_ROW = 9u,
    SPARRING_QUICK_ROW = 10u,
    SPARRING_LEFT_X = 0x2a,
    SPARRING_LEFT_WIDTH = 0xe0,
    SPARRING_TEXT_X = 0x1060,      /* (0x2a + 0xdc) << 4 */
    SPARRING_ROW_Y = 100,
    SPARRING_ROW_STEP = 30,
    SPARRING_ROW_SHIFT = -36,      /* moves header and rows up so 11 rows clear PRESS START (y 397) */
    SPARRING_HEADER_SPRITE_ACTIONS = 0x01a2003fu,
    SPARRING_HEADER_SPRITE_ROWS = 0x01a20040u,
    SPARRING_HEADER_Y = 0x31,
    SPARRING_HEADER_STRIP_X = 0x2a0,
    SPARRING_HEADER_STRIP_Y = 0x2b0,
    SPARRING_HEADER_STRIP_W = 0x27c0,
    SPARRING_HEADER_STRIP_H = 0x280,
    SPARRING_SUBTITLE_X = 0x1390,
    SPARRING_SUBTITLE_Y = 0x430,
    SPARRING_SUBTITLE_FLAGS = 0x11019100u,
    SPARRING_VALUE_X = 0x112,
    SPARRING_VALUE_WIDTH = 0xf4,
    SPARRING_VALUE_TEXT_X = 0x1180,
    SPARRING_INPUT_VALUE_X = 0x1160,

    PHOTO_ID = 0x0du,
    QUICK_ID = 0x0eu,
    LIST_MAX = 14u,
    ROW_Y = 0x1a0,                 /* 1/16 px per row */
    ROW_TEXT_Y = 0xae0,
    ROW_BAR_Y = 0xa90,
    BAR_X = 0xf30,
    TEXT_FLAGS = 0x10029101u,
    TEXT_WIDTH = 0xdc,
    TITLE_FLAGS = 0x10011100u,
    TITLE_WIDTH = TEXT_WIDTH,   /* the game's 100 would squeeze a longer header */
    DESCRIPTION_WIDTH = 680,    /* 720 px less a 20 px margin each side: a longer line is squeezed */
    BAR_SPRITE = 0x1018du,
    BAR_SPRITE_ALT = 0x1018eu,
    BAR_FLAGS = 0x10000004u,
    TITLE_BAR_FLAGS = 0x10000005u,
    TITLE_BAR_FLAGS_ALT = 0x10500005u,
    BTN_UP = 0x10001u,             /* d-pad or stick up */
    BTN_DOWN = 0x20002u,           /* d-pad or stick down */
    BTN_CONFIRM = 0x100u,          /* A */
    BTN_CONFIRM_ANY = 0x110u,      /* A or Start */
    BTN_BACK = 0x220u,             /* B or Back */
    BTN_CLOSE = 0x230u,            /* Start, B or Back */
    SOUND_MOVE = 0x23,
    SOUND_CONFIRM = 0x24,
    SOUND_BACK = 0x29,
};

/* The pause menu's two text and sprite descriptors, as its draw builds them.
   Text: 0x20 type/font, +4 the string, +8/+0xa where it draws, +0xc colour,
   +0x10 flags (a byte of them the anchor), +0x14 a width, +0x18 scales.
   Sprite: 0x20 type/mode, +4 the sprite id, +0xc/+0xe where, +0x10 flags,
   +0x14 scales, +0x1c colour. */
typedef struct FightText {
    uint16_t type, font;
    uint32_t text;
    int16_t x, y;
    uint32_t colour;
    uint32_t flags;
    uint16_t width;
    uint8_t indent, height;
    float scale_x, scale_y;
} FightText;
typedef struct FightSprite {
    uint16_t type, mode;
    uint32_t id;
    uint32_t unused;
    int16_t x, y;
    uint32_t flags;
    float scale_x, scale_y;
    uint32_t colour;
} FightSprite;
_Static_assert(sizeof (FightText) == 0x20u, "the pause menu's text descriptor");
_Static_assert(sizeof (FightSprite) == 0x20u, "the pause menu's sprite descriptor");

extern void sub_000DB2F0(void);
extern void sub_000DB400(void);
extern void sub_000DB280(void);
extern void sub_000DBB50(void);
extern void sub_0006BAA0(void);
extern void sub_000B9900(void);
extern void sub_000B7840(void);
extern void sub_000BA120(void);
extern void sub_000FE450(void);
extern void sub_000B20B0(void);
extern void sub_000B1060(void);
extern void sub_00075A50(void);
extern void sub_000B13A0(void);
extern void sub_00134550(void);
extern void sub_000212E0(void);
extern void sub_002928C0(void);
extern void sub_00291CB0(void);
extern void sub_00291900(void);
extern void sub_0028EC10(void);
extern void sub_002903B0(void);
extern void sub_000AB4E0(void);
extern void sub_000AB460(void);
extern void sub_000A0AE0(void);

/* The labels per game language (Japanese reads English). */
static const recomp_utf16 *const PHOTO_LABEL[6] = {
    u"PHOTO MODE", u"PHOTO MODE", u"MODE PHOTO", u"FOTOMODUS",
    u"MODALIT\u00c0 FOTO", u"MODO FOTO",
};
static const recomp_utf16 *const QUICK_LABEL[6] = {
    u"QUICK SETTINGS", u"QUICK SETTINGS", u"R\u00c9GLAGES RAPIDES", u"SCHNELLE EINSTELL.",
    u"IMPOSTAZIONI RAPIDE", u"AJUSTES R\u00c1PIDOS",
};
static const recomp_utf16 *const PHOTO_HELP[6] = {
    u"Take the camera, freeze the scene and hide the HUD.",
    u"Take the camera, freeze the scene and hide the HUD.",
    u"Prendre la cam\u00e9ra, figer la sc\u00e8ne et masquer l'affichage.",
    u"Die Kamera \u00fcbernehmen, die Szene einfrieren und das HUD ausblenden.",
    u"Prendi la telecamera, blocca la scena e nascondi l'HUD.",
    u"Toma la c\u00e1mara, congela la escena y oculta el HUD.",
};
static const recomp_utf16 *const QUICK_HELP[6] = {
    u"Change display, graphics, audio and HUD settings while paused.",
    u"Change display, graphics, audio and HUD settings while paused.",
    u"Modifier l'affichage, les graphismes, l'audio et l'interface en pause.",
    u"Anzeige, Grafik, Audio und HUD w\u00e4hrend der Pause \u00e4ndern.",
    u"Cambia schermo, grafica, audio e HUD in pausa.",
    u"Cambia pantalla, gr\u00e1ficos, audio y HUD en pausa.",
};

static RecompFightMenuHost host;
static uint32_t list;          /* guest copy of the game's list, then the two ids */
static uint32_t text;          /* guest text descriptor */
static uint32_t sprite;        /* two guest bar descriptors */
static unsigned base;          /* the game's own entry count */
static int photo_position, quick_position, quit_position;
static uint8_t last_entry;     /* the game's last id, moved below the runner's */
static uint32_t quit_text;     /* the game's label for that row, as its draw passed it */
static bool drawing;           /* inside the game's pause menu draw */
static bool sparring_drawing;  /* inside Sparring's menu draw (0x291900) */
static bool photo_pending;     /* PHOTO MODE chosen; the close takes it up */
static uint32_t photo_port;    /* the pad of whoever chose it */

static void set_u8(uint32_t address, uint8_t v) { *recomp_memory(address, 1u) = v; }
static void set_u32(uint32_t address, uint32_t v) { *recomp_memory_u32(address) = v; }

static unsigned game_language(void)
{
    return kernel_call_lifted(sub_000212E0, NULL, 0u) & 0xffu;
}

/* game_sfx_play_ex (0xfe450) takes the id and a second value it passes to the
   voice; the pause menu's own sounds pass 0 (EBX, zeroed at 0xdb416), as
   game_sfx_play (0xfed70) does. Leaving it out played whatever the stack held,
   about 13 dB louder than the game's menu sounds. */
void recomp_fight_menu_sound(unsigned id)
{
    const uint32_t arguments[2] = {id, 0u};
    kernel_call_lifted(sub_000FE450, arguments, 2u);
}

static bool sparring(void)
{
    const uint8_t mode = *recomp_memory(BATTLE_MODE, 1u);
    return mode == 9u || mode == 10u;
}

/* The one pad the menu reads: whoever paused, or Sparring's own. */
static unsigned menu_pad(void)
{
    if (sparring()) return *recomp_memory(SPARRING_PAD, 1u);
    return *recomp_memory(PLAYER_PAD + *recomp_memory(PAUSE_PLAYER, 1u), 1u);
}

/* The buttons pressed this frame on the pad of whoever paused, which is the
   only pad pause_menu_page_update reads (in Sparring, its menu's pad). The game's list takes fresh presses
   (0xa94a78); this takes the pad's repeat word (0xa94a80), which holds those
   same presses and, for a held direction, a repeat, so a page can step a value
   by holding. As the game does, it drops the stick's bits 16 to 19 unless the
   stick is held (0xa94a70 bits 16 to 19), and then drops the d-pad's 0 to 3. */
uint32_t recomp_fight_menu_buttons(void)
{
    const unsigned pad = menu_pad();
    if (pad > 3u) return 0u;
    const uint32_t pressed = *recomp_memory_u32(PAD_REPEAT + PAD_STRIDE * pad);
    return (*recomp_memory_u32(PAD_STATE + PAD_STRIDE * pad) & 0xf0000u) == 0u ? pressed & 0xfff0ffffu
                                                                               : pressed & 0xfffffff0u;
}

/* ---- The entries ------------------------------------------------------ */

/* Appends the runner's ids to the list the game just built. */
static void reset_extensions(void)
{
    base = 0u;
    photo_position = quick_position = quit_position = -1;
    photo_pending = false;
}

/* The guest list: the game's own entries, PHOTO MODE while the free camera
   can fly, QUICK SETTINGS, then the game's last entry. Rebuilt when the
   camera setting changes. */
static bool photo_wanted(void) { return host.photo_available != NULL && host.photo_available(); }
static bool quick_wanted(void)
{
    return host.quick_open != NULL && (host.quick_available == NULL || host.quick_available());
}

/* The game's last entry sits below the runner's rows. */
static bool moved(void) { return base != 0u && quit_position > (int)base - 1; }

static void layout_list(void)
{
    unsigned length = base - 1u;
    photo_position = quick_position = -1;
    if (photo_wanted()) {
        photo_position = (int)length;
        set_u8(list + length++, PHOTO_ID);
    }
    if (quick_wanted()) {
        quick_position = (int)length;
        set_u8(list + length++, QUICK_ID);
    }
    quit_position = (int)length;
    set_u8(list + length++, last_entry);
    set_u8(list + length, 0xffu);
    set_u32(PAUSE_LIST, list);
    set_u8(PAUSE_COUNT, (uint8_t)length);
}

static void extend_list(void)
{
    if (host.quick_close != NULL) host.quick_close();
    if (!photo_wanted() && !quick_wanted()) {
        reset_extensions();
        return;
    }
    /* Online there is no pause: leave the game's list as it is. */
    if ((kernel_call_lifted(sub_00134550, NULL, 0u) & 0xffu) != 0u) {
        reset_extensions();
        return;
    }
    if (*recomp_memory_u32(PAUSE_LIST) == list) return; /* already extended */
    reset_extensions();
    const unsigned count = *recomp_memory(PAUSE_COUNT, 1u);
    if (count == 0u || count > LIST_MAX - 2u) return;
    const uint32_t source = *recomp_memory_u32(PAUSE_LIST);
    const uint8_t *entries = recomp_memory(source, count + 1u);
    for (unsigned i = 0u; i < count; ++i) set_u8(list + i, entries[i]);
    base = count;
    last_entry = entries[count - 1u];
    layout_list();
}

/* PC settings turn the free camera on and off while the menu is up: add or
   drop PHOTO MODE, and keep the cursor on the entry it was on. */
static void sync_list(void)
{
    if (base == 0u || photo_wanted() == (photo_position >= 0)) return;
    const unsigned position = *recomp_memory(PAUSE_POSITION, 1u);
    const uint8_t was = *recomp_memory(list + position, 1u);
    layout_list();
    const unsigned length = *recomp_memory(PAUSE_COUNT, 1u);
    unsigned at = position < length ? position : length - 1u;
    for (unsigned i = 0u; i < length; ++i)
        if (*recomp_memory(list + i, 1u) == was) at = i;
    set_u8(PAUSE_POSITION, (uint8_t)at);
}

static void menu_begin(void)
{
    sub_000DB2F0();
    extend_list();
}

/* pause_menu_open tail-jumps into 0xdb2f0, past the lookup, so the list is
   extended again after it: the jump's list is the game's own. */
static void menu_open(void)
{
    sub_000DBB50();
    extend_list();
}

/* The entry a position stands for, or -1. */
static int entry_at(unsigned position)
{
    if (photo_position >= 0 && (int)position == photo_position) return PHOTO_ID;
    if (quick_position >= 0 && (int)position == quick_position) return QUICK_ID;
    return -1;
}

/* Acts on PHOTO MODE or QUICK SETTINGS; returns true when PHOTO MODE was chosen. */
static bool choose_entry(int entry)
{
    if (entry == PHOTO_ID) {
        recomp_fight_menu_sound(SOUND_CONFIRM);
        photo_pending = true;
        photo_port = menu_pad();
        fprintf(stderr, "recomp fight menu: PHOTO MODE\n");
        return true;
    }
    if (host.quick_open()) {
        recomp_fight_menu_sound(SOUND_CONFIRM);
        fprintf(stderr, "recomp fight menu: QUICK SETTINGS\n");
    }
    return false;
}

static void act_on_confirm(void)
{
    if (*recomp_memory(PAUSE_STATE, 1u) != 0u) return;
    const unsigned position = *recomp_memory(PAUSE_POSITION, 1u);
    const int entry = entry_at(position);
    if (entry < 0) return;
    if ((recomp_fight_menu_buttons() & BTN_CONFIRM_ANY) == 0u) return;
    if (choose_entry(entry))
        set_u32(PAUSE_CONTINUE, 1u); /* as CONTINUE: the next update returns it and the menu closes */
}

/* The page is up and owns the pause menu's update and draw. */
static bool quick_page_active(void)
{
    return host.quick_active != NULL && host.quick_active();
}

static void menu_update(void)
{
    if (quick_page_active()) {
        host.quick_input();
        if (!quick_page_active()) sync_list(); /* the page may have turned the camera on or off */
        /* Keep the game's own page update alive behind the page: the pause
           menu's frame expects its turn. It reads no input this frame, since
           the page owns the pad. Calling it consumes the return address, as
           it does for the game. */
        uint32_t pressed[4];
        for (unsigned pad = 0u; pad < 4u; ++pad) {
            pressed[pad] = *recomp_memory_u32(PAD_PRESSED + PAD_STRIDE * pad);
            *recomp_memory_u32(PAD_PRESSED + PAD_STRIDE * pad) = 0u;
        }
        sub_000DB400();
        const uint32_t result = recomp_runtime.registers.eax;
        for (unsigned pad = 0u; pad < 4u; ++pad)
            *recomp_memory_u32(PAD_PRESSED + PAD_STRIDE * pad) = pressed[pad];
        recomp_runtime.registers.eax = result;
        return;
    }
    sync_list();
    act_on_confirm();
    sub_000DB400();
    /* Its caller reads EAX, so the original update's answer must stand. */
}

static void menu_close(void)
{
    sub_000DB280();
    if (host.quick_close != NULL) host.quick_close();
    if (!photo_pending) return;
    photo_pending = false;
    if (host.photo_enter != NULL) host.photo_enter(photo_port);
}

/* ---- Drawing ---------------------------------------------------------- */

/* One pair of the pause menu's plate sprites, scaled to width, at x/y. */
static void plate(int x, int y, int width, uint32_t first, uint32_t second, uint32_t first_flags, uint32_t second_flags)
{
    const uint32_t scale = *recomp_memory_u32(0x003c1a44u);
    const float stretch = (float)width / (float)0xE70;
    for (unsigned i = 0u; i < 2u; ++i) {
        FightSprite bar;
        memset(&bar, 0, sizeof bar);
        bar.type = 0x20u;
        bar.mode = 0x101u;
        bar.id = i == 0u ? BAR_SPRITE : BAR_SPRITE_ALT;
        bar.x = (int16_t)x;
        bar.y = (int16_t)y;
        bar.flags = i == 0u ? first_flags : second_flags;
        bar.scale_x = stretch;
        memcpy(&bar.scale_y, &scale, 4u);
        bar.colour = i == 0u ? first : second;
        const uint32_t at = sprite + (uint32_t)i * (uint32_t)sizeof bar;
        memcpy(recomp_memory(at, sizeof bar), &bar, sizeof bar);
        const uint32_t arguments = at;
        kernel_call_lifted(sub_000B1060, &arguments, 1u);
    }
}

/* The pause menu's row plate: the player's colours on the selected row. */
void recomp_fight_menu_plate(int x, int y, int width, bool selected)
{
    const unsigned pad = menu_pad();
    uint32_t first, second;
    if (selected) {
        first = (*recomp_memory_u32(PLAYER_COLOURS + 4u * pad) & 0xffffffu) | 0xff000000u;
        second = *recomp_memory_u32(PLAYER_COLOURS_ALT + 4u * pad);
    } else {
        first = 0x80000000u;
        second = 0x808c8c8cu;
    }
    plate(x, y, width, first, second, BAR_FLAGS, BAR_FLAGS);
}

static void draw_text(uint32_t string, int x, int y, uint32_t colour, uint32_t flags, uint16_t width,
                      uint8_t indent, uint8_t height, uint32_t scale, uint32_t continuation)
{
    FightText desc;
    memset(&desc, 0, sizeof desc);
    desc.type = 0x20u;
    desc.font = 0x108u;
    desc.text = string;
    desc.x = (int16_t)x;
    desc.y = (int16_t)y;
    desc.colour = colour;
    desc.flags = flags;
    desc.width = width;
    desc.indent = indent;
    desc.height = height;
    memcpy(&desc.scale_x, &scale, 4u);
    memcpy(&desc.scale_y, &scale, 4u);
    memcpy(recomp_memory(text, sizeof desc), &desc, sizeof desc);
    const uint32_t arguments[2] = {text, continuation};
    kernel_call_lifted(sub_000B20B0, arguments, 2u);
}

/* A row of the pause menu's text, centred at x, starting at x, or ending at
   x: ui_draw_text (0xb20b0) aligns by the flags' bits 0-1, 1 centre and 2
   right, and squeezes text wider than TEXT_WIDTH to fit. */
void recomp_fight_menu_text(uint32_t string, int x, int y, bool bright, unsigned align)
{
    draw_text(string, x, y, bright ? 0xffffffffu : 0xff7f7f7fu, (TEXT_FLAGS & ~3u) | (align & 3u), TEXT_WIDTH,
              0x40u, 0x30u, *recomp_memory_u32(0x003c1a44u), 0u);
}

/* The PAUSED header's plate and its title, left-aligned 0xb0 in and 0x40
   below the plate's top, as 0xb9900 draws them. */
void recomp_fight_menu_title(int x, int y, int width, uint32_t string)
{
    plate(x, y, width, 0xff1a1a1au, 0x808c8c8cu, TITLE_BAR_FLAGS, TITLE_BAR_FLAGS_ALT);
    draw_text(string, x + 0xb0, y + 0x40, 0xffffffffu, TITLE_FLAGS, TITLE_WIDTH, 0x40u, 0x30u,
              *recomp_memory_u32(0x003c1a44u), 0u);
}

/* The pause menu's help line, in the game's own place at the bottom. */
void recomp_fight_menu_description(uint32_t string)
{
    const uint32_t flags = (((game_language() & 0xfu) | 0x100090u) << 8) | 1u;
    draw_text(string, 0x1680, 0x1aa0, 0xffffffffu, flags, DESCRIPTION_WIDTH, 0u, 0u,
              *recomp_memory_u32(0x003c1a44u), 0u);
}

/* Draws one of the runner's labels the way the pause menu draws its own. */
static void draw_row(unsigned position, uint32_t string)
{
    const int x = ((int)*recomp_memory_u16(SCREEN_WIDTH) >> 1) << 4;
    const int y = (int)position * ROW_Y;
    const bool selected = position == *recomp_memory(PAUSE_POSITION, 1u);
    recomp_fight_menu_plate(x - 0x750, y + ROW_BAR_Y, 0xE70, selected);
    recomp_fight_menu_text(string, x, y + ROW_TEXT_Y, selected, RECOMP_FIGHT_TEXT_CENTRE);
}

/* 0xb7840: the description beside the list. The game has none for the
   runner's ids and would fall back to its "reconnect the controller"
   message, so the two draw their own. */
static void menu_help_line(void)
{
    const unsigned position = *recomp_memory(PAUSE_POSITION, 1u);
    const int entry = *recomp_memory(PAUSE_STATE, 1u) == 0u ? entry_at(position) : -1;
    if (entry >= 0) {
        uint32_t string = 0u;
        const uint32_t number = entry == PHOTO_ID ? RECOMP_RUNNER_TEXT_FIGHT_PHOTO_HELP
                                                  : RECOMP_RUNNER_TEXT_FIGHT_QUICK_HELP;
        if (recomp_runner_text_lookup(number, game_language(), &string)) {
            recomp_fight_menu_description(string);
            kernel_return_caller_cleanup(0u);
            return;
        }
    }
    /* The game picks its description by row: QUIT's is its own last row. */
    if (moved() && *recomp_memory(PAUSE_STATE, 1u) == 0u && (int)position == quit_position)
        *recomp_memory_u32(recomp_runtime.registers.esp + 4u) = base - 1u;
    sub_000B7840();
}

static void draw_entries(void)
{
    if (base == 0u) return; /* the game's list only */
    const unsigned language = game_language();
    uint32_t string = 0u;
    if (photo_position >= 0 && recomp_runner_text_lookup(RECOMP_RUNNER_TEXT_FIGHT_PHOTO, language, &string))
        draw_row((unsigned)photo_position, string);
    if (quick_position >= 0 && recomp_runner_text_lookup(RECOMP_RUNNER_TEXT_FIGHT_QUICK, language, &string))
        draw_row((unsigned)quick_position, string);
    if (moved() && quit_text != 0u) draw_row((unsigned)quit_position, quit_text);
}

/* The game's last row is held back while it draws: it now sits below the
   runner's rows, and draw_entries draws it there. */
static bool held_back(int y, int row_y)
{
    return moved() && y == (int)(base - 1u) * ROW_Y + row_y;
}

static int sparring_remap_text_y(const FightText *desc);

static void text_draw(void)
{
    const uint32_t addr = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (drawing) {
        FightText desc;
        memcpy(&desc, recomp_memory(addr, sizeof desc), sizeof desc);
        if (desc.flags == TEXT_FLAGS && held_back(desc.y, ROW_TEXT_Y)) {
            quit_text = desc.text;
            kernel_return_caller_cleanup(0u);
            return;
        }
    } else if (sparring_drawing) {
        FightText desc;
        memcpy(&desc, recomp_memory(addr, sizeof desc), sizeof desc);
        const int16_t new_y = (int16_t)sparring_remap_text_y(&desc);
        if (new_y != desc.y) {
            const int16_t old_y = desc.y;
            memcpy(recomp_memory(addr + offsetof(FightText, y), sizeof new_y), &new_y, sizeof new_y);
            sub_000B20B0();
            memcpy(recomp_memory(addr + offsetof(FightText, y), sizeof old_y), &old_y, sizeof old_y);
            return;
        }
    }
    sub_000B20B0();
}

static void sprite_draw(void)
{
    if (drawing) {
        FightSprite bar;
        memcpy(&bar, recomp_memory(*recomp_memory_u32(recomp_runtime.registers.esp + 4u), sizeof bar), sizeof bar);
        if ((bar.id == BAR_SPRITE || bar.id == BAR_SPRITE_ALT) && bar.x == BAR_X && held_back(bar.y, ROW_BAR_Y)) {
            kernel_return_caller_cleanup(0u);
            return;
        }
    }
    sub_000B1060();
}

static void menu_draw(void)
{
    if (quick_page_active()) {
        /* The page replaces the pause menu's own labels; the game's draw is
           skipped, as the page draws its own text. */
        kernel_call_lifted(sub_0006BAA0, NULL, 0u); /* ui_draw_state_reset, as 0xb9900 starts */
        host.quick_draw();
        kernel_return_caller_cleanup(0u);
        return;
    }
    quit_text = 0u;
    drawing = true;
    sub_000B9900();
    drawing = false;
    draw_entries();
}

/* 0xba120, fight_hud_draw: the fight's life bars, portraits, timer and stage
   banner. fight_screen_update (0x97c90) draws it apart from the pause menu,
   so leaving it out hides the HUD without touching the page. */
static void menu_hud(void)
{
    if (quick_page_active()) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_000BA120();
}

/* ---- Sparring ---------------------------------------------------------- */

static unsigned sparring_extras(void) { return (unsigned)photo_wanted() + (unsigned)quick_wanted(); }

static unsigned sparring_first_extra(void) { return photo_wanted() ? SPARRING_PHOTO_ROW : SPARRING_QUICK_ROW; }
static unsigned sparring_last_extra(void) { return quick_wanted() ? SPARRING_QUICK_ROW : SPARRING_PHOTO_ROW; }

static unsigned sparring_quit_slot(void)
{
    const bool actions = *recomp_memory(SPARRING_ROWS_FLAG, 1u) == 0u;
    return SPARRING_LAST - (unsigned)(actions && *recomp_memory(TAG_MATCH, 1u) != 0u);
}

static int sparring_slot_y(unsigned slot)
{
    return SPARRING_ROW_Y + SPARRING_ROW_SHIFT + (int)slot * SPARRING_ROW_STEP;
}

static int sparring_remap_plate_y(int x, int y, int width)
{
    if (x == SPARRING_LEFT_X && width == SPARRING_LEFT_WIDTH && y >= SPARRING_ROW_Y &&
        (y - SPARRING_ROW_Y) % SPARRING_ROW_STEP == 0) {
        const unsigned quit_slot = sparring_quit_slot();
        const int slot = (y - SPARRING_ROW_Y) / SPARRING_ROW_STEP;
        if (slot <= (int)quit_slot) {
            const unsigned to = (unsigned)slot == quit_slot ? (unsigned)slot + sparring_extras() : (unsigned)slot;
            return sparring_slot_y(to);
        }
    }
    if (*recomp_memory(SPARRING_POPUP, 1u) == 0u && x == SPARRING_VALUE_X && width == SPARRING_VALUE_WIDTH &&
        (y == 0x82 || y == 0xa0 || y == 0xbe))
        return y + SPARRING_ROW_SHIFT;
    return y;
}

static int sparring_remap_text_y(const FightText *desc)
{
    if (desc->x == SPARRING_SUBTITLE_X && desc->y == SPARRING_SUBTITLE_Y && desc->flags == SPARRING_SUBTITLE_FLAGS)
        return desc->y + SPARRING_ROW_SHIFT * 16;
    const int row_base_y = (SPARRING_ROW_Y + 6) * 16;
    const int row_step_y = SPARRING_ROW_STEP * 16;
    if (desc->x == SPARRING_TEXT_X && desc->flags == 0x30031102u && desc->y >= row_base_y &&
        (desc->y - row_base_y) % row_step_y == 0) {
        const unsigned quit_slot = sparring_quit_slot();
        const int slot = (desc->y - row_base_y) / row_step_y;
        if (slot <= (int)quit_slot) {
            const unsigned to = (unsigned)slot == quit_slot ? (unsigned)slot + sparring_extras() : (unsigned)slot;
            return (sparring_slot_y(to) + 6) * 16;
        }
    }
    if (*recomp_memory(SPARRING_POPUP, 1u) == 0u && desc->x == SPARRING_VALUE_TEXT_X && desc->flags == 0x30031100u &&
        (desc->y == 0x860 || desc->y == 0xa40 || desc->y == 0xc20))
        return desc->y + SPARRING_ROW_SHIFT * 16;
    return desc->y;
}

/* The runner's entry on a Sparring row, or -1. */
static int sparring_entry(unsigned row)
{
    if (row == SPARRING_PHOTO_ROW && photo_wanted()) return PHOTO_ID;
    if (row == SPARRING_QUICK_ROW && quick_wanted()) return QUICK_ID;
    return -1;
}

/* The list is up, with no row's popup open. */
static bool sparring_list(void)
{
    return *recomp_memory(SPARRING_OPEN, 1u) != 0u && *recomp_memory(SPARRING_POPUP, 1u) == 0u;
}

/* As CONTINUE does over two frames: the toggle (0x291cb0) marks the menu
   closing, then restores the fight's settings, closes it and answers 1. */
static uint32_t sparring_close(void)
{
    set_u8(SPARRING_CLOSING, 1u);
    kernel_call_lifted(sub_00291CB0, NULL, 0u);
    return kernel_call_lifted(sub_00291CB0, NULL, 0u) & 0xffu;
}

/* Input on the runner's rows, and the steps into them from CHARACTER SELECT
   and QUIT: its answer is the frame's. */
static uint32_t sparring_input(unsigned row, uint32_t buttons)
{
    if (row > SPARRING_LAST && (buttons & BTN_CLOSE) != 0u) { /* Start or B closes, as on its rows */
        if ((buttons & BTN_BACK) != 0u) recomp_fight_menu_sound(SOUND_BACK);
        return sparring_close();
    }
    if (row > SPARRING_LAST && (buttons & BTN_CONFIRM) != 0u)
        return choose_entry(sparring_entry(row)) ? sparring_close() : 0u;
    unsigned to = row;
    if ((buttons & BTN_UP) != 0u) {
        if (row == SPARRING_LAST) to = sparring_last_extra();
        else if (row == SPARRING_QUICK_ROW) to = photo_wanted() ? SPARRING_PHOTO_ROW : SPARRING_BEFORE_EXTRAS;
        else if (row == SPARRING_PHOTO_ROW) to = SPARRING_BEFORE_EXTRAS;
    } else if ((buttons & BTN_DOWN) != 0u) {
        if (row == SPARRING_BEFORE_EXTRAS) to = sparring_first_extra();
        else if (row == SPARRING_PHOTO_ROW) to = quick_wanted() ? SPARRING_QUICK_ROW : SPARRING_LAST;
        else if (row == SPARRING_QUICK_ROW) to = SPARRING_LAST;
    }
    if (to != row) {
        set_u8(SPARRING_ROW, (uint8_t)to);
        recomp_fight_menu_sound(SOUND_MOVE);
    }
    return 0u;
}

/* 0x2928c0. The page, while up, owns the frame in place of the game's menu
   and draws itself as the pause page does inside its update. */
static void sparring_frame(void)
{
    if (quick_page_active()) {
        host.quick_input();
        if (quick_page_active()) {
            kernel_call_lifted(sub_0006BAA0, NULL, 0u);
            host.quick_draw();
        }
        kernel_return_caller_cleanup(0u);
        return;
    }
    unsigned row = *recomp_memory(SPARRING_ROW, 1u);
    if (sparring_list()) {
        if (row == SPARRING_PHOTO_ROW && !photo_wanted()) /* the camera turned off */
            set_u8(SPARRING_ROW, (uint8_t)(row = quick_wanted() ? SPARRING_QUICK_ROW : SPARRING_LAST));
        else if (row == SPARRING_QUICK_ROW && !quick_wanted())
            set_u8(SPARRING_ROW, (uint8_t)(row = photo_wanted() ? SPARRING_PHOTO_ROW : SPARRING_LAST));
    }
    if (sparring_list() && sparring_extras() > 0u) {
        const uint32_t buttons = recomp_fight_menu_buttons();
        const bool nav_only = (buttons & (BTN_CONFIRM_ANY | BTN_CLOSE)) == 0u;
        if (row > SPARRING_LAST ||
            (nav_only && row == SPARRING_BEFORE_EXTRAS && (buttons & BTN_DOWN) != 0u) ||
            (nav_only && row == SPARRING_LAST && (buttons & BTN_UP) != 0u)) {
            kernel_return_caller_cleanup(sparring_input(row, buttons));
            return;
        }
    }
    sub_002928C0();
}

static void sparring_text(uint32_t string, int x, int y)
{
    draw_text(string, x, y, 0xffffffffu, 0x30031102u, 0xc0u, 0x40u, 0x30u,
              *recomp_memory_u32(HUD_TEXT_SCALE), 1u);
}

static void rect_draw(void)
{
    if (sparring_drawing) {
        const uint32_t addr = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
        uint16_t fields[6]; /* type, subtype, x, y, w, h */
        memcpy(fields, recomp_memory(addr, sizeof fields), sizeof fields);
        if (fields[0] == 0x14u && fields[1] == 0x104u && fields[2] == SPARRING_HEADER_STRIP_X &&
            fields[3] == SPARRING_HEADER_STRIP_Y && fields[4] == SPARRING_HEADER_STRIP_W &&
            fields[5] == SPARRING_HEADER_STRIP_H) {
            const int16_t old_y = (int16_t)fields[3];
            const int16_t new_y = (int16_t)(old_y + SPARRING_ROW_SHIFT * 16);
            memcpy(recomp_memory(addr + 6u, sizeof new_y), &new_y, sizeof new_y);
            sub_000B13A0();
            memcpy(recomp_memory(addr + 6u, sizeof old_y), &old_y, sizeof old_y);
            return;
        }
    }
    sub_000B13A0();
}

static void sprite_packed_draw(void)
{
    if (sparring_drawing) {
        const uint32_t addr = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
        uint32_t pair[2];
        memcpy(pair, recomp_memory(addr, sizeof pair), sizeof pair);
        if ((pair[0] == SPARRING_HEADER_SPRITE_ACTIONS || pair[0] == SPARRING_HEADER_SPRITE_ROWS) &&
            ((pair[1] >> 12) & 0xfffu) == SPARRING_HEADER_Y) {
            const uint32_t old_pos = pair[1];
            const uint32_t new_y = (uint32_t)(SPARRING_HEADER_Y + SPARRING_ROW_SHIFT) & 0xfffu;
            set_u32(addr + 4u, (old_pos & ~0x00fff000u) | (new_y << 12));
            sub_00075A50();
            set_u32(addr + 4u, old_pos);
            return;
        }
    }
    sub_00075A50();
}

static void sparring_plate_draw(void)
{
    if (sparring_drawing) {
        const uint32_t y_slot = recomp_runtime.registers.esp + 8u;
        const int x = (int)(int16_t)*recomp_memory_u32(recomp_runtime.registers.esp + 4u);
        const int y = (int)(int16_t)*recomp_memory_u32(y_slot);
        const int width = (int)*recomp_memory_u32(recomp_runtime.registers.esp + 12u);
        const int new_y = sparring_remap_plate_y(x, y, width);
        if (new_y != y) {
            const uint32_t old_arg = *recomp_memory_u32(y_slot);
            set_u32(y_slot, (uint32_t)(int32_t)new_y);
            sub_0028EC10();
            set_u32(y_slot, old_arg);
            return;
        }
    }
    sub_0028EC10();
}

static void sparring_input_draw(void)
{
    if (sparring_drawing && *recomp_memory(SPARRING_POPUP, 1u) == 0u) {
        uint16_t x = 0u, y = 0u;
        memcpy(&x, recomp_memory(SPARRING_INPUT_X, 2u), 2u);
        memcpy(&y, recomp_memory(SPARRING_INPUT_Y, 2u), 2u);
        if (x == SPARRING_INPUT_VALUE_X && (y == 0x850u || y == 0xa30u)) {
            const int16_t new_y = (int16_t)((int)y + SPARRING_ROW_SHIFT * 16);
            memcpy(recomp_memory(SPARRING_INPUT_Y, 2u), &new_y, 2u);
            sub_002903B0();
            memcpy(recomp_memory(SPARRING_INPUT_Y, 2u), &y, 2u);
            return;
        }
    }
    sub_002903B0();
}

/* Both draws key their help line by row, which has none for the runner's: a
   prompt value of 2 keeps it out (0 adds it, 1 also drops the button line),
   and the runner draws its own. While either extra row is present,
   sparring_drawing shifts the header, rows and idle value boxes up by
   SPARRING_ROW_SHIFT and drops QUIT below the extras so all eleven rows sit
   above PRESS START TO CONTINUE (y 397).

   sparring_hud_update (0x291900) ends in a tail jump to either draw, and the
   lifter emits that as a plain C call that skips the manual lookup, so a hook
   on the draws never runs. This hooks the caller, which the fight HUD
   (0xba120) reaches through the lookup, and draws after the game's draw. */
static void sparring_hud(void)
{
    const unsigned extras = sparring_extras();
    const int selected = sparring_list() ? sparring_entry(*recomp_memory(SPARRING_ROW, 1u)) : -1;
    const uint8_t prompt = *recomp_memory(SPARRING_PROMPT, 1u);
    const bool open = *recomp_memory(SPARRING_OPEN, 1u) != 0u;
    const bool commands = open && *recomp_memory(SPARRING_ROW, 1u) == 5u &&
                          *recomp_memory(SPARRING_POPUP, 1u) == 1u;
    sparring_drawing = open && !commands && *recomp_memory(SPARRING_POPUP, 1u) <= 2u && extras > 0u;
    if (selected >= 0) set_u8(SPARRING_PROMPT, 2u);
    sub_00291900();
    sparring_drawing = false;
    if (selected >= 0) set_u8(SPARRING_PROMPT, prompt);
    if (!open || commands || *recomp_memory(SPARRING_COMMANDS, 1u) != 0u ||
        *recomp_memory(SPARRING_POPUP, 1u) > 2u || extras == 0u)
        return;
    const uint32_t origin[2] = {0x348u, 0xd8u}, opaque = 0x3f800000u;
    kernel_call_lifted(sub_000AB4E0, origin, 2u); /* ui_draw_origin, matching Sparring's row draw */
    kernel_call_lifted(sub_000AB460, &opaque, 1u); /* ui_draw_alpha */
    const unsigned language = game_language();
    unsigned slot = sparring_quit_slot();
    for (unsigned row = SPARRING_PHOTO_ROW; row <= SPARRING_QUICK_ROW; ++row) {
        const int entry = sparring_entry(row);
        if (entry < 0) continue;
        uint32_t string = 0u;
        const int y = sparring_slot_y(slot++);
        const uint32_t plate[4] = {SPARRING_LEFT_X, (uint32_t)y, SPARRING_LEFT_WIDTH,
                                   entry == selected ? 1u : 0u};
        kernel_call_lifted(sub_0028EC10, plate, 4u);
        if (recomp_runner_text_lookup(entry == PHOTO_ID ? RECOMP_RUNNER_TEXT_FIGHT_PHOTO
                                                        : RECOMP_RUNNER_TEXT_FIGHT_QUICK, language, &string))
            sparring_text(string, SPARRING_TEXT_X, (y + 6) << 4);
    }
    uint32_t help = 0u;
    if (selected < 0 || !recomp_runner_text_lookup(selected == PHOTO_ID ? RECOMP_RUNNER_TEXT_FIGHT_PHOTO_HELP
                                                                        : RECOMP_RUNNER_TEXT_FIGHT_QUICK_HELP,
                                                    language, &help))
        return;
    recomp_fight_menu_description(help);
    const uint32_t none = 0u;
    kernel_call_lifted(sub_000A0AE0, &none, 1u); /* ui_message_clear(NULL), as its help line ends */
}

/* ---- Install ---------------------------------------------------------- */

void recomp_fight_menu_install(const RecompFightMenuHost *with)
{
    host = with != NULL ? *with : (RecompFightMenuHost){0};
    base = 0u;
    photo_position = quick_position = quit_position = -1;
    photo_pending = false;
    drawing = false;
    sparring_drawing = false;
    list = recomp_runner_alloc(LIST_MAX + 1u, 4u);
    text = recomp_runner_alloc(sizeof (FightText), 4u);
    sprite = recomp_runner_alloc(2u * sizeof (FightSprite), 4u);
    recomp_runner_text_set(RECOMP_RUNNER_TEXT_FIGHT_PHOTO, PHOTO_LABEL);
    recomp_runner_text_set(RECOMP_RUNNER_TEXT_FIGHT_QUICK, QUICK_LABEL);
    recomp_runner_text_set(RECOMP_RUNNER_TEXT_FIGHT_PHOTO_HELP, PHOTO_HELP);
    recomp_runner_text_set(RECOMP_RUNNER_TEXT_FIGHT_QUICK_HELP, QUICK_HELP);
}

void recomp_fight_menu_reopen_pause(void)
{
    if (host.photo_available == NULL) return;
    if ((kernel_call_lifted(sub_00134550, NULL, 0u) & 0xffu) != 0u) return;
    if (*recomp_memory(PAUSE_OPEN_FLAG, 1u) != 0u) return;
    /* Called from the camera build, not from a CALL: give the guest function
       its return address and restore the stack after it. */
    kernel_call_lifted(sub_000DBB50, NULL, 0u);
    extend_list();
    fprintf(stderr, "recomp fight menu: pause menu back\n");
}

RecompFunction recomp_fight_menu_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case PAUSE_BEGIN: return menu_begin;
    case PAUSE_OPEN: return menu_open;
    case PAUSE_UPDATE: return menu_update;
    case PAUSE_HELP_LINE: return menu_help_line;
    case PAUSE_CLOSE: return menu_close;
    case PAUSE_DRAW: return menu_draw;
    case PAUSE_HUD: return menu_hud;
    case UI_TEXT: return text_draw;
    case UI_SPRITE: return sprite_draw;
    case UI_SPRITE_PACKED: return sprite_packed_draw;
    case UI_RECT: return rect_draw;
    case SPARRING_FRAME: return sparring_frame;
    case SPARRING_HUD: return sparring_hud;
    case SPARRING_PLATE: return sparring_plate_draw;
    case SPARRING_INPUT_DRAW: return sparring_input_draw;
    default: return NULL;
    }
}
