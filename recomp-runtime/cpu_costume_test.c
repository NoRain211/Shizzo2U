/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cpu_costume.h"
#include "extra_costumes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Synthetic guest memory for the Story costume write-back. The game's plain
   pick is group 0; a random pick from one unlocked group is the same value,
   so the array write is checked against a sentinel. */

enum {
    STACK = 0x00100000u,
    BATTLE_MODE = 0x0087cfa0u,
    TAG_MATCH = 0x0087d49du,
    SIDE_SETUP = 0x0087ae30u,
    SIDE_STRIDE = 0x94u,
    TAG_CHARACTERS = 0x0087ae0cu,
    TAG_COSTUMES = 0x0087d24cu,
    STORY_PLAYER_CHAR = 0x008a3829u,
    STORY_PLAYER_COS = 0x008a382au,
    OPPONENT_LIST = 0x008a3a08u,
    TEAM_LIST = 0x008a3a24u,
    STORY_COSTUMES = 0x008a393cu,
    FIGHTER_COSTUME = 0x000c6b00u,
    FIND_OPPONENT_COSTUME = 0x000c3ee0u,
    COSTUME_ID = 0x0011e570u,
    UNLOCKED_GROUPS = 0x0011e410u,
    SAME_COSTUME = 0x000c5490u,
};

static int failures;
static void expect(const char *name, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram; /* NULL: every access goes through recomp_memory */

static uint8_t stack[0x200]; /* at 0x100000 */
static uint8_t battle_mode;   /* at 0x87cfa0 */
static uint8_t tag_match;     /* at 0x87d49d */
static uint8_t side_setup[2u * SIDE_STRIDE]; /* at 0x87ae30 */
static uint8_t tag_characters[2u * 7u];      /* at 0x87ae0c */
static uint8_t tag_costumes[2u * 7u];        /* at 0x87d24c */
static uint8_t story_player_char;            /* at 0x8a3829 */
static uint8_t story_player_cos;             /* at 0x8a382a */
static uint8_t opponents[7];                 /* at 0x8a3a08 */
static uint8_t team[16];                     /* at 0x8a3a24 */
static uint8_t story[8];                     /* at 0x8a393c, one spare byte */
static uint8_t unlocked_groups;
static uint32_t base_result;     /* what battle_get_fighter_costume returns */
static uint32_t same_result;     /* what SAME_COSTUME returns */
static bool same_compare_args;   /* when true, SAME_COSTUME compares (c1,cos1)==(c2,cos2) */
static bool christie_tag_on;
static uint8_t christie_tag_value;

bool recomp_christie_tag_costume(uint8_t character, uint8_t *costume)
{
    if (!christie_tag_on || character != 0x14u) return false;
    if (costume != NULL) *costume = christie_tag_value;
    return true;
}

static bool stock_table_on;
static int stock_table_status[2];
static uint8_t stock_table_ids[2];
static uint8_t folded_group1_override;
static uint8_t col0_ids[32];
static unsigned col0_ids_count;
static bool list_entries_on;
static RecompCostumeEntry list_entries[128];
static unsigned list_entries_count;
static unsigned list_entries_calls;

int recomp_extra_costume_stock_id(unsigned character, unsigned stock_group, unsigned col,
    uint8_t *id_out)
{
    (void)character;
    if (!stock_table_on || col != 0u || stock_group >= 2u) return -1;
    if (stock_table_status[stock_group] <= 0) return stock_table_status[stock_group];
    if (id_out != NULL) *id_out = stock_table_ids[stock_group];
    return 1;
}

unsigned recomp_extra_costumes_list_entries(unsigned character, unsigned side,
    RecompCostumeEntry *out, unsigned cap)
{
    (void)character;
    (void)side;
    ++list_entries_calls;
    if (!list_entries_on) return 0u;
    const unsigned n = list_entries_count < cap ? list_entries_count : cap;
    if (out != NULL && n > 0u) memcpy(out, list_entries, n * sizeof(RecompCostumeEntry));
    return list_entries_count;
}

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= STACK && address + width <= STACK + sizeof stack) return &stack[address - STACK];
    if (address == BATTLE_MODE && width == 1u) return &battle_mode;
    if (address == TAG_MATCH && width == 1u) return &tag_match;
    if (address >= SIDE_SETUP && address + width <= SIDE_SETUP + sizeof side_setup)
        return &side_setup[address - SIDE_SETUP];
    if (address >= TAG_CHARACTERS && address + width <= TAG_CHARACTERS + sizeof tag_characters)
        return &tag_characters[address - TAG_CHARACTERS];
    if (address >= TAG_COSTUMES && address + width <= TAG_COSTUMES + sizeof tag_costumes)
        return &tag_costumes[address - TAG_COSTUMES];
    if (address == STORY_PLAYER_CHAR && width == 1u) return &story_player_char;
    if (address == STORY_PLAYER_COS && width == 1u) return &story_player_cos;
    if (address >= OPPONENT_LIST && address + width <= OPPONENT_LIST + sizeof opponents)
        return &opponents[address - OPPONENT_LIST];
    if (address >= TEAM_LIST && address + width <= TEAM_LIST + sizeof team)
        return &team[address - TEAM_LIST];
    if (address >= STORY_COSTUMES && address + width <= STORY_COSTUMES + sizeof story)
        return &story[address - STORY_COSTUMES];
    fprintf(stderr, "unexpected guest access %08x\n", address);
    abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

static uint32_t arg8(unsigned index)
{
    return *recomp_memory(recomp_runtime.registers.esp + 4u * index, 1u);
}

/* As battle_get_fighter_costume: returns the game's pick. The hook is the
   caller; this stub pops the return address like the lifted function does. */
void sub_000C6B00(void)
{
    recomp_runtime.registers.eax = base_result;
    recomp_runtime.registers.esp += 4u;
}

/* As battle_find_opponent_costume: the array entry of the character's bout, or 0. */
void sub_000C3EE0(void)
{
    const uint8_t character = (uint8_t)arg8(1u);
    recomp_runtime.registers.eax = 0u;
    for (unsigned i = 0u; i < 7u; ++i)
        if (opponents[i] == character) { recomp_runtime.registers.eax = story[i]; break; }
    recomp_runtime.registers.esp += 4u;
}

/* The guest calls the hook makes: costumes from an unlocked group, the group
   count and the player-costume comparison. */
void recomp_dispatch_indirect_site(
    uint32_t guest_address,
    uint32_t saved_esp,
    const char *member,
    int line)
{
    (void)saved_esp;
    (void)member;
    (void)line;
    if (guest_address == COSTUME_ID) {
        const uint32_t character = arg8(1u), group = arg8(2u);
        if (col0_ids_count != 0u)
            recomp_runtime.registers.eax = group < col0_ids_count ? col0_ids[group] : 0u;
        else if (folded_group1_override != 0u && group == 1u)
            recomp_runtime.registers.eax = folded_group1_override;
        else
            recomp_runtime.registers.eax = 0x40u + 0x20u * character + group;
    } else if (guest_address == UNLOCKED_GROUPS) {
        recomp_runtime.registers.eax = unlocked_groups;
    } else if (guest_address == SAME_COSTUME) {
        if (same_compare_args) {
            recomp_runtime.registers.eax = (arg8(1u) == arg8(3u) && arg8(2u) == arg8(4u)) ? 1u : 0u;
        } else {
            recomp_runtime.registers.eax = same_result;
        }
    } else {
        fprintf(stderr, "unexpected guest call %08x\n", guest_address);
        abort();
    }
}

static uint8_t plain(uint8_t character) { return (uint8_t)(0x40u + 0x20u * character); }

/* Each case starts from a Story bout with no write-back yet. */
static void begin(void)
{
    memset(stack, 0, sizeof stack);
    memset(side_setup, 0, sizeof side_setup);
    memset(tag_characters, 0, sizeof tag_characters);
    memset(tag_costumes, 0, sizeof tag_costumes);
    memset(team, 0, sizeof team);
    memset(story, 0xff, sizeof story);
    battle_mode = 3u;
    tag_match = 0u;
    unlocked_groups = 1u;
    base_result = 0u;
    same_result = 0u;
    same_compare_args = false;
    story_player_char = 0x0fu;
    story_player_cos = 0x0fu;
    stock_table_on = false;
    stock_table_status[0] = stock_table_status[1] = -1;
    stock_table_ids[0] = stock_table_ids[1] = 0u;
    folded_group1_override = 0u;
    col0_ids_count = 0u;
    list_entries_on = false;
    list_entries_count = 0u;
    list_entries_calls = 0u;
    for (unsigned i = 0u; i < sizeof opponents / sizeof opponents[0]; ++i) opponents[i] = (uint8_t)(i + 1u);
    side_setup[1] = 0x0fu;
    side_setup[2] = 0x0fu;
    side_setup[SIDE_STRIDE + 1u] = 0x0eu;
    side_setup[SIDE_STRIDE + 2u] = 0x0eu;
    recomp_cpu_costume_set_online(false);
    recomp_cpu_costume_set_enabled(true);
}

static uint32_t call_costume(uint8_t character, uint8_t index)
{
    recomp_runtime.registers.esp = STACK + 0x100u;
    *recomp_memory_u32(STACK + 0x100u) = 0xdeadbeefu; /* return address */
    *recomp_memory_u32(STACK + 0x104u) = character;
    *recomp_memory_u32(STACK + 0x108u) = index;
    RecompFunction function = recomp_cpu_costume_lookup_manual(FIGHTER_COSTUME);
    if (function == NULL) {
        fprintf(stderr, "no costume hook\n");
        abort();
    }
    function();
    if (recomp_runtime.registers.esp != STACK + 0x104u) {
        fprintf(stderr, "FAIL hook leaves ESP %08x\n", recomp_runtime.registers.esp);
        ++failures;
    }
    return recomp_runtime.registers.eax & 0xffu;
}

/* Story's scenes ask by character alone. */
static uint32_t call_find(uint8_t character)
{
    recomp_runtime.registers.esp = STACK + 0x100u;
    *recomp_memory_u32(STACK + 0x100u) = 0xdeadbeefu;
    *recomp_memory_u32(STACK + 0x104u) = character;
    RecompFunction function = recomp_cpu_costume_lookup_manual(FIND_OPPONENT_COSTUME);
    if (function == NULL) {
        fprintf(stderr, "no find hook\n");
        abort();
    }
    function();
    if (recomp_runtime.registers.esp != STACK + 0x104u) {
        fprintf(stderr, "FAIL find hook leaves ESP %08x\n", recomp_runtime.registers.esp);
        ++failures;
    }
    return recomp_runtime.registers.eax & 0xffu;
}

int main(void)
{
    const uint8_t character = 2u, index = 3u, plain_pick = plain(character);

    recomp_cpu_costume_install(false); /* seed once: every call shares the run */

    /* A plain Story pick is replaced and written into the opponent array. */
    begin();
    base_result = plain_pick;
    opponents[index] = character;
    expect("plain pick is written back",
        call_costume(character, index) == plain_pick && story[index] == plain_pick);

    /* The game now returns the array's value; a repeat keeps it. */
    base_result = story[index];
    expect("a repeat keeps the stored pick",
        call_costume(character, index) == plain_pick && story[index] == plain_pick);

    /* Costume 2 is the other plain pick, and is replaced the same way. */
    begin();
    base_result = (uint32_t)plain(character) + 1u;
    opponents[index] = character;
    expect("the second plain pick is replaced",
        call_costume(character, index) == plain_pick && story[index] == plain_pick);

    /* A group beyond the first two stays: Story's own pick, or a random pick
       an earlier call wrote back. The hook leaves it and a repeat matches. */
    begin();
    base_result = (uint32_t)plain(character) + 2u;
    opponents[index] = character;
    story[index] = (uint8_t)base_result;
    expect("Story's own pick stays",
        call_costume(character, index) == base_result && story[index] == (uint8_t)base_result);

    /* Modes 4, 6 and 7 have no Story array to keep in step. */
    for (unsigned i = 0u; i < 3u; ++i) {
        static const uint8_t modes[3] = {4u, 6u, 7u};
        begin();
        battle_mode = modes[i];
        base_result = plain_pick;
        opponents[index] = character;
        expect("another mode does not write",
            call_costume(character, index) == plain_pick && story[index] == 0xffu);
    }

    /* Only the seven Story bouts have an array entry. */
    begin();
    base_result = plain_pick;
    expect("an eighth bout does not write",
        call_costume(character, 7u) == plain_pick && story[7] == 0xffu);

    /* The array belongs to the opponent in that bout. */
    begin();
    base_result = plain_pick;
    opponents[index] = (uint8_t)(character + 1u);
    expect("another character's bout does not write",
        call_costume(character, index) == plain_pick && story[index] == 0xffu);

    /* Default and online keep the game's own pick. */
    begin();
    recomp_cpu_costume_set_enabled(false);
    base_result = plain_pick;
    opponents[index] = character;
    expect("the default setting does not write",
        call_costume(character, index) == plain_pick && story[index] == 0xffu);
    begin();
    recomp_cpu_costume_set_online(true);
    base_result = plain_pick;
    opponents[index] = character;
    expect("online does not write",
        call_costume(character, index) == plain_pick && story[index] == 0xffu);

    /* Character 9 is in no default bout, so a lookup finds only the one set here. */
    const uint8_t scene_character = 9u, scene_plain = plain(9u);
    /* A scene asking before the fight gets the run's pick, writes it back,
       and the fight then agrees. The game's costume 2 is the plain pick here,
       so the one unlocked group's costume tells the two apart. */
    begin();
    opponents[index] = scene_character;
    story[index] = (uint8_t)(scene_plain + 1u);
    expect("the scene gets the run's pick",
        call_find(scene_character) == scene_plain && story[index] == scene_plain);
    base_result = story[index];
    expect("the fight agrees with the scene", call_costume(scene_character, index) == scene_plain);
    /* With three groups the pick varies by run, but both hooks still agree. */
    begin();
    unlocked_groups = 3u;
    opponents[index] = scene_character;
    story[index] = scene_plain;
    const uint32_t scene = call_find(scene_character);
    base_result = story[index];
    expect("both hooks make the same pick", story[index] == scene && call_costume(scene_character, index) == scene);

    /* Not an opponent, another mode, or the default setting: the game's answer stands. */
    begin();
    story[index] = (uint8_t)(scene_plain + 1u);
    expect("a character outside the list gets the game's 0", call_find(0x1au) == 0u);
    begin();
    battle_mode = 4u;
    opponents[index] = scene_character;
    story[index] = (uint8_t)(scene_plain + 1u);
    expect("the scene hook is Story's only", call_find(scene_character) == scene_plain + 1u && story[index] == scene_plain + 1u);
    begin();
    recomp_cpu_costume_set_enabled(false);
    opponents[index] = scene_character;
    story[index] = (uint8_t)(scene_plain + 1u);
    expect("the default setting leaves the scene alone",
        call_find(scene_character) == scene_plain + 1u && story[index] == scene_plain + 1u);

    /* Christie's tag-ladder costume overrides Zack's slot in modes 7 and 4-tag even with random off. */
    begin();
    recomp_cpu_costume_set_enabled(false);
    christie_tag_on = true;
    christie_tag_value = 1u;
    base_result = 0x77u;
    battle_mode = 7u;
    expect("tag battle uses Christie's stored costume", call_costume(0x14u, 0u) == 1u);
    battle_mode = 4u;
    tag_match = 1u;
    expect("time attack tag uses Christie's stored costume", call_costume(0x14u, 0u) == 1u);
    tag_match = 0u;
    expect("time attack single keeps game's costume", call_costume(0x14u, 0u) == 0x77u);
    battle_mode = 7u;
    expect("other fighters keep game's costume", call_costume(2u, 0u) == 0x77u);
    christie_tag_on = false;

    /* Folded stock rows (e.g. Kasumi stock_merges folding group 1 -> 0):
       COSTUME_ID(c, 1) returns stock group 2 (or extra costume 80 in Earn mode),
       so random_pick must check the original unfolded stock table instead. */
    const uint8_t kasumi = 5u, kasumi_stock0 = plain(kasumi);
    const uint8_t kasumi_stock1 = 0x10u, kasumi_stock2 = 0x20u, kasumi_extra = 0x50u;
    begin();
    opponents[index] = kasumi;
    stock_table_on = true;
    stock_table_status[0] = 1; stock_table_ids[0] = kasumi_stock0;
    stock_table_status[1] = 1; stock_table_ids[1] = kasumi_stock1;
    folded_group1_override = kasumi_stock2;
    unlocked_groups = 1u;
    /* Scripted stock group 2 must stay untouched in both fight and scene lookups. */
    base_result = kasumi_stock2;
    story[index] = kasumi_stock2;
    expect("folded row 1 (stock group 2) is preserved in fight",
        call_costume(kasumi, index) == kasumi_stock2 && story[index] == kasumi_stock2);
    expect("folded row 1 (stock group 2) is preserved in scene",
        call_find(kasumi) == kasumi_stock2 && story[index] == kasumi_stock2);
    /* Plain stock group 1 is randomized consistently in both scene and fight. */
    story[index] = kasumi_stock1;
    expect("plain stock group 1 is randomized in scene",
        call_find(kasumi) == kasumi_stock0 && story[index] == kasumi_stock0);
    base_result = kasumi_stock1;
    story[index] = 0xffu;
    expect("plain stock group 1 is randomized in fight",
        call_costume(kasumi, index) == kasumi_stock0 && story[index] == kasumi_stock0);
    /* Earn mode: folded row 1 is extra costume 0x50, which must also stay untouched. */
    folded_group1_override = kasumi_extra;
    base_result = kasumi_extra;
    story[index] = kasumi_extra;
    expect("folded row 1 (extra costume) is preserved in fight",
        call_costume(kasumi, index) == kasumi_extra && story[index] == kasumi_extra);
    expect("folded row 1 (extra costume) is preserved in scene",
        call_find(kasumi) == kasumi_extra && story[index] == kasumi_extra);
    /* Out-of-range stock group 1 on an active row must NOT fall back to COSTUME_ID. */
    stock_table_status[1] = 0;
    folded_group1_override = kasumi_stock2;
    base_result = kasumi_stock2;
    story[index] = kasumi_stock2;
    expect("active row out-of-range stock group 1 does not fall back",
        call_costume(kasumi, index) == kasumi_stock2 && story[index] == kasumi_stock2);
    /* Default CPU Costumes setting leaves both fight and scene untouched. */
    recomp_cpu_costume_set_enabled(false);
    stock_table_status[1] = 1;
    base_result = kasumi_stock1;
    story[index] = kasumi_stock2;
    expect("Default leaves fight untouched", call_costume(kasumi, index) == kasumi_stock1);
    expect("Default leaves scene untouched", call_find(kasumi) == kasumi_stock2 && story[index] == kasumi_stock2);

    /* Story cutscene overwrites SIDE_SETUP[0] with an opponent actor (e.g.
       sc 0x53 puts Leifang in slot 0 while Tina is the story player). When
       the opponent's random pick lands on a plain group (0/1), fighter_costume
       called mid-cutscene (0xc92c0) must compare against STORY_PLAYER_CHAR/COS
       instead of SIDE_SETUP[0] so it does not self-collide and diverge. */
    begin();
    same_compare_args = true;
    unlocked_groups = 2u;
    const uint8_t leifang = 0x0cu, leifang_plain = plain(leifang);
    story_player_char = 0x01u; /* Tina */
    story_player_cos = 0x00u;
    side_setup[0] = 1u; /* P1 human */
    opponents[1] = leifang;
    story[1] = leifang_plain;
    const uint32_t cutscene_pick = call_find(leifang);
    /* Cutscene script puts Leifang in SIDE_SETUP[0] wearing cutscene_pick. */
    side_setup[1] = leifang;
    side_setup[2] = (uint8_t)cutscene_pick;
    base_result = story[1];
    expect("cutscene actor in SIDE_SETUP[0] does not self-collide",
        call_costume(leifang, 1u) == cutscene_pick && story[1] == cutscene_pick);

    /* Real collision against STORY_PLAYER_CHAR/COS is still avoided even when
       SIDE_SETUP[0] holds a different cutscene actor. */
    begin();
    same_compare_args = true;
    unlocked_groups = 2u;
    story_player_char = leifang;
    story_player_cos = leifang_plain;
    side_setup[0] = 1u;
    side_setup[1] = 0x06u; /* Gen Fu in slot 0 */
    side_setup[2] = 0x00u;
    opponents[1] = leifang;
    story[1] = leifang_plain;
    base_result = leifang_plain;
    const uint32_t non_mirror = call_costume(leifang, 1u);
    expect("Story player costume collision is avoided via STORY_PLAYER_CHAR/COS",
        non_mirror == (uint32_t)(leifang_plain + 1u) && story[1] == non_mirror);

    /* Tengu's scripted Story alt costume (group 1, paired with hardcoded
       LIT(1) pre-scenes 0x6a/0x6c) stays intact in Story mode while group 0
       (pre-scenes 0x69/0x6b) still randomizes consistently, and other modes
       still randomize group 1. */
    const uint8_t tengu = 0x11u, tengu_g0 = plain(tengu), tengu_g1 = (uint8_t)(tengu_g0 + 1u);
    begin();
    unlocked_groups = 1u;
    story_player_char = 0x05u; /* Kasumi */
    opponents[6] = tengu;
    story[6] = tengu_g1;
    base_result = tengu_g1;
    expect("Tengu Story scripted group 1 stays in fight",
        call_costume(tengu, 6u) == tengu_g1 && story[6] == tengu_g1);
    expect("Tengu Story scripted group 1 stays in scene",
        call_find(tengu) == tengu_g1 && story[6] == tengu_g1);
    /* Group 0 in Story (0x69/0x6b) still randomizes and agrees across scene &
       fight. The first opponent's low bit flips the hash's, so with two groups
       exactly one of these runs changes his costume. */
    unsigned tengu_changed = 0u;
    for (uint8_t first = 0u; first < 2u; ++first) {
        begin();
        unlocked_groups = 2u;
        story_player_char = 0x05u;
        opponents[0] = first;
        opponents[6] = tengu;
        story[6] = tengu_g0;
        const uint32_t tengu_scene = call_find(tengu);
        base_result = story[6];
        expect("Tengu Story group 0 agrees between scene and fight",
            story[6] == tengu_scene && call_costume(tengu, 6u) == tengu_scene);
        tengu_changed += tengu_scene != tengu_g0;
    }
    expect("Tengu Story group 0 still randomizes", tengu_changed == 1u);
    /* Outside Story (e.g. Time Attack), Tengu group 1 is still plain and replaced. */
    begin();
    battle_mode = 4u;
    unlocked_groups = 1u;
    base_result = tengu_g1;
    expect("Tengu group 1 still randomizes outside Story", call_costume(tengu, 6u) == tengu_g0);

    /* Bass Story's scripted Tina group 1 (paired with LIT(1) ending sc 0x26)
       stays intact in Bass's Story, while other Story runs still treat Tina
       group 1 as plain. */
    const uint8_t tina = 0x01u, tina_g0 = plain(tina), tina_g1 = (uint8_t)(tina_g0 + 1u);
    begin();
    unlocked_groups = 1u;
    story_player_char = 0x09u; /* Bass */
    opponents[5] = tina;
    story[5] = tina_g1;
    base_result = tina_g1;
    expect("Bass Story keeps Tina's scripted group 1",
        call_costume(tina, 5u) == tina_g1 && story[5] == tina_g1);
    begin();
    unlocked_groups = 1u;
    story_player_char = 0x0cu; /* Leifang */
    opponents[1] = tina;
    story[1] = tina_g1;
    base_result = tina_g1;
    expect("non-Bass Story still randomizes Tina's plain group 1",
        call_costume(tina, 1u) == tina_g0 && story[1] == tina_g0);

    /* Folded stock recolors, stock-attached add-ons and multi-color standalone
       extra rows must all be reachable under Random (not stuck on column 0). */
    {
        static const struct { uint8_t group, variant, id; } zack_entries[] = {
            {0u, 0u, 0u},
            {1u, 0u, 1u}, {1u, 1u, 5u}, {1u, 2u, 80u}, /* stock 1 + folded stock 5 + s05_0 */
            {2u, 0u, 2u}, {2u, 1u, 6u},                /* stock 2 + folded stock 6 */
            {3u, 0u, 3u}, {4u, 0u, 4u}, {5u, 0u, 7u},
            {6u, 0u, 81u}, {6u, 1u, 82u},              /* standalone extra row, 2 colors */
        };
        static const uint8_t zack_col0[7] = {0u, 1u, 2u, 3u, 4u, 7u, 81u};
        const unsigned zack_n = (unsigned)(sizeof zack_entries / sizeof zack_entries[0]);
        unsigned seen = 0u, unexpected = 0u;
        uint8_t run_for_folded5 = 0xffu, run_for_extra80 = 0xffu;
        for (unsigned run = 0u; run < 256u; ++run) {
            begin();
            battle_mode = 4u;
            unlocked_groups = 7u;
            memcpy(col0_ids, zack_col0, sizeof zack_col0);
            col0_ids_count = 7u;
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u;
            stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = zack_n;
            for (unsigned i = 0u; i < zack_n; ++i) {
                list_entries[i] = (RecompCostumeEntry){
                    .group = zack_entries[i].group,
                    .variant = zack_entries[i].variant,
                    .raw_id = zack_entries[i].id,
                };
            }
            team[0] = (uint8_t)run;
            opponents[2] = 0u;
            base_result = 0u;
            const uint32_t picked = call_costume(0u, 2u);
            bool found = false;
            for (unsigned i = 0u; i < zack_n; ++i) {
                if (picked == zack_entries[i].id) {
                    seen |= 1u << i;
                    found = true;
                }
            }
            if (!found) ++unexpected;
            if (picked == 5u && run_for_folded5 == 0xffu) run_for_folded5 = (uint8_t)run;
            if (picked == 80u && run_for_extra80 == 0xffu) run_for_extra80 = (uint8_t)run;
        }
        expect("all Zack folded stock recolors and extra color variants are reachable",
            seen == ((1u << zack_n) - 1u) && unexpected == 0u);

        /* Same pick on repeat lookups in Time Attack, and scene/fight agreement in Story. */
        expect("found runs selecting folded stock 5 and stock-attached 80",
            run_for_folded5 != 0xffu && run_for_extra80 != 0xffu);
        if (run_for_folded5 != 0xffu && run_for_extra80 != 0xffu) {
            const uint8_t target_runs[2] = {run_for_folded5, run_for_extra80};
            const uint8_t target_ids[2] = {5u, 80u};
            for (unsigned t = 0u; t < 2u; ++t) {
                begin();
                battle_mode = 4u;
                unlocked_groups = 7u;
                memcpy(col0_ids, zack_col0, sizeof zack_col0);
                col0_ids_count = 7u;
                stock_table_on = true;
                stock_table_status[0] = stock_table_status[1] = 1;
                stock_table_ids[0] = 0u;
                stock_table_ids[1] = 1u;
                list_entries_on = true;
                list_entries_count = zack_n;
                for (unsigned i = 0u; i < zack_n; ++i) {
                    list_entries[i] = (RecompCostumeEntry){
                        .group = zack_entries[i].group,
                        .variant = zack_entries[i].variant,
                        .raw_id = zack_entries[i].id,
                    };
                }
                team[0] = target_runs[t];
                opponents[2] = 0u;
                base_result = 0u;
                const uint32_t p1 = call_costume(0u, 2u);
                const uint32_t p2 = call_costume(0u, 2u);
                expect("repeat lookup returns same folded variant", p1 == target_ids[t] && p2 == p1);

                /* Story scene and fight agree on the folded variant. */
                battle_mode = 3u;
                story[2] = 0u;
                const uint32_t scene_pick = call_find(0u);
                base_result = story[2];
                const uint32_t fight_pick = call_costume(0u, 2u);
                expect("Story scene and fight agree on folded variant",
                    scene_pick == target_ids[t] && story[2] == target_ids[t] && fight_pick == scene_pick);
            }
        }

        /* Default and Online keep the game's pick untouched and skip list_entries. */
        begin();
        recomp_cpu_costume_set_enabled(false);
        stock_table_on = true;
        stock_table_status[0] = stock_table_status[1] = 1;
        stock_table_ids[0] = 0u; stock_table_ids[1] = 1u;
        list_entries_on = true;
        list_entries_count = zack_n;
        for (unsigned i = 0u; i < zack_n; ++i) list_entries[i].raw_id = zack_entries[i].id;
        base_result = 0u;
        expect("Default ignores folded list_entries", call_costume(0u, 2u) == 0u && list_entries_calls == 0u);
        begin();
        recomp_cpu_costume_set_online(true);
        list_entries_on = true;
        list_entries_count = zack_n;
        for (unsigned i = 0u; i < zack_n; ++i) list_entries[i].raw_id = zack_entries[i].id;
        battle_mode = 4u;
        base_result = plain(0u);
        expect("Online ignores folded list_entries", call_costume(0u, 2u) == plain(0u) && list_entries_calls == 0u);
        recomp_cpu_costume_set_online(false);
        call_costume(0u, 2u);
        expect("Offline uses folded list_entries", list_entries_calls == 1u);
    }

    /* No DOA1 leaves out both games' costumes, and keeps the game's pick when nothing else is left. */
    {
        bool worn[4] = {false};
        for (unsigned run = 0u; run < 64u; ++run) {
            begin();
            recomp_cpu_costume_set_doa1(run < 32u);
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u; stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = 4u;
            list_entries[0] = (RecompCostumeEntry){.raw_id = 40u, .source = RECOMP_COSTUME_SOURCE_DOA1U};
            list_entries[1] = (RecompCostumeEntry){.raw_id = 41u, .source = RECOMP_COSTUME_SOURCE_DOA1};
            list_entries[2] = (RecompCostumeEntry){.raw_id = 42u, .source = RECOMP_COSTUME_SOURCE_DOA3};
            list_entries[3] = (RecompCostumeEntry){.raw_id = 43u, .source = RECOMP_COSTUME_SOURCE_DOA2U};
            base_result = 0u;
            opponents[0] = (uint8_t)run;
            const uint32_t pick = call_costume(0u, 2u);
            if (run < 32u) {
                if (pick >= 40u && pick < 44u) worn[pick - 40u] = true;
            } else {
                expect("No DOA1 picks another game's costume", pick == 42u || pick == 43u);
            }
        }
        expect("Random picks every game's costumes", worn[0] && worn[1] && worn[2] && worn[3]);
        list_entries_count = 2u;
        base_result = 0u;
        expect("No DOA1 with nothing else keeps the game's pick", call_costume(0u, 2u) == 0u);
        recomp_cpu_costume_set_doa1(true);
    }

    /* Kasumi Story: folded stock group 1 (id 1) stays consistent between scene
       and fight even though id 1 still passes is_plain_costume on the second call. */
    {
        unsigned hit_g1 = 0u;
        for (unsigned run = 0u; run < 32u; ++run) {
            begin();
            battle_mode = 3u;
            unlocked_groups = 1u;
            col0_ids[0] = 0u;
            col0_ids_count = 1u;
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u;
            stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = 2u;
            list_entries[0] = (RecompCostumeEntry){.group = 0u, .variant = 0u, .raw_id = 0u};
            list_entries[1] = (RecompCostumeEntry){.group = 0u, .variant = 1u, .raw_id = 1u};
            team[0] = (uint8_t)run;
            opponents[2] = 5u;
            opponents[4] = 0x0eu; /* keep character 5 unique in opponents[] */
            story[2] = 0u;
            const uint32_t s = call_find(5u);
            base_result = story[2];
            const uint32_t f = call_costume(5u, 2u);
            expect("Kasumi folded stock group 1 agrees across scene and fight",
                s == f && story[2] == s && (s == 0u || s == 1u));
            if (s == 1u) ++hit_g1;
        }
        expect("Kasumi folded stock group 1 is reachable in Story", hit_g1 > 0u);
    }

    /* Lei Fang row 0 merges 4 stock recolors (1/6/10/15) behind 0; each color
       appears once at its base hairstyle, never duplicating alt hairstyles. */
    {
        static const uint8_t lf_colors[5] = {0u, 1u, 6u, 10u, 15u};
        unsigned seen = 0u, bad = 0u;
        for (unsigned run = 0u; run < 128u; ++run) {
            begin();
            battle_mode = 4u;
            unlocked_groups = 1u;
            col0_ids[0] = 0u;
            col0_ids_count = 1u;
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u;
            stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = 5u;
            for (unsigned i = 0u; i < 5u; ++i)
                list_entries[i] = (RecompCostumeEntry){.group = 0u, .variant = (uint8_t)i, .raw_id = lf_colors[i]};
            opponents[0] = (uint8_t)run;
            base_result = 0u;
            const uint32_t picked = call_costume(12u, 1u);
            bool ok = false;
            for (unsigned i = 0u; i < 5u; ++i)
                if (picked == lf_colors[i]) { seen |= 1u << i; ok = true; }
            if (!ok) ++bad;
        }
        expect("Lei Fang folded qipaos 1/6/10/15 are all reachable", seen == 0x1fu && bad == 0u);
    }

    /* No player clash with folded variants (single and tag): when the player
       wears column 0 or a folded variant, random_pick steps to a non-clashing
       folded variant instead of colliding. */
    {
        bool single_avoids_col0 = true, single_avoids_folded = true, tag_avoids_both = true;
        for (unsigned run = 0u; run < 32u; ++run) {
            begin();
            battle_mode = 4u;
            same_compare_args = true;
            unlocked_groups = 1u;
            col0_ids[0] = 1u;
            col0_ids_count = 1u;
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u;
            stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = 2u;
            list_entries[0] = (RecompCostumeEntry){.group = 1u, .variant = 0u, .raw_id = 1u};
            list_entries[1] = (RecompCostumeEntry){.group = 1u, .variant = 1u, .raw_id = 5u};
            opponents[0] = (uint8_t)run;
            side_setup[0] = 1u; /* side 0 is human */
            side_setup[1] = 0u; /* Zack */
            side_setup[2] = 1u; /* player wears stock 1 */
            base_result = 0u;
            if (call_costume(0u, 1u) != 5u) single_avoids_col0 = false;

            side_setup[2] = 5u; /* player wears folded stock 5 */
            if (call_costume(0u, 1u) != 1u) single_avoids_folded = false;

            /* Tag: player team wears both 1 and 5 -> CPU picks stock-attached 80. */
            tag_match = 1u;
            list_entries_count = 3u;
            list_entries[2] = (RecompCostumeEntry){.group = 1u, .variant = 2u, .raw_id = 80u};
            tag_characters[0] = 0u; tag_costumes[0] = 1u;
            tag_characters[1] = 0u; tag_costumes[1] = 5u;
            if (call_costume(0u, 1u) != 80u) tag_avoids_both = false;
        }
        expect("player wearing col 0 avoids clash by picking folded variant", single_avoids_col0);
        expect("player wearing folded variant avoids clash by picking col 0", single_avoids_folded);
        expect("tag player wearing both variants avoids clash via stock-attached add-on", tag_avoids_both);
    }

    /* Earn mode lock respected: only unlocked entries returned by list_entries
       can be picked; locked stock costumes (including folded children of locked
       parents like Hitomi 13 behind 12) never appear. */
    {
        static const uint8_t hitomi_earn[5] = {0u, 1u, 2u, 3u, 80u};
        unsigned seen = 0u, locked_picked = 0u;
        for (unsigned run = 0u; run < 128u; ++run) {
            begin();
            battle_mode = 4u;
            unlocked_groups = 5u;
            stock_table_on = true;
            stock_table_status[0] = stock_table_status[1] = 1;
            stock_table_ids[0] = 0u;
            stock_table_ids[1] = 1u;
            list_entries_on = true;
            list_entries_count = 5u;
            for (unsigned i = 0u; i < 5u; ++i)
                list_entries[i] = (RecompCostumeEntry){.group = (uint8_t)i, .variant = 0u, .raw_id = hitomi_earn[i]};
            opponents[0] = (uint8_t)run;
            base_result = 0u;
            const uint32_t picked = call_costume(21u, 1u);
            bool ok = false;
            for (unsigned i = 0u; i < 5u; ++i)
                if (picked == hitomi_earn[i]) { seen |= 1u << i; ok = true; }
            if (!ok) ++locked_picked;
        }
        expect("Earn mode never picks locked stock costumes", seen == 0x1fu && locked_picked == 0u);
    }

    /* Unmodded fighter (1:1 unfolded entries): picks match the original
       COSTUME_ID path identically across runs. */
    {
        bool identical = true;
        for (unsigned run = 0u; run < 32u; ++run) {
            begin();
            battle_mode = 4u;
            unlocked_groups = 6u;
            opponents[0] = (uint8_t)run;
            base_result = plain(3u);
            const uint32_t legacy = call_costume(3u, 2u);

            begin();
            battle_mode = 4u;
            unlocked_groups = 6u;
            list_entries_on = true;
            list_entries_count = 6u;
            for (unsigned g = 0u; g < 6u; ++g)
                list_entries[g] = (RecompCostumeEntry){.group = (uint8_t)g, .variant = 0u, .raw_id = (uint8_t)(plain(3u) + g)};
            opponents[0] = (uint8_t)run;
            base_result = plain(3u);
            const uint32_t listed = call_costume(3u, 2u);
            if (legacy != listed) identical = false;
        }
        expect("unmodded fighter picks match pre-merge behavior identically", identical);
    }

    if (failures == 0) puts("cpu costume tests passed");
    return failures != 0;
}
