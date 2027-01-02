/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cpu_costume.h"
#include "christie.h"
#include "extra_costumes.h"
#include "kernel_abi.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* battle_get_fighter_costume (0xc6b00, cdecl character, opponent index)
   gives each CPU opponent its costume in Story (mode 3), Time Attack (4),
   Survival (6) and Team (7). Other callers ask again during a run, so a
   random pick is keyed by the run's opponent lists and stays the same. Only
   the game's plain picks change: costume 1, or costume 2 when the player
   wears costume 1. Story's own picks (a costume about to unlock, Kasumi's
   clone) stay. Story's scenes read its per-opponent costume array (0x8a393c)
   instead, through battle_find_opponent_costume (0xc3ee0, cdecl character),
   which the scene scripts' costume opcodes (scene_resolve_costume_code 0x66ac0)
   call, often before the
   fight asks; both hooks make the same pick and write it back there, so a
   scene shows the costume the fight uses. */
enum {
    FIGHTER_COSTUME = 0x000c6b00u,
    FIND_OPPONENT_COSTUME = 0x000c3ee0u,
    COSTUME_ID = 0x0011e570u,        /* cdecl (character, group, column, side) */
    UNLOCKED_GROUPS = 0x0011e410u,   /* cdecl (character, side) */
    SAME_COSTUME = 0x000c5490u,      /* cdecl (character, costume, character, costume) */
    BATTLE_MODE = 0x0087cfa0u,
    TAG_MATCH = 0x0087d49du,
    SIDE_SETUP = 0x0087ae30u,        /* +1 character, +2 costume; sides 0x94 apart */
    TAG_CHARACTERS = 0x0087ae0cu,    /* two per side, seven apart */
    TAG_COSTUMES = 0x0087d24cu,
    STORY_PLAYER_CHAR = 0x008a3829u, /* story player character; SIDE_SETUP holds cutscene actors */
    STORY_PLAYER_COS = 0x008a382au,  /* story player costume */
    OPPONENT_LIST = 0x008a3a08u,     /* seven opponents */
    TEAM_LIST = 0x008a3a24u,         /* opponent pairs */
    STORY_COSTUMES = 0x008a393cu,    /* seven opponent costumes, by story bout */
    CHAR_TINA = 0x01u,
    CHAR_BASS = 0x09u,
    CHAR_TENGU = 0x11u,
    MAX_COSTUME_ENTRIES = RECOMP_EXTRA_COSTUME_FIRST + RECOMP_EXTRA_COSTUME_SLOTS,
};

extern void sub_000C6B00(void);
extern void sub_000C3EE0(void);

static bool chosen, online_session, doa1_allowed = true;
static uint32_t seed;

void recomp_cpu_costume_install(bool online)
{
    const char *value = getenv("RECOMP_RANDOM_CPU_COSTUMES");
    online_session = online;
    chosen = value != NULL && strcmp(value, "1") == 0;
    struct timespec now;
    timespec_get(&now, TIME_UTC); /* nanoseconds, so quick reboots still differ */
    seed = ((uint32_t)now.tv_sec * 2654435761u ^ (uint32_t)now.tv_nsec) | 1u;
}

static bool enabled(void) { return chosen && !online_session; }

void recomp_cpu_costume_set_online(bool online) { online_session = online; }

static uint32_t hash_bytes(uint32_t hash, const uint8_t *bytes, uint32_t size)
{
    for (uint32_t i = 0u; i < size; ++i) hash = (hash ^ bytes[i]) * 16777619u; /* FNV-1a */
    return hash;
}

/* The same run, character and index give the same pick, so every lookup in a
   run agrees. */
static unsigned run_pick(uint8_t character, uint8_t index, unsigned choices)
{
    uint32_t hash = 2166136261u ^ seed;
    hash = hash_bytes(hash, recomp_memory(OPPONENT_LIST, 7u), 7u);
    hash = hash_bytes(hash, recomp_memory(TEAM_LIST, 16u), 16u);
    const uint8_t key[2] = {character, index};
    hash = hash_bytes(hash, key, 2u);
    return choices == 0u ? 0u : (unsigned)(hash % choices);
}

static uint8_t call_byte(uint32_t function, uint32_t a, uint32_t b, uint32_t c, uint32_t d, unsigned count)
{
    const uint32_t arguments[4] = {a, b, c, d};
    const uint32_t eax = recomp_runtime.registers.eax; /* the game's pick, which every return keeps */
    kernel_call_guest(function, arguments, count);
    const uint8_t value = (uint8_t)recomp_runtime.registers.eax;
    recomp_runtime.registers.eax = eax;
    return value;
}

static bool wears_player_costume(uint8_t character, uint8_t costume)
{
    /* Story cutscenes overwrite SIDE_SETUP[0/1] with script actors (0x68790,
       0x672c0), which would make an opponent in slot 0 collide with itself
       when the upcoming bout preloads mid-cutscene (0xcd850 -> 0xc92c0). */
    if (*recomp_memory(BATTLE_MODE, 1u) == 3u && *recomp_memory(TAG_MATCH, 1u) == 0u) {
        return call_byte(SAME_COSTUME, character, costume,
            *recomp_memory(STORY_PLAYER_CHAR, 1u),
            *recomp_memory(STORY_PLAYER_COS, 1u), 4u) != 0u;
    }
    const uint32_t side = *recomp_memory(SIDE_SETUP, 1u) != 1u;
    if (*recomp_memory(TAG_MATCH, 1u) == 0u) {
        return call_byte(SAME_COSTUME, character, costume, *recomp_memory(SIDE_SETUP + side * 0x94u + 1u, 1u),
            *recomp_memory(SIDE_SETUP + side * 0x94u + 2u, 1u), 4u) != 0u;
    }
    for (uint32_t i = 0u; i < 2u; ++i) {
        if (call_byte(SAME_COSTUME, character, costume, *recomp_memory(TAG_CHARACTERS + side * 7u + i, 1u),
                *recomp_memory(TAG_COSTUMES + side * 7u + i, 1u), 4u) != 0u) return true;
    }
    return false;
}

void recomp_cpu_costume_set_enabled(bool on)
{
    chosen = on;
}

void recomp_cpu_costume_set_doa1(bool allowed) { doa1_allowed = allowed; }

bool recomp_cpu_costume_enabled(void)
{
    return enabled();
}

static bool stock_costume_id(uint8_t character, uint8_t group, uint8_t *id_out)
{
    uint8_t id = 0u;
    const int stock = recomp_extra_costume_stock_id(character, group, 0u, &id);
    if (stock < 0) id = call_byte(COSTUME_ID, character, group, 0u, 0u, 4u);
    else if (stock == 0) return false;
    *id_out = id;
    return true;
}

/* Check whether the game's pick is a plain costume (stock group 0 or 1, col 0).
   extra_costumes.c folds stock groups into menu rows, so consult its original
   stock table when active instead of assuming COSTUME_ID(c, 1) is stock group 1.
   In Story mode, battle_select_opponent_mode3 (0xc6d40) explicitly assigns
   stock group 1 to Tengu (1-in-4 when Bayman is unlocked, pairing with
   hardcoded LIT(1) pre-scenes 0x6a/0x6c) and to Tina in Bass's Story (pairing
   with hardcoded LIT(1) ending scene 0x26); preserve those scripted picks so
   cutscenes and bouts stay synchronized. */
static bool is_plain_costume(uint8_t mode, uint8_t character, uint8_t picked)
{
    uint8_t id = 0u;
    if (stock_costume_id(character, 0u, &id) && picked == id) return true;
    if (mode == 3u) {
        const uint8_t story_player = *recomp_memory(STORY_PLAYER_CHAR, 1u);
        if ((character == CHAR_TENGU && story_player != CHAR_TENGU) ||
            (story_player == CHAR_BASS && character == CHAR_TINA))
            return false;
    }
    return stock_costume_id(character, 1u, &id) && picked == id;
}

/* The run's pick for a plain costume: false keeps the game's. Enumerate
   unlocked color variants via extra_costumes so folded stock recolors,
   stock-attached add-ons and multi-color extra rows are all reachable with one
   chance per outfit color (base hairstyle), matching pre-merge behavior when no
   added costumes are installed. */
static bool random_pick(uint8_t mode, uint8_t character, uint8_t index, uint8_t picked, uint8_t *costume)
{
    if (!is_plain_costume(mode, character, picked)) return false;
    const uint8_t groups = call_byte(UNLOCKED_GROUPS, character, 0u, 0u, 0u, 2u);
    RecompCostumeEntry entries[MAX_COSTUME_ENTRIES];
    unsigned count = recomp_extra_costumes_list_entries(character, 0u, entries, MAX_COSTUME_ENTRIES);
    if (count > 0u) {
        if (count > MAX_COSTUME_ENTRIES) count = MAX_COSTUME_ENTRIES;
        if (!doa1_allowed) {
            unsigned kept = 0u;
            for (unsigned i = 0u; i < count; ++i) {
                if (entries[i].source != RECOMP_COSTUME_SOURCE_DOA1U && entries[i].source != RECOMP_COSTUME_SOURCE_DOA1)
                    entries[kept++] = entries[i];
            }
            count = kept;
        }
        const unsigned first = run_pick(character, index, count);
        for (unsigned step = 0u; step < count; ++step) {
            *costume = entries[(first + step) % count].raw_id;
            if (!wears_player_costume(character, *costume)) return true;
        }
        return false;
    }
    const unsigned first = run_pick(character, index, groups);
    for (unsigned step = 0u; step < groups; ++step) {
        *costume = call_byte(COSTUME_ID, character, (uint8_t)((first + step) % groups), 0u, 0u, 4u);
        if (!wears_player_costume(character, *costume)) return true;
    }
    return false;
}

static void fighter_costume(void)
{
    const uint32_t entry = recomp_runtime.registers.esp;
    const uint8_t character = *recomp_memory(entry + 4u, 1u), index = *recomp_memory(entry + 8u, 1u);
    sub_000C6B00();
    uint32_t result = recomp_runtime.registers.eax;
    const uint8_t mode = *recomp_memory(BATTLE_MODE, 1u);
    uint8_t christie_costume;
    if ((mode == 7u || (mode == 4u && *recomp_memory(TAG_MATCH, 1u) != 0u)) &&
        recomp_christie_tag_costume(character, &christie_costume)) {
        result = (result & ~0xffu) | christie_costume;
        recomp_runtime.registers.eax = result;
    }
    if (!enabled()) return;
    if (mode != 3u && mode != 4u && mode != 6u && mode != 7u) return;
    uint8_t costume;
    if (!random_pick(mode, character, index, (uint8_t)result, &costume)) return;
    recomp_runtime.registers.eax = (result & ~0xffu) | costume;
    if (mode == 3u && index < 7u && *recomp_memory(OPPONENT_LIST + index, 1u) == character)
        *recomp_memory(STORY_COSTUMES + index, 1u) = costume;
}

/* Story's scenes ask by character; the bout is where it stands in the list. */
static void find_opponent_costume(void)
{
    if (!enabled()) {
        sub_000C3EE0();
        return;
    }
    const uint8_t character = *recomp_memory(recomp_runtime.registers.esp + 4u, 1u);
    sub_000C3EE0();
    if (*recomp_memory(BATTLE_MODE, 1u) != 3u) return;
    uint8_t index = 0u;
    while (index < 7u && *recomp_memory(OPPONENT_LIST + index, 1u) != character) ++index;
    if (index == 7u) return; /* not an opponent: the game's 0 stands */
    const uint32_t result = recomp_runtime.registers.eax;
    uint8_t costume;
    if (!random_pick(3u, character, index, (uint8_t)result, &costume)) return;
    recomp_runtime.registers.eax = (result & ~0xffu) | costume;
    *recomp_memory(STORY_COSTUMES + index, 1u) = costume;
}

RecompFunction recomp_cpu_costume_lookup_manual(uint32_t guest_address)
{
    /* Routed for every boot, so a cached lookup sees a later online switch;
       fighter_costume checks the state itself. */
    return guest_address == FIGHTER_COSTUME ? fighter_costume
         : guest_address == FIND_OPPONENT_COSTUME ? find_opponent_costume : NULL;
}
