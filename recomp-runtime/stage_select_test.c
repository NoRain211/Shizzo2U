/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select.h"
#include "christie.h"
#include "overlay_stage_select.h"
#include "game_hud_text.h"
#include "xbox_memory_layout.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t guest_stack[0x200];                 /* at 0xf00, the arguments at 0x1000 */
static uint8_t variant_out;                        /* at 0x3000 */
static uint8_t pad_slots[0x20];                    /* at 0x6e2264, 8 bytes per slot */
static uint8_t stage_table[0x6e2500u - 0x6e22a0u]; /* list modes, row count and entries */
static uint8_t pad_pressed[0x60];                  /* at 0x87d268, two pads */
static uint8_t stage_tag_match;                    /* at 0x87d49d */
static uint8_t game_mode;                          /* at 0x878392 */
static uint8_t stage_cursor;                       /* at 0xdf57c4 */
static uint8_t stage_confirming[2];               /* at 0xdf57ce */
static uint8_t stage_selection_random;             /* at 0xdf5812 */
static uint8_t stage_rows[32];                     /* at 0xdf5f10 */
static uint8_t kernel_page[0xa0];                  /* reserved page +0xc00 */
static uint8_t custom_entries[8u * 0x18u];         /* reserved page +0xf20 */
static unsigned stub_custom_count;
static uint8_t stub_custom_ids[8];
static bool stub_custom_tag[8];
static uint32_t stub_custom_thumb_normal[8];
static uint32_t stub_custom_thumb_wide[8];

unsigned recomp_custom_stages_count(void) { return stub_custom_count; }
uint8_t recomp_custom_stage_id(unsigned index) { return index < stub_custom_count ? stub_custom_ids[index] : 0xffu; }
bool recomp_custom_stage_tag_allowed(uint8_t id)
{
    for (unsigned i = 0u; i < stub_custom_count; ++i)
        if (stub_custom_ids[i] == id) return stub_custom_tag[i];
    return false;
}
const char *recomp_custom_stage_name(uint8_t id) { return id == 66u ? "Test Arena" : NULL; }
uint8_t recomp_custom_stage_thumbnail(uint8_t id) { return id == 66u ? 10u : 18u; }
bool recomp_custom_stage_thumb_sprites(uint8_t id, uint32_t *normal, uint32_t *wide)
{
    for (unsigned i = 0u; i < stub_custom_count; ++i) {
        if (stub_custom_ids[i] != id) continue;
        if (stub_custom_thumb_normal[i] == 0u || stub_custom_thumb_wide[i] == 0u) return false;
        if (normal != NULL) *normal = stub_custom_thumb_normal[i];
        if (wide != NULL) *wide = stub_custom_thumb_wide[i];
        return true;
    }
    return false;
}
static uint32_t white_storm_storm;                 /* at 0x6fe9d0 */
static uint32_t white_storm_live;                  /* at 0x6fe9d8 */
static uint32_t white_storm_snowman_force;         /* at 0x6ffa0c */
static uint32_t white_storm_snowman_mode;          /* at 0xe28658 */
static uint32_t online_xuid_lo = 0x11223344u;      /* at 0xf191f4 */
static uint32_t online_xuid_hi = 0x55667788u;      /* at 0xf191f8 */
static uint32_t online_player_count;               /* at 0xf099ec */
static uint32_t online_session_active_flag;        /* sub_0029F790 return */
static uint8_t stage_groups[8];                    /* at 0x693370 */
static uint8_t stage_partners[70];                 /* at 0x695978 */
static uint8_t time_attack_pool[0x16];             /* at 0x692ba4 */
static uint8_t rotation_index;                     /* at 0x8783b5 */
static uint8_t ROTATION[21] = {0, 8, 9, 10, 12, 15, 19, 21, 24, 31, 41, 48, 49, 50, 51, 52, 53, 57, 54, 55, 56};
static uint8_t tag_index, team_index, battle_mode, battle_players, opponent_index, new_course, initial_stage;
static uint32_t selected_mode;                     /* at 0xdf57b4 */
static uint8_t selected_mode_pad[0x190];             /* stage select state block at 0xdf5698 */
static uint8_t online_timer_on;                      /* at 0xdf5ce3 */
static uint8_t online_timer_team;                    /* at 0xdf5ce5 */
static uint8_t online_timer_expired;                 /* at 0xdf5ce4 */
static uint8_t stage_preview[2] = {0xffu, 0xffu};    /* at 0xdf5c67, loaded and pending ids */
static uint32_t online_timer_fallback;               /* at 0xdf5d0c */
static uint8_t online_player_map[4];                 /* at 0x8a56f4 */
static uint8_t frame_rate = 60u;                     /* at 0x87af58 */
static uint8_t online_select_flag;                 /* at 0xf252a4 */

/* The ids one stage group (0x693370) holds; Up steps through them in order. */
static const uint8_t MIYAMA_IDS[4] = {18u, 64u, 63u, 65u};

/* The 21 stage entries at 0x6e22b0, with made-up ids except where the alternates
   are: entry 4 is The Aerial Gardens (15), 8 The White Storm (0), 9 The Great
   Opera (10) and 10 the stage after it (12), as in the retail table. */
static void build_stage_entries(uint8_t *entries)
{
    for (unsigned i = 0u; i < 0x15u; ++i) memset(entries + i * 0x18u + 1u, (int)(i + 30u), 3u);
    memset(entries + 4u * 0x18u + 1u, 15, 3u);
    memset(entries + 8u * 0x18u + 1u, 0, 3u);
    memset(entries + 9u * 0x18u + 1u, 10, 3u);
    memset(entries + 10u * 0x18u + 1u, 12, 3u);
    entries[0x15u * 0x18u] = 1u;
    memset(entries + 0x15u * 0x18u + 1u, 0xff, 3u);
}

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= 0x0f00u && address + width <= 0x1100u) return &guest_stack[address - 0x0f00u];
    if (address >= 0x6e2264u && address + width <= 0x6e2264u + sizeof pad_slots) return &pad_slots[address - 0x6e2264u];
    if (address >= 0x6e22a0u && address + width <= 0x6e22a0u + sizeof stage_table)
        return &stage_table[address - 0x6e22a0u];
    if (address >= 0x87d268u && address + width <= 0x87d268u + sizeof pad_pressed) return &pad_pressed[address - 0x87d268u];
    if (address == 0x87d49du && width == 1u) return &stage_tag_match;
    if (address == 0x878392u && width == 1u) return &game_mode;
    if (address == 0xdf57c4u && width == 1u) return &stage_cursor;
    if (address >= 0xdf57ceu && address + width <= 0xdf57ceu + sizeof stage_confirming)
        return &stage_confirming[address - 0xdf57ceu];
    if (address == 0xdf5812u && width == 1u) return &stage_selection_random;
    if (address >= 0xdf5f10u && address + width <= 0xdf5f10u + sizeof stage_rows) return &stage_rows[address - 0xdf5f10u];
    if (address >= XBOX_KERNEL_DATA_BASE + 0xc00u && address + width <= XBOX_KERNEL_DATA_BASE + 0xc00u + sizeof kernel_page)
        return &kernel_page[address - XBOX_KERNEL_DATA_BASE - 0xc00u];
    if (address >= XBOX_KERNEL_DATA_BASE + 0xf20u && address + width <= XBOX_KERNEL_DATA_BASE + 0xf20u + sizeof custom_entries)
        return &custom_entries[address - XBOX_KERNEL_DATA_BASE - 0xf20u];
    if (address == 0x3000u && width == 1u) return &variant_out;
    if (address >= 0x693370u && address + width <= 0x693370u + sizeof stage_groups) return &stage_groups[address - 0x693370u];
    if (address >= 0x695978u && address + width <= 0x695978u + sizeof stage_partners)
        return &stage_partners[address - 0x695978u];
    if (address >= 0x692ba4u && address + width <= 0x692ba4u + sizeof time_attack_pool)
        return &time_attack_pool[address - 0x692ba4u];
    if (address == 0x8783a8u && width == 1u) return &battle_players;
    if (address == 0x87d3ecu && width == 1u) return &tag_index;
    if (address == 0x87d48cu && width == 1u) return &team_index;
    if (address == 0x87cfa0u && width == 1u) return &battle_mode;
    if (address == 0x8783ecu && width == 1u) return &opponent_index;
    if (address == 0x8a3924u && width == 1u) return &new_course;
    if (address == 0x8a3a16u && width == 1u) return &initial_stage;
    if (address >= 0x692bd0u && address + width <= 0x692bd0u + sizeof ROTATION)
        return &ROTATION[address - 0x692bd0u];
    if (address == 0x8783b5u && width == 1u) return &rotation_index;
    if (address == 0x6fe9d0u && width == 4u) return (uint8_t *)&white_storm_storm;
    if (address == 0x6fe9d8u && width == 4u) return (uint8_t *)&white_storm_live;
    if (address == 0x6ffa0cu && width == 4u) return (uint8_t *)&white_storm_snowman_force;
    if (address == 0xe28658u && width == 4u) return (uint8_t *)&white_storm_snowman_mode;
    if (address == 0xdf57b4u && width == 4u) return (uint8_t *)&selected_mode;
    if (address >= 0xdf5698u && address + width <= 0xdf5698u + sizeof selected_mode_pad)
        return &selected_mode_pad[address - 0xdf5698u];
    if (address == 0xdf5ce3u && width == 1u) return &online_timer_on;
    if (address == 0xdf5ce4u && width == 1u) return &online_timer_expired;
    if (address == 0xdf5ce5u && width == 1u) return &online_timer_team;
    if (address >= 0xdf5c67u && address + width <= 0xdf5c67u + sizeof stage_preview)
        return &stage_preview[address - 0xdf5c67u];
    if (address == 0xdf5d0cu && width == 4u) return (uint8_t *)&online_timer_fallback;
    if (address >= 0x8a56f4u && address + width <= 0x8a56f4u + sizeof online_player_map)
        return &online_player_map[address - 0x8a56f4u];
    if (address == 0x87af58u && width == 1u) return &frame_rate;
    if (address == 0xf252a4u && width == 1u) return &online_select_flag;
    if (address == 0xf191f4u && width == 4u) return (uint8_t *)&online_xuid_lo;
    if (address == 0xf191f8u && width == 4u) return (uint8_t *)&online_xuid_hi;
    if (address == 0xf099ecu && width == 4u) return (uint8_t *)&online_player_count;
    abort();
}
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

static uint32_t call_cdecl(uint32_t address, uint32_t a, uint32_t b)
{
    RecompFunction function = recomp_stage_select_lookup_manual(address);
    if (function == NULL) return 0xdeadu;
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1004u) = a;
    *recomp_memory_u32(0x1008u) = b;
    function();
    return recomp_runtime.registers.esp == 0x1004u ? recomp_runtime.registers.eax : 0xbeefu;
}

static RecompHudTextDrawFn name_draw;
static const char *drawn_name;
static unsigned name_sprites;
bool recomp_hud_text_add_draw(RecompHudTextDrawFn draw) { name_draw = draw; return true; }
bool recomp_hud_text_draw(const char *text, int x, int y, RecompHudTextTone tone, const RecompHudTextStyle *style)
{
    (void)x; (void)y; (void)tone; (void)style;
    drawn_name = text;
    return true;
}
void sub_00075A50(void)
{
    ++name_sprites;
    recomp_runtime.registers.esp += 4u;
}
static void draw_name_sprite(uint32_t entry, uint32_t return_address)
{
    recomp_runtime.registers.esp = 0x1000u;
    recomp_runtime.registers.edi = entry;
    *recomp_memory_u32(0x1000u) = return_address;
    recomp_stage_select_lookup_manual(0x00075a50u)();
}

/* The lifted functions the confirm and open hooks call, as the game would run them. */
static uint32_t sfx_played, commit_calls, commit_side, commit_id, commit_loader, commit_slot;
static uint32_t opened_row, open_calls, original_calls, original_slot;
static uint32_t online_slot, sent_stage, sent_count; /* 0x298f70 and 0x293f00 */
static uint32_t msg08_send_count, msg08_last_slot, msg08_last_word;
static uint8_t msg08_last_type;
static uint32_t weather_init_calls, snowman_init_calls;

static uint32_t arg(unsigned i) { return *recomp_memory_u32(recomp_runtime.registers.esp + 4u * i); }
static void ret(uint32_t eax)
{
    recomp_runtime.registers.eax = eax;
    recomp_runtime.registers.esp += 4u;
}

void sub_000FED70(void)
{
    sfx_played = arg(1u);
    ret(0u);
}
void sub_0012F360(void)
{
    ++commit_calls;
    commit_side = arg(1u);
    commit_id = arg(2u);
    commit_loader = arg(3u);
    commit_slot = arg(4u);
    ret(commit_side == 0u ? 2u : 1u);
}
void sub_001357A0(void)
{
    ++open_calls;
    opened_row = arg(1u);
    ret(0u);
}
void sub_001357F0(void)
{
    ++original_calls;
    original_slot = arg(1u);
    if (stage_cursor == 8u) { /* The White Storm row: A/Start clears, X storms. */
        const uint8_t pad = pad_slots[arg(1u) * 8u];
        const uint32_t pressed = *recomp_memory_u32(0x87d268u + pad * 0x30u);
        *recomp_memory_u32(0x6fe9d0u) = (pressed & 0x400u) != 0u ? 1u : 0u;
        ret(1u);
        return;
    }
    ret(0x77u);
}
/* online_get_local_player_slot, online_session_active, stage broadcast, and
   stage 0 weather/snowman inits. */
void sub_00298F70(void) { ret(online_slot); }
void sub_0029F790(void) { ret(online_session_active_flag); }
void sub_00293F00(void)
{
    sent_stage = arg(1u) & 0xffu;
    ++sent_count;
    ret(0u);
}
void sub_002A2BE0(void)
{
    const uint32_t buf_addr = arg(1u);
    const uint32_t slot = arg(2u);
    const uint8_t *buf = recomp_memory(buf_addr, 13u);
    msg08_last_type = buf[0];
    memcpy(&msg08_last_word, buf + 9u, 4u);
    msg08_last_slot = slot;
    ++msg08_send_count;
    ret(0u);
}
void sub_001A3EB0(void)
{
    ++weather_init_calls;
    white_storm_live = online_session_active_flag != 0u ? 0u : (white_storm_storm <= 1u ? white_storm_storm : 0u);
    ret(0u);
}
void sub_001A9720(void)
{
    ++snowman_init_calls;
    if (online_session_active_flag != 0u) {
        white_storm_snowman_mode = 0u;
        white_storm_snowman_force = 0xffffffffu;
    } else {
        white_storm_snowman_mode = white_storm_snowman_force <= 2u ? white_storm_snowman_force : 0u;
        white_storm_snowman_force = 0xffffffffu;
    }
    ret(0u);
}

static uint32_t stub_dir_up, stub_dir_down, stub_dir_left, stub_dir_right;
static uint32_t strip_input_passthrough, draw_2d_passthrough;
static uint32_t stub_online_team, stub_online_team_pick, stub_online_team_timer, stub_online_match_timer;

void sub_0011B3F0(void) { ret(stub_dir_up); }
void sub_0011B450(void) { ret(stub_dir_down); }
void sub_0011B4B0(void) { ret(stub_dir_left); }
void sub_0011B510(void) { ret(stub_dir_right); }
void sub_0012A480(void)
{
    ++strip_input_passthrough;
    recomp_runtime.registers.eax = 0u;
    recomp_runtime.registers.esp += 16u; /* ret 12 */
}
void sub_0012C880(void) { ++draw_2d_passthrough; ret(0u); }
void sub_00130CA0(void) { ret(stub_online_team); }
void sub_00130CC0(void) { ret(stub_online_team_pick); }
void sub_00130CF0(void) { ret(stub_online_team_timer); }
void sub_00293A40(void) { ret(stub_online_match_timer); }

/* Singles, Tag and Team Battle share the same rows and reverse lookups. */
static int test_stage_select(void)
{
    const char *failed = NULL;
    uint8_t *modes = &stage_table[4], *entries = &stage_table[0x10];
    modes[2] = 0x10u; modes[3] = 5u; modes[4] = 0u; modes[5] = 0x15u; /* tag: 16-20, regular: 0-20 */
    build_stage_entries(entries);
    if (call_cdecl(0x001354a0u, 2u, 0u) != 23u || stage_table[0xa] != 23u ||
        stage_rows[20] != 20u || stage_rows[21] != 0x16u || stage_rows[22] != 0x15u) failed = "regular rows";
    else if (call_cdecl(0x00135510u, 21u, 0u) != 18u || call_cdecl(0x00135510u, 3u, 1u) != 33u ||
        call_cdecl(0x00135510u, 40u, 0u) != 0xffu) failed = "row stage"; /* past the end clamps to Random */
    else if (recomp_stage_select_row_for_stage(30u) != 0u || recomp_stage_select_row_for_stage(50u) != 20u ||
        recomp_stage_select_row_for_stage(18u) != 21u || recomp_stage_select_row_for_stage(0xffu) != 0xffu)
        failed = "row for stage";
    else if (call_cdecl(0x00135410u, 21u, 0u) != XBOX_KERNEL_DATA_BASE + 0xc00u ||
        kernel_page[4] != 61u || kernel_page[5] != 0u || kernel_page[8] != 14u || kernel_page[9] != 0u ||
        kernel_page[12] != 36u || kernel_page[13] != 0u) failed = "Miyama entry";
    else if (call_cdecl(0x00135410u, 22u, 0u) != 0x6e22b0u + 0x15u * 0x18u) failed = "Random entry";
    else if (call_cdecl(0x00135410u, 9u, 0u) != XBOX_KERNEL_DATA_BASE + 0xc68u ||
        call_cdecl(0x00135410u, 10u, 0u) != 0x6e22b0u + 10u * 0x18u) failed = "Opera entry";
    if (failed != NULL) {
        fprintf(stderr, "FAIL stage select: %s\n", failed);
        return 0;
    }
    variant_out = 9;
    if (call_cdecl(0x00135580u, 18u, 0x3000u) != 21u || variant_out != 1) failed = "find Miyama";
    else if (call_cdecl(0x00135580u, 0xffu, 0x3000u) != 0u || variant_out != 0) failed = "find missing";
    for (unsigned online = 0u; online <= 1u; ++online) {
        selected_mode = online ? 0x12u : 0u;
        online_select_flag = (uint8_t)online;
        for (unsigned team = 0u; team <= 1u && !failed; ++team) {
            stage_tag_match = (uint8_t)!team;
            game_mode = team ? 8u : 5u;
            if (call_cdecl(0x001354a0u, 1u, 0u) != 23u || stage_rows[21] != 0x16u ||
                stage_rows[22] != 0x15u || recomp_stage_select_row_for_stage(18u) != 21u ||
                call_cdecl(0x00135510u, 21u, 0u) != 18u) failed = "expanded tag or team list";
            for (unsigned i = 0u; i < 21u && !failed; ++i)
                if (stage_rows[i] != i || recomp_stage_select_row_for_stage(entries[i * 0x18u + 1u]) != i)
                    failed = "expanded stage lookup";
        }
    }
    game_mode = 5u;
    stage_tag_match = 0u;
    modes[0] = 0u; modes[1] = 3u; /* list 0 stays unchanged online */
    if (failed == NULL && (call_cdecl(0x001354a0u, 0u, 0u) != 4u || stage_rows[3] != 0x15u))
        failed = "online list 0";
    selected_mode = 0u;
    online_select_flag = 0u;
    stage_tag_match = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

/* Up on the Miyama row is the only way to reach the other three variants: it
   steps 18 to 64, 63 and 65, then back to 18, sounds the row and commits the
   preview each time, and in an online select with a local side broadcasts the
   new id as a row change does; Down steps back the same way. X (27, a black
   void) does nothing there. Other rows and other presses stay the game's. */
static int test_miyama_variants(void)
{
    const char *failed = NULL;
    /* A remembered variant set before the grid opens is the one its row shows. */
    recomp_stage_select_show_stage(64u);
    call_cdecl(0x001354a0u, 2u, 0u);
    if (kernel_page[1] != 64u || kernel_page[2] != 64u || kernel_page[3] != 64u) failed = "remembered variant";
    recomp_stage_select_show_stage(3u); /* not Miyama: the row keeps its variant */
    if (failed == NULL && kernel_page[1] != 64u) failed = "other stage leaves Miyama";
    /* A remembered Aerial Gardens night or Great Opera calm, before its row's
       copy holds it, still finds the row, and the grid opens on it. */
    if (failed == NULL && (recomp_stage_select_row_for_stage(1u) != 4u ||
        recomp_stage_select_row_for_stage(11u) != 9u)) failed = "alt variant row";
    recomp_stage_select_show_stage(1u);
    call_cdecl(0x001354a0u, 2u, 0u);
    if (failed == NULL && (kernel_page[0x51] != 1u || kernel_page[1] != 64u)) failed = "remembered alt variant";
    recomp_stage_select_show_stage(11u);
    call_cdecl(0x001354a0u, 2u, 0u);
    if (failed == NULL && kernel_page[0x69] != 11u) failed = "remembered opera variant";
    recomp_stage_select_show_stage(10u);
    recomp_stage_select_show_stage(15u); /* back to day for the steps below */
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 18u;
    call_cdecl(0x001354a0u, 2u, 0u);
    stage_cursor = 21u; /* the Miyama row */
    pad_slots[3u * 8u] = 1u; /* slot 3 reads pad 1 */
    *recomp_memory_u32(0x87d268u) = 0x400u; /* pad 0 is not the one read */
    *recomp_memory_u32(0x87d298u) = 0x1u; /* pad 1's D-pad Up */
    for (unsigned i = 1u; i <= 4u; ++i) {
        const uint8_t id = MIYAMA_IDS[i % 4u];
        sfx_played = 0u;
        if (i == 4u) *recomp_memory_u32(0x87d298u) = 0x10000u; /* left-stick up */
        if (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u || kernel_page[1] != id || kernel_page[2] != id ||
            kernel_page[3] != id || sfx_played != 0x23u || commit_side != 1u || commit_id != id ||
            commit_loader != 0x1364e0u || commit_slot != 0xffffffffu) {
            failed = "Miyama up";
            break;
        }
    }
    for (unsigned i = 1u; i <= 4u && failed == NULL; ++i) {
        const uint8_t id = MIYAMA_IDS[(4u - i) % 4u]; /* 65, 63, 64, 18 */
        *recomp_memory_u32(0x87d298u) = i == 4u ? 0x20000u : 0x2u; /* D-pad Down, then left-stick down */
        if (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u || kernel_page[1] != id || commit_id != id) failed = "Miyama down";
    }
    stage_cursor = 3u;
    original_calls = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0x77u || original_calls != 1u ||
        original_slot != 3u)) failed = "other row";
    stage_cursor = 21u;
    *recomp_memory_u32(0x87d298u) = 0x400u; /* X, the game's pick of 27 */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u || original_calls != 1u))
        failed = "X";
    *recomp_memory_u32(0x87d298u) = 0x800u; /* Y, which belongs to the game's handler */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0x77u || original_calls != 2u))
        failed = "other press";
    *recomp_memory_u32(0x87d298u) = 0x1u;
    stage_confirming[1] = 1u; /* after a confirm, Up leaves the chosen id alone */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0x77u || original_calls != 3u ||
        kernel_page[1] != 18u)) failed = "confirmed";
    stage_confirming[1] = 0u;
    variant_out = 9u;
    if (failed == NULL && (call_cdecl(0x00135580u, 27u, 0x3000u) != 0u || variant_out != 0u ||
        kernel_page[1] != 18u)) failed = "find 27";
    for (unsigned i = 1u; i < 4u && failed == NULL; ++i) { /* find-stage restores the online scene's id */
        kernel_page[1] = kernel_page[2] = kernel_page[3] = 18u;
        variant_out = 9u;
        if (call_cdecl(0x00135580u, MIYAMA_IDS[i], 0x3000u) != 21u || variant_out != 1u ||
            kernel_page[1] != MIYAMA_IDS[i] || kernel_page[2] != MIYAMA_IDS[i] ||
            kernel_page[3] != MIYAMA_IDS[i]) failed = "find variant";
    }
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 63u; /* a rebuilt list keeps the pick */
    if (failed == NULL && (call_cdecl(0x001354a0u, 2u, 0u) != 23u ||
        kernel_page[1] != 63u || kernel_page[2] != 63u || kernel_page[3] != 63u)) failed = "kept variant";
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 7u;
    if (failed == NULL && (call_cdecl(0x001354a0u, 2u, 0u) != 23u ||
        kernel_page[1] != 18u || kernel_page[2] != 18u || kernel_page[3] != 18u)) failed = "reset variant";
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 65u; /* Random reads the current variant */
    if (failed == NULL && call_cdecl(0x00135510u, 21u, 0u) != 65u) failed = "Random variant";
    /* Up and Down broadcast the new id like a row change does, so a peer's
       fallback match scene follows; offline, or with no local side, they send
       nothing. */
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 18u;
    stage_cursor = 21u;
    *recomp_memory_u32(0x87d298u) = 0x1u;
    selected_mode = 0x12u;
    online_select_flag = 1u;
    online_slot = 1u;
    sent_count = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[1] != 64u || sent_count != 1u || sent_stage != 64u)) failed = "online send";
    online_slot = 0xffffffffu;
    sent_count = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[1] != 63u || sent_count != 0u)) failed = "online no side";
    online_slot = 1u;
    selected_mode = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[1] != 65u || sent_count != 0u)) failed = "offline no send";
    online_select_flag = 0u;
    online_slot = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

/* Up/Down on The Aerial Gardens and The Great Opera rows steps their stage id
   to the alternate and back. The White Storm row steps four combinations of the
   storm flag its confirm uses and the snowman: stage 0's live flags, preview
   and init force follow; the confirm keeps the chosen flags instead of the
   button's. Find-stage, which the online match scene uses, restores the peer's
   alt id. */
static int test_stage_alts(void)
{
    const char *failed = NULL;
    uint8_t *entries = &stage_table[0x10];
    uint8_t *aerial = recomp_memory(XBOX_KERNEL_DATA_BASE + 0xc50u, 0x18u);
    uint8_t *opera = recomp_memory(XBOX_KERNEL_DATA_BASE + 0xc68u, 0x18u);
    build_stage_entries(entries);
    memset(aerial + 1u, 15, 3u);
    memset(opera + 1u, 10, 3u);
    kernel_page[0x40] = 0u; /* White Storm variant: clear, no snowman */
    white_storm_storm = 9u;
    white_storm_live = 9u;
    white_storm_snowman_force = 1u;
    white_storm_snowman_mode = 9u;
    call_cdecl(0x001354a0u, 2u, 0u);
    pad_slots[3u * 8u] = 1u;
    *recomp_memory_u32(0x87d268u) = 0x400u;
    *recomp_memory_u32(0x87d298u) = 0x1u; /* D-pad Up */
    stage_cursor = 4u; /* The Aerial Gardens */
    if (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u || aerial[1] != 1u ||
        aerial[2] != 1u || aerial[3] != 1u ||
        commit_id != 1u || sfx_played != 0x23u) failed = "Aerial up";
    call_cdecl(0x001354a0u, 2u, 0u); /* a rebuilt list keeps the alt */
    if (failed == NULL && aerial[1] != 1u) failed = "kept Aerial alt";
    *recomp_memory_u32(0x87d298u) = 0x2u; /* D-pad Down */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        aerial[1] != 15u || commit_id != 15u)) failed = "Aerial down";
    stage_cursor = 9u; /* The Great Opera */
    *recomp_memory_u32(0x87d298u) = 0x1u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        opera[1] != 11u || opera[2] != 11u ||
        opera[3] != 11u || commit_id != 11u)) failed = "Opera up";
    if (failed == NULL && (entries[9u * 0x18u + 1u] != 10u ||
        entries[9u * 0x18u + 2u] != 10u || entries[9u * 0x18u + 3u] != 10u ||
        entries[4u * 0x18u + 1u] != 15u || entries[4u * 0x18u + 2u] != 15u ||
        entries[4u * 0x18u + 3u] != 15u)) failed = "retail ids kept";
    call_cdecl(0x001354a0u, 2u, 0u); /* a rebuilt list keeps the alt */
    if (failed == NULL && opera[1] != 11u) failed = "kept Opera alt";
    *recomp_memory_u32(0x87d298u) = 0x2u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        opera[1] != 10u || commit_id != 10u)) failed = "Opera down";
    stage_cursor = 8u; /* The White Storm */
    *recomp_memory_u32(0x87d298u) = 0x1u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        entries[8u * 0x18u + 1u] != 0u || kernel_page[0x40] != 1u ||
        white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_force != 0xffffffffu || white_storm_snowman_mode != 0u ||
        commit_id != 0u)) failed = "Storm flag up";
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 2u || white_storm_storm != 0u || white_storm_live != 0u ||
        white_storm_snowman_force != 0xffffffffu || white_storm_snowman_mode != 1u))
        failed = "Snowman up";
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 3u || white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_force != 0xffffffffu || white_storm_snowman_mode != 1u))
        failed = "Snowman storm up";
    *recomp_memory_u32(0x87d298u) = 0x2u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 2u || white_storm_storm != 0u || white_storm_live != 0u ||
        white_storm_snowman_force != 0xffffffffu || white_storm_snowman_mode != 1u))
        failed = "Snowman down";
    *recomp_memory_u32(0x87d298u) = 0x1u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 3u || white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_force != 0xffffffffu || white_storm_snowman_mode != 1u))
        failed = "Snowman storm up again";
    *recomp_memory_u32(0x87d298u) = 0x2u;
    call_cdecl(0x001357f0u, 3u, 0xdeadu); /* 3 -> 2: snowman, clear */
    *recomp_memory_u32(0x87d298u) = 0x100u; /* A: the game's confirm would clear the storm flag */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 1u ||
        kernel_page[0x40] != 2u || white_storm_storm != 0u || white_storm_live != 0u ||
        white_storm_snowman_force != 1u || white_storm_snowman_mode != 1u))
        failed = "Snowman confirm";
    *recomp_memory_u32(0x87d298u) = 0x2u; /* back to snowing, no snowman */
    call_cdecl(0x001357f0u, 3u, 0xdeadu);
    *recomp_memory_u32(0x87d298u) = 0x400u; /* X remains the game's storm pick */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 1u ||
        kernel_page[0x40] != 1u || white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_force != 0u || white_storm_snowman_mode != 0u))
        failed = "Storm X";
    *recomp_memory_u32(0x87d298u) = 0u; /* the next frame must keep X's pick */
    call_cdecl(0x001357f0u, 3u, 0xdeadu);
    if (failed == NULL && (kernel_page[0x40] != 1u || white_storm_storm != 1u ||
        white_storm_live != 1u || white_storm_snowman_force != 0u ||
        white_storm_snowman_mode != 0u)) failed = "Storm X next frame";
    white_storm_snowman_force = 1u; /* another row clears a forced snowman */
    stage_cursor = 4u;
    call_cdecl(0x001357f0u, 3u, 0xdeadu);
    if (failed == NULL && white_storm_snowman_force != 0xffffffffu) failed = "snowman force cleared";
    memset(aerial + 1u, 15, 3u);
    memset(opera + 1u, 10, 3u);
    variant_out = 9u;
    if (failed == NULL && (call_cdecl(0x00135580u, 1u, 0x3000u) != 4u || variant_out != 1u ||
        aerial[1] != 1u || aerial[2] != 1u || aerial[3] != 1u)) failed = "find Aerial night";
    variant_out = 9u;
    if (failed == NULL && (call_cdecl(0x00135580u, 11u, 0x3000u) != 9u || variant_out != 1u ||
        opera[1] != 11u || opera[2] != 11u || opera[3] != 11u)) failed = "find Opera calm";
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

/* A lookup before the grid opens (a remembered stage restored at boot) must
   see the retail rows, not the alt rows' kernel-page copies while they are
   still zero: id 0 would match The Aerial Gardens' row before The White
   Storm's, and the retail alt ids would match nothing. */
static int test_stage_entry_early(void)
{
    const char *failed = NULL;
    build_stage_entries(&stage_table[0x10]);
    memset(&kernel_page[0x40], 0, 0x40); /* nothing has filled the copies yet */
    stage_table[0xa] = 23u;
    for (unsigned row = 0u; row < 21u; ++row) stage_rows[row] = (uint8_t)row;
    stage_rows[21] = 0x16u;
    stage_rows[22] = 0x15u;
    const uint32_t aerial = call_cdecl(0x00135410u, 4u, 0u);
    const uint32_t opera = call_cdecl(0x00135410u, 9u, 0u);
    if (aerial != XBOX_KERNEL_DATA_BASE + 0xc50u || opera != XBOX_KERNEL_DATA_BASE + 0xc68u)
        failed = "early entry addresses";
    else if (*recomp_memory(aerial + 1u, 1u) != 15u || *recomp_memory(aerial + 2u, 1u) != 15u ||
        *recomp_memory(aerial + 3u, 1u) != 15u || *recomp_memory(opera + 1u, 1u) != 10u)
        failed = "early retail ids";
    variant_out = 9u;
    if (failed == NULL && (call_cdecl(0x00135580u, 0u, 0x3000u) != 8u || variant_out != 1u))
        failed = "early find White Storm";
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

/* Online Stage Select resets Aerial, Opera and White Storm to their retail
   defaults on grid build (so offline picks never leak into online sync), then
   steps all four rows identically to offline, broadcasts stage/variant updates
   to spectators via 0x293f00 / 0x2a2be0, unpacks them on spectators via
   0x135580 / 0x12f360, and applies confirmed White Storm weather and snowman
   in 0x1a3eb0 / 0x1a9720 while leaving Random online clear. */
static int test_stage_alts_online(void)
{
    const char *failed = NULL;
    uint8_t *modes = &stage_table[4], *entries = &stage_table[0x10];
    uint8_t *aerial = recomp_memory(XBOX_KERNEL_DATA_BASE + 0xc50u, 0x18u);
    uint8_t *opera = recomp_memory(XBOX_KERNEL_DATA_BASE + 0xc68u, 0x18u);
    build_stage_entries(entries);
    modes[2] = 0x10u; modes[3] = 5u; modes[4] = 0u; modes[5] = 0x15u;
    pad_slots[3u * 8u] = 1u;
    *recomp_memory_u32(0x87d268u) = 0x400u;
    selected_mode = 0x12u;
    online_select_flag = 1u;
    online_slot = 1u;
    online_player_count = 4u; /* 2 fighters + 2 spectators (slots 2 and 3) */

    /* Offline picks are reset when building an online grid. */
    memset(aerial + 1u, 1, 3u);
    memset(opera + 1u, 11, 3u);
    kernel_page[0x40] = 3u;
    kernel_page[0x41] = 1u;
    call_cdecl(0x001354a0u, 2u, 0u);
    if (aerial[1] != 15u || opera[1] != 10u || kernel_page[0x40] != 0u || kernel_page[0x41] != 0u)
        failed = "online rows reset";

    /* Aerial Gardens and Great Opera step online and broadcast their alt IDs. */
    *recomp_memory_u32(0x87d298u) = 0x1u; /* Up */
    sent_count = 0u;
    stage_cursor = 4u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        aerial[1] != 1u || commit_id != 1u || sent_count != 1u || sent_stage != 1u))
        failed = "online Aerial up";
    stage_cursor = 9u;
    *recomp_memory_u32(0x87d298u) = 0x2u; /* Down */
    sent_count = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        opera[1] != 11u || commit_id != 11u || sent_count != 1u || sent_stage != 11u))
        failed = "online Opera down";

    /* White Storm steps online, previews live, packs variant in msg08 subtype 0xc. */
    stage_cursor = 8u;
    kernel_page[0x40] = 0u;
    white_storm_storm = 0u;
    white_storm_live = 0u;
    white_storm_snowman_force = 0xffffffffu;
    white_storm_snowman_mode = 0u;
    msg08_send_count = 0u;
    *recomp_memory_u32(0x87d298u) = 0x1u; /* 0 -> 1 (Snowing) */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 1u || white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_mode != 0u || msg08_send_count != 2u || msg08_last_type != 0x0cu ||
        msg08_last_word != 0x100u || msg08_last_slot != 3u))
        failed = "online White Storm up 1";
    msg08_send_count = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 2u || white_storm_storm != 0u || white_storm_live != 0u ||
        white_storm_snowman_mode != 1u || msg08_send_count != 2u || msg08_last_word != 0x200u))
        failed = "online White Storm up 2";
    msg08_send_count = 0u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 0u ||
        kernel_page[0x40] != 3u || white_storm_storm != 1u || white_storm_live != 1u ||
        white_storm_snowman_mode != 1u || msg08_send_count != 2u || msg08_last_word != 0x300u))
        failed = "online White Storm up 3";

    /* Confirming White Storm online marks online-active and sets snowman force. */
    *recomp_memory_u32(0x87d298u) = 0x100u; /* A */
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 1u ||
        kernel_page[0x40] != 3u || kernel_page[0x41] != 1u ||
        white_storm_storm != 1u || white_storm_snowman_force != 1u))
        failed = "online White Storm confirm";

    /* Periodic 0x293f00 broadcast packs current White Storm variant for spectators. */
    msg08_send_count = 0u;
    call_cdecl(0x00293f00u, 0u, 0u);
    if (failed == NULL && (msg08_send_count != 2u || msg08_last_word != 0x300u))
        failed = "broadcast hook White Storm";

    /* Stage 0 weather & snowman inits (0x1a3eb0 / 0x1a9720) apply confirmed online variant. */
    online_session_active_flag = 1u;
    white_storm_live = 0u;
    white_storm_snowman_mode = 0u;
    call_cdecl(0x001a3eb0u, 0u, 0u);
    if (failed == NULL && white_storm_live != 1u) failed = "online 0x1a3eb0 storm";
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1000u) = 0x001aa2a8u; /* stage00_init caller */
    *recomp_memory_u32(0x1004u) = 0u;
    recomp_stage_select_lookup_manual(0x001a9720u)();
    if (failed == NULL && white_storm_snowman_mode != 1u) failed = "online 0x1a9720 snowman";

    /* Spectator rewind calls (0x1a9f68, 0x1aa02b) keep the accepted snowman. */
    const uint32_t rewind_calls[2] = {0x001a9f68u, 0x001aa02bu};
    for (unsigned i = 0u; i < 2u && failed == NULL; ++i) {
        recomp_runtime.registers.esp = 0x1000u;
        *recomp_memory_u32(0x1000u) = rewind_calls[i];
        *recomp_memory_u32(0x1004u) = 0u;
        recomp_stage_select_lookup_manual(0x001a9720u)();
        if (white_storm_snowman_mode != 1u || kernel_page[0x40] != 3u || kernel_page[0x41] != 1u)
            failed = "spectator rewind 0x1a9720";
    }
    kernel_page[0x40] = 1u; /* accepted snowing, no snowman */
    white_storm_snowman_mode = 1u;
    if (failed == NULL) {
        recomp_runtime.registers.esp = 0x1000u;
        *recomp_memory_u32(0x1000u) = 0x001aa02bu;
        *recomp_memory_u32(0x1004u) = 0u;
        recomp_stage_select_lookup_manual(0x001a9720u)();
        if (white_storm_snowman_mode != 0u || kernel_page[0x40] != 1u || kernel_page[0x41] != 1u)
            failed = "spectator rewind no snowman";
    }

    /* Inactive online flag (e.g. Random rolling White Storm) stays clear / no snowman. */
    kernel_page[0x41] = 0u;
    call_cdecl(0x001a3eb0u, 0u, 0u);
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1000u) = 0x001aa2a8u;
    *recomp_memory_u32(0x1004u) = 0u;
    recomp_stage_select_lookup_manual(0x001a9720u)();
    if (failed == NULL && (white_storm_live != 0u || white_storm_snowman_mode != 0u))
        failed = "online inactive stays clear";

    /* Spectator find_stage unpacks 0x200 (Snowman, Clear) and preview masks to 0. */
    kernel_page[0x40] = 0u;
    kernel_page[0x41] = 0u;
    variant_out = 9u;
    if (failed == NULL && (call_cdecl(0x00135580u, 0x200u, 0x3000u) != 8u || variant_out != 1u ||
        kernel_page[0x40] != 2u || kernel_page[0x41] != 1u ||
        white_storm_storm != 0u || white_storm_live != 0u || white_storm_snowman_mode != 1u))
        failed = "spectator unpack White Storm";
    commit_id = 0x99u;
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1000u) = 0x00132570u;
    *recomp_memory_u32(0x1004u) = 1u;
    *recomp_memory_u32(0x1008u) = 0x200u;
    *recomp_memory_u32(0x100cu) = 0x001364e0u;
    *recomp_memory_u32(0x1010u) = 0xffffffffu;
    recomp_stage_select_lookup_manual(0x0012f360u)();
    if (failed == NULL && commit_id != 0u) failed = "spectator preview masks stage";

    /* X confirm on White Storm online picks Snowing (variant 1) and broadcasts it. */
    stage_cursor = 8u;
    kernel_page[0x40] = 0u;
    msg08_send_count = 0u;
    *recomp_memory_u32(0x87d298u) = 0x400u;
    if (failed == NULL && (call_cdecl(0x001357f0u, 3u, 0xdeadu) != 1u ||
        kernel_page[0x40] != 1u || kernel_page[0x41] != 1u ||
        white_storm_storm != 1u || msg08_send_count != 2u || msg08_last_word != 0x100u))
        failed = "online White Storm X";

    online_session_active_flag = 0u;
    online_player_count = 0u;
    online_slot = 0u;
    selected_mode = 0u;
    online_select_flag = 0u;
    kernel_page[0x41] = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

/* The lifted stage pickers, as the game runs them: the fill copies the pool
   and the group it sees, the draw returns a set value, and the next-stage
   pick either steps the 21-stage rotation or draws from it through 0xc4410. */
static uint32_t fill_list, fill_count, fill_group_list, drawn_value, pick_draws, pick_fixed;
static uint8_t fill_pool[0x20], fill_group_count, pick_fixed_stage;


void sub_000C7FD0(void)
{
    fill_list = arg(1u);
    fill_count = arg(2u);
    if (fill_list == XBOX_KERNEL_DATA_BASE + 0xc20u) memcpy(fill_pool, recomp_memory(fill_list, sizeof fill_pool), sizeof fill_pool);
    memcpy(&fill_group_list, stage_groups, 4u);
    fill_group_count = stage_groups[4];
    ret(0u);
}
static uint32_t draw_bound, draw_from;
void sub_000C60B0(void)
{
    rotation_index = tag_index = team_index = 0u;
    ret(0u);
}
void recomp_christie_select_opponent(void)
{
    new_course = 0u;
    ret(123u);
}
void sub_000C4410(void)
{
    draw_bound = recomp_runtime.registers.eax;
    ret(drawn_value);
}
void sub_000C7C80(void)
{
    uint8_t stage;
    if (pick_fixed) {
        stage = pick_fixed_stage;
    } else if (pick_draws) {
        recomp_runtime.registers.esp -= 4u;
        *recomp_memory_u32(recomp_runtime.registers.esp) = draw_from ? draw_from : 0x000c7e8bu;
        recomp_runtime.registers.eax = draw_from ? 5u : 21u;
        recomp_stage_select_lookup_manual(0x000c4410u)();
        if (draw_from && recomp_runtime.registers.eax >= 5u) abort();
        stage = ROTATION[recomp_runtime.registers.eax];
    } else if (battle_mode == 8u || stage_tag_match) {
        uint8_t *index = battle_mode == 8u ? &team_index : &tag_index;
        stage = 9u;
        *index = (uint8_t)((*index + 1u) % 5u);
    } else {
        stage = ROTATION[rotation_index];
        if (++rotation_index >= 21u) rotation_index = 0u;
    }
    ret(0xabcd00u | stage);
}

/* Time Attack's pool gains Miyama, with its group narrowed to the four
   variants only while the fill runs; other pools pass through. The rotation
   runs Miyama after its 21st stage, and the draw's 22nd result is Miyama, both
   on the row's current variant. Draws from other callers are left alone. */
static int test_mode_rotations(void)
{
    const char *failed = NULL;
    static const uint8_t pool[] = {48, 53, 0, 12, 52, 50, 15, 57, 19, 31, 41, 21, 8, 49, 10, 9, 56, 51, 55, 54, 0xff};
    memcpy(time_attack_pool, pool, sizeof pool);
    const uint32_t group_list = 0x693300u;
    memcpy(stage_groups, &group_list, 4u);
    stage_groups[4] = 5u;
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 63u;
    call_cdecl(0x000c7fd0u, 0x692ba4u, 8u);
    uint32_t restored;
    memcpy(&restored, stage_groups, 4u);
    if (fill_list != XBOX_KERNEL_DATA_BASE + 0xc20u || fill_count != 8u || memcmp(fill_pool, pool, 20u) != 0 ||
        fill_pool[20] != 18u || fill_pool[21] != 0xffu) failed = "time attack pool";
    else if (fill_group_list != XBOX_KERNEL_DATA_BASE + 0xc1cu || fill_group_count != 4u ||
        memcmp(&kernel_page[0x1c], MIYAMA_IDS, 4u) != 0) failed = "narrowed group";
    else if (restored != group_list || stage_groups[4] != 5u) failed = "restored group";
    else if (call_cdecl(0x000c7fd0u, 0x692b00u, 3u) != 0u || fill_list != 0x692b00u || fill_count != 3u)
        failed = "other pool";
    rotation_index = 19u;
    static const uint8_t expected[4] = {55u, 56u, 63u, 0u};
    for (unsigned i = 0u; i < 4u && failed == NULL; ++i)
        if (call_cdecl(0x000c7c80u, 0u, 0u) != expected[i]) failed = "rotation";
    if (failed == NULL && (rotation_index != 1u || kernel_page[0x18] != 0u)) failed = "rotation index";
    kernel_page[0x18] = 1u; /* a pending step the index has since left behind */
    rotation_index = 5u;
    if (failed == NULL && (call_cdecl(0x000c7c80u, 0u, 0u) != 15u || rotation_index != 6u || kernel_page[0x18] != 0u))
        failed = "stale pending";
    pick_draws = 1u;
    drawn_value = 21u;
    if (failed == NULL && (call_cdecl(0x000c7c80u, 0u, 0u) != 63u || kernel_page[0x19] != 0u)) failed = "Miyama draw";
    drawn_value = 4u;
    if (failed == NULL && call_cdecl(0x000c7c80u, 0u, 0u) != 12u) failed = "stage draw";
    pick_draws = 0u;
    *recomp_memory_u32(0x1000u) = 0x00123456u; /* a draw from elsewhere */
    recomp_runtime.registers.esp = 0x1000u;
    recomp_runtime.registers.eax = 21u;
    drawn_value = 21u;
    recomp_stage_select_lookup_manual(0x000c4410u)();
    if (failed == NULL && (recomp_runtime.registers.eax != 21u || kernel_page[0x19] != 0u)) failed = "other draw";
    const uint32_t sources[] = {0xc7ce7u, 0xc7e01u, 0xc44b0u};
    pick_draws = 1u;
    for (unsigned i = 0u; i < 3u && !failed; ++i) {
        draw_from = sources[i];
        for (drawn_value = 0u; drawn_value < 22u; ++drawn_value) {
            const uint8_t want = drawn_value == 21u ? 63u : ROTATION[drawn_value];
            if (call_cdecl(0xc7c80u, 0u, 0u) != want || draw_bound != 22u) failed = "tag draw";
        }
    }
    pick_draws = draw_from = 0u;
    stage_tag_match = 1u;
    for (unsigned i = 0u; i < 23u && !failed; ++i) {
        const uint8_t want = i == 21u ? 63u : ROTATION[i % 22u];
        battle_mode = 5u;
        if (call_cdecl(0xc7c80u, 0u, 0u) != want) failed = "tag rotation";
        battle_mode = 8u;
        if (call_cdecl(0xc7c80u, 0u, 0u) != want) failed = "team rotation";
    }
    call_cdecl(0xc60b0u, 0u, 0u);
    if (kernel_page[0x1a] || kernel_page[0x1b]) failed = "rotation reset";
    for (unsigned team = 0u; team < 2u && !failed; ++team) {
        battle_mode = team ? 7u : 4u;
        stage_tag_match = (uint8_t)!team;
        new_course = 1u;
        if (call_cdecl(0xcced0u, 0u, 0u) != 123u || fill_count != 5u ||
            memcmp(fill_pool, ROTATION, 21u) || fill_pool[21] != 18u || fill_pool[22] != 0xffu)
            failed = "five-bout course";
        fill_count = 0u;
        call_cdecl(0xcced0u, 0u, 0u);
        if (fill_count) failed = "course reshuffled";
    }
    battle_mode = 6u;
    stage_tag_match = new_course = 1u;
    call_cdecl(0xcced0u, 0u, 0u);
    if (fill_count) failed = "Survival changed";
    stage_tag_match = battle_mode = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

static uint8_t open_hook_seen_default, open_hook_return;
static uint8_t test_open_hook(uint8_t default_row)
{
    open_hook_seen_default = default_row;
    return open_hook_return;
}

static uint32_t call_preview(uint32_t from, uint32_t enable, uint32_t stage)
{
    RecompFunction function = recomp_stage_select_lookup_manual(0x0012f360u);
    if (function == NULL) return 0xdeadu;
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1000u) = from;
    *recomp_memory_u32(0x1004u) = enable;
    *recomp_memory_u32(0x1008u) = stage;
    *recomp_memory_u32(0x100cu) = 0x001364e0u;
    *recomp_memory_u32(0x1010u) = 0xffffffffu;
    function();
    return recomp_runtime.registers.esp == 0x1004u ? recomp_runtime.registers.eax : 0xbeefu;
}

/* Stage Select opens on Random in every mode (regular, offline Tag/Team,
   online Regular/Tag/Team) unless an open hook overrides it, and clears any
   stale Random-confirm flag. Preview requests for Random (0xff) are skipped so
   stage_preview_task never deadlocks, and only the online retry timeout marks
   Random confirmed, even while the other side is confirming. */
static int test_default_random(void)
{
    const char *failed = NULL;
    uint8_t *modes = &stage_table[4];
    modes[2] = 0x10u; modes[3] = 5u; modes[4] = 0u; modes[5] = 0x15u; /* tag: 16-20, regular: 0-20 */
    build_stage_entries(&stage_table[0x10]);
    const struct { uint8_t tag, mode, online; uint32_t want; const char *name; } cases[] = {
        {0u, 5u, 0u, 22u, "offline regular"},
        {1u, 5u, 0u, 22u, "offline tag"},
        {0u, 8u, 0u, 22u, "offline mode 8"},
        {0u, 5u, 1u, 22u, "online regular"},
        {1u, 5u, 1u, 22u, "online tag"},
        {0u, 8u, 1u, 22u, "online mode 8"},
    };
    recomp_stage_select_set_open_hook(NULL);
    for (unsigned i = 0u; i < sizeof cases / sizeof cases[0]; ++i) {
        stage_tag_match = cases[i].tag;
        game_mode = cases[i].mode;
        selected_mode = cases[i].online ? 0x12u : 0u;
        online_select_flag = cases[i].online;
        stage_selection_random = 1u;
        white_storm_snowman_force = 1u;
        open_calls = 0u;
        opened_row = 99u;
        if (call_cdecl(0x001357a0u, 2u, 0u) != 0u || open_calls != 1u ||
            opened_row != cases[i].want || stage_selection_random != 0u || white_storm_snowman_force != 0xffffffffu) {
            failed = cases[i].name;
            break;
        }
    }
    stage_tag_match = 0u;
    game_mode = 5u;
    selected_mode = 0u;
    online_select_flag = 0u;
    open_hook_seen_default = 0u;
    open_hook_return = 4u;
    recomp_stage_select_set_open_hook(test_open_hook);
    if (failed == NULL && (call_cdecl(0x001357a0u, 2u, 0u) != 0u ||
        open_hook_seen_default != 22u || opened_row != 4u)) failed = "open hook override";
    recomp_stage_select_set_open_hook(NULL);

    commit_calls = 0u;
    stage_confirming[0] = stage_confirming[1] = 0u;
    stage_selection_random = 0u;
    if (failed == NULL && (call_preview(0x00139790u, 1u, 0xffu) != 0u ||
        commit_calls != 0u || stage_selection_random != 0u)) failed = "enter random preview skipped";
    stage_confirming[0] = 1u;
    if (failed == NULL && (call_preview(0x00139790u, 1u, 0xffu) != 0u ||
        commit_calls != 0u || stage_selection_random != 0u)) failed = "enter random while other side confirms";
    if (failed == NULL && (call_preview(0x001331cbu, 1u, 0xffu) != 0u ||
        commit_calls != 0u || stage_selection_random != 1u)) failed = "online retry timeout random";
    stage_confirming[0] = 0u;
    stage_selection_random = 0u;
    if (failed == NULL && (call_preview(0x00139790u, 0u, 0xffu) != 2u ||
        commit_calls != 1u || commit_side != 0u)) failed = "disable preview passes through";
    if (failed == NULL && (call_preview(0x00139790u, 1u, 15u) != 1u ||
        commit_calls != 2u || commit_id != 15u || stage_selection_random != 0u)) failed = "real stage preview passes through";
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

static unsigned variant_hook_calls;
static bool variant_hook_present;
static RecompStageVariantState variant_hook_state;

static void test_variant_hook(const RecompStageVariantState *state)
{
    ++variant_hook_calls;
    variant_hook_present = state != NULL;
    if (state != NULL) variant_hook_state = *state;
    else memset(&variant_hook_state, 0, sizeof variant_hook_state);
}

/* Current-variant inspection and hook reporting across offline/online modes,
   Random, single-variant rows, White Storm X confirm and confirming state. */
static int test_variant_state_and_hook(void)
{
    const char *failed = NULL;
    uint8_t *modes = &stage_table[4], *entries = &stage_table[0x10];
    build_stage_entries(entries);
    modes[4] = 0u;
    modes[5] = 0x15u;
    selected_mode = 0u;
    online_select_flag = 0u;
    stage_confirming[0] = stage_confirming[1] = 0u;
    memset(&kernel_page[0x40], 0, 0x40); /* unseeded alt copies + variant 0 */

    /* Read-only check before alt copies are seeded must not mutate guest RAM. */
    stage_table[0xa] = 23u;
    for (unsigned r = 0u; r < 21u; ++r) stage_rows[r] = (uint8_t)r;
    stage_rows[21] = 0x16u;
    stage_rows[22] = 0x15u;
    stage_cursor = 4u; /* Aerial Gardens */
    RecompStageVariantState st;
    if (!recomp_stage_select_current_variant(&st) || st.kind != RECOMP_STAGE_VARIANT_AERIAL_GARDENS ||
        st.index != 0u || st.count != 2u || st.stage_id != 15u || kernel_page[0x51] != 0u)
        failed = "readonly unseeded aerial";

    /* Out-of-range White Storm byte clamps to 0 without writing guest RAM. */
    stage_cursor = 8u;
    kernel_page[0x40] = 9u;
    if (failed == NULL && (!recomp_stage_select_current_variant(&st) ||
        st.kind != RECOMP_STAGE_VARIANT_WHITE_STORM || st.index != 0u || st.count != 4u ||
        st.stage_id != 0u || kernel_page[0x40] != 9u))
        failed = "readonly white storm clamp";
    kernel_page[0x40] = 0u;

    call_cdecl(0x001354a0u, 2u, 0u);
    pad_slots[3u * 8u] = 1u;
    *recomp_memory_u32(0x87d298u) = 0u;

    recomp_stage_select_set_variant_hook(test_variant_hook);
    variant_hook_calls = 0u;
    variant_hook_present = true;
    call_cdecl(0x001357a0u, 2u, 0u); /* open_grid clears stale variant state */
    if (failed == NULL && (variant_hook_calls != 1u || variant_hook_present))
        failed = "open grid clears hook";

    /* Random and single-variant rows hide the cue. */
    stage_cursor = 22u; /* Random */
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (recomp_stage_select_current_variant(&st) || variant_hook_present))
        failed = "random hides cue";
    stage_cursor = 3u; /* single-variant retail row */
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (recomp_stage_select_current_variant(&st) || variant_hook_present))
        failed = "single variant hides cue";

    /* White Storm offline: Up steps 0->1->2->3, X confirms Snowing (index 1, confirming). */
    stage_cursor = 8u;
    kernel_page[0x40] = 0u;
    *recomp_memory_u32(0x87d298u) = 0x1u; /* D-pad Up */
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_WHITE_STORM ||
        variant_hook_state.index != 1u || variant_hook_state.count != 4u || variant_hook_state.confirming))
        failed = "white storm up 1";
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.index != 2u))
        failed = "white storm up 2";
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.index != 3u))
        failed = "white storm up 3";
    *recomp_memory_u32(0x87d298u) = 0x400u; /* X confirms Snowing */
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_WHITE_STORM ||
        variant_hook_state.index != 1u || !variant_hook_state.confirming))
        failed = "white storm X confirm";

    /* Aerial Gardens and Great Opera offline. */
    *recomp_memory_u32(0x87d298u) = 0x1u;
    stage_cursor = 4u;
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_AERIAL_GARDENS ||
        variant_hook_state.index != 1u || variant_hook_state.stage_id != 1u))
        failed = "aerial offline step";
    stage_cursor = 9u;
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_GREAT_OPERA ||
        variant_hook_state.index != 1u || variant_hook_state.stage_id != 11u))
        failed = "opera offline step";

    /* Miyama offline + suppressed X keeps notifying active variant. */
    stage_cursor = 21u;
    kernel_page[1] = kernel_page[2] = kernel_page[3] = 18u;
    *recomp_memory_u32(0x87d298u) = 0x1u;
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_MIYAMA ||
        variant_hook_state.index != 1u || variant_hook_state.stage_id != 64u))
        failed = "miyama offline step";
    *recomp_memory_u32(0x87d298u) = 0x400u; /* suppressed X on Miyama */
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_MIYAMA ||
        variant_hook_state.index != 1u || variant_hook_state.confirming))
        failed = "miyama suppressed X";

    /* Online: all four variant rows (Miyama, White Storm, Aerial Gardens, Great Opera) stay visible. */
    selected_mode = 0x12u;
    online_select_flag = 1u;
    *recomp_memory_u32(0x87d298u) = 0u;
    stage_cursor = 21u;
    call_cdecl(0x001357f0u, 3u, 0u);
    if (failed == NULL && (!variant_hook_present || variant_hook_state.kind != RECOMP_STAGE_VARIANT_MIYAMA ||
        !variant_hook_state.online))
        failed = "miyama online visible";
    const struct { uint8_t row; RecompStageVariantKind kind; } online_rows[3] = {
        {8u, RECOMP_STAGE_VARIANT_WHITE_STORM},
        {4u, RECOMP_STAGE_VARIANT_AERIAL_GARDENS},
        {9u, RECOMP_STAGE_VARIANT_GREAT_OPERA},
    };
    for (unsigned i = 0u; i < 3u && failed == NULL; ++i) {
        stage_cursor = online_rows[i].row;
        call_cdecl(0x001357f0u, 3u, 0u);
        if (!recomp_stage_select_current_variant(&st) || !variant_hook_present ||
            st.kind != online_rows[i].kind || !st.online || !variant_hook_state.online)
            failed = "variant row visible online";
    }

    /* Confirming state marks active cue read-only. */
    stage_cursor = 21u;
    stage_confirming[0] = 1u;
    if (failed == NULL && (!recomp_stage_select_current_variant(&st) || !st.confirming))
        failed = "confirming flag";

    stage_confirming[0] = 0u;
    selected_mode = 0u;
    online_select_flag = 0u;
    recomp_stage_select_set_variant_hook(NULL);
    if (failed != NULL) fprintf(stderr, "FAIL stage select variant hook: %s\n", failed);
    return failed == NULL;
}

/* Fixed-stage rematches on two-tier stages in Versus Tag and Team Battle
   must return g_initial_stage (0x8a3a16) instead of staying on the prior lower
   tier (Crimson 12/13, Demon Church 8/33, Aerial Garden 15/16 and 1/26,
   Dragon Hills 21/30, White Storm 0/3), while Battle Record and Story lower-
   tier fights keep retail's returned stage. */
static int test_tag_rematch_upper_tier(void)
{
    const char *failed = NULL;
    memset(stage_partners, 0xff, sizeof stage_partners);
    stage_partners[0] = 3u;   stage_partners[3] = 0xfeu;  /* White Storm */
    stage_partners[1] = 26u;  stage_partners[26] = 0xfeu; /* Aerial Garden night */
    stage_partners[8] = 33u;  stage_partners[33] = 0xfeu; /* Demon Church */
    stage_partners[12] = 13u; stage_partners[13] = 0xfeu; /* Crimson */
    stage_partners[15] = 16u; stage_partners[16] = 0xfeu; /* Aerial Garden day */
    stage_partners[21] = 30u; stage_partners[30] = 0xfeu; /* Dragon Hills */

    const struct { uint8_t upper, lower; const char *name; } pairs[] = {
        {12u, 13u, "Crimson"},
        {8u, 33u, "Demon Church"},
        {15u, 16u, "Aerial Garden day"},
        {1u, 26u, "Aerial Garden night"},
        {21u, 30u, "Dragon Hills"},
        {0u, 3u, "White Storm"},
    };
    pick_draws = 0u;
    pick_fixed = 1u;
    stage_tag_match = 1u;
    battle_mode = 5u;
    battle_players = 1u;
    for (unsigned i = 0u; failed == NULL && i < sizeof pairs / sizeof pairs[0]; ++i) {
        initial_stage = pairs[i].upper;
        pick_fixed_stage = pairs[i].lower;
        if (call_cdecl(0x000c7c80u, 0u, 0u) != pairs[i].upper) failed = pairs[i].name;
    }

    /* Team Battle fixed-stage rematch also restores upper tier. */
    stage_tag_match = 0u;
    battle_mode = 8u;
    initial_stage = 12u;
    pick_fixed_stage = 13u;
    if (failed == NULL && call_cdecl(0x000c7c80u, 0u, 0u) != 12u) failed = "Team Battle Crimson";

    /* Battle Record (0xf / 0x10) keeps lower tier when recorded there. */
    stage_tag_match = 1u;
    battle_mode = 0x10u;
    initial_stage = 12u;
    pick_fixed_stage = 13u;
    if (failed == NULL && call_cdecl(0x000c7c80u, 0u, 0u) != 13u) failed = "Battle Record tag";

    /* Story single-player keeps lower tier when a bout starts there. */
    stage_tag_match = 0u;
    battle_mode = 3u;
    battle_players = 0u;
    initial_stage = 12u;
    pick_fixed_stage = 13u;
    if (failed == NULL && call_cdecl(0x000c7c80u, 0u, 0u) != 13u) failed = "Story lower tier";

    /* Non-partner initial stage does not rewrite an unrelated lower stage. */
    stage_tag_match = 1u;
    battle_mode = 5u;
    battle_players = 1u;
    initial_stage = 10u; /* Great Opera (single-slot) */
    pick_fixed_stage = 13u;
    if (failed == NULL && call_cdecl(0x000c7c80u, 0u, 0u) != 13u) failed = "non-partner initial";

    pick_fixed = 0u;
    stage_tag_match = 0u;
    battle_mode = 0u;
    battle_players = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select rematch: %s\n", failed);
    return failed == NULL;
}

static uint32_t call_thiscall3(uint32_t address, uint32_t this_ptr, uint32_t a, uint32_t b, uint32_t c)
{
    RecompFunction function = recomp_stage_select_lookup_manual(address);
    if (function == NULL) return 0xdeadu;
    recomp_runtime.registers.ecx = this_ptr;
    recomp_runtime.registers.esp = 0x1000u;
    *recomp_memory_u32(0x1004u) = a;
    *recomp_memory_u32(0x1008u) = b;
    *recomp_memory_u32(0x100cu) = c;
    function();
    return recomp_runtime.registers.esp == 0x1010u ? recomp_runtime.registers.eax : 0xbeefu;
}

static int test_shattered_glass(void)
{
    const char *failed = NULL;
    uint8_t *modes = &stage_table[4];
    modes[2] = 0x10u; modes[3] = 5u; modes[4] = 0u; modes[5] = 0x15u;
    build_stage_entries(&stage_table[0x10]);
    memset(kernel_page, 0, sizeof kernel_page);
    stage_tag_match = 0u;
    game_mode = 5u;
    selected_mode = 0u;
    online_select_flag = 0u;
    stage_confirming[0] = stage_confirming[1] = 0u;
    pad_slots[0] = 0u;
    *recomp_memory_u32(0x87d268u) = 0u;
    call_cdecl(0x001354a0u, 2u, 0u); /* builds 23 rows */

    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_SHATTERED);

    /* Non-stage strip widget (different ecx) must pass straight through to retail 0x12a480. */
    strip_input_passthrough = 0u;
    if (call_thiscall3(0x0012a480u, 0x00dead00u, 0x00df57c4u, 0u, 11u) != 0u ||
        strip_input_passthrough != 1u) failed = "non-stage strip passthrough";

    /* Stage strip widget (0xdf5ec8) uses 4-way Voronoi spatial navigation. */
    stage_cursor = 11u;
    stub_dir_up = 1u; stub_dir_down = stub_dir_left = stub_dir_right = 0u;
    if (failed == NULL && (call_thiscall3(0x0012a480u, 0x00df5ec8u, 0x00df57c4u, 0u, 11u) != 1u ||
        stage_cursor == 11u || stage_cursor >= 23u)) failed = "voronoi up move";
    stub_dir_up = 0u;

    /* Y cycles variants in Shattered Glass mode (Aerial Gardens 15 -> 1). */
    stage_cursor = 4u;
    sfx_played = 0u;
    commit_calls = 0u;
    *recomp_memory_u32(0x87d268u) = 0x00000800u; /* Y */
    if (failed == NULL && (call_cdecl(0x001357f0u, 0u, 0u) != 0u ||
        sfx_played != 0x23u || commit_calls != 1u || commit_id != 1u)) failed = "shattered Y variant";

    /* X jumps straight to Random (row 22) without confirming. */
    stage_cursor = 4u;
    sfx_played = 0u;
    original_calls = 0u;
    *recomp_memory_u32(0x87d268u) = 0x00000400u; /* X */
    if (failed == NULL && (call_cdecl(0x001357f0u, 0u, 0u) != 0u ||
        stage_cursor != 22u || sfx_played != 0x23u || original_calls != 0u)) failed = "shattered X random jump";
    *recomp_memory_u32(0x87d268u) = 0u;

    /* 0x12c880 suppresses retail 2D draw when actively picking and publishes snapshot. */
    draw_2d_passthrough = 0u;
    stage_cursor = 4u; /* 0xdf5698 + 0x12c == 0xdf57c4 (STAGE_CURSOR) */
    selected_mode_pad[0x183] = 0u; /* P1 */
    if (failed == NULL && (call_cdecl(0x0012c880u, 0x00df5698u, 0u) != 0u ||
        draw_2d_passthrough != 0u)) failed = "shattered draw suppress";
    RecompOverlayStageSelect snap;
    if (failed == NULL && (!recomp_overlay_stage_select_take(&snap) ||
        !snap.visible || snap.count != 23u || snap.cursor != 4u ||
        snap.entries[4].entry_id != 4u || snap.entries[4].variant_count != 2u ||
        snap.entries[4].variant_index != 1u)) failed = "shattered snapshot";
    snap.preview_live = true;
    recomp_overlay_stage_select_publish(&snap);
    if (failed == NULL && recomp_overlay_stage_select_shows_scene()) failed = "shattered has no scene card";
    if (failed == NULL && (strcmp(snap.keys[0], "Z") != 0 || strcmp(snap.keys[1], "X") != 0))
        failed = "default keyboard prompts";
    static const char *const rebound[4] = {"Space", "Backspace", "Q", NULL};
    recomp_overlay_stage_select_set_keys(rebound);
    recomp_overlay_stage_select_publish(&snap);
    if (failed == NULL && (!recomp_overlay_stage_select_take(&snap) || strcmp(snap.keys[0], "Space") != 0 ||
        strcmp(snap.keys[2], "Q") != 0 || snap.keys[3][0] != '\0')) failed = "rebound keyboard prompts";

    /* Online spectator (not actively picking) clears overlay and falls through to retail banner. */
    selected_mode = 0x12u;
    online_select_flag = 1u;
    stub_online_team = 0u;
    online_slot = 0xffffffffu;
    if (failed == NULL && (call_cdecl(0x0012c880u, 0x00df5698u, 0u) != 0u ||
        draw_2d_passthrough != 1u || recomp_overlay_stage_select_visible())) failed = "online spectator passthrough";

    /* Online every layout keeps the game's input, or the two sides would part. */
    online_slot = 0u;
    for (int style = RECOMP_STAGE_SELECT_CLASSIC; failed == NULL && style <= RECOMP_STAGE_SELECT_SHATTERED; ++style) {
        recomp_stage_select_set_style((RecompStageSelectStyle)style);
        stub_dir_up = stub_dir_right = 1u;
        stage_cursor = 4u;
        strip_input_passthrough = 0u;
        if (call_thiscall3(0x0012a480u, 0x00df5ec8u, 0x00df57c4u, 0u, 4u) != 0u || stage_cursor != 4u ||
            strip_input_passthrough != 1u) failed = "online cursor ignores the layout";
        stub_dir_up = stub_dir_right = 0u;
        stage_cursor = 4u;
        const uint8_t before = kernel_page[0x51];
        *recomp_memory_u32(0x87d268u) = 0x00000001u; /* Up */
        call_cdecl(0x001357f0u, 0u, 0u);
        if (failed == NULL && kernel_page[0x51] == before) failed = "online Up steps the variant";
        *recomp_memory_u32(0x87d268u) = 0u;
    }
    call_cdecl(0x0012c880u, 0x00df5698u, 0u);
    if (failed == NULL && (!recomp_overlay_stage_select_take(&snap) ||
        snap.style != RECOMP_STAGE_SELECT_WIDE_HERO)) failed = "online draws Wide Hero";

    selected_mode = 0u;
    online_select_flag = 0u;
    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_CLASSIC);
    if (failed != NULL) fprintf(stderr, "FAIL stage select shattered glass: %s\n", failed);
    return failed == NULL;
}

/* The wide layout steps the list with Left and Right; Up and Down stay the game's. */
static int test_wide_hero(void)
{
    const char *failed = NULL;
    build_stage_entries(&stage_table[0x10]);
    memset(kernel_page, 0, sizeof kernel_page);
    call_cdecl(0x001354a0u, 2u, 0u);
    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_WIDE_HERO);

    strip_input_passthrough = 0u;
    if (call_thiscall3(0x0012a480u, 0x00dead00u, 0x00df57c4u, 0u, 4u) != 0u ||
        strip_input_passthrough != 1u) failed = "other strips stay the game's";
    const struct { bool right; uint8_t from, to; } steps[] = {{true, 4u, 5u}, {true, 22u, 0u}, {false, 4u, 3u}, {false, 0u, 22u}};
    for (unsigned i = 0u; failed == NULL && i < sizeof steps / sizeof steps[0]; ++i) {
        stage_cursor = steps[i].from;
        stub_dir_right = steps[i].right;
        stub_dir_left = !steps[i].right;
        if (call_thiscall3(0x0012a480u, 0x00df5ec8u, 0x00df57c4u, 0u, steps[i].from) != 1u ||
            stage_cursor != steps[i].to) failed = "left and right step and wrap";
    }
    stub_dir_left = stub_dir_right = 0u;
    stub_dir_up = 1u;
    stage_cursor = 4u;
    if (failed == NULL && (call_thiscall3(0x0012a480u, 0x00df5ec8u, 0x00df57c4u, 0u, 4u) != 0u ||
        stage_cursor != 4u)) failed = "up does not move the row";
    stub_dir_up = 0u;
    stage_cursor = 4u;
    commit_calls = 0u;
    *recomp_memory_u32(0x87d268u) = 0x00000001u; /* Up steps The Aerial Gardens 15 -> 1 */
    if (failed == NULL && (call_cdecl(0x001357f0u, 0u, 0u) != 0u ||
        commit_calls != 1u || commit_id != 1u)) failed = "up steps the variant";
    *recomp_memory_u32(0x87d268u) = 0u;

    /* The scene counts as live only once the cursor row's own id has loaded. */
    const struct { uint8_t cursor, loaded, pending; bool live; } previews[] = {
        {4u, 1u, 0xffu, true}, {4u, 15u, 0xffu, false}, {4u, 1u, 1u, false},
        {22u, 0xffu, 0xffu, false}, {22u, 1u, 0xffu, false},
    };
    for (unsigned i = 0u; failed == NULL && i < sizeof previews / sizeof previews[0]; ++i) {
        RecompOverlayStageSelect snap;
        stage_cursor = previews[i].cursor;
        stage_preview[0] = previews[i].loaded;
        stage_preview[1] = previews[i].pending;
        draw_2d_passthrough = 0u;
        if (call_cdecl(0x0012c880u, 0x00df5698u, 0u) != 0u || draw_2d_passthrough != 0u ||
            !recomp_overlay_stage_select_take(&snap) || snap.style != RECOMP_STAGE_SELECT_WIDE_HERO ||
            snap.preview_live != previews[i].live ||
            recomp_overlay_stage_select_shows_scene() != previews[i].live) failed = "live preview";
    }

    /* Leaving the screen clears the menu within a few frames, not after the 250 ms expiry. */
    call_cdecl(0x0012c880u, 0x00df5698u, 0u);
    for (unsigned i = 0u; i < RECOMP_OVERLAY_STAGE_SELECT_CLEAR_FRAMES; ++i) recomp_overlay_stage_select_on_frame();
    if (failed == NULL && !recomp_overlay_stage_select_visible()) failed = "a late frame keeps the menu";
    recomp_overlay_stage_select_on_frame();
    if (failed == NULL && recomp_overlay_stage_select_visible()) failed = "leaving clears the menu";

    /* On Random the scene tours the list, one loaded stage at a time, offline and until a confirm. */
    stage_cursor = 22u;
    stage_preview[0] = stage_preview[1] = 0xffu;
    commit_calls = 0u;
    call_cdecl(0x001357f0u, 0u, 0u);
    if (failed == NULL && (commit_calls != 1u || commit_id == 0xffu)) failed = "random starts a scene";
    stage_preview[1] = (uint8_t)commit_id;
    for (unsigned i = 0u; i < 1000u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
    if (failed == NULL && commit_calls != 1u) failed = "random waits for its scene to load";
    uint32_t toured = 0u; /* scenes seen since the last full tour */
    bool seen[256] = {false};
    for (unsigned stage = 0u; failed == NULL && stage < 44u; ++stage) {
        if (seen[commit_id & 0xffu]) failed = "random repeats a scene before the tour ends";
        seen[commit_id & 0xffu] = true;
        if (++toured == 22u) {
            toured = 0u;
            memset(seen, 0, sizeof seen);
        }
        stage_preview[0] = (uint8_t)commit_id;
        stage_preview[1] = 0xffu;
        const uint32_t before = commit_calls, last = commit_id;
        for (unsigned i = 0u; i < 300u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
        if (commit_calls != before) failed = "random holds each scene";
        call_cdecl(0x001357f0u, 0u, 0u);
        if (failed == NULL && (commit_calls != before + 1u || commit_id == last || commit_id == 0xffu))
            failed = "random moves to another scene";
    }
    commit_calls = 0u;
    stage_confirming[0] = 1u;
    for (unsigned i = 0u; i < 1000u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
    stage_confirming[0] = 0u;
    stage_cursor = 5u;
    for (unsigned i = 0u; i < 1000u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
    selected_mode = 0x12u;
    online_select_flag = 1u;
    stage_cursor = 22u;
    for (unsigned i = 0u; i < 1000u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
    selected_mode = 0u;
    online_select_flag = 0u;
    recomp_stage_select_set_online(true); /* a synctest run's own menus */
    for (unsigned i = 0u; i < 1000u; ++i) call_cdecl(0x001357f0u, 0u, 0u);
    recomp_stage_select_set_online(false);
    if (failed == NULL && commit_calls != 0u) failed = "no tour after a confirm, off Random or online";

    /* The renderer this replaces also marks the online countdown as run out. */
    selected_mode = 0x12u;
    online_select_flag = online_timer_on = 1u;
    online_slot = 0u;
    online_timer_expired = 0u;
    stub_online_match_timer = 1199u;
    call_cdecl(0x0012c880u, 0x00df5698u, 0u);
    if (failed == NULL && online_timer_expired != 0u) failed = "countdown still running";
    stub_online_match_timer = 1200u;
    call_cdecl(0x0012c880u, 0x00df5698u, 0u);
    if (failed == NULL && online_timer_expired != 1u) failed = "countdown run out";
    selected_mode = 0u;
    online_select_flag = online_timer_on = 0u;

    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_CLASSIC);
    if (failed == NULL && recomp_overlay_stage_select_visible()) failed = "classic clears the overlay";
    if (failed != NULL) fprintf(stderr, "FAIL stage select wide hero: %s\n", failed);
    return failed == NULL;
}

static int test_custom_stages_rows(void)
{
    const char *failed = NULL;
    memset(stage_table, 0, sizeof stage_table);
    memset(custom_entries, 0, sizeof custom_entries);
    stage_table[6] = 0x10u;
    stage_table[7] = 5u;   /* tag list: 5 retail stages (expanded to regular) */
    stage_table[8] = 0u;
    stage_table[9] = 21u;  /* regular list: 21 retail stages */
    build_stage_entries(&stage_table[0x10]);
    stage_tag_match = 0u;
    game_mode = 5u;
    selected_mode = 0u;
    online_select_flag = 0u;
    stub_custom_count = 2u;
    stub_custom_ids[0] = 66u;
    stub_custom_tag[0] = true;
    stub_custom_ids[1] = 67u;
    stub_custom_tag[1] = false;

    /* Regular list: 21 retail + Miyama + 2 custom + Random = 25 rows. */
    const uint32_t regular = call_cdecl(0x001354a0u, 2u, 0u);
    if (regular != 25u) failed = "regular count with custom";
    else if (call_cdecl(0x00135410u, 22u, 0u) != XBOX_KERNEL_DATA_BASE + 0xf20u ||
        call_cdecl(0x00135410u, 23u, 0u) != XBOX_KERNEL_DATA_BASE + 0xf38u)
        failed = "custom entry kernel address";
    else if (call_cdecl(0x00135510u, 22u, 0u) != 66u || call_cdecl(0x00135510u, 23u, 0u) != 67u)
        failed = "regular custom ids";
    else if (call_cdecl(0x00135510u, 24u, 0u) != 0xffu) failed = "regular random last";
    else if (call_cdecl(0x00135510u, 23u, 19u) != 67u || call_cdecl(0x00135510u, 24u, 19u) != 0xffu)
        failed = "a costume in place of a variant"; /* the bytes from row 24 on are player 1's costumes */
    else if (call_cdecl(0x00135580u, 67u, 0x3000u) != 23u) failed = "find custom stage";
    else if (recomp_stage_select_row_for_stage(66u) != 22u || recomp_stage_select_row_for_stage(67u) != 23u)
        failed = "row_for_stage regular";

    /* A custom row borrows its thumbnail stage's pictures when no custom picture is installed,
       and uses its own runner sprite ids when custom pictures are installed. */
    const uint32_t entry = XBOX_KERNEL_DATA_BASE + 0xf20u;
    unsigned opera = 0u;
    while (opera < 21u && *recomp_memory(0x6e22b0u + opera * 0x18u + 1u, 1u) != 10u) ++opera;
    if (failed == NULL && (opera == 21u ||
        memcmp(recomp_memory(entry + 8u, 8u), recomp_memory(0x6e22b0u + opera * 0x18u + 8u, 8u), 8u) != 0 ||
        *recomp_memory(entry + 0x18u + 8u, 1u) != 14u))
        failed = "custom thumbnails";
    stub_custom_thumb_normal[0] = 0x01f00044u;
    stub_custom_thumb_wide[0] = 0x01f00045u;
    if (failed == NULL && call_cdecl(0x001354a0u, 2u, 0u) != 25u) failed = "rebuild with custom thumb sprites";
    if (failed == NULL && (*recomp_memory_u32(entry + 8u) != 0x01f00044u ||
        *recomp_memory_u32(entry + 12u) != 0x01f00045u ||
        *recomp_memory(entry + 0x18u + 8u, 1u) != 14u))
        failed = "custom thumb sprite ids";
    stub_custom_thumb_normal[0] = 0u;
    stub_custom_thumb_wide[0] = 0u;
    name_sprites = 0u;
    draw_name_sprite(entry, 0x0012caadu);
    if (failed == NULL && (name_sprites != 0u || name_draw == NULL)) failed = "custom name replaces the sprite";
    if (name_draw != NULL) name_draw();
    if (failed == NULL && (drawn_name == NULL || strcmp(drawn_name, "Test Arena") != 0)) failed = "custom name text";
    draw_name_sprite(entry, 0x1234u);
    draw_name_sprite(entry + 0x18u, 0x0012caadu);
    draw_name_sprite(0x6e22b0u, 0x0012caadu);
    if (failed == NULL && name_sprites != 3u) failed = "retail sprites";

    /* Open grid starts on the shifted Random row (24). */
    open_calls = 0u;
    opened_row = 99u;
    if (failed == NULL && (call_cdecl(0x001357a0u, 2u, 0u) != 0u || opened_row != 24u))
        failed = "open grid shifted random regular";

    /* Hovering a custom row has no retail variant and does not read past STAGE_ENTRIES. */
    RecompStageVariantState variant_state;
    stage_cursor = 22u;
    if (failed == NULL && recomp_stage_select_current_variant(&variant_state))
        failed = "custom row has no variant";

    /* Tag list keeps all 21 retail + Miyama, filters custom stages by tag_allowed, and shifts Random (23). */
    stage_tag_match = 1u;
    const uint32_t tag = call_cdecl(0x001354a0u, 1u, 0u);
    if (failed == NULL && tag != 24u) failed = "tag count with custom";
    else if (failed == NULL && call_cdecl(0x00135510u, 22u, 0u) != 66u) failed = "tag custom id";
    else if (failed == NULL && call_cdecl(0x00135510u, 23u, 0u) != 0xffu) failed = "tag random last";
    else if (failed == NULL && (recomp_stage_select_row_for_stage(66u) != 22u ||
        recomp_stage_select_row_for_stage(67u) != 0xffu))
        failed = "row_for_stage tag";
    opened_row = 99u;
    if (failed == NULL && (call_cdecl(0x001357a0u, 2u, 0u) != 0u || opened_row != 23u))
        failed = "open grid shifted random tag";

    /* Team battle (game_mode == 8) matches Tag filtering. */
    stage_tag_match = 0u;
    game_mode = 8u;
    if (failed == NULL && (call_cdecl(0x001354a0u, 1u, 0u) != 24u ||
        recomp_stage_select_row_for_stage(66u) != 22u ||
        recomp_stage_select_row_for_stage(67u) != 0xffu))
        failed = "team battle custom filtering";

    /* With all 8 the overlay menu still gets every row, and Random's scene tours them all. */
    game_mode = 5u;
    stub_custom_count = 8u;
    for (unsigned i = 0u; i < 8u; ++i) stub_custom_ids[i] = (uint8_t)(66u + i);
    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_WIDE_HERO);
    RecompOverlayStageSelect snap;
    const uint32_t full = call_cdecl(0x001354a0u, 2u, 0u);
    stage_cursor = 30u;
    call_cdecl(0x0012c880u, 0x00df5698u, 0u);
    if (failed == NULL && (full != 31u || !recomp_overlay_stage_select_take(&snap) || snap.count != 31u ||
        snap.entries[22].entry_id != 23u || snap.entries[29].entry_id != 30u || snap.entries[30].entry_id != 21u))
        failed = "overlay rows with 8 custom stages";
    bool seen[256] = {false};
    for (unsigned stage = 0u; failed == NULL && stage < 30u; ++stage) {
        stage_preview[0] = stage == 0u ? 0xffu : (uint8_t)commit_id;
        stage_preview[1] = 0xffu;
        for (unsigned i = 0u; i < 301u; ++i) {
            call_cdecl(0x001357f0u, 0u, 0u);
            if (stage == 0u) break;
        }
        if (commit_id == 0xffu || seen[commit_id & 0xffu]) failed = "random tours the custom stages";
        seen[commit_id & 0xffu] = true;
    }
    recomp_stage_select_set_style(RECOMP_STAGE_SELECT_CLASSIC);

    stub_custom_count = 0u;
    stage_tag_match = 0u;
    game_mode = 5u;
    stage_cursor = 0u;
    if (failed != NULL) fprintf(stderr, "FAIL stage select: %s\n", failed);
    return failed == NULL;
}

int main(void)
{
    if (recomp_stage_select_lookup_manual(0x00135400u) != NULL) return 1;
    return test_stage_entry_early() && test_stage_select() && test_miyama_variants() &&
        test_stage_alts() && test_stage_alts_online() && test_mode_rotations() &&
        test_default_random() && test_variant_state_and_hook() && test_tag_rematch_upper_tier() && test_shattered_glass() && test_wide_hero() &&
        test_custom_stages_rows() ? 0 : 1;
}
