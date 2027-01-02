/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "select_memory.h"
#include "christie.h"
#include "costume_menu.h"
#include "costume_select.h"
#include "extra_costumes.h"
#include "kernel_abi.h"
#include "settings_file.h"
#include "stage_select.h"

#include <algorithm>
#include <charconv>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

/* Character Select's four records sit at 0xdf56b0, 0x40 bytes apart, one per
   pad: +0x12 the character, +0x13 the costume id, +0x14 the cursor (a grid
   index), +0x18 the pad's side, and the per-character costume group array at
   the record start. select_player_reset (0x11ee20) is called with a cursor
   argument, 0xff for "this pad's default": it puts the default character
   (0x6e0db8, one byte per pad) at the cursor and leaves the group array, so a
   pad keeps each character's costume for the session but always starts on the
   game's fixed character. Replacing it lets a fresh Character Select start on
   the pad's last confirmed pick instead.

   select_confirm_character (0x122fa0) is where a player's pick becomes the
   record's character, costume and group. The costume list confirms through it
   (select_state_choose_costume, 0x123e90), so the group is final there, and
   backing out of the list never reaches it. Every offline mode that opens
   Character Select goes through frontend_match_enter (0x138e10) and
   select_init_new_match (0x1203f0), and none is singled out here.

   Stage Select opens through stage_select_open_grid (0x1357a0, stage_select.c),
   which asks this module's open hook for the remembered stage's row before
   opening on its Random default; its confirmed stage goes through
   stage_select_confirm_input (0x1357f0, stage_select.c).

   Live selection uses the same records through the online select states, so
   every hook stands down while frontend_online_select_enabled (0x134550; the
   game has an identical copy at 0xcfa20) is true, keeping Live and rollback on
   the game's own state. A remembered character or costume the profile has not
   unlocked is not applied. */
enum {
    SELECT_RECORD_BASE = 0x00df56b0u,
    SELECT_RECORD_STRIDE = 0x40u,
    SELECT_RECORD_COUNT = 4u,
    SELECT_RECORD_CHARACTER = 0x12u,
    SELECT_RECORD_GROUPS = SELECT_RECORD_CHARACTER, /* a costume group per cursor, before the fields */
    SELECT_RECORD_COSTUME = 0x13u,
    SELECT_RECORD_CURSOR = 0x14u,
    SELECT_RECORD_PICKS = 0x17u,
    SELECT_RECORD_SIDE = 0x18u,
    SELECT_RECORD_STATE = 0x38u, /* 0 choose character, 1 choose costume, 2 confirmed */
    SIDE_SLOT = 0x008a56dcu,      /* side -> controller slot */
    PAD_SLOTS = 0x006e2264u,      /* slot -> physical pad, stride 8 */
    PAD_HELD = 0x0087d260u,       /* stride 0x30 */
    PAD_PRESSED = 0x0087d268u,    /* pressed edges */
    PAD_REPEAT = 0x0087d270u,     /* pressed, or a held direction repeating */
    SIDE_IN_USE = 0x008a56d4u, /* per side: a human pad plays it */
    SELECT_DEFAULT_CURSOR = 0xffu,
    MAX_CHARACTER = 0x1cu,
    MAX_COSTUME_GROUP = RECOMP_EXTRA_COSTUME_FIRST + RECOMP_EXTRA_COSTUME_SLOTS - 1u,
    FRONTEND_SELECTED_MODE = 0x00df57b4u,
    FRONTEND_ONLINE_MODE = 0x12u,
    ONLINE_SELECT_FLAG = 0x00f252a4u,
    SELECT_PREVIEW_BASE = 0x006e1fc8u, /* 4 x 0x2c preview slot structs */
    SELECT_PREVIEW_STRIDE = 0x2cu,
    SELECT_PREVIEW_MOTION = 0x08u,     /* u16: 3 = idle standing pose */
    SELECT_PREVIEW_CONFIRMED = 0x0bu,  /* u8: 0 = close-up preview, 1 = full-body confirm */
    SELECT_PREVIEW_VISIBLE = 0x0cu,    /* u8: 1 when active */
    SELECT_PREVIEW_CHARACTER = 0x0du,  /* u8: character id used by camera/offset/lighting tables */
    CHAR_TINA = 0x01u,
    CHAR_KASUMI = 0x05u,
    CHAR_HELENA = 0x07u,
    FIGHTER_BANK_LOADED = 0x0087ad74u, /* u8[4]: 1 when slot model is loaded */
};

extern "C" {
void sub_0011EE20(void); /* select_player_reset(record, cursor) */
void sub_0011EFF0(void); /* select_get_pick_slot_index(record) */
void sub_0011FF70(void); /* select_cancel_confirmation(EAX=menu, ESI=record) */
void sub_00121650(void); /* select_setup_new_match() */
void sub_00123E90(void); /* select_state_choose_costume(state, record) */
void sub_00122B20(void); /* select_cycle_costume(state, record, direction) */
void sub_00122FA0(void); /* select_confirm_character(state, slot, column) */
void sub_0012EA40(void); /* select_preview_setup_camera(preview_obj, slot) */
void sub_0011E360(void); /* select_character_to_cursor_index(character) */
void sub_0011E250(void); /* select_get_grid_character(cursor) */
void sub_0011E410(void); /* select_get_unlocked_costume_group_count(character, side) */
void sub_0011E570(void); /* select_get_costume_id(character, group, column, side) */
}

namespace {

struct Pick {
    int character = -1;
    int costume = -1;
    std::string costumeKey;
};

Pick picks[SELECT_RECORD_COUNT];
int stage = -1;
bool restorePending[SELECT_RECORD_COUNT];
std::string settingsPath;
bool installed, featureEnabled, sessionOnline;

bool liveSelect()
{
    return *recomp_memory_u32(FRONTEND_SELECTED_MODE) == FRONTEND_ONLINE_MODE &&
        *recomp_memory(ONLINE_SELECT_FLAG, 1u) != 0u;
}

bool offline()
{
    return installed && !sessionOnline && !liveSelect();
}

bool enabled()
{
    return featureEnabled && offline();
}

bool verbose()
{
    static const bool on = std::getenv("RECOMP_SELECT_MEMORY_VERBOSE") != nullptr;
    return on;
}

void note(const char *format, ...)
{
    if (!verbose()) return;
    std::fputs("recomp select memory: ", stderr);
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}

uint8_t guest_byte(uint32_t address) { return *recomp_memory(address, 1u); }

int number(const RecompSettingsEntries &entries, const char *key, int fallback)
{
    for (const auto &entry : entries) {
        if (entry.first != key || entry.second.empty()) continue;
        char *end = nullptr;
        const long value = std::strtol(entry.second.c_str(), &end, 10);
        if (end != nullptr && *end == '\0') return static_cast<int>(value);
    }
    return fallback;
}

std::string text(const RecompSettingsEntries &entries, const char *key)
{
    for (const auto &entry : entries) {
        if (entry.first != key) continue;
        std::string out;
        if (recomp_settings_string(entry.second, &out)) return out;
    }
    return {};
}

bool valid_costume_key(const std::string &key)
{
    if (key.size() < 3u || key.size() > 32u || key[1] != ':' || (key[0] != 'm' && key[0] != 's')) return false;
    if (key[0] == 's') {
        unsigned id = 0u;
        const char *end = key.data() + key.size();
        const auto parsed = std::from_chars(key.data() + 2, end, id);
        return parsed.ec == std::errc{} && parsed.ptr == end && id < RECOMP_EXTRA_COSTUME_FIRST;
    }
    for (size_t i = 2u; i < key.size(); ++i) {
        const char ch = key[i];
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
        if (!ok) return false;
    }
    return true;
}

void put(std::string *out, bool *first, const std::string &key, int value)
{
    if (!*first) *out += ',';
    *first = false;
    *out += '"';
    *out += key;
    *out += "\":";
    *out += std::to_string(value);
}

void putString(std::string *out, bool *first, const std::string &key, const std::string &value)
{
    if (!*first) *out += ',';
    *first = false;
    *out += '"';
    *out += key;
    *out += "\":\"";
    *out += value;
    *out += '"';
}

bool save()
{
    if (settingsPath.empty()) return false;
    std::string out = "{";
    bool first = true;
    for (unsigned i = 0u; i < SELECT_RECORD_COUNT; ++i) {
        if (picks[i].character < 0) continue;
        put(&out, &first, "pick" + std::to_string(i) + "Character", picks[i].character);
        if (picks[i].costume >= 0) put(&out, &first, "pick" + std::to_string(i) + "Costume", picks[i].costume);
        if (valid_costume_key(picks[i].costumeKey))
            putString(&out, &first, "pick" + std::to_string(i) + "CostumeKey", picks[i].costumeKey);
    }
    if (stage >= 0) put(&out, &first, "stage", stage);
    out += '}';
    return recomp_settings_write(settingsPath, out);
}

void load()
{
    std::string content;
    RecompSettingsEntries entries;
    if (settingsPath.empty() || !recomp_settings_read(settingsPath, &content) ||
        !recomp_settings_parse(content, &entries)) return;
    for (unsigned i = 0u; i < SELECT_RECORD_COUNT; ++i) {
        const std::string prefix = "pick" + std::to_string(i);
        const int character = number(entries, (prefix + "Character").c_str(), -1);
        const int costume = number(entries, (prefix + "Costume").c_str(), -1);
        const std::string key = text(entries, (prefix + "CostumeKey").c_str());
        if (character >= 0 && character <= MAX_CHARACTER) {
            picks[i].character = character;
            if (costume >= 0 && costume <= MAX_COSTUME_GROUP) picks[i].costume = costume;
            if (valid_costume_key(key)) picks[i].costumeKey = key;
        }
    }
    const int savedStage = number(entries, "stage", -1);
    if (savedStage >= 0 && savedStage < 0x80) stage = savedStage;
}

/* A byte-returning guest routine with cdecl arguments. */
uint32_t call_byte(RecompFunction function, const uint32_t *arguments, unsigned count)
{
    return kernel_call_lifted(function, arguments, count) & 0xffu;
}

/* The index of the record at this address, or -1 when it is not one of the four. */
int pad_of(uint32_t record)
{
    if (record < SELECT_RECORD_BASE) return -1;
    const uint32_t offset = record - SELECT_RECORD_BASE;
    return offset % SELECT_RECORD_STRIDE == 0u && offset / SELECT_RECORD_STRIDE < SELECT_RECORD_COUNT
        ? static_cast<int>(offset / SELECT_RECORD_STRIDE) : -1;
}

void remember(unsigned pad, uint8_t character, uint8_t costume, const std::string &costumeKey)
{
    if (picks[pad].character == character && picks[pad].costume == costume &&
        picks[pad].costumeKey == costumeKey) return;
    picks[pad].character = character;
    picks[pad].costume = costume;
    picks[pad].costumeKey = costumeKey;
    if (!save()) note("could not save pad %u", pad);
    note("pad %u now remembers character %u costume %u (%s)", pad, character, costume, costumeKey.c_str());
}

/* Put the pad's remembered costume group on the record's cursor (group 0 when
   the profile has not earned it or the saved extra stem was removed) and the
   costume id the preview and the match config read. */
void apply_costume(uint32_t record, unsigned pad, uint32_t character, uint32_t cursor)
{
    uint8_t *fields = recomp_memory(record, SELECT_RECORD_STRIDE);
    const uint32_t side = fields[SELECT_RECORD_SIDE];
    uint32_t groupsArguments[2] = {character, side};
    RecompFunction base = recomp_christie_lookup_manual(0x0011e410u);
    const uint32_t groups = call_byte(base != nullptr ? base : sub_0011E410, groupsArguments, 2u);
    uint8_t group = 0u, col = 0u;
    const std::string &key = picks[pad].costumeKey;
    if (!key.empty()) {
        if (key[0] == 'm') {
            recomp_extra_costume_resolve_stem(character, key.c_str() + 2, groups, &group, &col);
        } else if (key[0] == 's') {
            const unsigned rawId = static_cast<unsigned>(std::strtoul(key.c_str() + 2, nullptr, 10));
            const int resolved = recomp_extra_costume_resolve_stock(character, rawId, groups, &group, &col);
            if (resolved < 0 && picks[pad].costume >= 0 &&
                static_cast<uint32_t>(picks[pad].costume) < groups) {
                group = static_cast<uint8_t>(picks[pad].costume);
            }
        }
    } else if (picks[pad].costume >= 0) {
        const uint32_t remembered = static_cast<uint32_t>(picks[pad].costume);
        if (remembered >= RECOMP_EXTRA_COSTUME_FIRST) {
            recomp_extra_costume_position(character, remembered, groups, &group, &col);
        } else if (!recomp_extra_costume_resolve_legacy_stock(character, remembered, groups, &group, &col) &&
            remembered < groups) {
            group = static_cast<uint8_t>(remembered);
        }
    }
    fields[cursor] = group;
    uint32_t costumeArguments[4] = {character, group, col, side};
    fields[SELECT_RECORD_COSTUME] = static_cast<uint8_t>(call_byte(sub_0011E570, costumeArguments, 4u));
}

/* select_player_reset(record, cursor): after the game's own default, move the
   record to the pad's remembered character and its unlocked costume group. */
void player_reset()
{
    const uint32_t record = recomp_runtime.registers.ecx;
    const uint32_t cursorArg = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const int pad = pad_of(record);
    if (pad >= 0) note("reset pad %d with cursor %u", pad, cursorArg & 0xffu);
    uint32_t arguments[1] = {cursorArg};
    recomp_runtime.registers.ecx = record;
    kernel_call_lifted(sub_0011EE20, arguments, 1u);

    if (pad >= 0) restorePending[pad] = false;
    if (!enabled() || pad < 0 || (cursorArg & 0xffu) != SELECT_DEFAULT_CURSOR) {
        kernel_return(1u, 0u);
        return;
    }
    if (picks[pad].character < 0) {
        note("pad %d has no remembered pick yet", pad);
        kernel_return(1u, 0u);
        return;
    }

    uint32_t character = static_cast<uint32_t>(picks[pad].character);
    uint32_t cursor = call_byte(sub_0011E360, &character, 1u);
    uint32_t onGrid = call_byte(sub_0011E250, &cursor, 1u);
    if (onGrid != character || cursor >= SELECT_RECORD_GROUPS) {
        note("pad %d keeps the default: character %u is not on the grid", pad, character);
        kernel_return(1u, 0u);
        return;
    }
    uint8_t *fields = recomp_memory(record, SELECT_RECORD_STRIDE);
    fields[SELECT_RECORD_CURSOR] = static_cast<uint8_t>(cursor);
    fields[SELECT_RECORD_CHARACTER] = static_cast<uint8_t>(character);
    apply_costume(record, static_cast<unsigned>(pad), character, cursor);
    restorePending[pad] = true; /* match setup clears the group array; see setup_new_match */
    note("pad %d starts on character %u costume group %u", pad, character, fields[cursor]);
    kernel_return(1u, 0u);
}

/* Only the cycle and confirmation nested in choose_costume belong to the
   virtual row. The same routines also run for Random and preset picks. */
struct CostumeList {
    uint32_t record;
    unsigned slot;
    bool confirmed;
};
CostumeList *currentList;

/* select_preview_setup_camera (0x12ea40, cdecl(obj, slot)): while DOAXBV is
   active on an unconfirmed offline slot, use a front-facing full-body confirm
   camera script while keeping the idle standing pose (motion 3) and unconfirmed
   state (obj+0x0b == 0) so the entire swimsuit is visible while browsing.
   Tina's confirm camera (0x1f4) sits behind her turned confirm pose (-Z, with
   rear lighting and a +93 px widescreen offset) and Helena's (0x1f1) aims low
   (Y=0.75) for her crouched confirm pose; borrowing Kasumi's front-facing
   confirm camera (0x1ec), centered offset and front lighting frames both
   upright fighters cleanly without altering their real confirm path. The men
   keep the portrait camera: theirs aim at the poses they confirm with. */
void preview_setup_camera()
{
    const uint32_t obj = kernel_arg(1u);
    const uint32_t slot = kernel_arg(2u);
    const bool fullBody = offline() && slot < SELECT_RECORD_COUNT &&
        costume_select::active(slot) &&
        obj == SELECT_PREVIEW_BASE + slot * SELECT_PREVIEW_STRIDE &&
        recomp_costume_menu_girl(*recomp_memory(obj + SELECT_PREVIEW_CHARACTER, 1u)) >= 0 &&
        *recomp_memory(obj + SELECT_PREVIEW_CONFIRMED, 1u) == 0u;
    if (!fullBody) {
        sub_0012EA40();
        return;
    }
    uint8_t *confirmed = recomp_memory(obj + SELECT_PREVIEW_CONFIRMED, 1u);
    uint8_t *character = recomp_memory(obj + SELECT_PREVIEW_CHARACTER, 1u);
    const uint8_t savedCharacter = *character;
    if (savedCharacter == CHAR_TINA || savedCharacter == CHAR_HELENA)
        *character = CHAR_KASUMI;
    *confirmed = 1u;
    const uint32_t args[2] = {obj, slot};
    kernel_call_lifted(sub_0012EA40, args, 2u);
    *character = savedCharacter;
    *confirmed = 0u;
    *recomp_memory_u16(obj + SELECT_PREVIEW_MOTION) = 3u;
    kernel_return(0u, 0u);
}

/* Re-apply the slot's preview camera immediately when entering or leaving
   DOAXBV without a costume reload (e.g. Up from COS. 1, Down from DOAXBV,
   or Back out of the costume list). */
void refresh_preview_camera(unsigned slot)
{
    if (!offline() || slot >= SELECT_RECORD_COUNT) return;
    const uint32_t obj = SELECT_PREVIEW_BASE + slot * SELECT_PREVIEW_STRIDE;
    if (*recomp_memory_u32(obj) == 0xffffffffu) return;
    if (*recomp_memory(obj + SELECT_PREVIEW_VISIBLE, 1u) == 0u) return;
    if (*recomp_memory(obj + SELECT_PREVIEW_CONFIRMED, 1u) != 0u) return;
    if (*recomp_memory(FIGHTER_BANK_LOADED + slot, 1u) == 0u) return;
    const uint32_t args[2] = {obj, slot};
    kernel_call_lifted(preview_setup_camera, args, 2u);
}

void cycle_costume()
{
    /* Only user Up/Down (-1/+1) steps inside choose_costume belong to the
       virtual DOAXBV row. select_confirm_character calls select_cycle_costume
       with direction 0 after confirming a pick to advance past taken costumes
       for the next pick (e.g. Sparring / VS CPU / Tag); intercepting that
       would falsely enter DOAXBV on unchanged multi-variant rows or wrapped
       last costumes, or leave DOAXBV while confirming a chosen swimsuit. */
    const int32_t direction = static_cast<int32_t>(kernel_arg(3));
    if (!currentList || currentList->confirmed || kernel_arg(2) != currentList->record || direction == 0) {
        sub_00122B20();
        return;
    }
    const unsigned slot = currentList->slot;
    const uint32_t record = currentList->record;
    const uint32_t args[] = {kernel_arg(1), record, kernel_arg(3)};
    const bool up = direction < 0;
    const bool selected = costume_select::active(slot);
    if (selected) {
        costume_select::leave(slot);
        if (!up) {
            refresh_preview_camera(slot);
            kernel_return(0, 0);
            return;
        }
    }
    /* Let the game skip unavailable and duplicate groups. At wrap, keep
       the first legal group underneath DOAXBV, even on a one-costume profile.
       Without suits the browser opens on the costume worn, from either end. */
    const bool keep = up || !costume_select::hasSuits(slot);
    uint8_t *group = recomp_memory(record + guest_byte(record + SELECT_RECORD_CURSOR), 1);
    const uint8_t before = *group;
    const uint8_t side = guest_byte(record + SELECT_RECORD_SIDE);
    const uint8_t beforeVar = costume_select::selectedVariant(side);
    uint32_t changed = kernel_call_lifted(sub_00122B20, args, 3);
    if (!selected && (up ? *group >= before : *group <= before) &&
        costume_select::enter(slot, kernel_arg(1), record, side, keep ? before : *group, keep ? beforeVar : 0u)) {
        if (keep) {
            /* Without suits, enter() has set the group of the costume it shows. */
            if (costume_select::hasSuits(slot)) *group = before;
            changed = 0;
        }
        if (changed == 0u) refresh_preview_camera(slot);
        note("slot %u entered DOAXBV on base %u", slot, *group);
    } else if (selected && changed == 0u) {
        refresh_preview_camera(slot);
    }
    kernel_return(0, changed);
}

/* select_cancel_confirmation (0x11ff70, EAX=menu, ESI=record, 0 stack args):
   when a confirmed pick is undone, clear its confirmed DOAXBV selection so the
   fighter returns to stock on the grid and when reopening the costume list. */
void cancel_confirmation()
{
    const uint32_t record = recomp_runtime.registers.esi;
    const bool track = offline() && pad_of(record) >= 0;
    const int8_t picksBefore = track ? static_cast<int8_t>(guest_byte(record + SELECT_RECORD_PICKS)) : 0;
    const bool cancelledRandom = recomp_christie_cancel_confirmation(record, sub_0011FF70);
    if (!track || cancelledRandom) return;
    const int8_t picksAfter = static_cast<int8_t>(guest_byte(record + SELECT_RECORD_PICKS));
    if (picksAfter >= picksBefore) return;
    const RecompRegisters saved = recomp_runtime.registers;
    const unsigned slot = call_byte(sub_0011EFF0, &record, 1u);
    const uint8_t character = guest_byte(record + SELECT_RECORD_CHARACTER);
    recomp_runtime.registers = saved;
    if (slot < SELECT_RECORD_COUNT) costume_select::cancelConfirmed(slot, character);
}

RecompFunction choose_costume_next()
{
    RecompFunction extra = recomp_extra_costumes_lookup_manual(0x00123e90u);
    return extra != nullptr ? extra : sub_00123E90;
}

void choose_costume()
{
    const uint32_t args[] = {kernel_arg(1), kernel_arg(2)};
    const uint32_t record = args[1];
    if (!offline() || pad_of(record) < 0) {
        choose_costume_next()();
        return;
    }
    const unsigned slot = call_byte(sub_0011EFF0, &args[1], 1);
    if (!costume_select::available(guest_byte(record + SELECT_RECORD_CHARACTER),
            guest_byte(record + SELECT_RECORD_SIDE))) {
        const uint32_t result = kernel_call_lifted(choose_costume_next(), args, 2);
        costume_select::setNativeList(slot, guest_byte(record + SELECT_RECORD_STATE) == 1u);
        kernel_return(0, result);
        return;
    }
    const uint8_t cursor = guest_byte(record + SELECT_RECORD_CURSOR);
    const uint8_t side = guest_byte(record + SELECT_RECORD_SIDE);
    const unsigned padSlot = side < SELECT_RECORD_COUNT ? guest_byte(SIDE_SLOT + side) : SELECT_RECORD_COUNT;
    const unsigned pad = padSlot < SELECT_RECORD_COUNT ? guest_byte(PAD_SLOTS + padSlot * 8) : SELECT_RECORD_COUNT;
    if (cursor >= SELECT_RECORD_GROUPS || pad >= SELECT_RECORD_COUNT || slot >= SELECT_RECORD_COUNT) {
        choose_costume_next()();
        return;
    }
    const uint32_t pressed = *recomp_memory_u32(PAD_PRESSED + pad * 0x30);
    CostumeList list{record, slot, false};
    uint32_t result = 1;
    const bool wasActiveBeforeInput = costume_select::active(slot);
    const costume_select::PadButtons buttons = {
        *recomp_memory_u32(PAD_HELD + pad * 0x30), pressed, *recomp_memory_u32(PAD_REPEAT + pad * 0x30)};
    if (!costume_select::input(slot, guest_byte(record + SELECT_RECORD_CHARACTER), pad, buttons,
            args[0], record, side)) {
        currentList = &list;
        result = kernel_call_lifted(choose_costume_next(), args, 2);
        currentList = nullptr;
        if (list.confirmed || (pressed & 0x220u)) {
            const bool wasActive = costume_select::active(slot);
            costume_select::finish(slot, list.confirmed);
            if (!list.confirmed && wasActive) refresh_preview_camera(slot);
            kernel_return(0, result);
            return;
        }
    } else if (wasActiveBeforeInput && !costume_select::active(slot)) {
        refresh_preview_camera(slot);
    }
    costume_select::draw(slot, guest_byte(record + cursor));
    kernel_return(0, result);
}

/* select_confirm_character(state, pad slot, column) runs when the player
   confirms the costume (select_state_choose_costume, 0x123e90) or confirms
   Random, so the record's costume group is final here. Random and locked
   slots hold no character, and a pick for the opposing CPU side (Sparring
   and 1P VS CPU) or a side without a human pad is kept out of the file. */
void confirm_character()
{
    const uint32_t state = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    const uint32_t slot = *recomp_memory_u32(recomp_runtime.registers.esp + 8u);
    const uint32_t column = *recomp_memory_u32(recomp_runtime.registers.esp + 12u);
    uint32_t pickSlot = 0xffu;
    if (enabled() && slot < SELECT_RECORD_COUNT) {
        uint32_t record = SELECT_RECORD_BASE + slot * SELECT_RECORD_STRIDE;
        pickSlot = call_byte(sub_0011EFF0, &record, 1u);
    }
    uint32_t arguments[3] = {state, slot, column};
    if (currentList && slot < SELECT_RECORD_COUNT &&
        currentList->record == SELECT_RECORD_BASE + slot * SELECT_RECORD_STRIDE)
        currentList->confirmed = true;
    const uint32_t result = kernel_call_lifted(sub_00122FA0, arguments, 3u);

    if (enabled() && slot < SELECT_RECORD_COUNT) {
        const uint32_t record = SELECT_RECORD_BASE + slot * SELECT_RECORD_STRIDE;
        const uint8_t character = guest_byte(record + SELECT_RECORD_CHARACTER);
        const uint8_t cursor = guest_byte(record + SELECT_RECORD_CURSOR);
        const uint8_t side = guest_byte(record + SELECT_RECORD_SIDE);
        if (character <= MAX_CHARACTER && cursor < SELECT_RECORD_GROUPS && side < SELECT_RECORD_COUNT &&
            guest_byte(SIDE_IN_USE + side) != 0u && (pickSlot & 1u) == (side & 1u)) {
            const uint8_t id = guest_byte(record + SELECT_RECORD_COSTUME);
            const bool isExtra = id >= RECOMP_EXTRA_COSTUME_FIRST && id <= MAX_COSTUME_GROUP;
            std::string key;
            if (isExtra) {
                const char *stem = recomp_extra_costume_stem(character, id);
                if (stem != nullptr && stem[0] != '\0') key = std::string("m:") + stem;
            } else {
                key = "s:" + std::to_string(id);
            }
            remember(static_cast<unsigned>(slot), character,
                isExtra ? id : guest_byte(record + cursor), key);
        }
    }
    kernel_return(0u, result);
}

/* select_setup_new_match (0x121650) clears each record's costume group array
   after select_init_new_match -> select_player_reset. Restoring the remembered
   group right after it returns puts the remembered costume in place before
   select_state_apply_preset_picks (0x11f830) loads the preview and before the
   costume list opens, so both start on it without jumping from costume 0. */
void setup_new_match()
{
    if (offline()) costume_select::reset(); /* online the L3 menu's suits last the whole session */
    const uint32_t result = kernel_call_lifted(sub_00121650, nullptr, 0u);
    if (enabled()) {
        for (unsigned pad = 0u; pad < SELECT_RECORD_COUNT; ++pad) {
            if (!restorePending[pad]) continue;
            restorePending[pad] = false;
            const uint32_t record = SELECT_RECORD_BASE + pad * SELECT_RECORD_STRIDE;
            const uint8_t character = guest_byte(record + SELECT_RECORD_CHARACTER);
            const uint8_t cursor = guest_byte(record + SELECT_RECORD_CURSOR);
            if (picks[pad].character == character && cursor < SELECT_RECORD_GROUPS) {
                apply_costume(record, pad, character, cursor);
                note("pad %u preview starts on costume group %u", pad, guest_byte(record + cursor));
            }
        }
    } else {
        std::fill(restorePending, restorePending + SELECT_RECORD_COUNT, false);
    }
    kernel_return(0u, result);
}

#ifdef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
costume_select::OutfitSource mapExtraSource(RecompCostumeSource source)
{
    switch (source) {
    case RECOMP_COSTUME_SOURCE_DOA2U: return costume_select::OutfitSource::Doa2u;
    case RECOMP_COSTUME_SOURCE_DOA1U: return costume_select::OutfitSource::Doa1u;
    case RECOMP_COSTUME_SOURCE_DOA1: return costume_select::OutfitSource::Doa1;
    case RECOMP_COSTUME_SOURCE_DOA2HC: return costume_select::OutfitSource::Doa2hc;
    case RECOMP_COSTUME_SOURCE_DOA3: return costume_select::OutfitSource::Doa3;
    case RECOMP_COSTUME_SOURCE_DOA4: return costume_select::OutfitSource::Doa4;
    case RECOMP_COSTUME_SOURCE_DOA5: return costume_select::OutfitSource::Doa5;
    default: return costume_select::OutfitSource::Unknown;
    }
}

unsigned extraListOutfits(unsigned character, unsigned side,
    costume_select::OutfitEntry *out, unsigned cap)
{
    if (out == nullptr || cap == 0u)
        return recomp_extra_costumes_list_entries(character, side, nullptr, 0u);
    std::vector<RecompCostumeEntry> raw(cap);
    const unsigned total = recomp_extra_costumes_list_entries(character, side, raw.data(), cap);
    const unsigned n = std::min(total, cap);
    for (unsigned i = 0u; i < n; ++i) {
        out[i].group = raw[i].group;
        out[i].variant = raw[i].variant;
        out[i].rawId = raw[i].raw_id;
        out[i].source = mapExtraSource(raw[i].source);
        out[i].sharesPreviousTile = raw[i].shares_previous_tile;
        /* Tiles are narrow: "COS. 15", then "COS. 15/2" for its other colors. */
        std::snprintf(out[i].label, sizeof out[i].label, raw[i].variant ? "COS. %u/%u" : "COS. %u",
            raw[i].group + 1u, raw[i].variant + 1u);
    }
    return total;
}

uint8_t extraSelectedVariant(unsigned side)
{
    return recomp_extra_costumes_selected_variant(side);
}

static_assert(costume_select::kNativeHair == RECOMP_EXTRA_COSTUME_HAIR_NATIVE);

bool extraPreviewOutfit(uint32_t menu, uint32_t state, unsigned group, unsigned variant, int hair,
    bool checkTaken, bool playSfx)
{
    return recomp_extra_costumes_preview_entry(menu, state, group, variant, hair, checkTaken, playSfx);
}

const costume_select::OutfitProvider kExtraOutfitProvider = {
    extraListOutfits,
    extraSelectedVariant,
    extraPreviewOutfit,
    recomp_extra_costumes_hairs,
    recomp_extra_costumes_set_hair_override,
};
#endif

} // namespace

void recomp_select_memory_install(const char *path, bool online)
{
    picks[0] = picks[1] = picks[2] = picks[3] = Pick{};
    stage = -1;
    std::fill(restorePending, restorePending + SELECT_RECORD_COUNT, false);
    recomp_stage_select_set_open_hook(recomp_select_memory_open_row);
    recomp_stage_select_set_confirm_hook(recomp_select_memory_note_stage);
    settingsPath = path != nullptr ? path : "";
    featureEnabled = false;
    sessionOnline = online;
    installed = true;
#ifdef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
    costume_select::setOutfitProvider(&kExtraOutfitProvider);
#endif
    costume_select::reset();
    load();
    note("installed from %s%s", settingsPath.c_str(), online ? " (online)" : "");
}

void recomp_select_memory_set_enabled(bool on)
{
    featureEnabled = on;
    if (!on) std::fill(restorePending, restorePending + SELECT_RECORD_COUNT, false);
}

void recomp_select_memory_set_online(bool online)
{
    if (online) costume_select::reset();
    sessionOnline = online;
}

uint8_t recomp_select_memory_open_row(uint8_t default_row)
{
    if (enabled() && stage >= 0) {
        const uint8_t remembered = recomp_stage_select_row_for_stage(static_cast<uint8_t>(stage));
        if (remembered != 0xffu) {
            recomp_stage_select_show_stage(static_cast<uint8_t>(stage));
            note("stage select starts on row %u for stage %u", remembered, stage);
            return remembered;
        }
    }
    return default_row;
}

void recomp_select_memory_note_stage(uint8_t remembered)
{
    if (!enabled() || remembered >= 0x80u || stage == remembered) return;
    stage = remembered;
    if (!save()) note("could not save stage %u", remembered);
    note("stage %u now remembered", remembered);
}

RecompFunction recomp_select_memory_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case 0x0011ee20u: return player_reset;
    case 0x0011ff70u: return cancel_confirmation;
    case 0x00121650u: return setup_new_match;
    case 0x00122b20u: return cycle_costume;
    case 0x00122fa0u: return confirm_character;
    case 0x00123e90u: return choose_costume;
    case 0x0012ea40u: return preview_setup_camera;
    default: return NULL;
    }
}
