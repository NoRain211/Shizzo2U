/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_test_harness.h"

#include <stdlib.h>

static void test_ladders_and_stats(const char *folder)
{
    /* Her CPU AI reads entry 15 of its per-stat tables, which holds her moves. */
    /* 0x13df0 and 0x149a0 are reached by tail jumps from 0x140d0 and 0x18c50, which skip the lookup: hook the callers. */
    call(0x000140d0u, 0u, 0u, 0u, 0u);
    expect("ai reply", ai_index == 15u && *(uint16_t *)(void *)b(AI_REPLY_MOVES + 30u) == 0xdfu);
    call(0x000149a0u, 0u, 0u, 0u, 0u);
    expect("ai comeback", ai_index == 0x1fu && *(uint16_t *)(void *)b(AI_COMEBACK_MOVES + 30u) == 0x185u &&
        *b(STAT_INDEX + CHRISTIE) == 0u);
    *(uint32_t *)(void *)b(0x007ca9d4u) = SIDE_CHARACTER - 1u;
    *b(SIDE_CHARACTER - 1u + 0x37u) = 12u;
    call(0x00018c50u, 0u, 0u, 0u, 0u);
    expect("ai comeback from neutral on a downed opponent", ai_index == 0x2fu && *b(STAT_INDEX + CHRISTIE) == 0u);
    *b(SIDE_CHARACTER - 1u + 0x37u) = 0u;
    call(0x00018c50u, 0u, 0u, 0u, 0u);
    expect("ai neutral keeps the disc index otherwise", ai_index == 0x20u);

    /* Her fights change no profile record; awards still run when she is only the CPU opponent. */
    call(0x00025450u, 0u, 0u, 0u, 0u);
    expect("stats skip her", stats_index == 15u && *b(STAT_INDEX + CHRISTIE) == 0u);
    *b(PLAYER_SIDE) = 0u;
    *b(PICKS) = KASUMI;
    *b(SIDE_CHARACTER) = KASUMI;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    expect("awards run when she is CPU opponent", awards == 1u);
    *b(PICKS) = CHRISTIE;
    call(0x000dc640u, 1u, 0u, 0u, 0u);
    call(0x000dc4c0u, 1u, 0u, 0u, 0u);
    expect("awards skip when player picked her", awards == 1u);
    *b(PICKS) = KASUMI;
    call(0x00297870u, 2u, 0u, 1u, 0u);
    expect("stock player still uploads against Christie", boards == 1u);

    /* Unlock-preview check treats all her costumes as unlocked; single-play counts skip her. */
    expect("all costumes unlocked for her", call(0x000dbcc0u, 1u, CHRISTIE, 0u, 0u) == 1u && dbcc0_calls == 0u);
    expect("all costumes unlocked passes others through", call(0x000dbcc0u, 1u, KASUMI, 0u, 0u) == 0u && dbcc0_calls == 1u);
    call(0x000c48c0u, 1u, 0u, 0u, 0u);
    call(0x000c48c0u, 1u, 1u, 0u, 0u);
    expect("single plays skip her side only", single_play_calls == 1u);
    *u(0x0087cfa8u) = 0x00400000u;
    *b(STAT_INDEX + KASUMI) = 5u;
    *b(STAT_INDEX + CHRISTIE) = 2u;
    *u(0x00400000u + 0x2c68u + 4u * 5u) = 10u;
    *u(0x00400000u + 0x2c68u + 4u * 2u) = 20u;
    call(0x000c8040u, 1u, 0u, 0u, 0u);
    expect("match plays bump Kasumi but not Zack",
        match_play_calls == 1u && *u(0x00400000u + 0x2c68u + 4u * 5u) == 11u &&
        *u(0x00400000u + 0x2c68u + 4u * 2u) == 20u);
    *b(STAT_INDEX + CHRISTIE) = 0u;

    /* Time Attack Single appends her into the spare byte of 0x692b94. */
    for (unsigned i = 0u; i < 14u; ++i) *b(0x00692b94u + i) = (uint8_t)i;
    *b(0x00692b94u + 14u) = 0xffu;
    *b(0x00692b94u + 15u) = 0u;
    *b(BATTLE_MODE) = 6u;
    recomp_christie_select_opponent();
    expect("other modes keep the time attack pool", ta_calls == 0u && *b(0x00692b94u + 14u) == 0xffu);
    *b(BATTLE_MODE) = 4u;
    recomp_christie_select_opponent();
    expect("time attack pool includes her", ta_calls == 1u &&
        *b(0x00692b94u + 14u) == CHRISTIE && *b(0x00692b94u + 15u) == 0xffu);

    /* Survival Single & Tag shuffle draws from the 15-fighter pool including her, without overflowing count. */
    const uint8_t stat_chars[15] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 0x11, 0x18, 0x15};
    memcpy(b(0x006959dcu), stat_chars, 15u);
    *b(0x008a3824u) = 14u;
    *b(0x008783ecu) = 0u;
    *b(TAG_MATCH) = 0u;
    *b(0x008a3a08u + 14u) = 0x5au;
    rand_seq = 0u;
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    bool saw_christie = false, saw_tengu = false, unique = true;
    for (unsigned i = 0u; i < 14u; ++i) {
        const uint8_t c = *b(0x008a3a08u + i);
        if (c == CHRISTIE) saw_christie = true;
        if (c == 0x11u) saw_tengu = true;
        for (unsigned j = i + 1u; j < 14u; ++j)
            if (*b(0x008a3a08u + j) == c) unique = false;
    }
    expect("survival single includes her without overflow",
        shuffle_calls == 0u && saw_christie && !saw_tengu && unique && *b(0x008a3a08u + 14u) == 0x5au);
    *b(TAG_MATCH) = 1u;
    *b(0x008a3824u) = 12u;
    *b(0x008783ecu) = 12u;
    *b(0x0087ae30u) = 1u;
    *b(0x0087ae0cu + 7u) = CHRISTIE;
    *b(0x0087ae0cu + 8u) = 1u;
    rand_seq = 0u;
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    bool tag_has_christie = false, tag_has_zack = false;
    for (unsigned i = 0u; i < 12u; ++i) {
        if (*b(0x008a3a08u + i) == CHRISTIE) tag_has_christie = true;
        if (*b(0x008a3a08u + i) == 2u) tag_has_zack = true;
    }
    expect("survival tag excludes active Christie without excluding Zack", !tag_has_christie && tag_has_zack);
    *b(TAG_MATCH) = 0u;
    *b(0x0087ae0cu + 7u) = 0u;
    *b(0x0087ae0cu + 8u) = 0u;

    /* Time Attack Tag & Tag Battle inject her into the 5-pair ladder and track her own costume. */
    *b(0x0087ae30u) = 1u;
    *b(0x0087ae0cu) = CHRISTIE;
    *b(0x0087d24cu) = 0u;
    *b(0x008783ecu) = 0u;
    *b(0x008a3924u) = 1u;
    rand_seq = 0u;
    *b(TAG_MATCH) = 1u;
    recomp_christie_select_opponent();
    uint8_t tag_c = 0xffu;
    expect("time attack tag places her and avoids mirror costume",
        ta_tag_calls == 1u && *b(0x008a3a24u) == CHRISTIE &&
        recomp_christie_tag_costume(CHRISTIE, &tag_c) && tag_c == 1u &&
        *b(0x0087ae0cu + 7u) == CHRISTIE && *b(0x0087d24cu + 7u) == 1u &&
        *b(SIDE_CHARACTER + 0x94u) == CHRISTIE && *b(SIDE_CHARACTER + 0x94u + 1u) == 1u);
    *b(0x008a3acdu) = 0u;
    *b(0x008a3924u) = 1u;
    rand_seq = 1u;
    *b(BATTLE_MODE) = 7u;
    recomp_christie_select_opponent();
    expect("tag battle preset skips player mirror", tag_battle_calls == 1u && *b(0x008a3a24u + 1u) == 1u);
    *b(0x008a3acdu) = 1u;
    *b(0x008a3924u) = 1u;
    rand_seq = 3u;
    recomp_christie_select_opponent();
    expect("tag battle random pairs places her", tag_battle_calls == 2u && *b(0x008a3a24u + 3u) == CHRISTIE);
    *b(BATTLE_MODE) = 0u;
    *b(TAG_MATCH) = 0u;
    *b(0x0087ae0cu) = 0u;
    *b(0x0087ae0cu + 7u) = 0u;
    *b(0x0087d24cu + 7u) = 0u;

    /* Only Time Attack and Survival feed her local ranking boards. */
    call(0x000c1440u, 2u, RANKS, RESULT, 0u);
    call(0x002b4a70u, 0u, 0u, 0u, 0u);
    expect("others rank", ranked == 1u && captured == 1u);
    *b(PLAYER_SIDE) = 1u;
    *b(PICKS + 7u) = CHRISTIE;
    *u(RESULT) = 7u;
    expect("other modes set no record", call(0x000c1440u, 2u, RANKS, RESULT, 0u) == 0u && ranked == 1u &&
        *u(RANKS) == 0xffu && *u(RANKS + 12u) == 0xffu && *u(RESULT) == 0u);
    call(0x002b4a70u, 0u, 0u, 0u, 0u);
    expect("her run goes through Live capture", captured == 2u);
    *b(PICKS + 7u) = 0u;

    /* Tag throws, no pair motion patch, tag AI moves, no tag play count. */
    const uint32_t throws = *u(0x006ac150u + 4u * CHRISTIE);
    expect("her tag throw", throws != 0u && *u(0x006ac220u + 4u * CHRISTIE) == throws &&
        *u(0x006ac1b8u + 4u * CHRISTIE) == 0u && *b(throws) == 0xffu &&
        *(uint16_t *)(void *)b(throws + 2u) == 0x190u && *(uint16_t *)(void *)b(throws + 4u) == 0xfff0u &&
        *(uint16_t *)(void *)b(throws + 14u) == 0xffffu && *(uint16_t *)(void *)b(0x006ac300u + 8u * CHRISTIE) == 0x192u);
    call(0x000d50d0u, 1u, 0u, 0u, 0u);
    expect("no pair patch", patch_index == 12u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000d3e60u, 3u, 0u, CHRISTIE, KASUMI);
    expect("no pair patch to wait for", patch_index == 0x1cu && *b(STAT_INDEX + CHRISTIE) == 0u);
    *(uint16_t *)(void *)b(0x003c1ac4u) = 0x13fu;
    *u(0x007ca870u) = PLAYER;
    *b(PLAYER + 1u) = KASUMI;
    call(0x00016320u, 0u, 0u, 0u, 0u);
    expect("others' tag ai moves", tag_moves[0] == 0x13fu);
    *b(PLAYER + 1u) = CHRISTIE;
    call(0x00017e50u, 0u, 0u, 0u, 0u);
    expect("her tag ai moves", tag_moves[0] == 0x142u && tag_moves[1] == 0u && tag_moves[2] == 0x142u &&
        *(uint16_t *)(void *)b(0x003c1ac4u) == 0x13fu);
    *b(PLAYER + 1u) = 0u;
    call(0x000c4900u, 1u, 0u, 0u, 0u);
    *b(0x0087ae0cu + 7u + 1u) = CHRISTIE;
    call(0x000c4900u, 1u, 1u, 0u, 0u);
    expect("no tag play count for her team", tag_plays == 1u);
    *b(0x0087ae0cu + 8u) = 0u;

    /* Throw links, sound bank, digest, Random swap, and Character Select legend drop. */
    memset(b(LINK_TABLE), 0x77, 60u);
    *b(SIDE_CHARACTER) = KASUMI;
    call(0x001091b0u, 1u, 1u, 0u, 0u);
    const uint32_t kept = *u(LINK_KEPT);
    expect("her links", link_seen == 0x0161u && *b(LINK_TABLE) == 0x77u && *b(LINK_TABLE + 39u) == 0x77u &&
        kept >= XBOX_KERNEL_DATA_BASE && kept < XBOX_KERNEL_DATA_BASE + XBOX_KERNEL_DATA_SIZE &&
        *(uint16_t *)(void *)b(kept + 2u) == 0x0151u);
    call(0x001091b0u, 1u, 0u, 0u, 0u);
    expect("others' links", link_seen == 0x7777u && *u(LINK_KEPT + 4u) == LINK_TABLE + 20u);

    expect("her bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1800u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x7f04u);
    static const uint16_t expected_break[3] = {0x1801u, 0x1801u, 0x1801u};
    static const uint16_t expected_stage[6] = {0x1806u, 0x1819u, 0x1819u, 0x1806u, 0x1819u, 0x1819u};
    expect("her shout tables", memcmp(b(SHOUT_BREAK), expected_break, sizeof expected_break) == 0 &&
        memcmp(b(SHOUT_STAGE), expected_stage, sizeof expected_stage) == 0);
    call(0x000d46f0u, 2u, 0u, CHRISTIE, 0u);
    expect("her bank file", bank_index == 16u && *b(STAT_INDEX + CHRISTIE) == 0u);
    call(0x000d60a0u, 1u, 0u, 0u, 0u);
    expect("her bank preload", bank_index == 16u && *b(STAT_INDEX + CHRISTIE) == 0u);

    const uint64_t digest = recomp_christie_digest();
    char cat[256];
    snprintf(cat, sizeof cat, "%s/cos01.cat", folder);
    FILE *grown = fopen(cat, "ab");
    if (grown != NULL) { fputc(1, grown); fclose(grown); }
    expect("digest", digest != 0u && recomp_christie_digest() != digest);

    *b(GRID + 15u * 20u) = 0xffu;
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("swapped with random", *u(CURSOR_COUNT) == 16u &&
        *b(CURSOR_GRID_ROW + 15u) == 16u && *b(CHARACTER_CURSOR + CHRISTIE) == 15u);
    call(0x0011e640u, 1u, SPARRING, 0u, 0u);
    expect("sparring: 2x8 without random tile", *u(CURSOR_COUNT) == 16u &&
        *b(CURSOR_GRID_ROW + 15u) == 16u && *b(CHARACTER_CURSOR + CHRISTIE) == 15u);
    *b(GRID + 15u * 20u) = 0x4fu;

    *u(0x00e65a84u) = 480u;
    *u(0x0067b4b0u) = 2u;
    *u(0x00df5e08u) = 0x00442190u;
    *b(0x00df5dd8u) = 3u;
    *u(0x00442190u + 3u * 0x20u + 4u) = 0x0013c9b0u;
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("2x8 keeps legend height", legend_height == 480u && *u(0x00e65a84u) == 480u);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("fallback 3rd row legend lower", legend_height == 492u && *u(0x00e65a84u) == 480u);
    *u(0x0067b4b0u) = 0u;
    call(0x000a0b70u, 0u, 0u, 0u, 0u);
    expect("other bars unchanged", legend_height == 480u);
}

void test_combat_and_subtitles(const char *folder)
{
    test_ladders_and_stats(folder);
    uint8_t *const cursor = b(RECORD + 0x14u);
    const uint32_t her = 0x0087ae30u, victim = 0x0087ae30u + 0x94u;

    /* Her DOA3 condition rows answer where the game's tables have none, even when
       sub_00108CB0 leaves non-zero upper bytes in EAX on AL=0. */
    *b(her + 1u) = CHRISTIE;
    *b(her + 0x37u) = 2u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x121u;
    expect("her condition row", (call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) & 0xffu) == 1u &&
        (call(0x00108cb0u, 3u, 0x006a8b28u, her, her) & 0xffu) == 0u);
    *b(her + 0x37u) = 3u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x11cu;
    expect("her 214P tracking row", (call(0x00108cb0u, 3u, 0x006a8a48u, her, her) & 0xffu) == 1u);
    *b(her + 1u) = KASUMI;
    *b(her + 0x37u) = 2u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x121u;
    expect("others' rows unchanged", (call(0x00108cb0u, 3u, 0x006a8ae8u, her, her) & 0xffu) == 0u);
    *b(her + 1u) = CHRISTIE;
    *b(victim + 0x37u) = 9u;
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x285u;
    expect("her reaction row", (call(0x00108cb0u, 3u, 0x006a8b28u, her, victim) & 0xffu) == 1u);

    /* Like DOA3, her move 0x113 does not turn her after it hits. */
    *b(her + 0x37u) = 3u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x113u;
    turns = 0u;
    call(0x0010f230u, 2u, 0u, 1u, 0u);
    expect("her 0x113 unturned", turns == 0u && last_esp_delta == 4);
    call(0x0010f230u, 2u, 0u, 2u, 0u);
    *b(her + 1u) = KASUMI;
    call(0x0010f230u, 2u, 0u, 1u, 0u);
    expect("other turns unchanged", turns == 2u);
    *b(her + 1u) = CHRISTIE;

    /* continue_play_loser_line delegates for others and plays Christie's voice (and subtitles once loaded). */
    for (uint32_t i = 0u; i < 6u; ++i) *u(CONTINUE_SUB_TABLE + 4u * i) = 0x00500000u + 0x10u * i;
    *b(MATCH_WINNER) = 0u; /* loser is side 1 */
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    *u(CONTINUE_DURATION) = 0u;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    expect("continue delegates for non-Christie loser",
        continue_orig_calls == 1u && sfx_queue_calls == 0u && continue_sub_calls == 0u && *u(CONTINUE_DURATION) == 0u);
    *b(her + 1u) = KASUMI;
    *b(victim + 1u) = CHRISTIE;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    expect("continue without subtitles still queues voice and duration",
        continue_orig_calls == 1u && sfx_queue_calls == 1u &&
        sfx_queue_args[0] == 1u && sfx_queue_args[1] == 0x8319u && sfx_queue_args[2] == 0u &&
        *u(CONTINUE_DURATION) == 0xb4u && continue_sub_calls == 0u && last_esp_delta == 4);
    *b(her + 1u) = CHRISTIE;

    /* Command list / Exercise hooks swap stat slot 0 to Christie's relocated blob only for her. */
    const uint32_t zack_pages = 0x00445bacu, zack_counts = 0x00445bc8u;
    const uint32_t zack_title = 0x003c3d48u, zack_jp = 0x00446eb8u;
    *u(CMD_LIST_PAGES) = zack_pages;
    *u(CMD_LIST_COUNTS) = zack_counts;
    *u(CMD_LIST_TITLES) = zack_title;
    *u(CMD_LIST_JP_WIDTHS) = zack_jp;
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    cmd_list_calls = 0u;
    call(0x0028d580u, 1u, 1u, 0u, 0u);
    expect("command list leaves non-Christie side on disc tables",
        cmd_list_calls == 1u && cmd_list_seen[0] == zack_pages && cmd_list_seen[1] == zack_counts &&
        cmd_list_seen[2] == zack_title && cmd_list_seen[3] == zack_jp);
    call(0x0028d580u, 1u, 0u, 0u, 0u);
    const uint32_t her_pages = cmd_list_seen[0], her_counts = cmd_list_seen[1], her_title = cmd_list_seen[2];
    const uint32_t page0 = her_pages >= RUNNER_MEMORY ? *u(her_pages) : 0u;
    const uint32_t en_ptr = page0 >= RUNNER_MEMORY ? *u(page0) : 0u;
    const uint32_t inp_ptr = page0 >= RUNNER_MEMORY ? *u(page0 + 12u) : 0u;
    const uint32_t mv_ptr = page0 >= RUNNER_MEMORY ? *u(page0 + 20u) : 0u;
    const uint16_t want_title[] = {'C', 'H', 'R', 'I', 'S', 'T', 'I', 'E', 0u};
    const uint16_t want_en[] = {'J', 'a', 'b', 0u};
    const uint16_t want_inp[] = {'6', 'F', 0u};
    expect("command list relocates and swaps for Christie side",
        cmd_list_calls == 2u && her_pages >= RUNNER_MEMORY && her_counts >= RUNNER_MEMORY &&
        cmd_list_seen[3] == 0u && *b(her_counts) == 2u && *b(her_counts + 1u) == 0u &&
        memcmp(b(her_title), want_title, sizeof want_title) == 0 &&
        en_ptr >= RUNNER_MEMORY && memcmp(b(en_ptr), want_en, sizeof want_en) == 0 &&
        *u(page0 + 8u) == 0x31u && *u(page0 + 48u + 8u) == 0x39u &&
        inp_ptr >= RUNNER_MEMORY && memcmp(b(inp_ptr), want_inp, sizeof want_inp) == 0 &&
        mv_ptr >= RUNNER_MEMORY && *(uint16_t *)(void *)b(mv_ptr) == 0x0141u &&
        *(uint16_t *)(void *)b(mv_ptr - 2u) == 0xffffu &&
        *u(CMD_LIST_PAGES) == zack_pages && *u(CMD_LIST_COUNTS) == zack_counts &&
        *u(CMD_LIST_TITLES) == zack_title && *u(CMD_LIST_JP_WIDTHS) == zack_jp);
    /* Exercise header (0x28cf30) swaps Christie's 6-language "While running" strings over
       0x670bb8[0x3d2] and passes sit=0x31 only for her running (sit=0x39) entries. */
    const uint32_t crouch_row = LOCALIZED_TEXT_TABLE + CMD_LIST_CROUCH_TEXT_ID * 6u * 4u;
    for (unsigned lang = 0u; lang < 6u; ++lang) *u(crouch_row + lang * 4u) = 0x00500000u + lang * 0x10u;
    const uint32_t entry_buf = BUFFER + 0x100u;
    memset(b(entry_buf), 0, 48u);
    *b(SPARRING_EXERCISE_SIDE) = 0u;
    *u(entry_buf + 8u) = 0x39u;
    cmd_list_header_calls = 0u;
    call(0x0028cf30u, 2u, entry_buf, 0x26u, 0u);
    bool running_texts_ok = true;
    for (unsigned lang = 0u; lang < 6u; ++lang) {
        const uint16_t want[3] = {'R', (uint16_t)('0' + lang), 0u};
        if (cmd_list_header_texts[lang] < RUNNER_MEMORY ||
            memcmp(b(cmd_list_header_texts[lang]), want, sizeof want) != 0 ||
            *u(crouch_row + lang * 4u) != 0x00500000u + lang * 0x10u)
            running_texts_ok = false;
    }
    expect("exercise header swaps and restores 6-language running label for Christie",
        cmd_list_header_calls == 1u && cmd_list_header_sit == 0x31u &&
        *u(entry_buf + 8u) == 0x39u && running_texts_ok);
    *u(entry_buf + 8u) = 0x31u;
    call(0x0028cf30u, 2u, entry_buf, 0x26u, 0u);
    expect("exercise header keeps crouching label unchanged",
        cmd_list_header_calls == 2u && cmd_list_header_sit == 0x31u &&
        cmd_list_header_texts[1] == 0x00500010u);
    *b(SPARRING_EXERCISE_SIDE) = 1u; /* KASUMI */
    *u(entry_buf + 8u) = 0x39u;
    call(0x0028cf30u, 2u, entry_buf, 0x26u, 0u);
    expect("exercise header ignores non-Christie side",
        cmd_list_header_calls == 3u && cmd_list_header_sit == 0x39u &&
        cmd_list_header_texts[1] == 0x00500010u);
    *b(SPARRING_EXERCISE_SIDE) = 0u;

    call(0x0028b590u, 3u, CHRISTIE, 0u, 0u);
    const bool next_todo_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b760u, 3u, KASUMI, 0u, 0u);
    const bool next_other_ok = cmd_list_seen[0] == zack_pages;
    call(0x0028b4c0u, 2u, her, 0u, 0u);
    const bool match_her_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b8f0u, 2u, 0u, 0u, 0u);
    const bool input_her_ok = cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages;
    call(0x0028b3a0u, 1u, 0u, 0u, 0u);
    call(0x0028d3c0u, 1u, 0u, 0u, 0u);
    call(0x0028d960u, 1u, 0u, 0u, 0u);
    expect("exercise and input command list hooks swap for Christie",
        next_todo_ok && next_other_ok && match_her_ok && input_her_ok &&
        cmd_list_seen[0] == her_pages && *u(CMD_LIST_PAGES) == zack_pages);

    /* Her 4P+K charge (class 13) ends in its strike; hit reactions with id 0x116 (class 9) do not. */
    *b(her + 0x37u) = 13u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("an older import's charge ends in its strike", *(uint16_t *)(void *)b(her + 0x32u) == 0x117u);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    end_entry_move = 0u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    end_entry_move = 0x16au;
    expect("a current import's charge ends standing", *(uint16_t *)(void *)b(her + 0x32u) == 0u);
    *b(her + 0x37u) = 9u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("reaction 0x116 does not trigger charge strike", *(uint16_t *)(void *)b(her + 0x32u) == 0x16au);
    *b(her + 0x37u) = 13u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x115u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("her other ends unchanged", *(uint16_t *)(void *)b(her + 0x32u) == 0x16au);
    *b(her + 1u) = KASUMI;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x116u;
    call(0x0010eff0u, 1u, 0u, 0u, 0u);
    expect("others' ends unchanged", *(uint16_t *)(void *)b(her + 0x32u) == 0x16au);

    /* Optional DOA4 slope throws (edges.bin): no-op without edges.bin, then active for her throws only. */
    memset(b(0x004417f0u), 0x55, 56u);
    *(uint16_t *)(void *)b(0x004417f0u + 4u) = 0x0153u;
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = 0u;
    *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *b(victim + 0x36u) = 1u; *b(victim + 0x37u) = 10u;
    call(0x0010bec0u, 1u, 0u, 0u, 0u);
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("no edges.bin leaves ledge table alone",
        ledge_try_seen == 0x0153u && ledge_phase_seen == 0x0153u && ledge_fall_seen == 0x0153u);
    const uint64_t digest_no_edges = recomp_christie_digest();
    write_edges(folder);
    expect("reinstall with edges.bin", recomp_christie_install(folder) && recomp_christie_digest() != digest_no_edges);
    call(0x0010bec0u, 1u, 0u, 0u, 0u);
    expect("ledge_try swaps for her and restores",
        ledge_try_seen == 0x01aau && *(uint16_t *)(void *)b(0x004417f0u + 4u) == 0x0153u);
    call(0x0010bec0u, 1u, 1u, 0u, 0u);
    expect("ledge_try keeps Zack's rows", ledge_try_seen == 0x0153u);
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    expect("ledge_phase swaps for her attacker", ledge_phase_seen == 0x01aau);
    call(0x0010ba60u, 2u, 1u, 0u, 0u);
    expect("ledge_phase swaps for her victim", ledge_phase_seen == 0x01aau);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("ledge_fall swaps when she throws", ledge_fall_seen == 0x01aau);
    *b(her + 0x36u) = 1u; *b(her + 0x37u) = 10u;
    *b(victim + 0x36u) = 0u; *b(victim + 0x37u) = 4u;
    call(0x0010ba60u, 2u, 0u, 0u, 0u);
    call(0x0010ebe0u, 0u, 0u, 0u, 0u);
    expect("Zack throwing Christie keeps Zack's ledge rows",
        ledge_phase_seen == 0x0153u && ledge_fall_seen == 0x0153u);
    *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *b(victim + 0x36u) = 1u; *b(victim + 0x37u) = 10u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1aau;
    expect("e1 chains to fall", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1aeu);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1acu;
    expect("e2 chains to fall", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1aeu);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1aeu;
    expect("fall chains to land", call(0x0010eff0u, 1u, 0u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(her + 0x32u) == 0x1b0u);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1abu;
    expect("victim e1+1 chains to fall+1", call(0x0010eff0u, 1u, 1u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(victim + 0x32u) == 0x1afu);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1afu;
    expect("victim fall+1 chains to land+1", call(0x0010eff0u, 1u, 1u, 0u, 0u) == 0u && *(uint16_t *)(void *)b(victim + 0x32u) == 0x1b1u);

    /* White Storm fup (0x1b2/0x1b3) extends DOA4's -6.03m drop by -11.82m across frames 25..51. */
    const uint32_t pose = 0x00c00200u;
    float px = 0.0f, py0 = 0.0f, py4 = 0.0f;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b2u;
    call(0x000e3df0u, 3u, 0u, pose, 25u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    expect("fup frame 25 unchanged", py0 == 1.0f);
    call(0x000e3df0u, 3u, 0u, pose, 38u);
    memcpy(&px, b(pose), 4u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 38 midpoint quadratic drop", px == 2.0f && py0 > -1.96f && py0 < -1.95f && py4 == py0);
    call(0x000e3df0u, 3u, 0u, pose, 51u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 51 full extra drop on thrower", py0 > -10.83f && py0 < -10.81f && py4 == py0);
    *(uint16_t *)(void *)b(victim + 0x32u) = 0x1b3u;
    call(0x000e3df0u, 3u, 1u, pose, 114u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    memcpy(&py4, b(pose + 0xa4u), 4u);
    expect("fup frame 114 holds extra drop on victim", py0 > -10.83f && py0 < -10.81f && py4 == py0);
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b0u;
    call(0x000e3df0u, 3u, 0u, pose, 51u);
    memcpy(&py0, b(pose + 0x04u), 4u);
    expect("land move untouched by fup drop", py0 == 1.0f);

    /* White Storm lower ice cavern (stage 3) fall camera hooks (0x2f120 / 0x2f2e0). */
    *b(0x008783a9u) = 1u;
    *b(0x0087cfa4u + 0u) = 0u;
    *b(0x0087cfa4u + 1u) = 3u;
    *b(her + 1u) = CHRISTIE; *b(her + 0x36u) = 0u; *b(her + 0x37u) = 4u;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1b2u;
    stage_drop_has_result = 0u; stage_drop_cam_result = 0xffffffffu;
    expect("White Storm stage 3 fall cam matches Christie fup",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 1u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0x74u);
    stage_drop_has_result = 1u; stage_drop_cam_result = 0x1d1u;
    expect("White Storm stage 3 preserves original hit",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 1u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0x1d1u);
    stage_drop_has_result = 0u; stage_drop_cam_result = 0xffffffffu;
    *b(her + 0x36u) = 1u;
    expect("White Storm stage 3 ignores Christie as victim",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 0u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0xffffffffu);
    *b(her + 0x36u) = 0u; *b(0x008783a9u) = 0u;
    expect("White Storm stage 0 untouched",
        call(0x0002f120u, 0u, 0u, 0u, 0u) == 0u && call(0x0002f2e0u, 0u, 0u, 0u, 0u) == 0xffffffffu);
    *b(her + 1u) = 0u; *b(her + 0x36u) = 0u; *b(her + 0x37u) = 0u;

    /* Cloned slope-throw Camera A rows and lifted slope-chase scripts. */
    const uint32_t tina_cams = 0x00c10000u, jann_cams = 0x00c10200u;
    memset(b(tina_cams), 0, 8u * 20u);
    memset(b(jann_cams), 0, 5u * 20u);
    const struct { uint32_t base; uint32_t idx; uint16_t mv; int16_t st; int16_t area; uint16_t scr; } donor_cams[] = {
        {tina_cams, 0u, 0x0168u,  0,  1, 0x04fbu},
        {tina_cams, 1u, 0x0168u,  0,  1, 0x04fdu},
        {tina_cams, 2u, 0x0168u, 18, -1, 0x04ffu},
        {tina_cams, 3u, 0x016au,  0,  1, 0x053bu},
        {tina_cams, 4u, 0x016au, 18, -1, 0x053fu},
        {tina_cams, 5u, 0x016au, 18, -1, 0x0541u},
        {jann_cams, 0u, 0x0144u,  0,  1, 0x062au},
        {jann_cams, 1u, 0x0144u,  0,  1, 0x062cu},
        {jann_cams, 2u, 0x0144u, -1, -1, 0x0714u},
    };
    for (size_t i = 0u; i < sizeof donor_cams / sizeof donor_cams[0]; ++i) {
        const uint32_t r = donor_cams[i].base + donor_cams[i].idx * 20u;
        *(uint16_t *)(void *)b(r + 2u) = donor_cams[i].mv;
        *(int16_t *)(void *)b(r + 8u) = donor_cams[i].st;
        *(int16_t *)(void *)b(r + 10u) = donor_cams[i].area;
        *(uint16_t *)(void *)b(r + 12u) = 3u;
        *(uint16_t *)(void *)b(r + 14u) = donor_cams[i].scr;
        *(uint16_t *)(void *)b(r + 16u) = 113u;
    }
    *(uint16_t *)(void *)b(tina_cams + 6u * 20u) = 2u;
    *(uint16_t *)(void *)b(jann_cams + 3u * 20u) = 2u;
    *u(MOVE_CAMERAS + 4u * 1u) = tina_cams;
    *u(MOVE_CAMERAS + 4u * 2u) = jann_cams;
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    recomp_christie_install_assets();
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    const uint32_t her_cams = *u(MOVE_CAMERAS + 4u * CHRISTIE);
    bool slope_cams_ok = her_cams != 0u;
    const struct { uint16_t mv; int16_t st; int16_t area; uint16_t scr; } want_cams[] = {
        {0x01aau,  0,  1, 0x04fbu},
        {0x01aau, 18, -1, 0x04ffu},
        {0x01acu,  0,  1, 0x062au},
        {0x01acu, 18, -1, 0x053fu},
    };
    for (size_t i = 0u; slope_cams_ok && i < sizeof want_cams / sizeof want_cams[0]; ++i) {
        const uint32_t r = her_cams + (2u + (uint32_t)i) * 20u;
        slope_cams_ok = *(uint16_t *)(void *)b(r) == 0u &&
            *(uint16_t *)(void *)b(r + 2u) == want_cams[i].mv &&
            *(int16_t *)(void *)b(r + 8u) == want_cams[i].st &&
            *(int16_t *)(void *)b(r + 10u) == want_cams[i].area &&
            *(uint16_t *)(void *)b(r + 14u) == want_cams[i].scr;
    }
    slope_cams_ok = slope_cams_ok && *(uint16_t *)(void *)b(her_cams + 6u * 20u) == 2u;
    expect("slope throws clone Camera A rows from Tina e1 and Jann/Tina e2", slope_cams_ok);

    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    const uint32_t d_scr_n = *u(CAMERA_SCRIPT_COUNT);
    const uint32_t d_scr_tbl = *u(CAMERA_SCRIPTS);
    const uint32_t d_ch0_tbl = *u(CAMERA_SCRIPTS + 8u);
    const uint32_t d_ch1_tbl = *u(CAMERA_SCRIPTS + 16u);
    const uint32_t mock_base = 0x00c11000u;
    const uint32_t mock_scr0 = mock_base, mock_scr1 = mock_base + 0x40u;
    const uint32_t mock_ch0 = mock_base + 0x80u, mock_ch1 = mock_base + 0x100u;
    uint32_t *w = u(mock_scr0);
    w[0] = (3u << 16) | 12u; w[1] = 4u; w[2] = 1u;
    w[3] = (3u << 16) | 13u; w[4] = 0u; w[5] = 0u;
    w[6] = (3u << 16) | 13u; w[7] = 1u; w[8] = 0u;
    w[9] = (1u << 16) | 20u;
    w = u(mock_scr1);
    w[0] = (3u << 16) | 13u; w[1] = 0u; w[2] = 0u;
    w[3] = (3u << 16) | 13u; w[4] = 1u; w[5] = 0u;
    w[6] = (1u << 16) | 20u;
    const float pre0 = 1.0f, pre1 = 2.0f, post0 = 0.0f, post1 = -5.0f;
    w = u(mock_ch0);
    w[0] = (9u << 16) | 2u; w[1] = 40u; w[2] = 0u;
    memcpy(&w[4], &pre0, 4u); memcpy(&w[7], &pre1, 4u);
    w[9] = (2u << 16) | 8u; w[10] = 65u;
    w[11] = (9u << 16) | 2u; w[12] = 50u; w[13] = 0u;
    memcpy(&w[15], &post0, 4u); memcpy(&w[18], &post1, 4u);
    w[20] = (1u << 16) | 9u;
    memcpy(b(mock_ch1), b(mock_ch0), 21u * 4u);
    const uint32_t save_s0 = *u(d_scr_tbl), save_s1 = *u(d_scr_tbl + 4u);
    const uint32_t save_c0 = *u(d_ch0_tbl), save_c1 = *u(d_ch1_tbl);
    *u(d_scr_tbl) = mock_scr0; *u(d_scr_tbl + 4u) = mock_scr1;
    *u(d_ch0_tbl) = mock_ch0; *u(d_ch1_tbl) = mock_ch1;
    *(uint16_t *)(void *)b(jann_cams + 14u) = 0u;
    recomp_christie_install_assets();
    recomp_christie_set_enabled(true);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    const uint32_t her_cams2 = *u(MOVE_CAMERAS + 4u * CHRISTIE);
    const uint16_t mapped_scr = *(uint16_t *)(void *)b(her_cams2 + 4u * 20u + 14u);
    const uint32_t cur_scr_tbl = *u(CAMERA_SCRIPTS);
    const uint32_t cur_ch0_tbl = *u(CAMERA_SCRIPTS + 8u);
    const uint32_t cur_ch1_tbl = *u(CAMERA_SCRIPTS + 16u);
    bool lifted_ok = mapped_scr >= d_scr_n && mapped_scr < *u(CAMERA_SCRIPT_COUNT);
    if (lifted_ok) {
        const uint32_t csp = *u(cur_scr_tbl + mapped_scr * 4u);
        const uint32_t alt_id = *u(csp + 8u);
        const uint32_t c0_id = *u(csp + 20u), c1_id = *u(csp + 32u);
        const uint32_t cp0 = *u(cur_ch0_tbl + c0_id * 4u);
        const uint32_t cp1 = *u(cur_ch1_tbl + c1_id * 4u);
        float t_pre, t_post0, t_post1, e_pre, e_post0, e_post1;
        memcpy(&t_pre, b(cp0 + 16u), 4u);
        memcpy(&t_post0, b(cp0 + 44u + 16u), 4u);
        memcpy(&t_post1, b(cp0 + 44u + 28u), 4u);
        memcpy(&e_pre, b(cp1 + 16u), 4u);
        memcpy(&e_post0, b(cp1 + 44u + 16u), 4u);
        memcpy(&e_post1, b(cp1 + 44u + 28u), 4u);
        lifted_ok = alt_id == (uint32_t)mapped_scr + 1u &&
            t_pre == pre0 && e_pre == pre0 &&
            t_post0 > 0.79f && t_post0 < 0.81f &&
            t_post1 > -4.21f && t_post1 < -4.19f &&
            e_post0 > 0.39f && e_post0 < 0.41f &&
            e_post1 > -4.61f && e_post1 < -4.59f;
    }
    expect("cloned slope camera scripts lift TGT (+0.80) and EYE (+0.40) after cut_t", lifted_ok);
    *u(d_scr_tbl) = save_s0; *u(d_scr_tbl + 4u) = save_s1;
    *u(d_ch0_tbl) = save_c0; *u(d_ch1_tbl) = save_c1;
    *u(MOVE_CAMERAS + 4u * 1u) = 0u;
    *u(MOVE_CAMERAS + 4u * 2u) = 0u;
    *b(victim + 1u) = 0u; *b(victim + 0x36u) = 0u; *b(victim + 0x37u) = 0u;

    /* Op 0x13 with 0x8000 on its move tests the side's previous move. */
    const uint32_t operand = 0x00c00000u, state = 0x00c00100u;
    *b(operand) = 0x05u;
    *b(operand + 1u) = 0x80u;
    *b(0x007ca98cu) = 1u;
    *(uint16_t *)(void *)b(0x007caa2cu + 2u) = 5u;
    *u(state) = operand + 1u;
    *b(state + 4u) = 0u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("previous move matches", *u(state) == operand - 1u && *b(state + 4u) == 0u &&
        own_move_tests == 0u && last_esp_delta == 4);
    *(uint16_t *)(void *)b(0x007caa2cu + 2u) = 6u;
    *u(state) = operand + 1u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("previous move differs", *u(state) == operand - 1u && *b(state + 4u) == 1u &&
        own_move_tests == 0u && last_esp_delta == 4);
    *b(operand + 1u) = 0u;
    *u(state) = operand + 1u;
    call(0x0001a5b0u, 1u, state, 0u, 0u);
    expect("current move test unchanged", own_move_tests == 1u);

    /* fighter_timers_update populates 0x8a6cfc[side] with pelvis_y - floor_y while she fights. */
    const float p0[3] = {2.0f, 3.5f, 1.0f}, p1[3] = {-4.0f, 1.25f, 2.0f};
    memcpy(b(0x00879410u), p0, sizeof p0);
    memcpy(b(0x00879610u), p1, sizeof p1);
    *u(0x008a6cfcu) = *u(0x008a6d00u) = 0u;
    *b(0x008783c9u) = 0u;
    *b(her + 1u) = CHRISTIE;
    *b(victim + 1u) = KASUMI;
    recomp_runtime.fpu_top = 3u;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    float h0 = 0.0f, h1 = 0.0f;
    memcpy(&h0, b(0x008a6cfcu), 4u);
    memcpy(&h1, b(0x008a6d00u), 4u);
    expect("airborne height blend populated", timers_calls == 1u && h0 == 2.5f && h1 == 1.25f &&
        recomp_runtime.fpu_top == 3u);
    *u(0x008a6cfcu) = *u(0x008a6d00u) = 0u;
    *b(0x008783c9u) = 1u;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    expect("suspended leaves height zero", *u(0x008a6cfcu) == 0u && *u(0x008a6d00u) == 0u);
    *b(0x008783c9u) = 0u;
    *b(her + 1u) = KASUMI;
    call(0x000e6090u, 0u, 0u, 0u, 0u);
    expect("non-christie match leaves height zero", *u(0x008a6cfcu) == 0u && *u(0x008a6d00u) == 0u);

    /* Switched off, the disc's tables are back. */
    recomp_christie_set_enabled(false);
    call(0x0011e640u, 1u, VERSUS, 0u, 0u);
    expect("off again", *u(CURSOR_COUNT) == 16u && *b(CHARACTER_ICON + CHRISTIE) == 0xfeu &&
        u(FILE_LISTS + CHRISTIE * 8u)[0] == 0x00693420u && *b(COSTUME_ROWS + CHRISTIE) == 1u &&
        *u(FACE_TABLE + 4u * CHRISTIE) == 0x10077u && *u(FACE_TABLE_ALT + 4u * CHRISTIE) == 0x10086u);
    call(0x000d46f0u, 2u, 0u, CHRISTIE, 0u);
    expect("off: disc collisions", *u(COLLISIONS + 4u * CHRISTIE) == 0x006ab8f8u &&
        *u(PREVIEW_CAMERA + 4u * CHRISTIE) == 0x1dcu && *u(PREVIEW_CONFIRM_CAMERA + 4u * CHRISTIE) == 0x1dcu &&
        *u(CAMERA_SCRIPTS + 8u) == STREAM_TABLES && *u(CAMERA_SCRIPT_COUNT + 32u) == 0x40u &&
        *u(POSE_CAMERAS + 4u * CHRISTIE) == 0x0062e870u &&
        *u(WIN_CAMERAS + 4u * CHRISTIE) == 0x0063c1f8u &&
        *u(MOVE_CAMERAS + 4u * CHRISTIE) == 0x0062f734u &&
        *u(CAMERA_SCRIPTS) == SCRIPT_TABLE && *u(CAMERA_SCRIPT_COUNT) == 0x200u &&
        *u(SPRITE_GROUPS + 0x2au * 4u) == PANEL_TABLE && *u(0x006ac150u + 4u * CHRISTIE) == 0x006ac140u &&
        *(uint16_t *)(void *)b(0x006ac300u + 8u * CHRISTIE) == 0xffffu &&
        *(uint16_t *)(void *)b(0x006ac8bcu + 2u * CHRISTIE) == 0xffffu &&
        *(uint16_t *)(void *)b(0x006ac8f0u + 2u * CHRISTIE) == 0xffffu);
    expect("off: disc bank", *(uint16_t *)(void *)b(BANKS + CHRISTIE * 2u) == 0x1000u &&
        *(uint16_t *)(void *)b(BANK_FILES + 32u) == 0x0503u && bank_index == 0u);
    static const uint16_t disc_break[3] = {0x1000u, 0x1000u, 0x1000u};
    static const uint16_t disc_stage[6] = {0x1001u, 0x100cu, 0x100cu, 0x1001u, 0x100cu, 0x100cu};
    expect("off: disc shout tables", memcmp(b(SHOUT_BREAK), disc_break, sizeof disc_break) == 0 &&
        memcmp(b(SHOUT_STAGE), disc_stage, sizeof disc_stage) == 0);
    *b(MATCH_WINNER) = 0u;
    *b(victim + 1u) = CHRISTIE;
    call(0x000c6750u, 0u, 0u, 0u, 0u);
    expect("off: continue delegates", continue_orig_calls == 2u && sfx_queue_calls == 1u && continue_sub_calls == 0u);
    *b(SIDE_CHARACTER) = BASS;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    expect("off: tag panel and intro delegate", call(0x000bd120u, 1u, CHRISTIE, 0u, 0u) == 0x2a0018u &&
        call(0x00110b70u, 1u, 0u, 0u, 0u) == 0xa7u && *b(FEMALE_TABLE + CHRISTIE) == 0u);
    uint8_t tag_c = 0xffu;
    *b(BATTLE_MODE) = 4u;
    recomp_christie_select_opponent();
    *b(BATTLE_MODE) = 0u;
    call(0x000c3f70u, 0u, 0u, 0u, 0u);
    expect("off: opponent pools restored", *b(0x00692b94u + 14u) == 0xffu && *b(0x00692b94u + 15u) == 0u &&
        shuffle_calls == 1u && !recomp_christie_tag_costume(CHRISTIE, &tag_c));

    recomp_christie_set_enabled(true);
    expect("older import uses Helena's disc bank", call(0xd6f60u, 3u, 0x20u, BUFFER, 0u) == 0u);
    write_gameplay(folder);
    write_win_cameras(folder, true);
    const uint64_t before_subs = recomp_christie_digest();
    write_subtitles(folder, true);
    recomp_christie_install_assets();
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    expect("bad subtitle offset rejects the whole file", *u(0x690348u + CHRISTIE * 4u) == 0x69032cu);
    expect("bad win camera duration rejects the whole file", *u(WIN_CAMERAS + CHRISTIE * 4u) == 0x0063c1f8u);
    /* Legacy 40-byte command_list.bin (flags=0) loads without running labels;
       unknown flags (>1) or invalid running-sit offsets reject the file. */
    *b(her + 1u) = CHRISTIE;
    *b(SPARRING_EXERCISE_SIDE) = 0u;
    write_command_list(folder, 0u, false);
    recomp_christie_install_assets();
    cmd_list_calls = 0u;
    call(0x0028d580u, 1u, 0u, 0u, 0u);
    *u(entry_buf + 8u) = 0x39u;
    call(0x0028cf30u, 2u, entry_buf, 0x26u, 0u);
    expect("legacy 40-byte command_list.bin still loads and passes 0x28cf30 through",
        cmd_list_calls == 1u && cmd_list_seen[0] >= RUNNER_MEMORY &&
        cmd_list_header_sit == 0x39u && cmd_list_header_texts[1] == 0x00500010u);
    write_command_list(folder, 2u, false);
    recomp_christie_install_assets();
    cmd_list_calls = 0u;
    call(0x0028d580u, 1u, 0u, 0u, 0u);
    expect("command_list.bin rejects unknown flags", cmd_list_calls == 1u && cmd_list_seen[0] == zack_pages);
    write_command_list(folder, 1u, true);
    recomp_christie_install_assets();
    cmd_list_calls = 0u;
    call(0x0028d580u, 1u, 0u, 0u, 0u);
    expect("command_list.bin rejects bad running-sit offset", cmd_list_calls == 1u && cmd_list_seen[0] == zack_pages);
    write_command_list(folder, 1u, false);
    write_subtitles(folder, false);
    expect("digest includes subtitles", before_subs != recomp_christie_digest());
    const uint64_t before_win_cams = recomp_christie_digest();
    write_win_cameras(folder, false);
    expect("digest includes win_cameras", before_win_cams != recomp_christie_digest());
    *u(0x68fa10u) = 123u;
    *u(0x690b18u) = 456u;
    *(uint16_t *)(void *)b(0x0062ef38u + 2u) = 0x00e5u;
    *(uint16_t *)(void *)b(0x0062ef38u + 13u * 20u) = 2u;
    recomp_christie_install_assets();
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    {
        const uint32_t h_poses = *u(POSE_CAMERAS + HELENA * 4u);
        expect("Helena tag win camera row prepended ahead of stock rows",
            h_poses >= RUNNER_MEMORY &&
            *(uint16_t *)(void *)b(h_poses) == 0u &&
            *(uint16_t *)(void *)b(h_poses + 2u) == 0x1c2u &&
            *u(h_poses + 8u) == 0xffffffffu &&
            *(uint16_t *)(void *)b(h_poses + 12u) == 0x0cu &&
            *(uint16_t *)(void *)b(h_poses + 14u) == 0xffffu &&
            *(uint16_t *)(void *)b(h_poses + 16u) == 0x78u &&
            *(uint16_t *)(void *)b(h_poses + 20u + 2u) == 0x00e5u &&
            *(uint16_t *)(void *)b(h_poses + 14u * 20u) == 2u);
        const uint32_t desc = *u(WIN_CAMERAS + CHRISTIE * 4u);
        const uint32_t arr = desc >= RUNNER_MEMORY ? *u(desc) : 0u;
        const uint16_t cnt = desc >= RUNNER_MEMORY ? *(uint16_t *)(void *)b(desc + 4u) : 0u;
        bool ok = desc >= RUNNER_MEMORY && arr >= RUNNER_MEMORY && cnt == 9u;
        for (uint32_t i = 0u; ok && i < 9u; ++i) {
            const uint32_t sub = *u(arr + i * 4u);
            const uint32_t var_arr = sub >= RUNNER_MEMORY ? *u(sub) : 0u;
            const uint16_t var_cnt = sub >= RUNNER_MEMORY ? *(uint16_t *)(void *)b(sub + 4u) : 0u;
            const uint32_t rec = var_arr >= RUNNER_MEMORY ? *u(var_arr) : 0u;
            float fov1 = 0.0f, d1 = 0.0f;
            if (rec >= RUNNER_MEMORY) {
                memcpy(&fov1, b(rec + 48u), 4u);
                memcpy(&d1, b(rec + 52u), 4u);
            }
            ok = rec >= RUNNER_MEMORY && var_cnt == 1u &&
                *(int32_t *)(void *)b(rec) == 1820 &&
                *(int32_t *)(void *)b(rec + 4u) == -(int32_t)(1000u * i) &&
                fov1 == 25.0f && d1 == 1.5f &&
                *u(rec + 72u) == 150u + 10u * i &&
                *u(rec + 76u) == 0u;
        }
        expect("her win camera table wires all 9 poses", ok);
        recomp_christie_set_enabled(false);
        call(0x0011e640u, 1u, VERSUS, 0u, 0u);
        expect("off restores disc win and Helena pose camera tables",
            *u(WIN_CAMERAS + CHRISTIE * 4u) == 0x0063c1f8u &&
            *u(POSE_CAMERAS + HELENA * 4u) == 0x0062ef38u);
        recomp_christie_set_enabled(true);
        call(0x0011e640u, 1u, VERSUS, 0u, 0u);
        expect("on restores her win and Helena pose camera tables",
            *u(WIN_CAMERAS + CHRISTIE * 4u) == desc &&
            *u(POSE_CAMERAS + HELENA * 4u) == h_poses);
    }
    *b(GRID + 15u * 20u) = 0xffu;
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    *cursor = 7u;
    pad = 1;
    pick_slot = 1u;
    call(0x123760u, 2u, 0u, RECORD, 0u);
    call(0x137530u, 0u, 0u, 0u, 0u);
    expect("dummy and random can pick her", *cursor == 15u && shown_character == CHRISTIE &&
        *b(CHARACTER_CURSOR + CHRISTIE) == 15u && random_count == 16u);
    *b(0xeb8680u) = 1u;
    *b(SIDE_CHARACTER) = CHRISTIE;
    *b(SIDE_CHARACTER + 0x94u) = CHRISTIE;
    *u(0x7ca870u) = SIDE_CHARACTER + 0x94u - 1u;
    *u(0x445310u) = 77u;
    const uint32_t dummy_calls[] = {0x28a110u, 0x28a8d0u, 0x97c90u, 0x292050u};
    for (unsigned i = 0; i < 4u; ++i) {
        call(dummy_calls[i], 0u, 0u, 0u, 0u);
        expect("dummy actions and labels", seen_action == 0x4406u && seen_combos >= RUNNER_MEMORY &&
            *u(seen_combos) == 21u && *b(*u(seen_combos + 4u)) == 'P' && *u(0x445310u) == 77u);
    }
    *b(SIDE_CHARACTER + 0x94u) = KASUMI;
    call(0x28a110u, 0u, 0u, 0u, 0u);
    expect("stock dummy", seen_combos == 77u);
    *b(SIDE_CHARACTER - 1u) = 1u;
    *b(SIDE_CHARACTER + 0x94u - 1u) = 0u;
    *b(PICKS) = KASUMI;
    *b(PICKS + 1u) = CHRISTIE;
    *u(0x442078u) = 123u;
    *b(CHARACTER_ICON) = 0u;
    call(0x129f00u, 0u, 0u, 0u, 0u);
    expect("tag partner name", seen_name == 0x3c3c06u && *u(0x442078u) == 123u);
    *b(PICKS) = CHRISTIE;
    *b(PICKS + 1u) = KASUMI;
    *b(CHARACTER_ICON + KASUMI) = 5u;
    call(0x12a100u, 0u, 0u, 0u, 0u);
    expect("tag lead's partner", seen_partner == KASUMI);
    const uint32_t win_list = *u(0x6ad958u + CHRISTIE * 4u);
    expect("poses and camera", win_list >= RUNNER_MEMORY && *b(win_list + 2u) == 0xd7u &&
        *u(0x6adcf0u + CHRISTIE * 4u) == win_list + 16u &&
        *u(0x6ae098u + CHRISTIE * 4u) == win_list + 108u &&
        *b(*u(POSE_CAMERAS + CHRISTIE * 4u) + 192u) == 12u);
    expect("tag poses for both leads", *b(*u(0x6ae360u + CHRISTIE * 4u)) == HELENA &&
        *b(*u(0x6ae738u + HELENA * 4u)) == CHRISTIE);
    const uint32_t wins = *u(0x690348u + CHRISTIE * 4u), intros = *u(0x691088u + CHRISTIE * 4u);
    const uint32_t hw = *u(0x690348u + HELENA * 4u), hi = *u(0x691088u + HELENA * 4u);
    expect("subtitle lists relocate all languages and terminate", wins >= RUNNER_MEMORY && intros >= RUNNER_MEMORY &&
        *b(*u(wins + 20u)) == 'F' && *b(*u(intros)) == 'K' &&
        (*u(wins + 9u * 28u + 24u) & 0xffffu) == 0xffffu && (*u(intros + 9u * 28u + 24u) & 0xffffu) == 0xffffu);
    expect("partner subtitles retain Helena's other pairs", hw >= RUNNER_MEMORY && hi >= RUNNER_MEMORY &&
        *b(*u(hw)) == 'J' && *b(*u(hi)) == 'T' && *u(hw + 28u) == 123u && *u(hi + 28u) == 456u);
    const uint16_t plain[] = {'X', '.', '.', '.', 0};
    const uint16_t spaced[] = {'X', '.', '@', '+', '3', '.', '@', '+', '3', '.', 0};
    expect("both victory speakers use plain ellipses, intro text stays intact",
        memcmp(b(*u(wins + 8u * 28u + 4u)), plain, sizeof plain) == 0 &&
        memcmp(b(*u(hw + 4u)), plain, sizeof plain) == 0 &&
        memcmp(b(*u(hi + 4u)), spaced, sizeof spaced) == 0);
    {
        const uint32_t op = 0x00530000u;
        *u(0x008a9730u) = 0u;
        *b(0x008a8c78u + 0x56u) = 0u;
        *b(0x008a8c78u + 0x58u) = 0u;
        *b(0x00878394u) = 1u;
        *u(0x008a3ad0u) = 0u;
        *b(SIDE_CHARACTER) = HELENA;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x1c1u;
        *(uint16_t *)(void *)b(op + 2u) = 0x830du;
        partner_voice_calls = intro_sub_calls = win_sub_calls = 0u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Helena-lead tag intro partner voice triggers intro subtitle",
            partner_voice_calls == 1u && intro_sub_calls == 1u &&
            sub_seen_side == 0u && sub_seen_char == HELENA && sub_seen_move == 0x1c1u);
        *b(0x00878394u) = 5u;
        *u(0x008a3ad0u) = 1u;
        *b(SIDE_CHARACTER) = CHRISTIE;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0xe2u;
        *(uint16_t *)(void *)b(op + 2u) = 0x831du;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Christie-lead tag win partner voice triggers Helena subtitle and keeps lead move",
            win_sub_calls == 1u && sub_seen_char == HELENA && sub_seen_move == 0x1c2u &&
            *b(SIDE_CHARACTER) == CHRISTIE &&
            *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) == 0xe2u &&
            *(uint16_t *)(void *)b(0x008a31a8u) == 0xe2u);
        *b(SIDE_CHARACTER) = HELENA;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x1c2u;
        *(uint16_t *)(void *)b(op + 2u) = 0x8300u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("Helena-lead tag win partner voice triggers Christie subtitle and keeps lead move",
            win_sub_calls == 2u && sub_seen_char == CHRISTIE && sub_seen_move == 0xe2u &&
            *b(SIDE_CHARACTER) == HELENA &&
            *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) == 0x1c2u &&
            *(uint16_t *)(void *)b(0x008a31a8u) == 0x1c2u);
        *b(0x008a8c78u + 0x56u) = 1u;
        call(0x000ee420u, 1u, op, 0u, 0u);
        expect("muted partner skips subtitle", win_sub_calls == 2u);
        *b(0x008a8c78u + 0x56u) = 0u;
        *b(SIDE_CHARACTER) = CHRISTIE;

        /* 6F+K (class 2) pose_sample smoothsteps 180 deg across frames 24..44; hit reaction 0x128 (class 9) does not. */
        const uint32_t pose_buf = 0x00540000u;
        *u(0x008a7550u) = 0x11112222u;
        *u(0x008a75e8u) = 0x33334444u;
        *b(0x0087d248u) = 1u;
        *b(0x0087ae30u + 0x37u) = 9u;
        *(uint16_t *)(void *)b(0x0087ae30u + 0x32u) = 0x128u;
        pelvis_rot_calls = limb_rot_calls = 0u;
        call(0x000e3df0u, 3u, 0u, pose_buf, 35u);
        expect("reaction 0x128 does not trigger 6F+K spin", pelvis_rot_calls == 0u && limb_rot_calls == 0u);
        *b(0x0087ae30u + 0x37u) = 2u;
        call(0x000e3df0u, 3u, 0u, pose_buf, 23u);
        expect("6F+K pose untouched before frame 24", pelvis_rot_calls == 0u && limb_rot_calls == 0u);
        call(0x000e3df0u, 3u, 0u, pose_buf, 24u);
        expect("6F+K pose smoothsteps at frame 24 and restores state",
            pelvis_rot_calls == 1u && limb_rot_calls == 1u && rot_seen_pose == pose_buf &&
            pelvis_rot_arg == 215 && limb_rot_arg == -215 &&
            *u(0x008a7550u) == 0x11112222u && *u(0x008a75e8u) == 0x33334444u);
        call(0x000e3df0u, 3u, 0u, pose_buf, 50u);
        expect("6F+K pose holds full 180 deg at and after frame 44",
            pelvis_rot_arg == 0x8000 && limb_rot_arg == -0x8000);
        *b(0x0087d248u) = 0u;
        call(0x000e3df0u, 3u, 0u, pose_buf, 44u);
        expect("6F+K pose mirrors spin sign on facing-left side",
            pelvis_rot_arg == -0x8000 && limb_rot_arg == 0x8000);
    }
    /* Both Continue lines now come from subtitles.bin (rows 20 and 21). */
    *b(MATCH_WINNER) = 1u;
    rand_seq = 0u;
    call(0xc6750u, 0u, 0u, 0u, 0u);
    expect("first Continue matches voice and subtitles.bin row 20",
        sfx_queue_args[1] == 0x8319u && continue_sub_calls == 1u &&
        *b(continue_sub_seen[0]) == ('A' + 20) && *u(CONTINUE_SUB_TABLE) == 0x00500000u);
    call(0xc6750u, 0u, 0u, 0u, 0u);
    expect("alternate Continue matches voice and subtitles.bin row 21",
        sfx_queue_args[1] == 0x831au && continue_sub_calls == 2u &&
        *b(continue_sub_seen[5]) == ('A' + 21 + 5) && *u(CONTINUE_SUB_TABLE) == 0x00500000u);
    expect("Helena's extended bank", call(0xd6f60u, 3u, 0x20u, BUFFER, 0u) == 3u &&
        *u(BUFFER + 21u * 4u) == 132u && *u(BUFFER) > *u(BUFFER + 21u * 4u) + (0x2cdu + 1u) * 4u);
    expect("Helena's extended motions", call(0xd6f60u, 3u, 0x21u, 0x2000000u, 0u) == 3u &&
        memcmp(b(0x2000000u), "helena.mot", 10u) == 0);
    *u(0x69e710u) = 88u;
    call(0xf35d0u, 0u, 0u, 0u, 0u);
    expect("launch speed", seen_launch == 51u && *u(0x69e710u) == 88u);
    call(0xf4be0u, 0u, 0u, 0u, 0u);
    expect("launch start", seen_launch == 52u);
    call(0xf5ad0u, 0u, 0u, 0u, 0u);
    expect("launch step", seen_launch == 54u);
    *b(SIDE_CHARACTER) = KASUMI;
    call(0xf35d0u, 0u, 0u, 0u, 0u);
    expect("stock launch table untouched", seen_launch == 88u);
    const uint32_t own = call(0x292970u, 2u, CHRISTIE, 0x123u, 0u);
    expect("own rumble precedes common", own >= RUNNER_MEMORY && *b(own + 2u) == 42u);
    const uint32_t jlist = 0x00520000u;
    *u(jlist + 0u) = 0x20u;
    *u(jlist + 4u) = 0x40u;
    *u(jlist + 8u) = 0xffffffffu;
    *u(jlist + 12u) = 0xffffffffu;
    recomp_runtime.registers.eax = 0x100u;
    recomp_runtime.registers.ecx = jlist;
    recomp_christie_lookup_manual(0x000638e0u)();
    expect("joint extra list sentinel zeroed",
        *u(jlist + 0u) == 0x1020u && *u(jlist + 4u) == 0x2040u &&
        *u(jlist + 8u) == 0xffffffffu && *u(jlist + 12u) == 0u);
    recomp_christie_set_enabled(false);
    call(0x11e640u, 1u, SPARRING, 0u, 0u);
    expect("stock pose table restored", *u(0x6ad958u + CHRISTIE * 4u) == 0x6ad954u);
    expect("stock subtitles restored", *u(0x690348u + CHRISTIE * 4u) == 0x69032cu &&
        *u(0x691088u + CHRISTIE * 4u) == 0x691068u && *u(0x690348u + HELENA * 4u) == 0x68fa10u &&
        *u(0x691088u + HELENA * 4u) == 0x690b18u);
    expect("stock Helena restored", *u(0x6ae360u + HELENA * 4u) == 0x6ae240u &&
        *u(0x6ae738u + HELENA * 4u) == 0x6ae588u && call(0xd6f60u, 3u, 0x21u, BUFFER, 0u) == 0u);

    /* Christie/Helena special tag throws: pair routing, patches, Helena camera & wall clearance. */
    const uint32_t disc_h_throws = 0x00c12000u, disc_h_cams = 0x00c12100u;
    memset(b(disc_h_throws), 0, 24u);
    *b(disc_h_throws) = 0xffu;
    *(uint16_t *)(void *)b(disc_h_throws + 2u) = 0x19bu;
    *(uint16_t *)(void *)b(disc_h_throws + 4u) = 0xfff0u;
    *b(disc_h_throws + 12u) = 0xffu;
    *(uint16_t *)(void *)b(disc_h_throws + 14u) = 0xffffu;
    *(uint16_t *)(void *)b(disc_h_throws + 16u) = 0xffffu;
    *u(0x006ac150u + 4u * HELENA) = disc_h_throws;
    memset(b(disc_h_cams), 0, 40u);
    *(uint16_t *)(void *)b(disc_h_cams + 2u) = 0x18fu;
    *(uint16_t *)(void *)b(disc_h_cams + 20u) = 2u;
    *u(MOVE_CAMERAS + 4u * HELENA) = disc_h_cams;

    const uint64_t digest_before_pair = recomp_christie_digest();
    write_pair_throws(folder);
    expect("digest covers pair throw files", recomp_christie_digest() != digest_before_pair);
    recomp_christie_install_assets();
    recomp_christie_set_enabled(true);
    call(0x11e640u, 1u, VERSUS, 0u, 0u);

    /* TAG_THROWS[0][CHRISTIE] has Helena pair throw then generic; TAG_THROWS[2][CHRISTIE] stays generic only. */
    const uint32_t ch_t0 = *u(0x006ac150u + 4u * CHRISTIE);
    const uint32_t ch_t2 = *u(0x006ac220u + 4u * CHRISTIE);
    float ch_dist = 0.0f;
    memcpy(&ch_dist, b(ch_t0 + 8u), 4u);
    expect("Christie TAG_THROWS[0] routes Helena pair throw then generic",
        ch_t0 >= RUNNER_MEMORY && *b(ch_t0) == HELENA &&
        *(uint16_t *)(void *)b(ch_t0 + 2u) == 0x187u && *(uint16_t *)(void *)b(ch_t0 + 4u) == 0x189u &&
        ch_dist == -2.5f && *b(ch_t0 + 12u) == 0xffu &&
        *(uint16_t *)(void *)b(ch_t0 + 14u) == 0x190u && *(uint16_t *)(void *)b(ch_t0 + 16u) == 0xfff0u &&
        *(uint16_t *)(void *)b(ch_t0 + 26u) == 0xffffu);
    expect("Christie TAG_THROWS[2] (4PKH) stays generic only",
        ch_t2 >= RUNNER_MEMORY && ch_t2 != ch_t0 && *b(ch_t2) == 0xffu &&
        *(uint16_t *)(void *)b(ch_t2 + 2u) == 0x190u && *(uint16_t *)(void *)b(ch_t2 + 4u) == 0xfff0u &&
        *(uint16_t *)(void *)b(ch_t2 + 14u) == 0xffffu);

    /* TAG_THROWS[0][HELENA] prepends Christie pair throw before Helena's stock rows. */
    const uint32_t hc_t0 = *u(0x006ac150u + 4u * HELENA);
    float hc_dist = 0.0f;
    memcpy(&hc_dist, b(hc_t0 + 8u), 4u);
    expect("Helena TAG_THROWS[0] prepends Christie pair throw and keeps stock rows",
        hc_t0 >= RUNNER_MEMORY && *b(hc_t0) == CHRISTIE &&
        *(uint16_t *)(void *)b(hc_t0 + 2u) == 0x1c3u && *(uint16_t *)(void *)b(hc_t0 + 4u) == 0x1c5u &&
        hc_dist > 5.09f && hc_dist < 5.11f && *b(hc_t0 + 12u) == 0xffu &&
        *(uint16_t *)(void *)b(hc_t0 + 14u) == 0x19bu && *(uint16_t *)(void *)b(hc_t0 + 26u) == 0xffffu);

    /* MOVE_CAMERAS[HELENA] prepends Helena's 0x1c3 camera row with relocated script ID before stock rows. */
    const uint32_t hc_cams = *u(MOVE_CAMERAS + 4u * HELENA);
    const uint16_t hc_scr = *(uint16_t *)(void *)b(hc_cams + 14u);
    expect("Helena MOVE_CAMERAS installs 0x1c3 camera and preserves stock rows",
        hc_cams >= RUNNER_MEMORY && *(uint16_t *)(void *)b(hc_cams + 2u) == 0x1c3u &&
        *(uint16_t *)(void *)b(hc_cams + 12u) == 3u && hc_scr >= 0x200u && hc_scr < *u(CAMERA_SCRIPT_COUNT) &&
        *(uint16_t *)(void *)b(hc_cams + 22u) == 0x18fu && *(uint16_t *)(void *)b(hc_cams + 40u) == 2u);

    /* motion_load applies pre-relocated pair patches and patch_ready gates on loaded_partner. */
    const uint32_t mot_idx0 = 0x00c20000u, mot_idx1 = 0x00c21000u;
    memset(b(mot_idx0), 0, 0x1000u);
    memset(b(mot_idx1), 0, 0x1000u);
    *u(0x0087d07cu + 0u) = mot_idx0;
    *u(0x0087d07cu + 4u) = mot_idx1;
    const uint32_t slot0 = 0x008a3facu, slot1 = 0x008a3facu + 0x10u;
    memset(b(slot0), 0, 0x20u);
    *b(slot0) = 0xffu; *b(slot0 + 4u) = 0xfeu; *b(slot0 + 5u) = CHRISTIE; *b(slot0 + 7u) = 0xffu;
    *b(0x0087ae0cu + 1u) = HELENA;
    expect("Christie+Helena patch_ready false before patch",
        call(0x000d3e60u, 3u, 0u, CHRISTIE, HELENA) == 0u);
    call(0x000d50d0u, 1u, 0u, 0u, 0u);
    const uint32_t p_2bc = *u(mot_idx0 + 0x2bcu * 4u);
    expect("Christie+Helena motion_load patches 0x2bc..0x2be and marks ready",
        *b(slot0 + 7u) == HELENA && p_2bc >= RUNNER_MEMORY && *u(p_2bc) >= RUNNER_MEMORY &&
        *u(mot_idx0 + 0x2bdu * 4u) >= RUNNER_MEMORY && *u(mot_idx0 + 0x2beu * 4u) >= RUNNER_MEMORY &&
        call(0x000d3e60u, 3u, 0u, CHRISTIE, HELENA) == 1u);

    *b(slot1) = 0xffu; *b(slot1 + 4u) = CHRISTIE; *b(slot1 + 5u) = HELENA; *b(slot1 + 7u) = 0xffu;
    expect("Helena+Christie patch_ready false before patch",
        call(0x000d3e60u, 3u, 1u, HELENA, CHRISTIE) == 0u);
    call(0x000d50d0u, 1u, 1u, 0u, 0u);
    const uint32_t p_2cb = *u(mot_idx1 + 0x2cbu * 4u);
    expect("Helena+Christie motion_load patches 0x2cb..0x2cd and marks ready",
        *b(slot1 + 7u) == CHRISTIE && p_2cb >= RUNNER_MEMORY && *u(p_2cb) >= RUNNER_MEMORY &&
        *u(mot_idx1 + 0x2ccu * 4u) >= RUNNER_MEMORY && *u(mot_idx1 + 0x2cdu * 4u) >= RUNNER_MEMORY &&
        call(0x000d3e60u, 3u, 1u, HELENA, CHRISTIE) == 1u);

    /* Helena 0x1c3 partner wall-clearance offset (0x10ace0 table 2). */
    *b(0x006acd48u) = 6u;
    *(uint16_t *)(void *)b(0x006acd48u + 2u) = 0x160u;
    *b(her + 1u) = HELENA;
    *(uint16_t *)(void *)b(her + 0x32u) = 0x1c3u;
    call(0x0010ace0u, 3u, 0x00c00300u, 0u, 2u);
    expect("Helena 0x1c3 injects wall clearance offset and restores table",
        tag_wall_char == HELENA && tag_wall_move == 0x1c3u && tag_wall_x > 3.39f && tag_wall_x < 3.41f &&
        *b(0x006acd48u) == 6u && *(uint16_t *)(void *)b(0x006acd48u + 2u) == 0x160u);
    call(0x0010ace0u, 3u, 0x00c00300u, 0u, 0u);
    expect("Helena 0x1c3 leaves other wall tables untouched", tag_wall_char == 6u && tag_wall_move == 0x160u);

    /* Switching Christie off restores Helena's stock tag throws and move cameras. */
    recomp_christie_set_enabled(false);
    call(0x11e640u, 1u, VERSUS, 0u, 0u);
    expect("off restores Helena tag throws and cameras",
        *u(0x006ac150u + 4u * HELENA) == disc_h_throws &&
        *u(MOVE_CAMERAS + 4u * HELENA) == disc_h_cams &&
        *u(0x006ac150u + 4u * CHRISTIE) == 0x006ac140u &&
        *u(0x006ac220u + 4u * CHRISTIE) == 0x006ac140u);

    /* Pre-1b439572 (larger script area, e.g. Build 2 keeping 0x58) and non-zero section 6
       slots both enable tag poses and Helena->Christie pair throws. */
    char path[256];
    {
        write_helena_bin(folder, true, 20u, 1u);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        const uint32_t hc_t0_b2 = *u(0x006ac150u + 4u * HELENA);
        expect("larger Build-2-style extended helena.bin (slot 1) enables tag poses and pair throw",
            *b(*u(0x006ae360u + CHRISTIE * 4u)) == HELENA &&
            *b(*u(0x006ae738u + HELENA * 4u)) == CHRISTIE &&
            hc_t0_b2 >= RUNNER_MEMORY && *b(hc_t0_b2) == CHRISTIE &&
            *(uint16_t *)(void *)b(hc_t0_b2 + 2u) == 0x1c3u);
    }

    /* Legacy poses-only helena.bin alongside tag_hc.mot keeps tag poses and stock Helena throws. */
    {
        write_helena_bin(folder, false, 16u, 0u);
        recomp_christie_set_enabled(false);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        expect("legacy poses-only helena.bin keeps tag poses and Helena stock throws",
            *b(*u(0x006ae360u + CHRISTIE * 4u)) == HELENA &&
            *b(*u(0x006ae738u + HELENA * 4u)) == CHRISTIE &&
            *u(0x006ac150u + 4u * HELENA) == disc_h_throws &&
            *u(MOVE_CAMERAS + 4u * HELENA) == disc_h_cams);
        write_helena_bin(folder, true, 16u, 0u);
    }

    /* Missing tag_hc.mot with valid extended helena.bin preserves tag poses while falling back on Helena's throw. */
    {
        snprintf(path, sizeof path, "%s/tag_hc.mot", folder);
        remove(path);
        recomp_christie_set_enabled(false);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        expect("missing tag_hc.mot keeps tag poses and restores Helena stock throws",
            *b(*u(0x006ae360u + CHRISTIE * 4u)) == HELENA &&
            *b(*u(0x006ae738u + HELENA * 4u)) == CHRISTIE &&
            *u(0x006ac150u + 4u * HELENA) == disc_h_throws &&
            *u(MOVE_CAMERAS + 4u * HELENA) == disc_h_cams);
        static const uint32_t hc_mots[3] = {0x2cbu, 0x2ccu, 0x2cdu};
        write_tag_patch_file(folder, "tag_hc.mot", hc_mots);
    }

    /* Invalid helena.bin files (zero-filled old size 0x1425c, wrong motion id, bad sec6,
       mismatched sec6 slots, and 12-byte tail truncation) are rejected. */
    {
        const char *const bad_cases[5] = {
            "zero-filled old-size helena.bin rejected",
            "wrong motion id in helena.bin rejected",
            "bad section 6 terminator in helena.bin rejected",
            "mismatched section 6 slots in helena.bin rejected",
            "tail-truncated helena.bin rejected"
        };
        for (unsigned kind = 0u; kind < 5u; ++kind) {
            recomp_christie_set_enabled(false);
            call(0x11e640u, 1u, VERSUS, 0u, 0u);
            snprintf(path, sizeof path, "%s/helena.bin", folder);
            if (kind == 0u) {
                FILE *f = fopen(path, "wb");
                if (f == NULL || fseek(f, 0x1425cu - 1u, SEEK_SET) != 0 || fputc(0, f) == EOF) abort();
                fclose(f);
            } else if (kind == 1u) {
                write_helena_bin(folder, true, 16u, 0u);
                FILE *f = fopen(path, "r+b");
                if (f == NULL) abort();
                uint32_t s0_off = 0u;
                if (fread(&s0_off, 4u, 1u, f) != 1u) abort();
                const uint16_t bad_mot = 0x299u;
                if (fseek(f, (long)(s0_off + 0x1c3u * 8u), SEEK_SET) != 0 ||
                    fwrite(&bad_mot, 2u, 1u, f) != 1u) abort();
                fclose(f);
            } else if (kind == 2u) {
                write_helena_bin(folder, true, 16u, 0u);
                FILE *f = fopen(path, "r+b");
                if (f == NULL) abort();
                uint32_t s6_off = 0u;
                if (fseek(f, 6L * 4L, SEEK_SET) != 0 || fread(&s6_off, 4u, 1u, f) != 1u) abort();
                const uint32_t bad_term = 0u;
                if (fseek(f, (long)(s6_off + 24u + 8u), SEEK_SET) != 0 ||
                    fwrite(&bad_term, 4u, 1u, f) != 1u) abort();
                fclose(f);
            } else if (kind == 3u) {
                write_helena_bin(folder, true, 16u, 1u);
                FILE *f = fopen(path, "r+b");
                if (f == NULL) abort();
                uint32_t s0_off = 0u;
                if (fread(&s0_off, 4u, 1u, f) != 1u) abort();
                const uint8_t mismatch = 0u;
                if (fseek(f, (long)(s0_off + 0x1c4u * 8u + 4u), SEEK_SET) != 0 ||
                    fwrite(&mismatch, 1u, 1u, f) != 1u) abort();
                fclose(f);
            } else {
                write_helena_bin(folder, true, 16u, 0u);
                FILE *f = fopen(path, "rb");
                if (f == NULL || fseek(f, 0, SEEK_END) != 0) abort();
                const long len = ftell(f);
                if (len <= 12 || fseek(f, 0, SEEK_SET) != 0) abort();
                uint8_t *copy = (uint8_t *)malloc((size_t)(len - 12));
                if (copy == NULL || fread(copy, 1u, (size_t)(len - 12), f) != (size_t)(len - 12)) abort();
                fclose(f);
                f = fopen(path, "wb");
                if (f == NULL || fwrite(copy, 1u, (size_t)(len - 12), f) != (size_t)(len - 12)) abort();
                fclose(f);
                free(copy);
            }
            recomp_christie_install_assets();
            recomp_christie_set_enabled(true);
            call(0x11e640u, 1u, VERSUS, 0u, 0u);
            const uint32_t ch_t0_keep = *u(0x006ac150u + 4u * CHRISTIE);
            expect(bad_cases[kind],
                *u(0x006ae360u + CHRISTIE * 4u) == 0x006ae350u &&
                *u(0x006ae738u + HELENA * 4u) == 0x006ae588u &&
                *u(0x006ac150u + 4u * HELENA) == disc_h_throws &&
                *u(MOVE_CAMERAS + 4u * HELENA) == disc_h_cams &&
                ch_t0_keep >= RUNNER_MEMORY && *b(ch_t0_keep) == HELENA);
        }
        write_helena_bin(folder, true, 16u, 0u);
    }

    /* Malformed pair-throw patches (short buffer or overlapping records) fall back safely. */
    snprintf(path, sizeof path, "%s/tag_ch.mot", folder);
    {
        const uint32_t short_patch[2] = {0x2bcu, 0x1000u};
        FILE *f = fopen(path, "wb");
        if (f == NULL || fwrite(short_patch, 1u, sizeof short_patch, f) != sizeof short_patch) abort();
        fclose(f);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        const uint32_t t0 = *u(0x006ac150u + 4u * CHRISTIE);
        expect("short tag_ch.mot rejected without special row",
            t0 >= RUNNER_MEMORY && *b(t0) == 0xffu && *(uint16_t *)(void *)b(t0 + 2u) == 0x190u);
    }
    {
        uint8_t overlap[32u + 4u + 2u * 176u];
        memset(overlap, 0, sizeof overlap);
        const uint32_t mots[3] = {0x2bcu, 0x2bdu, 0x2beu};
        const uint32_t offs[3] = {36u, 36u, 36u + 176u};
        const uint32_t ch_off = 32u, end_mot = 0xffffffffu;
        for (uint32_t i = 0u; i < 3u; ++i) {
            memcpy(overlap + i * 8u, &mots[i], 4u);
            memcpy(overlap + i * 8u + 4u, &offs[i], 4u);
            for (uint32_t ch = 0u; ch < 44u; ++ch)
                memcpy(overlap + offs[i] + ch * 4u, &ch_off, 4u);
        }
        memcpy(overlap + 24u, &end_mot, 4u);
        FILE *f = fopen(path, "wb");
        if (f == NULL || fwrite(overlap, 1u, sizeof overlap, f) != sizeof overlap) abort();
        fclose(f);
        recomp_christie_set_enabled(false);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        const uint32_t t0 = *u(0x006ac150u + 4u * CHRISTIE);
        expect("overlapping tag_ch.mot records rejected",
            t0 >= RUNNER_MEMORY && *b(t0) == 0xffu && *(uint16_t *)(void *)b(t0 + 2u) == 0x190u);
    }

    /* Invalid Christie throw-camera row still publishes script counts covering retained Helena cameras. */
    {
        recomp_christie_set_enabled(false);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        snprintf(path, sizeof path, "%s/throw_cameras.bin", folder);
        FILE *f = fopen(path, "r+b");
        if (f == NULL) abort();
        const uint16_t bad_rel = 2u;
        if (fseek(f, 24 + 14, SEEK_SET) != 0 || fwrite(&bad_rel, 1u, sizeof bad_rel, f) != sizeof bad_rel) abort();
        fclose(f);
        recomp_christie_install_assets();
        recomp_christie_set_enabled(true);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
        const uint32_t hc_kept = *u(MOVE_CAMERAS + 4u * HELENA);
        const uint16_t hc_kept_scr = *(uint16_t *)(void *)b(hc_kept + 14u);
        expect("retained Helena camera script stays within published table count",
            hc_kept >= RUNNER_MEMORY && *(uint16_t *)(void *)b(hc_kept + 2u) == 0x1c3u &&
            hc_kept_scr >= 0x200u && hc_kept_scr < *u(CAMERA_SCRIPT_COUNT) &&
            *u(MOVE_CAMERAS + 4u * CHRISTIE) == 0x0062f734u);
        recomp_christie_set_enabled(false);
        call(0x11e640u, 1u, VERSUS, 0u, 0u);
    }
}
