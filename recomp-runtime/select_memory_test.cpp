/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "select_memory.h"
#include "christie.h"
#include "costume_menu.h"
#include "costume_picture.h"
#include "costume_accessory.h"
#include "costume_select.h"
#include "extra_costumes.h"
#include "input_host_win32.h"
#include "input_keyboard_win32.h"
#include "kernel_abi.h"
#include "overlay_text.h"
#include "settings_file.h"
#include "stage_select.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;

namespace {

enum {
    STACK = 0x00001000u,
    RECORDS = 0x00df56b0u,
    RECORD_COUNT = 4u,
    RECORD_STRIDE = 0x40u,
    SELECTED_MODE = 0x00df57b4u,
    ONLINE_FLAG = 0x00f252a4u,
    SIDE_IN_USE = 0x008a56d4u,
    PREVIEW_BASE = 0x006e1fc8u,
    PREVIEW_STRIDE = 0x2cu,
    BANK_LOADED = 0x0087ad74u,
};

uint8_t stack[0x200]; /* at 0x0f00; the arguments start at 0x1000 */
uint8_t records[RECORD_COUNT * RECORD_STRIDE];
uint8_t previews[RECORD_COUNT * PREVIEW_STRIDE];
uint8_t bankLoaded[RECORD_COUNT];
uint32_t selectedMode;
uint8_t onlineFlag;
uint8_t sideInUse[4], sideSlots[4], padSlots[32];
uint32_t pads[4][12]; /* held at 0, pressed at 2, repeating at 4 */
bool hasDisc, starred[4], failedLoad, failStarSave;
int failIndex = -1;
int brokenLater = -1; /* failed by its background build, after it was selected */
unsigned failMask = 0u;
bool pickerActive[2];
int chosen[2], confirmations, groupCount, loadAttempts;
int cameraSetupCalls, lastCameraConfirmed = -1, lastCameraCharacter = -1;
unsigned simulatedPad;

/* The lifted routines the module calls, standing in for the game. */
uint8_t nextCharacter, nextCursor, nextCostume;
uint32_t nextPickSlot = 0xffffffffu; /* override for select_get_pick_slot_index; 0xffffffff uses the record's side */
uint32_t lastGroupSide = 0xffffffffu, lastIdSide = 0xffffffffu, lastIdCol = 0xffffffffu; /* the side and column each costume routine was given */
bool stubConfirmCyclesNext = false;
bool stubConfirmGroupTaken = false;
int takenGroup = -1;
int suitOrigins[4] = {0, 0, 1, -1}; /* Alpha: Kasumi, Other: Kasumi, Bravo: Ayane, Charlie: unknown */
costume_select::OutfitEntry stubOutfitEntries[16];
unsigned stubOutfitEntryCount = 0u;
uint8_t stubSelectedVariant[4];
int stubPreviewEntryCalls = 0;
int stubLastPreviewGroup = -1, stubLastPreviewVariant = -1, stubLastPreviewHair = -99;
int stubHairOverride[4] = {-1, -1, -1, -1};
int stubConfirmHairOverride = -99;
unsigned stubHairs = 1u;
int stubTakenOutfitGroup = -1;
int stubTakenVariant = -1;
bool stubFailRestore = false;

#ifndef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
unsigned stubListOutfits(unsigned character, unsigned side, costume_select::OutfitEntry *out, unsigned cap)
{
    (void)character;
    (void)side;
    if (out != nullptr) {
        const unsigned n = stubOutfitEntryCount < cap ? stubOutfitEntryCount : cap;
        for (unsigned i = 0u; i < n; ++i) out[i] = stubOutfitEntries[i];
    }
    return stubOutfitEntryCount;
}
#endif

uint8_t stubGetSelectedVariant(unsigned side)
{
    return side < 4u ? stubSelectedVariant[side] : 0u;
}

unsigned stubCountHairs(unsigned, unsigned, unsigned, unsigned) { return stubHairs; }

void stubSetHairOverride(unsigned side, int hair)
{
    if (side < 4u) stubHairOverride[side] = hair;
}

bool stubPreviewOutfit(uint32_t menu, uint32_t state, unsigned group, unsigned variant, int hair,
    bool checkTaken, bool playSfx)
{
    (void)menu;
    (void)playSfx;
    if (!checkTaken && stubFailRestore) return false;
    if (checkTaken && static_cast<int>(variant) == stubTakenVariant) return false;
    if (checkTaken && stubTakenOutfitGroup >= 0 && static_cast<int>(group) == stubTakenOutfitGroup)
        return false;
    uint8_t *fields = recomp_memory(state, RECORD_STRIDE);
    fields[fields[0x14]] = static_cast<uint8_t>(group);
    const unsigned side = fields[0x18];
    if (side < 4u) {
        stubSelectedVariant[side] = static_cast<uint8_t>(variant);
        stubHairOverride[side] = hair;
    }
    ++stubPreviewEntryCalls;
    stubLastPreviewGroup = static_cast<int>(group);
    stubLastPreviewVariant = static_cast<int>(variant);
    stubLastPreviewHair = hair;
    return true;
}

#ifdef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
extern "C" {
unsigned recomp_extra_costumes_list_entries(unsigned character, unsigned side,
    RecompCostumeEntry *out, unsigned cap)
{
    (void)character;
    (void)side;
    if (out != nullptr) {
        const unsigned n = stubOutfitEntryCount < cap ? stubOutfitEntryCount : cap;
        for (unsigned i = 0u; i < n; ++i) {
            out[i].group = stubOutfitEntries[i].group;
            out[i].variant = stubOutfitEntries[i].variant;
            out[i].raw_id = stubOutfitEntries[i].rawId;
            out[i].source = static_cast<RecompCostumeSource>(stubOutfitEntries[i].source);
            out[i].shares_previous_tile = stubOutfitEntries[i].sharesPreviousTile;
            std::snprintf(out[i].label, sizeof out[i].label, "%s", stubOutfitEntries[i].label);
        }
    }
    return stubOutfitEntryCount;
}

uint8_t recomp_extra_costumes_selected_variant(unsigned side)
{
    return stubGetSelectedVariant(side);
}

bool recomp_extra_costumes_preview_entry(uint32_t menu, uint32_t state,
    unsigned group, unsigned variant, int hair, bool check_taken, bool play_sfx)
{
    return stubPreviewOutfit(menu, state, group, variant, hair, check_taken, play_sfx);
}

unsigned recomp_extra_costumes_hairs(unsigned character, unsigned side, unsigned group, unsigned variant)
{
    return stubCountHairs(character, side, group, variant);
}

void recomp_extra_costumes_set_hair_override(unsigned side, int hair)
{
    stubSetHairOverride(side, hair);
}
}
#endif
bool stubExtraInstalled = true;
bool stubExtraShifted = false;
bool stubStockFolded = false;
bool stubExtraChooseHook = false;
int extraChooseCalls = 0;
bool stubChristieHook = false;
uint32_t stubChristieCostumes = 5u;
uint32_t lastResolveStockUnlocked = 0xffffffffu;
uint32_t lastResolveStemUnlocked = 0xffffffffu;

uint8_t characterAt(uint8_t cursor) { return cursor == 15u ? 20u : cursor == 3u ? 7u : cursor == 2u ? 6u : cursor == 0u ? 5u : 0xffu; }
uint8_t cursorOf(uint8_t character) { return character == 20u ? 15u : character == 7u ? 3u : character == 6u ? 2u : character == 5u ? 0u : 8u; }
uint8_t helenaGroups = 3u;
uint8_t groupsOf(uint8_t character) { return character == 20u ? static_cast<uint8_t>(groupCount) : character == 7u ? helenaGroups : 1u; }

uint32_t arg(unsigned index) { return *recomp_memory_u32(recomp_runtime.registers.esp + 4u * index); }

uint8_t *record(unsigned pad) { return &records[pad * RECORD_STRIDE]; }

int failures;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL select memory: %s\n", what);
    ++failures;
}

} // namespace

uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= STACK - 0x100u && address + width <= STACK - 0x100u + sizeof stack)
        return &stack[address - (STACK - 0x100u)];
    if (address >= RECORDS && address + width <= RECORDS + sizeof records) return &records[address - RECORDS];
    if (address == SELECTED_MODE && width == 4u) return reinterpret_cast<uint8_t *>(&selectedMode);
    if (address == ONLINE_FLAG && width == 1u) return &onlineFlag;
    if (address >= SIDE_IN_USE && address + width <= SIDE_IN_USE + sizeof sideInUse) return &sideInUse[address - SIDE_IN_USE];
    if (address >= 0x8a56dc && address < 0x8a56e0) return &sideSlots[address - 0x8a56dc];
    if (address >= 0x6e2264 && address < 0x6e2264 + sizeof padSlots) return &padSlots[address - 0x6e2264];
    if (address >= 0x87d260 && address < 0x87d260 + sizeof pads)
        return reinterpret_cast<uint8_t *>(pads) + address - 0x87d260;
    if (address >= PREVIEW_BASE && address + width <= PREVIEW_BASE + sizeof previews)
        return &previews[address - PREVIEW_BASE];
    if (address >= BANK_LOADED && address + width <= BANK_LOADED + sizeof bankLoaded)
        return &bankLoaded[address - BANK_LOADED];
    std::abort();
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return reinterpret_cast<uint32_t *>(recomp_memory(address, 4u));
}

namespace {
uint32_t wanted[2][RECOMP_COSTUME_PICTURE_WANTED];
unsigned wantedCount[2];
}

extern "C" void recomp_costume_picture_want(unsigned side, const uint32_t *keys, unsigned count)
{
    wantedCount[side] = count;
    for (unsigned i = 0u; i < count; ++i) wanted[side][i] = keys[i];
}
extern "C" RecompCostumePictureState recomp_costume_picture_copy(uint32_t key, uint8_t *rgba)
{
    rgba[0] = 7u;
    return key == recomp_costume_picture_suit_key(5u, 0u) ? RECOMP_COSTUME_PICTURE_READY : RECOMP_COSTUME_PICTURE_PENDING;
}

namespace {
bool accessoriesOn = false;
int16_t donned[2][RECOMP_ACCESSORY_KINDS];
}

/* The synthetic pack interleaves a second fighter to check filtering. */
extern "C" {
const char *recomp_accessory_item(unsigned index, int *girl, int *kind, int16_t *id)
{
    static const struct { const char *name; int girl, kind; int16_t id; } items[] = {
        {"Headwear 1", 3, RECOMP_ACCESSORY_HEAD, 2000}, {"Headwear 1", 1, RECOMP_ACCESSORY_HEAD, 2000},
        {"Headwear 2", 3, RECOMP_ACCESSORY_HEAD, 2004}, {"Glasses 1", 3, RECOMP_ACCESSORY_FACE, 2501}};
    if (!accessoriesOn || index >= 4u) return nullptr;
    *girl = items[index].girl;
    *kind = items[index].kind;
    *id = items[index].id;
    return items[index].name;
}
const char *recomp_accessory_kind_name(int kind)
{
    static const char *const names[] = {"Headwear", "Glasses", "Wristwear", "Footwear"};
    return names[kind];
}
int16_t recomp_accessory_worn(unsigned team, int, int kind) { return donned[team][kind]; }
void recomp_accessory_wear(unsigned team, int girl, int kind, int16_t id)
{
    check(team < 2 && girl == 3, "accessories go to the right fighter");
    donned[team][kind] = id;
}
bool recomp_costume_menu_enabled() { return hasDisc; }
int recomp_costume_menu_girl(uint8_t ch)
{
    switch (ch) {
    case 0x01u: /* Tina */
    case 0x05u: /* Kasumi */
    case 0x07u: /* Helena */
    case 0x0cu: /* Lei Fang */
    case 0x0du: /* Ayane */
    case 0x0eu: /* Hitomi alias */
    case 0x14u: /* Christie */
    case 0x15u: /* Hitomi */
        return 3;
    default:
        return -1;
    }
}
const char *recomp_costume_menu_item(unsigned index, int *girl, bool *favorite)
{
    static const char *names[] = {"Alpha", "Other", "Bravo", "Charlie"};
    if (index >= 4) return nullptr;
    *girl = index == 1 ? 1 : 3;
    *favorite = starred[index];
    return names[index];
}
int recomp_costume_menu_item_origin(unsigned index)
{
    return index < 4 ? suitOrigins[index] : -1;
}
bool recomp_costume_menu_star(int index)
{
    if (failStarSave || index < 0 || index >= 4) return false;
    starred[index] = !starred[index];
    return true;
}
void recomp_costume_menu_set_picker_active(unsigned team, bool active)
{
    if (team < 2) pickerActive[team] = active;
}
void recomp_costume_menu_reset_selection() { chosen[0] = chosen[1] = RECOMP_COSTUME_UNSET; }
bool recomp_costume_menu_failed(int index) { return index >= 0 && index == brokenLater; }
bool recomp_costume_menu_select(unsigned team, int girl, int index)
{
    check(team < 2 && girl == 3 && index != 1, "only the right fighter's suits can be selected");
    if (index >= 0) ++loadAttempts;
    if ((failedLoad || (failIndex >= 0 && index == failIndex) ||
        (index >= 0 && index < 32 && (failMask & (1u << index)) != 0u)) && index >= 0) return false;
    chosen[team] = index;
    return true;
}
RecompInputPromptMode recomp_input_host_prompt_mode() { return RECOMP_INPUT_PROMPT_XBOX; }
int recomp_input_host_bound(unsigned, bool) { return -1; }
const char *recomp_input_host_source_label(bool, int) { return nullptr; }
const char *recomp_input_host_binding_label(unsigned b)
{
    if (b == RECOMP_INPUT_BIND_A) return "A";
    if (b == RECOMP_INPUT_BIND_B) return "B";
    if (b == RECOMP_INPUT_BIND_WHITE) return "LB";
    if (b == RECOMP_INPUT_BIND_LTRIG) return "LT";
    if (b == RECOMP_INPUT_BIND_RTRIG) return "RT";
    return b == RECOMP_INPUT_BIND_X ? "X" : "Y";
}
uint32_t recomp_input_host_keyboard_port() { return 2; }

void sub_00122B20(void)
{
    uint8_t *fields = recomp_memory(arg(2), RECORD_STRIDE);
    auto &group = fields[fields[0x14]];
    const uint8_t before = group;
    int32_t step = static_cast<int32_t>(arg(3));
    if (groupCount > 0) {
        group = static_cast<uint8_t>((group + step % groupCount + groupCount) % groupCount);
        if ((takenGroup >= 0 && group == static_cast<uint8_t>(takenGroup)) ||
            (step == 0 && stubConfirmGroupTaken)) {
            if (step == 0) step = 1;
            group = static_cast<uint8_t>((group + step % groupCount + groupCount) % groupCount);
        }
    }
    kernel_return(0, group != before ? 1u : 0u);
}

void sub_00123E90(void)
{
    const uint32_t pressed = pads[simulatedPad][2];
    if (pressed & 3) {
        const uint32_t args[] = {arg(1), arg(2), (pressed & 1) ? 0xffffffffu : 1u};
        kernel_call_lifted(recomp_select_memory_lookup_manual(0x122b20), args, 3);
    }
    if (pressed & 0xd10) {
        ++confirmations;
        const uint8_t side = recomp_memory(arg(2), RECORD_STRIDE)[0x18];
        stubConfirmHairOverride = side < 4u ? stubHairOverride[side] : costume_select::kNativeHair;
        const uint32_t args[] = {arg(1), (arg(2) - RECORDS) / RECORD_STRIDE, 0};
        kernel_call_lifted(recomp_select_memory_lookup_manual(0x122fa0), args, 3);
    }
    kernel_return(0, 1);
}

/* The game's own select_player_reset: the pad's default (character 5, cursor
   0, costume group 0). */
const char *recomp_extra_costume_stem(unsigned character, unsigned id)
{
    if (!stubExtraInstalled) return nullptr;
    if (character == 20u && id == 80u) return "00";
    if (character != 7u) return nullptr;
    if (!stubExtraShifted && id == 82u) return "03_2";
    if (stubExtraShifted && id == 83u) return "03_2";
    return nullptr;
}

bool recomp_extra_costume_position(unsigned character, unsigned id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    if (character == 7u && id == 82u && !stubExtraShifted) {
        if (group_out != nullptr) *group_out = static_cast<uint8_t>(unlocked + 1u);
        if (col_out != nullptr) *col_out = 2u;
        return true;
    }
    return false;
}

bool recomp_extra_costume_resolve_stem(unsigned character, const char *stem, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    lastResolveStemUnlocked = unlocked;
    if (stubExtraInstalled && character == 20u && stem != nullptr && std::strcmp(stem, "00") == 0 && unlocked >= 5u) {
        if (group_out != nullptr) *group_out = static_cast<uint8_t>(unlocked);
        if (col_out != nullptr) *col_out = 0u;
        return true;
    }
    if (!stubExtraInstalled || character != 7u || stem == nullptr || std::strcmp(stem, "03_2") != 0)
        return false;
    if (group_out != nullptr) *group_out = static_cast<uint8_t>(unlocked + (stubExtraShifted ? 2u : 1u));
    if (col_out != nullptr) *col_out = 2u;
    return true;
}

int recomp_extra_costume_resolve_stock(unsigned character, unsigned stock_id, unsigned unlocked,
    uint8_t *group_out, uint8_t *col_out)
{
    lastResolveStockUnlocked = unlocked;
    if (character == 20u && stubChristieHook) {
        if (stock_id < unlocked) {
            if (group_out != nullptr) *group_out = static_cast<uint8_t>(stock_id);
            if (col_out != nullptr) *col_out = 0u;
            return 1;
        }
        return 0;
    }
    if (!stubStockFolded || character != 7u) return -1;
    if (stock_id == 2u && unlocked >= 3u) {
        if (group_out != nullptr) *group_out = 1u;
        if (col_out != nullptr) *col_out = 1u;
        return 1;
    }
    return 0;
}

bool recomp_extra_costume_resolve_legacy_stock(unsigned character, unsigned orig_stock_group,
    unsigned unlocked, uint8_t *group_out, uint8_t *col_out)
{
    if (!stubStockFolded || character != 7u || orig_stock_group != 2u || unlocked < 2u) return false;
    if (group_out != nullptr) *group_out = 1u;
    if (col_out != nullptr) *col_out = 1u;
    return true;
}

void stubExtraChooseCostume(void)
{
    ++extraChooseCalls;
    sub_00123E90();
}

RecompFunction recomp_extra_costumes_lookup_manual(uint32_t address)
{
    if (stubExtraChooseHook && address == 0x00123e90u) return stubExtraChooseCostume;
    return nullptr;
}

extern "C" void sub_0011E410(void);

void stubChristieUnlockedRows(void)
{
    if ((kernel_arg(1u) & 0xffu) == 20u) {
        kernel_return_caller_cleanup(stubChristieCostumes);
        return;
    }
    sub_0011E410();
}

RecompFunction recomp_christie_lookup_manual(uint32_t address)
{
    if (stubChristieHook && address == 0x0011e410u) return stubChristieUnlockedRows;
    return nullptr;
}
bool stubChristieCancelledRandom = false;
bool recomp_christie_cancel_confirmation(uint32_t, RecompFunction original)
{
    original();
    return stubChristieCancelledRandom;
}
void sub_0011EE20(void)
{
    uint8_t *fields = reinterpret_cast<uint8_t *>(recomp_memory(recomp_runtime.registers.ecx, RECORD_STRIDE));
    fields[0x12] = 5u;
    fields[0x14] = 0u;
    fields[0] = 0u;
}

/* select_cancel_confirmation (EAX=menu, ESI=record): undo a confirmed pick. */
void sub_0011FF70(void)
{
    uint8_t *fields = recomp_memory(recomp_runtime.registers.esi, RECORD_STRIDE);
    if (static_cast<int8_t>(fields[0x17]) < 1) {
        kernel_return(0u, 0u);
        return;
    }
    --fields[0x17];
    fields[0x12] = nextCharacter;
    fields[0x14] = nextCursor;
    kernel_return(0u, 1u);
}

void sub_0012EA40(void)
{
    const uint32_t obj = arg(1u);
    uint8_t *slot = recomp_memory(obj, PREVIEW_STRIDE);
    ++cameraSetupCalls;
    lastCameraConfirmed = slot[0x0bu];
    lastCameraCharacter = slot[0x0du];
    *reinterpret_cast<uint16_t *>(slot + 0x08u) = slot[0x0bu] ? 99u : 3u;
    kernel_return(0u, 0u);
}

/* select_confirm_character: commit what the screen is showing, and optionally
   simulate Sparring / 1P VS CPU / Tag Battle's post-confirm cycle(..., 0). */
void sub_00122FA0(void)
{
    const uint32_t state = arg(1u);
    const uint32_t slot = arg(2u);
    uint8_t *fields = record(slot);
    if (stubConfirmCyclesNext) {
        ++fields[0x17];
        const uint32_t cycleArgs[] = {state, RECORDS + slot * RECORD_STRIDE, 0u};
        kernel_call_lifted(recomp_select_memory_lookup_manual(0x122b20), cycleArgs, 3u);
    } else {
        fields[0x12] = nextCharacter;
        fields[0x13] = nextCostume;
        fields[0x14] = nextCursor;
        fields[nextCursor] = 1u;
    }
    recomp_runtime.registers.eax = 1u;
}

void sub_0011E360(void) { recomp_runtime.registers.eax = cursorOf(static_cast<uint8_t>(arg(1u))); }
void sub_0011E250(void) { recomp_runtime.registers.eax = characterAt(static_cast<uint8_t>(arg(1u))); }
void sub_0011E410(void)
{
    lastGroupSide = arg(2u);
    recomp_runtime.registers.eax = groupsOf(static_cast<uint8_t>(arg(1u)));
}
void sub_0011E570(void)
{
    lastIdCol = arg(3u);
    lastIdSide = arg(4u);
    recomp_runtime.registers.eax = (arg(2u) & 0xffu) + ((arg(3u) & 0xffu) << 4);
}
void sub_0011EFF0(void)
{
    const uint8_t *fields = recomp_memory(arg(1u), RECORD_STRIDE);
    recomp_runtime.registers.eax = nextPickSlot != 0xffffffffu ? nextPickSlot : fields[0x18];
}
/* select_setup_new_match: clears each record's costume group array [0..15],
   leaving character (+0x12), costume (+0x13) and cursor (+0x14) intact. */
void sub_00121650(void)
{
    for (unsigned pad = 0u; pad < RECORD_COUNT; ++pad) std::memset(record(pad), 0, 16u);
    recomp_runtime.registers.eax = 0u;
}
}

/* stage_select.c's row lookup, standing in for the game's list: stage 3 is
   row 5, anything else is not listed. */
extern "C" uint8_t recomp_stage_select_row_for_stage(uint8_t stage) { return stage == 3u ? 5u : 0xffu; }
unsigned shownStage = 0xffffu;
extern "C" void recomp_stage_select_show_stage(uint8_t stage) { shownStage = stage; }
RecompStageOpenHook stageOpenHook;
extern "C" void recomp_stage_select_set_open_hook(RecompStageOpenHook hook) { stageOpenHook = hook; }
RecompStageConfirmHook stageConfirmHook;
extern "C" void recomp_stage_select_set_confirm_hook(RecompStageConfirmHook hook) { stageConfirmHook = hook; }

namespace {

void resetStack(uint32_t argument)
{
    std::memset(stack, 0, sizeof stack);
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32(STACK) = 0xdeadbeefu; /* return address */
    *recomp_memory_u32(STACK + 4u) = argument;
}

void resetPad(unsigned pad, uint32_t argument)
{
    resetStack(argument);
    recomp_runtime.registers.ecx = RECORDS + pad * RECORD_STRIDE;
    recomp_select_memory_lookup_manual(0x0011ee20u)();
}

void setupNewMatch()
{
    std::memset(stack, 0, sizeof stack);
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32(STACK) = 0xdeadbeefu;
    recomp_select_memory_lookup_manual(0x00121650u)();
}

void confirmPad(unsigned pad)
{
    std::memset(stack, 0, sizeof stack);
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32(STACK) = 0xdeadbeefu;
    *recomp_memory_u32(STACK + 4u) = RECORDS - 0x18u; /* g_frontend_menu_state */
    *recomp_memory_u32(STACK + 8u) = pad;
    *recomp_memory_u32(STACK + 12u) = 0u;
    recomp_select_memory_lookup_manual(0x00122fa0u)();
}

uint8_t openStageGrid(uint8_t defaultRow)
{
    return stageOpenHook != nullptr ? stageOpenHook(defaultRow) : defaultRow;
}

void freshRecords()
{
    std::memset(records, 0, sizeof records);
    std::memset(previews, 0, sizeof previews);
    std::memset(bankLoaded, 0, sizeof bankLoaded);
    for (unsigned s = 0u; s < RECORD_COUNT; ++s)
        *reinterpret_cast<uint32_t *>(previews + s * PREVIEW_STRIDE) = 0xffffffffu;
    /* A record's side is not its index: pad 0 plays side 3, and so on. */
    for (unsigned pad = 0u; pad < RECORD_COUNT; ++pad) record(pad)[0x18] = static_cast<uint8_t>(RECORD_COUNT - 1u - pad);
    std::memset(sideInUse, 1, sizeof sideInUse);
}

void writePicks(const std::filesystem::path &path, const std::string &text)
{
    recomp_settings_write(path, text);
}

const RecompOverlayText &stepListAt(unsigned recordIndex, uint32_t pressed, uint32_t held = 0u)
{
    resetStack(RECORDS - 0x18);
    *recomp_memory_u32(STACK + 8) = RECORDS + recordIndex * RECORD_STRIDE;
    pads[simulatedPad][0] = pressed | held;
    pads[simulatedPad][2] = pressed;
    pads[simulatedPad][4] = pressed | held;
    recomp_select_memory_lookup_manual(0x123e90)();
    check(recomp_runtime.registers.esp == STACK + 4, "choose_costume returns cdecl");
    static RecompOverlayText text;
    text = {};
    recomp_overlay_take(&text);
    return text;
}

const RecompOverlayText &stepList(uint32_t pressed) { return stepListAt(0u, pressed); }
/* A frame on which the held direction repeats. */
const RecompOverlayText &holdList(uint32_t held, uint32_t pressed = 0u) { return stepListAt(0u, pressed, held); }

bool test_virtual_row()
{
    selectedMode = onlineFlag = 0;
    suitOrigins[2] = suitOrigins[3] = 0; /* one group */
    recomp_select_memory_install(nullptr, false);
    freshRecords();
    record(0)[0x12] = nextCharacter = 5;
    nextCursor = 0;
    nextPickSlot = 2; // partner on the left, driven by pad 2 via slot 0
    sideSlots[3] = 0;
    padSlots[0] = simulatedPad = 2;
    groupCount = 20;
    check(!stepList(1).suits[0].visible && record(0)[0] == 19,
        "missing disc keeps normal wrap");
    hasDisc = true;
    recomp_select_memory_set_online(true);
    check(!stepList(2).suits[0].visible && record(0)[0] == 0, "online keeps normal wrap");
    recomp_select_memory_set_online(false);
    selectedMode = 0x12;
    onlineFlag = 1;
    check(!stepList(1).suits[0].visible && record(0)[0] == 19, "Live selection stays native");
    selectedMode = onlineFlag = 0;
    record(0)[0x12] = 6;
    check(!stepList(2).suits[0].visible, "unsupported character keeps stock list");
    record(0)[0x12] = 5;
    check(stepList(0).suits[0].visible, "virtual row independent of Remember Picks");
    auto p1Browser = stepList(1);
    check(p1Browser.suits[0].browsing && record(0)[0] == 0 && chosen[0] == 0 && pickerActive[0],
        "Up from first opens the list with a real base");
    /* An unsupported opponent has no swimsuit overlay, but its native costume
       list still keeps the supported browser from docking over that side. */
    record(1)[0x12] = 6;
    record(1)[0x38] = 1; /* record state 1 = native costume list open */
    nextPickSlot = 1;
    auto nativeOpponent = stepListAt(1, 0);
    check(nativeOpponent.suits[0].visible && nativeOpponent.suits[0].browsing &&
        nativeOpponent.suits[1].native_list && !nativeOpponent.suits[1].visible,
        "opposite native costume list is tracked separately from swimsuit overlay");
    nextPickSlot = 2;
    check(stepList(0).suits[0].columns == RECOMP_SUIT_TILE_COLUMNS_NARROW,
        "opposite native costume list narrows the pictures");
    nextPickSlot = 1;
    record(1)[0x38] = 0; /* native costume list closed */
    auto nativeClosed = stepListAt(1, 0);
    check(nativeClosed.suits[0].browsing && !nativeClosed.suits[1].native_list,
        "closing the native costume list clears its visibility");
    nextPickSlot = 2;
    record(1)[0x12] = 0;
    check(!stepList(0x200).suits[0].browsing && pickerActive[0], "Back returns to the swimsuit row");
    check(!stepList(1).suits[0].active && record(0)[0] == 19 && chosen[0] == -1 && !pickerActive[0],
        "Up reaches last");
    auto list = stepList(2).suits[0];
    check(list.active && list.browsing && list.tile_count == 3 && list.highlight == 0 &&
        list.columns == RECOMP_SUIT_TILE_COLUMNS && record(0)[0] == 0 &&
        std::strstr(list.hint, "A Pick") && std::strstr(list.hint, "B Back"),
        "Down from last opens the swimsuit list over the first stock group");
    check(stepList(8).suits[0].highlight == 1 && chosen[0] == 2 && record(0)[0] == 0,
        "Right moves in the list instead of cycling stock costumes");
    check(!stepList(0x200).suits[0].browsing && chosen[0] == 0, "Back restores the entry preview");
    check(!stepList(2).suits[0].active && record(0)[0] == 0, "Down returns to first");
    stepList(1);
    stepList(0x100); // accept the first preview, leaving the compact row active
    stepList(8);
    check(chosen[0] == 2 && chosen[1] == RECOMP_COSTUME_UNSET, "right skips other fighter");
    failedLoad = true;
    stepList(8);
    failedLoad = false;
    check(chosen[0] == 2, "failed load keeps current suit");
    check(stepList(0x400).suits[0].browsing && !confirmations, "X opens browser without confirming");
    stepList(8);
    check(chosen[0] != 2, "right in browser moves to another suit");
    /* If restoring the pre-browse suit fails on Back, stay in browser with a notice. */
    failIndex = 2;
    auto cancelFail = stepList(0x200);
    failIndex = -1;
    check(cancelFail.suits[0].browsing && chosen[0] != 2 &&
        std::strstr(cancelFail.suits[0].hint, "restore") != nullptr,
        "failed browser Back stays open with notice");
    check(!stepList(0x200).suits[0].browsing && chosen[0] == 2,
        "browser Back restores the previous suit");
    stepList(0x400);
    stepList(0x400);
    check(stepList(0x100).suits[0].browsing && !confirmations, "empty favorites cannot confirm");
    stepList(0x400);
    /* Failed favorite save does not flip the star and surfaces a notice. */
    failStarSave = true;
    auto starFail = stepList(0x800);
    failStarSave = false;
    check(!starred[2] && std::strstr(starFail.suits[0].hint, "save favorite") != nullptr,
        "failed favorite save keeps star unchanged");
    stepList(0x800);
    check(starred[2] && stepList(0x400).suits[0].tile_count == 1, "star and filter");
    /* External favorite changes refresh immediately; a broken favorite advances to the next playable one. */
    stepList(0x400); // back to the group
    stepList(4);     // move to Alpha (index 0, not favorite)
    check(chosen[0] == 0, "left moves to Alpha");
    starred[3] = true; // externally star Charlie while picker is open
    failIndex = 2;     // Bravo fails to load, Charlie succeeds
    auto favSkip = stepList(0x400); // filter to Favorites -> skips broken Bravo and lands on Charlie
    failIndex = -1;
    check(favSkip.suits[0].tile_count == 1 && chosen[0] == 3 &&
        std::strstr(favSkip.suits[0].tiles[0].label, "Charlie") != nullptr,
        "broken filtered favorite advances to remaining playable favorite");
    starred[3] = false;
    stepList(0x400);
    /* A Favorites view left open while another control changes stars refreshes
       on draw and before accepting, so a removed favorite cannot be accepted. */
    starred[3] = true;
    auto favBoth = stepList(0x400); // switch to Favorites: Bravo, Charlie
    check(favBoth.suits[0].tile_count == 2 && chosen[0] == 2,
        "favorites view lists both stars");
    stepList(8); // highlight Charlie
    check(chosen[0] == 3, "favorites view moves to Charlie");
    starred[3] = false; // remove the highlighted favorite externally
    auto favRemoved = stepList(0);
    check(favRemoved.suits[0].tile_count == 1 && chosen[0] == 2 &&
        std::strstr(favRemoved.suits[0].tiles[0].label, "Bravo") != nullptr,
        "removed favorite leaves the open Favorites view");
    starred[3] = true; // add a favorite externally
    auto favAdded = stepList(0);
    check(favAdded.suits[0].tile_count == 2 && chosen[0] == 2 &&
        std::strstr(favAdded.suits[0].tiles[1].label, "Charlie") != nullptr,
        "added favorite appears in the open Favorites view");
    holdList(8); // scroll onto Charlie while Bravo stays worn
    starred[0] = true;
    check(holdList(8, 0x100).suits[0].browsing && chosen[0] == 2 && !confirmations,
        "accept needs a fresh press when refresh moves a scrolled highlight back");
    starred[0] = false;
    stepList(0);
    stepList(8); // highlight Charlie again
    check(chosen[0] == 3, "favorites view moves to Charlie again");
    starred[3] = false; // remove the highlighted favorite just before Star
    auto favStar = stepList(0x800);
    check(favStar.suits[0].browsing && chosen[0] == 2 && starred[2] && !starred[3] &&
        favStar.suits[0].tile_count == 1 &&
        std::strstr(favStar.suits[0].tiles[0].label, "Bravo") != nullptr,
        "star needs a fresh press when refresh replaces its target");
    starred[3] = true; // re-add Charlie and highlight it for the Accept guard
    stepList(0);
    stepList(8);
    check(chosen[0] == 3, "favorites view moves to Charlie after re-adding");
    starred[3] = false; // remove the highlighted favorite just before accept
    auto favAccept = stepList(0x100);
    check(favAccept.suits[0].browsing && chosen[0] == 2 && !confirmations,
        "accept keeps browser open when refresh changes the selected suit");
    auto favClose = stepList(0x100);
    check(!favClose.suits[0].browsing && chosen[0] == 2 && !confirmations,
        "replacement receives its own accept before closing");
    stepList(0x400); // reopen the browser for the search checks
    recomp_input_keyboard_event(0x71, true);
    stepList(0);
    recomp_input_keyboard_event(0x71, false);
    check(recomp_input_keyboard_text_wanted(), "F2 owns keyboard while searching");
    recomp_input_keyboard_char('c');
    recomp_input_keyboard_char('H');
    recomp_input_keyboard_char(13);
    check(stepList(0).suits[0].tile_count == 1 && chosen[0] == 3 && !recomp_input_keyboard_text_wanted(),
        "case-insensitive search releases keyboard");
    check(!stepList(0x100).suits[0].browsing && !confirmations, "first A accepts browser result");
    check(!holdList(8, 0x100).suits[0].visible && confirmations == 1 && chosen[0] == 3 && !pickerActive[0],
        "second A confirms and closes, even as a held Right repeats");
    record(0)[0] = 0;
    groupCount = 1;
    check(stepList(1).suits[0].active && chosen[0] == 3, "one unlocked group and remembered suit");
    stepList(0x200); // close the list
    check(!stepList(0x200).suits[0].visible && chosen[0] == RECOMP_COSTUME_UNSET,
        "cancel clears preview");
    stepList(0x400);
    check(confirmations == 2 && chosen[0] == -1, "stock X still confirms its costume column");
    record(0)[0] = 0;
    nextPickSlot = 1;
    stepList(1);
    check(chosen[1] == 2 && chosen[0] == -1, "CPU-side pick starts at first favorite independently");
    stepList(0x100);
    stepList(0x800);
    check(chosen[1] != 2 && chosen[1] >= 0 && confirmations == 2, "random rolls another suit");
    stepList(0x400);
    recomp_input_keyboard_event(0x71, true);
    stepList(0);
    recomp_input_keyboard_event(0x71, false);
    setupNewMatch();
    check(!recomp_input_keyboard_text_wanted(), "leaving selection stops text capture");
    check(chosen[1] == RECOMP_COSTUME_UNSET, "fresh match resets chosen suit");
    check(!stepList(0).suits[1].active && chosen[1] == -1, "opening costume list shows stock");
    failedLoad = true;
    loadAttempts = 0;
    auto unavailable = stepList(2).suits[1];
    check(!unavailable.active && loadAttempts == 2 && std::strstr(unavailable.title, "disc"),
        "a bad disc cannot stall entry by trying the whole catalog or silently loop");
    failedLoad = false;
    check(stepList(2).suits[1].browsing, "another press can try the remaining suit");

    /* Confirming ordinary costumes in multi-pick modes (Sparring / VS CPU / Tag),
       where select_confirm_character calls select_cycle_costume(..., 0):
       - multi-variant COS. 1 leaves *group unchanged (0 == 0)
       - last costume wraps *group (last -> 0)
       Neither may falsely enter DOAXBV or pick Sirius (index 0). */
    setupNewMatch();
    groupCount = 15;
    nextPickSlot = 0;
    record(0)[0x12] = nextCharacter = 5;
    record(0)[0x14] = nextCursor = 0;
    record(0)[0] = 0;
    record(0)[0x17] = 0;
    stubConfirmCyclesNext = true;
    stubConfirmGroupTaken = false;
    stepList(0);
    check(chosen[0] == -1, "opening COS. 1 previews stock");
    auto confirmCos1 = stepList(0x100);
    check(!confirmCos1.suits[0].visible && chosen[0] == -1 && record(0)[0] == 0,
        "confirming multi-variant COS. 1 does not enter DOAXBV");

    /* Last costume: cycle(..., 0) wraps 14 -> 0 (taken), must stay stock. */
    record(0)[0] = 14;
    record(0)[0x17] = 0;
    stubConfirmGroupTaken = true;
    stepList(0);
    check(chosen[0] == -1, "opening last costume previews stock");
    auto confirmLast = stepList(0x100);
    check(!confirmLast.suits[0].visible && chosen[0] == -1 && record(0)[0] == 0,
        "confirming last costume does not enter DOAXBV or pick Sirius");

    /* Confirming a chosen DOAXBV suit in a multi-pick mode must NOT be cancelled
       by select_confirm_character's cycle(..., 0) call. */
    record(0)[0] = 0;
    record(0)[0x17] = 0;
    stubConfirmGroupTaken = true;
    stepList(1); // Up from COS. 1 -> opens DOAXBV browser (remembers Charlie = 3)
    check(chosen[0] == 3, "re-entering DOAXBV starts on session-remembered suit");
    stepList(4); // Left in browser -> Bravo (index 2)
    check(chosen[0] == 2, "browser moves to Bravo");
    stepList(0x100); // accept Bravo in browser -> compact DOAXBV row
    auto confirmSuit = stepList(0x100); // confirm Bravo!
    check(!confirmSuit.suits[0].visible && chosen[0] == 2 && !pickerActive[0],
        "confirming DOAXBV suit in multi-pick mode preserves chosen suit");
    stubConfirmCyclesNext = false;
    stubConfirmGroupTaken = false;

    /* Cancelling a confirmed swimsuit (B -> select_cancel_confirmation 0x11ff70)
       must clear the swimsuit immediately, and reopening the costume list must
       restore regular costumes across COS. 1..last. */
    std::memset(stack, 0, sizeof stack);
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32(STACK) = 0xdeadbeefu;
    recomp_runtime.registers.eax = RECORDS - 0x18u;
    recomp_runtime.registers.esi = RECORDS;
    recomp_runtime.registers.ebx = 0x12345678u;
    recomp_select_memory_lookup_manual(0x0011ff70u)();
    check(recomp_runtime.registers.esp == STACK + 4u &&
        recomp_runtime.registers.eax == 1u &&
        recomp_runtime.registers.ebx == 0x12345678u &&
        recomp_runtime.registers.esi == RECORDS &&
        chosen[0] == RECOMP_COSTUME_UNSET,
        "cancel_confirmation clears confirmed swimsuit and preserves ABI");

    /* Cancelling a Random pick that Christie restored to a DOAXBV-eligible
       fighter must NOT clear that fighter's confirmed DOAXBV swimsuit choice
       on the team (e.g. Pick 1 Kasumi in swimsuit, Pick 2 Random cancelled). */
    chosen[0] = 2;
    record(0)[0x17] = 2;
    nextCharacter = 5u; /* Kasumi restored to grid */
    nextCursor = 0u;
    stubChristieCancelledRandom = true;
    std::memset(stack, 0, sizeof stack);
    recomp_runtime.registers.esp = STACK;
    *recomp_memory_u32(STACK) = 0xdeadbeefu;
    recomp_runtime.registers.eax = RECORDS - 0x18u;
    recomp_runtime.registers.esi = RECORDS;
    recomp_select_memory_lookup_manual(0x0011ff70u)();
    stubChristieCancelledRandom = false;
    check(record(0)[0x17] == 1 && chosen[0] == 2,
        "cancel_confirmation preserves team swimsuit when cancelling a Random pick");
    record(0)[0x17] = 0;

    /* Even if a swimsuit was still active (e.g. Start In Favorite or stale pick),
       opening the costume list on a regular costume restores stock immediately
       and keeps stock while scrolling COS. 1 -> COS. 2 -> ... -> COS. last. */
    chosen[0] = 2;
    record(0)[0] = 0;
    stepList(0);
    check(chosen[0] == -1, "reopening costume list after swimsuit restores stock immediately");
    stepList(2); // Down -> COS. 2
    check(record(0)[0] == 1 && chosen[0] == -1 && !stepList(0).suits[0].active,
        "scrolling regular costumes keeps stock");
    stepList(0x200); // Back out of list restores RECOMP_COSTUME_UNSET
    check(chosen[0] == RECOMP_COSTUME_UNSET, "backing out of regular list restores startup policy");

    /* Mirror match where COS. 1 (group 0) is already taken: Up from COS. 2
       enters DOAXBV on base COS. 2, Down returns to COS. 2, Up reaches last. */
    takenGroup = 0;
    record(0)[0] = 1;
    check(stepList(1).suits[0].browsing && record(0)[0] == 1 && chosen[0] == 2,
        "mirror match Up from first available enters DOAXBV on that base");
    stepList(0x200); // close browser -> compact row
    check(!stepList(2).suits[0].active && record(0)[0] == 1 && chosen[0] == -1,
        "mirror match Down from DOAXBV returns to first available stock costume");
    stepList(1);     // re-enter DOAXBV
    stepList(0x200); // close browser
    check(!stepList(1).suits[0].active && record(0)[0] == 14 && chosen[0] == -1,
        "mirror match Up from DOAXBV wraps to last stock costume");
    check(stepList(2).suits[0].browsing && record(0)[0] == 1 && chosen[0] == 2,
        "mirror match Down from last enters DOAXBV on first available base");
    takenGroup = -1;

    /* Peek toggle (LB = 0x1000) hides the browser list while keeping browser
       navigation live, and full-body preview camera (0x12ea40) activates on
       DOAXBV entry and restores close-up on leave or Back. */
    setupNewMatch();
    freshRecords();
    record(0)[0x12] = nextCharacter = 5;
    record(0)[0x14] = nextCursor = 0;
    record(0)[0] = 0;
    nextPickSlot = 0;
    sideSlots[3] = 0;
    padSlots[0] = simulatedPad = 2;
    groupCount = 15;
    // Mark preview slot 0 loaded and visible in unconfirmed close-up mode.
    *reinterpret_cast<uint32_t *>(previews) = 0u;
    previews[0x0bu] = 0u;
    previews[0x0cu] = 1u;
    previews[0x0du] = 5u;
    bankLoaded[0] = 1u;
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;

    auto entered = stepList(1).suits[0]; // Up from COS. 1 -> enters DOAXBV browser
    check(entered.active && entered.browsing && std::strstr(entered.hint, "LB Hide") != nullptr,
        "browser advertises LB Hide");
    check(cameraSetupCalls == 1 && lastCameraConfirmed == 1 && previews[0x0bu] == 0u &&
        *reinterpret_cast<uint16_t *>(previews + 0x08u) == 3u,
        "entering DOAXBV switches live camera to full-body while keeping idle stance and unconfirmed state");

    auto peekOn = stepList(0x1000).suits[0]; // LB hides list
    check(peekOn.active && !peekOn.browsing && std::strstr(peekOn.hint, "LB List") != nullptr,
        "LB hides browser list for unobscured preview");
    const int beforePeekMove = chosen[0];
    auto peekMoved = stepList(8).suits[0]; // Right still scrolls suits while hidden
    check(peekMoved.active && !peekMoved.browsing && chosen[0] != beforePeekMove,
        "Right still scrolls suits while browser list is hidden");
    auto peekOff = stepList(0x1000).suits[0]; // LB restores list
    check(peekOff.active && peekOff.browsing, "LB restores browser list");

    // Async preview_setup_camera call (e.g. after Down from last reloads COS. 1)
    // also applies full-body while DOAXBV is active.
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;
    resetStack(PREVIEW_BASE);
    *recomp_memory_u32(STACK + 8u) = 0u;
    recomp_select_memory_lookup_manual(0x0012ea40u)();
    check(recomp_runtime.registers.esp == STACK + 4u && cameraSetupCalls == 1 &&
        lastCameraConfirmed == 1 && previews[0x0bu] == 0u &&
        *reinterpret_cast<uint16_t *>(previews + 0x08u) == 3u,
        "select_preview_setup_camera hook applies full-body while DOAXBV is active");
    previews[0x0du] = 9u;
    resetStack(PREVIEW_BASE);
    *recomp_memory_u32(STACK + 8u) = 0u;
    recomp_select_memory_lookup_manual(0x0012ea40u)();
    check(lastCameraConfirmed == 0, "a man keeps the portrait camera");
    previews[0x0du] = 5u;

    // Leaving DOAXBV via Down restores close-up camera immediately.
    stepList(0x100); // accept suit -> compact DOAXBV row
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;
    stepList(2); // Down -> leave DOAXBV to COS. 1
    check(cameraSetupCalls == 1 && lastCameraConfirmed == 0,
        "leaving DOAXBV restores close-up preview camera");

    // Backing out of costume list from compact DOAXBV row also restores close-up camera.
    stepList(1);     // re-enter DOAXBV (full-body)
    stepList(0x200); // close browser -> compact DOAXBV row
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;
    stepList(0x200); // Back out of costume list
    check(cameraSetupCalls == 1 && lastCameraConfirmed == 0,
        "backing out of DOAXBV restores close-up preview camera");

    // Confirming a DOAXBV swimsuit does not overwrite the confirmed camera.
    stepList(1);     // enter DOAXBV
    stepList(0x100); // accept suit -> compact DOAXBV row
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;
    stepList(0x100); // confirm suit
    check(cameraSetupCalls == 0, "confirming DOAXBV suit lets DOA2U own the confirmed camera");

    setupNewMatch();
    /* When extra_costumes hooks 0x123e90, choose_costume chains to it both when
       DOAXBV is unavailable (online / unsupported character) and while browsing
       stock rows, and suppresses it while the DOAXBV picker owns input. */
    stubExtraChooseHook = true;
    extraChooseCalls = 0;
    record(0)[0x12] = 6; // unsupported by DOAXBV
    stepList(0);
    check(extraChooseCalls == 1, "unsupported character chains choose_costume to extra_costumes");
    record(0)[0x12] = 5;
    stepList(0);
    check(extraChooseCalls == 2, "inactive DOAXBV row chains choose_costume to extra_costumes");
    stepList(1); // enter DOAXBV browser on Up from first stock row (via sub_00123E90)
    check(extraChooseCalls == 3, "entering DOAXBV still passes through extra_costumes");
    stepList(2); // handled inside DOAXBV browser
    check(extraChooseCalls == 3, "active DOAXBV browser consumes input without calling extra_costumes");
    recomp_select_memory_set_online(true);
    stepList(0);
    check(extraChooseCalls == 4, "online mode chains choose_costume directly to extra_costumes");
    recomp_select_memory_set_online(false);
    stubExtraChooseHook = false;
    setupNewMatch();
    nextPickSlot = 0xffffffffu;
    hasDisc = false;
    return failures == 0;
}

bool test_opt_in_default_off()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    writePicks(path, "{\"pick0Character\":7,\"pick0Costume\":2,\"stage\":3}");
    selectedMode = 0u;
    onlineFlag = 0u;
    recomp_select_memory_install(path.string().c_str(), false);
    freshRecords();
    resetPad(0u, 0xffu);
    setupNewMatch();
    check(record(0u)[0x12] == 5u && record(0u)[0x14] == 0u, "off by default keeps character default");
    check(openStageGrid(22u) == 22u, "off by default keeps stage default");
    /* Confirming while off does not overwrite the saved picks or stage. */
    nextCharacter = 6u;
    nextCursor = 2u;
    confirmPad(0u);
    recomp_select_memory_note_stage(10u);
    /* Turning Remember Picks on applies the saved picks at once. */
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 7u && record(0u)[0x14] == 3u, "enabling applies saved character");
    check(openStageGrid(22u) == 5u, "enabling applies saved stage");
    recomp_select_memory_set_enabled(false);
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 5u, "disabling restores defaults immediately");
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_applies_pick()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    writePicks(path, "{\"pick0Character\":7,\"pick0Costume\":2,\"stage\":3}");
    selectedMode = 0u;
    onlineFlag = 0u;
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 7u, "character");
    check(record(0u)[0x14] == 3u, "cursor");
    check(record(0u)[3] == 2u, "costume group");
    check(record(0u)[0x13] == 2u, "costume id follows the group");
    check(lastGroupSide == 3u && lastIdSide == 3u, "reset passes the record's side");
    check(recomp_runtime.registers.esp == STACK + 8u, "reset pops its argument");
    /* select_setup_new_match clears the group array [0..15] right after
       select_init_new_match; setup_new_match restores it immediately before
       the preview loads or the costume list opens. */
    record(0u)[0x13] = 0u;
    setupNewMatch();
    check(recomp_runtime.registers.esp == STACK + 4u, "setup pops only the return address");
    check(record(0u)[3] == 2u && record(0u)[0x13] == 2u, "setup restores costume group before preview");
    check(lastGroupSide == 3u && lastIdSide == 3u, "costume routines get the record's side, not its index");
    /* A second setup call without a fresh reset does not restore the remembered group; the game's clear leaves it 0. */
    record(0u)[3] = 1u;
    record(0u)[0x13] = 1u;
    setupNewMatch();
    check(record(0u)[3] == 0u && record(0u)[0x13] == 1u, "restore runs once per reset");
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 5u, "another pad keeps its default");
    /* A cursor argument other than 0xff is the game's own restore; leave it. */
    resetPad(0u, 1u);
    check(record(0u)[0x12] == 5u && record(0u)[0x14] == 0u, "explicit cursor untouched");
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_extra_costume()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    writePicks(path, "{}");
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    nextCharacter = 7u;
    nextCursor = 3u;
    nextCostume = 82u;
    confirmPad(0u);
    nextCostume = 0u;
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    setupNewMatch();
    check(record(0u)[3] == 4u && lastIdCol == 2u, "added outfit restores both its group and variant column");
    /* Installing a new slot shifts ID 82 -> 83 and row 4 -> 5, yet stem "03_2" still finds it. */
    stubExtraShifted = true;
    freshRecords();
    resetPad(0u, 0xffu);
    setupNewMatch();
    check(record(0u)[3] == 5u && lastIdCol == 2u, "added outfit resolves by stem after slot shift");
    /* Removing the extra costume falls back to group 0, col 0 instead of another outfit. */
    stubExtraInstalled = false;
    freshRecords();
    resetPad(0u, 0xffu);
    setupNewMatch();
    check(record(0u)[3] == 0u && lastIdCol == 0u, "removed extra stem falls back to group 0");
    stubExtraInstalled = true;
    stubExtraShifted = false;
    /* Legacy folded stock group 2 resolves through original stock table to folded (1, 1). */
    writePicks(path, "{\"pick0Character\":7,\"pick0Costume\":2}");
    stubStockFolded = true;
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    setupNewMatch();
    check(record(0u)[3] == 1u && lastIdCol == 1u, "legacy stock group resolves into folded row and column");
    helenaGroups = 2u; /* past the raw count, but a color of an open outfit */
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[3] == 1u && lastIdCol == 1u, "legacy pick of an open outfit's color is kept");
    helenaGroups = 3u;
    for (const char *key : {"s:", "s:abc", "s:1abc", "s:80", "s:258", "s:9999999999999999999999"}) {
        writePicks(path, std::string("{\"pick0Character\":7,\"pick0Costume\":2,\"pick0CostumeKey\":\"") + key + "\"}");
        recomp_select_memory_install(path.string().c_str(), false);
        recomp_select_memory_set_enabled(true);
        freshRecords();
        resetPad(0u, 0xffu);
        check(record(0u)[3] == 1u && lastIdCol == 1u, "invalid stock key uses legacy group");
    }
    stubStockFolded = false;
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_earned_only()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    /* Character 7 has three costume groups; 9 was not earned. */
    writePicks(path, "{\"pick0Character\":7,\"pick0Costume\":9}");
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    record(0u)[3] = 2u; /* last session's group, still unlocked */
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 7u, "earned character");
    check(record(0u)[3] == 0u, "unearned costume falls back to group 0");
    /* A locked character (not on the grid) is not preselected. */
    writePicks(path, "{\"pick0Character\":9,\"pick0Costume\":0}");
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 5u && record(0u)[0x14] == 0u, "locked character untouched");
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_remembers_confirmation()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    std::filesystem::remove(path);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    nextCharacter = 7u;
    nextCursor = 3u;
    confirmPad(1u);
    check(recomp_runtime.registers.esp == STACK + 4u, "confirm pops only the return address");
    check(std::filesystem::is_regular_file(path), "confirmation saved");
    /* A restart reads the file back. */
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 7u && record(1u)[0x14] == 3u && record(1u)[3] == 1u,
        "confirmed pick restored");
    /* A pad picking for the opposing CPU side (Sparring / 1P VS CPU) is not remembered. */
    nextCharacter = 6u;
    nextCursor = 2u;
    nextPickSlot = (record(1u)[0x18] ^ 1u) & 1u;
    confirmPad(1u);
    nextPickSlot = 0xffffffffu;
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 7u, "opposing CPU pick ignored");
    /* A side no human plays (a CPU) is not remembered. */
    nextCharacter = 6u;
    nextCursor = 2u;
    sideInUse[record(1u)[0x18]] = 0u;
    confirmPad(1u);
    sideInUse[record(1u)[0x18]] = 1u;
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 7u, "CPU side ignored");
    /* Random and locked slots are not remembered. */
    nextCharacter = 0xffu;
    confirmPad(1u);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 7u, "random slot ignored");
    /* A cursor past the costume group array (it ends at the character field) is not trusted. */
    nextCharacter = 6u;
    nextCursor = 0x12u;
    confirmPad(1u);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(1u, 0xffu);
    check(record(1u)[0x12] == 7u, "cursor past the groups ignored");
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_online_stands_down()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    writePicks(path, "{\"pick0Character\":7,\"pick0Costume\":2,\"stage\":3}");
    recomp_select_memory_install(path.string().c_str(), true);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 5u, "online session keeps defaults");
    nextCharacter = 7u;
    nextCursor = 3u;
    confirmPad(0u);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    recomp_select_memory_set_online(true);
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 5u, "logged-on game keeps defaults");
    /* The game's Live select state also stands the module down. */
    recomp_select_memory_set_online(false);
    selectedMode = 0x12u;
    onlineFlag = 1u;
    resetPad(0u, 0xffu);
    check(record(0u)[0x12] == 5u, "Live select state keeps defaults");
    selectedMode = 0u;
    onlineFlag = 0u;
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_stage()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-test.json";
    writePicks(path, "{\"stage\":3}");
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    check(stageOpenHook == recomp_select_memory_open_row, "install wires stage open to the picks");
    check(stageConfirmHook == recomp_select_memory_note_stage, "install wires stage confirms to the picks");
    check(openStageGrid(22u) == 5u, "stage opens on its row");
    check(shownStage == 3u, "its row shows the remembered variant");
    /* A stage outside the list keeps the default Random row. */
    recomp_select_memory_note_stage(40u);
    check(std::filesystem::is_regular_file(path), "stage saved");
    check(openStageGrid(5u) == 5u, "unlisted stage keeps the default");
    /* Stage 3 again, then a confirmed random row does not replace it. */
    recomp_select_memory_note_stage(3u);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    check(openStageGrid(22u) == 5u, "stage restored from the file");
    recomp_select_memory_note_stage(0xffu);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    check(openStageGrid(22u) == 5u, "random stage ignored");
    std::filesystem::remove(path);
    return failures == 0;
}

bool shows(const RecompOverlaySuitSlot &slot, const char *title, unsigned count, const char *first)
{
    return slot.browsing && std::strstr(slot.title, title) != nullptr && slot.tile_count == count &&
        std::strcmp(slot.tiles[0].label, first) == 0;
}

RecompOverlaySuitSlot openList(unsigned groups)
{
    freshRecords();
    record(0)[0x12] = nextCharacter = 5u;
    record(0)[0x14] = nextCursor = 0u;
    record(0)[0] = 0u;
    nextPickSlot = 1u;
    sideSlots[3] = 0u;
    padSlots[0] = simulatedPad = 2u;
    groupCount = static_cast<int>(groups);
    return stepList(1).suits[1];
}

/* Accessories have groups after the suits; A puts one on and takes it off.
   Apart from the other groups' test, whose copies of the overlay nearly fill a
   debug build's 1 MB stack on Windows. */
bool test_browser_accessories()
{
    constexpr uint32_t RT = 0x8000u;
    selectedMode = onlineFlag = 0u;
    hasDisc = true;
    std::memset(starred, 0, sizeof starred);
    confirmations = 0;
    suitOrigins[0] = 0;
    suitOrigins[2] = 1;
    suitOrigins[3] = -1;
    accessoriesOn = true;
    recomp_select_memory_install(nullptr, false);
    costume_select::setOutfitProvider(nullptr);
    check(shows(openList(5u), "< Kasumi's suits >", 1u, "Alpha") && chosen[1] == 0, "accessories do not move the suits");
    check(shows(stepList(RT).suits[1], "< Ayane's suits >", 1u, "Bravo"), "nor their groups");
    auto hats = stepList(RT).suits[1];
    check(shows(hats, "< Headwear >   1/2", 2u, "Headwear 1") && chosen[1] == 2 && donned[1][RECOMP_ACCESSORY_HEAD] == 0 &&
        hats.tiles[1].picture == recomp_costume_picture_accessory_key(5u, 2u), "opening their group puts none on and keeps the suit");
    hats = stepList(0x100).suits[1];
    check(shows(hats, "Headwear", 2u, "Headwear 1 (on)") && donned[1][RECOMP_ACCESSORY_HEAD] == 2000 && confirmations == 0,
        "A wears it and keeps the browser open");
    hats = stepList(8).suits[1];
    check(hats.highlight == 1u && donned[1][RECOMP_ACCESSORY_HEAD] == 2000, "moving on does not change it");
    hats = stepList(0x100).suits[1];
    check(shows(hats, "Headwear", 2u, "Headwear 1") && std::strcmp(hats.tiles[1].label, "Headwear 2 (on)") == 0 &&
        donned[1][RECOMP_ACCESSORY_HEAD] == 2004, "one of each kind at a time");
    holdList(4);
    hats = holdList(4, 0x100).suits[1];
    check(hats.highlight == 0u && donned[1][RECOMP_ACCESSORY_HEAD] == 2000, "A wears one while still scrolling");
    check(std::strstr(stepList(0x800).suits[1].hint, "swimsuits") != nullptr, "they are not favorites");
    check(shows(stepList(RT).suits[1], "< Glasses >", 1u, "Glasses 1"), "RT opens the next kind");
    check(stepList(0x100).suits[1].browsing && donned[1][RECOMP_ACCESSORY_FACE] == 2501, "A wears that kind too");
    stepList(0x100);
    check(donned[1][RECOMP_ACCESSORY_FACE] == 0 && donned[1][RECOMP_ACCESSORY_HEAD] == 2000 && donned[0][RECOMP_ACCESSORY_HEAD] == 0,
        "A again takes it off, for this side alone");
    const auto dressed = stepList(0x200).suits[1];
    check(!dressed.browsing && donned[1][RECOMP_ACCESSORY_HEAD] == 2000, "Back keeps what she wears");
    costume_select::reset();
    openList(5u);
    stepList(RT);
    stepList(RT);
    brokenLater = chosen[1];
    const auto lost = stepList(0).suits[1];
    check(brokenLater == 2 && !lost.active && !lost.browsing && chosen[1] == -1 &&
        std::strstr(lost.title, "Could not load suit") != nullptr, "a suit that fails behind the accessories ends the browser");
    brokenLater = -1;
    accessoriesOn = false;
    std::memset(donned, 0, sizeof donned);
    return failures == 0;
}

bool test_browser_filters()
{
    selectedMode = onlineFlag = 0u;
    hasDisc = true;
    std::memset(starred, 0, sizeof starred);
    confirmations = 0;
    stubConfirmCyclesNext = false;
    stubConfirmGroupTaken = false;
    takenGroup = -1;
    stubTakenOutfitGroup = -1;
    std::memset(stubSelectedVariant, 0, sizeof stubSelectedVariant);
    stubPreviewEntryCalls = 0;
    stubLastPreviewGroup = stubLastPreviewVariant = -1;

    /* DOAXBV suits for Kasumi: Alpha (origin 0 = Kasumi), Bravo (origin 1 = Ayane),
       Charlie (origin -1 = unknown, must stay in ALL and DOAXBV only). */
    suitOrigins[0] = 0;
    suitOrigins[2] = 1;
    suitOrigins[3] = -1;

    constexpr uint32_t LT = 0x4000u, RT = 0x8000u;

    /* 1) Without an OutfitProvider only the DOAXBV groups exist, and a suit of
       unknown origin is under Other. Empty groups are skipped both ways. */
    recomp_select_memory_install(nullptr, false);
    costume_select::setOutfitProvider(nullptr);
    check(shows(openList(4u), "< Kasumi's suits >   1/1", 1u, "Alpha") && chosen[1] == 0,
        "browser opens on the group of the first suit");
    check(shows(stepList(RT).suits[1], "< Ayane's suits >", 1u, "Bravo") && chosen[1] == 2,
        "RT opens the next group and wears its first suit");
    check(shows(stepList(RT).suits[1], "< Other >", 1u, "Charlie") && chosen[1] == 3,
        "RT skips empty groups and wraps");
    check(shows(stepList(LT).suits[1], "< Ayane's suits >", 1u, "Bravo"), "LT goes back over the wrap");
    recomp_input_keyboard_event(0x71, true);
    stepList(0);
    recomp_input_keyboard_event(0x71, false);
    for (const char ch : {'a', 'l', 'p', 'h', 'a', '\r'}) recomp_input_keyboard_char(static_cast<uint32_t>(ch));
    stepList(0);
    const auto searched = stepList(0x100).suits[1];
    check(!searched.browsing && chosen[1] == 0 && std::strstr(searched.title, "< Alpha >") != nullptr,
        "the row names a suit found by search in another group");

    /* 2) With the provider: 2 DOA2U, 2 colors of one DOA1U row, 1 DOA3, no
       DOA4, 1 DOA5, and an unlabelled mod whose game is never guessed. */
    stubOutfitEntryCount = 7u;
    stubOutfitEntries[0] = {0u, 0u, 0u, costume_select::OutfitSource::Doa2u, "COS. 1"};
    stubOutfitEntries[1] = {1u, 0u, 1u, costume_select::OutfitSource::Doa2u, "COS. 2"};
    stubOutfitEntries[2] = {2u, 0u, 80u, costume_select::OutfitSource::Doa3, "COS. 3"};
    stubOutfitEntries[3] = {3u, 0u, 81u, costume_select::OutfitSource::Unknown, "COS. 4"};
    stubOutfitEntries[4] = {4u, 0u, 82u, costume_select::OutfitSource::Doa1u, "COS. 5"};
    stubOutfitEntries[5] = {4u, 1u, 83u, costume_select::OutfitSource::Doa1u, "COS. 5/2"};
    stubOutfitEntries[6] = {5u, 0u, 84u, costume_select::OutfitSource::Doa5, "COS. 6"};
    recomp_select_memory_install(nullptr, false);
#ifndef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
    const costume_select::OutfitProvider provider{stubListOutfits, stubGetSelectedVariant, stubPreviewOutfit, stubCountHairs, stubSetHairOverride};
    costume_select::setOutfitProvider(&provider);
#endif
    auto entered = openList(6u);
    *reinterpret_cast<uint32_t *>(previews + PREVIEW_STRIDE) = 0u;
    previews[PREVIEW_STRIDE + 0x0bu] = 0u;
    previews[PREVIEW_STRIDE + 0x0cu] = 1u;
    bankLoaded[1] = 1u;
    check(entered.active && shows(entered, "< Kasumi's suits >", 1u, "Alpha") && chosen[1] == 0 &&
        std::strstr(entered.hint, "LT/RT Group") != nullptr, "costumes do not crowd the swimsuit group");

    /* Tiles name their picture, and the page's pictures are asked for. */
    uint8_t pixel = 0u;
    check(entered.tiles[0].picture == recomp_costume_picture_suit_key(5u, 0u) && wantedCount[1] == 1u &&
        wanted[1][0] == entered.tiles[0].picture && recomp_overlay_picture(entered.tiles[0].picture, &pixel) &&
        pixel == 7u && !recomp_overlay_picture(entered.tiles[0].picture + 1u, &pixel),
        "tiles name pictures the overlay can fetch once ready");

    auto other = stepList(LT).suits[1];
    check(shows(other, "< Other >", 2u, "COS. 4") && std::strcmp(other.current, "COS. 4") == 0 &&
        stubLastPreviewGroup == 3 && chosen[1] == -1, "an unlabelled mod is under Other with no guessed game");
    check(shows(stepList(LT).suits[1], "< DOA5 >", 1u, "COS. 6") && stubLastPreviewGroup == 5, "DOA5 costumes have a group");
    auto doa3 = stepList(LT).suits[1];
    check(shows(doa3, "< DOA3 >", 1u, "COS. 3") && std::strcmp(doa3.current, "DOA3  COS. 3") == 0 &&
        stubLastPreviewGroup == 2 && doa3.tiles[0].picture == recomp_costume_picture_costume_key(5u, 80u),
        "LT skips the empty DOA4 group and names the costume's game");
    auto doa1u = stepList(LT).suits[1];
    check(shows(doa1u, "< DOA1/DOA1U >", 2u, "COS. 5") && std::strcmp(doa1u.tiles[1].label, "COS. 5/2") == 0 &&
        stubLastPreviewGroup == 4 && stubLastPreviewVariant == 0, "DOA1/DOA1U group shows both colors of its row");
    check(stepList(8).suits[1].highlight == 1u && stubLastPreviewVariant == 1, "Right wears the second color");
    check(shows(stepList(LT).suits[1], "< DOA2U >", 2u, "COS. 1") && stubLastPreviewGroup == 0 && chosen[1] == -1,
        "DOA2U group previews COS. 1 with the swimsuit cleared");
    auto starCostume = stepList(0x800).suits[1];
    check(!starred[0] && std::strstr(starCostume.hint, "swimsuits") != nullptr,
        "starring a DOA2U outfit shows notice without modifying favorites");
    check(stepList(8).suits[1].highlight == 1u && record(0)[0] == 1u, "Right previews COS. 2");

    /* Favorites: X opens it even when empty, and X again returns. */
    auto noFavorites = stepList(0x400).suits[1];
    check(noFavorites.browsing && noFavorites.tile_count == 0u && std::strcmp(noFavorites.current, "No favorites yet") == 0 &&
        wantedCount[1] == 0u, "empty Favorites says so");
    check(stepList(0x100).suits[1].browsing && confirmations == 0 && stepList(8).suits[1].browsing &&
        stepList(0x800).suits[1].browsing && record(0)[0] == 1u, "A, Right and Y do nothing in an empty group");
    auto emptyPeek = stepList(0x1000).suits[1];
    check(emptyPeek.active && !emptyPeek.browsing && std::strstr(emptyPeek.title, "No favorites") != nullptr,
        "peek in an empty group says so");
    stepList(0x1000);
    check(std::strstr(stepList(0x400).suits[1].title, "< DOA2U >   2/2") != nullptr, "X returns to the group and costume");

    /* A failed base restore rolls the suit back and keeps the previewed costume. */
    stubFailRestore = true;
    auto restoreFail = stepList(LT).suits[1]; // empty Favorites is skipped, wrapping to Ayane
    check(shows(restoreFail, "< Ayane's suits >", 1u, "Bravo") && chosen[1] == -1 && record(0)[0] == 1u &&
        std::strstr(restoreFail.hint, "Could not restore previous costume") != nullptr,
        "failed base restore on a suit group rolls back the suit and keeps the costume");
    check(stepList(0x100).suits[1].browsing && chosen[1] == -1 && record(0)[0] == 1u,
        "Accept while the restore still fails keeps the browser open");
    stubFailRestore = false;
    stepList(RT);
    check(shows(stepList(LT).suits[1], "< Ayane's suits >", 1u, "Bravo") && chosen[1] == 2 && record(0)[0] == 0u,
        "a suit group restores the stock base costume");

    /* Accepting a suit keeps its group on the compact row. */
    auto compactAya = stepList(0x100).suits[1];
    check(compactAya.active && !compactAya.browsing && std::strstr(compactAya.title, "Ayane's suits") != nullptr &&
        std::strstr(compactAya.title, "1/1") != nullptr && chosen[1] == 2 && wantedCount[1] == 0u,
        "accepting a suit keeps its group on the compact row and stops the pictures");

    /* Back restores the suit, base group and scope, and stays open until it can. */
    stepList(0x400);
    stepList(RT); // DOA2U
    stepList(RT); // DOA1/DOA1U
    check(shows(stepList(RT).suits[1], "< DOA3 >", 1u, "COS. 3") && record(0)[0] == 2u, "RT walks the games in order");
    stubFailRestore = true;
    auto restoreFailed = stepList(0x200).suits[1];
    check(restoreFailed.browsing && std::strstr(restoreFailed.hint, "Could not restore previous costume") != nullptr &&
        chosen[1] == -1 && record(0)[0] == 2u, "failed Back keeps the browser open");
    stubFailRestore = false;
    auto cancelled = stepList(0x200).suits[1];
    check(cancelled.active && !cancelled.browsing && chosen[1] == 2 && record(0)[0] == 0u &&
        std::strstr(cancelled.title, "Ayane's suits") != nullptr, "retrying Back restores suit, base and group");

    /* Accepting a costume leaves the virtual row for its COS. row. */
    stepList(0x400);
    stepList(RT);
    stepList(RT);
    stepList(RT);
    cameraSetupCalls = 0;
    lastCameraConfirmed = -1;
    auto acceptedDoa3 = stepList(0x100).suits[1];
    check(!acceptedDoa3.active && !acceptedDoa3.browsing && !pickerActive[1] && chosen[1] == -1 &&
        record(0)[0] == 2u && cameraSetupCalls == 1 && lastCameraConfirmed == 0,
        "Accepting a DOA3 outfit exits browser onto COS. 3 and restores close-up preview camera");
    check(!stepList(1).suits[1].active && record(0)[0] == 1u, "Up after accepting steps to COS. 2");
    check(!stepList(1).suits[1].active && record(0)[0] == 0u, "Up again steps to COS. 1");

    /* Search looks through every group and names each result's game. */
    stepList(1);
    recomp_input_keyboard_event(0x71, true);
    stepList(0);
    recomp_input_keyboard_event(0x71, false);
    for (const char ch : {'d', 'o', 'a', '3', '\r'}) recomp_input_keyboard_char(static_cast<uint32_t>(ch));
    auto found = stepList(0).suits[1];
    check(shows(found, "Find: doa3   1", 1u, "COS. 3") && std::strcmp(found.current, "DOA3  COS. 3") == 0,
        "search covers every group");
    check(shows(stepList(RT).suits[1], "< Ayane's suits >", 1u, "Bravo"), "changing group ends the search");

    /* 3) Holding a direction: 14 costumes make a full page and a short one. */
    stubOutfitEntryCount = 14u;
    for (unsigned i = 0u; i < 14u; ++i) {
        stubOutfitEntries[i] = {static_cast<uint8_t>(i), 0u, static_cast<uint8_t>(i), costume_select::OutfitSource::Doa2u, ""};
        std::snprintf(stubOutfitEntries[i].label, sizeof stubOutfitEntries[i].label, "COS. %u", i + 1u);
    }
    recomp_select_memory_install(nullptr, false);
#ifndef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
    costume_select::setOutfitProvider(&provider);
#endif
    openList(14u);
    stepList(LT); // Other
    auto page = stepList(LT).suits[1];
    check(shows(page, "< DOA2U >   1/14", 12u, "COS. 1") && wantedCount[1] == 14u &&
        wanted[1][0] == recomp_costume_picture_costume_key(5u, 0u), "a page of 12, asking for the next page's pictures too");
    check(stepList(1).suits[1].highlight == 0u, "Up stops at the first row");
    check(stepList(8).suits[1].highlight == 1u && stubLastPreviewGroup == 1, "a tap wears the next costume");
    const int calls = stubPreviewEntryCalls;
    holdList(8);
    holdList(8);
    auto held = holdList(8).suits[1];
    check(held.highlight == 4u && std::strcmp(held.current, "DOA2U  COS. 5") == 0 && stubPreviewEntryCalls == calls,
        "a held direction scrolls without loading what it passes");
    check(stepList(0).suits[1].highlight == 4u && stubPreviewEntryCalls == calls + 1 && stubLastPreviewGroup == 4,
        "letting go wears the costume it stopped on");
    holdList(2);
    auto lastRow = holdList(2).suits[1];
    check(shows(lastRow, "14/14", 2u, "COS. 13") && lastRow.highlight == 1u && holdList(2).suits[1].highlight == 1u,
        "held Down turns the page and stops at the end");
    check(shows(holdList(4).suits[1], "13/14", 2u, "COS. 13"), "held Left scrolls back");
    stubTakenOutfitGroup = 12;
    check(holdList(4, 0x100).suits[1].browsing && stubLastPreviewGroup == 13 && !confirmations,
        "accepting an unavailable costume never takes its stand-in");
    stubTakenOutfitGroup = -1;
    holdList(4);
    holdList(4);
    check(!holdList(4, 0x100).suits[1].active && record(0)[0] == 10u, "accepting while scrolling takes the highlighted costume");
    groupCount = 4;

    /* Suit-only fallback on enter() with provider costumes before suits:
       when the preferred last suit (Charlie, index 3) fails, wrapping past
       costumes at positions 0..3 must find earlier playable suits (Alpha)
       and retry must respect the 2-failure budget then find Bravo. */
    setupNewMatch();
    std::memset(starred, 0, sizeof starred);
    starred[3] = true; // prefer Charlie (last suit in items, right before wrap to pos 0 costumes)
    failMask = 1u << 3;
    freshRecords();
    record(0)[0x12] = nextCharacter = 5u;
    record(0)[0x14] = nextCursor = 0u;
    record(0)[0] = 0u;
    loadAttempts = 0;
    auto wrappedFallback = stepList(1).suits[1];
    check(wrappedFallback.active && wrappedFallback.browsing && chosen[1] == 0 && loadAttempts == 2,
        "suit-only fallback wraps past provider costumes to earlier playable suit Alpha");

    /* When both preferred Charlie (3) and wrapped Alpha (0) fail, the 2-failure
       budget stops cleanly and the next entry skips provider costumes to Bravo (2). */
    setupNewMatch();
    failMask = (1u << 3) | (1u << 0);
    freshRecords();
    record(0)[0x12] = nextCharacter = 5u;
    record(0)[0x14] = nextCursor = 0u;
    record(0)[0] = 0u;
    loadAttempts = 0;
    auto firstFail = stepList(1).suits[1];
    check(!firstFail.active && std::strstr(firstFail.title, "Check DOAXBV disc") != nullptr &&
        loadAttempts == 2,
        "suit-only fallback keeps 2-failure budget when preferred and first wrapped suit both fail");
    record(0)[0] = 0u;
    loadAttempts = 0;
    auto retryFallback = stepList(1).suits[1];
    check(retryFallback.active && retryFallback.browsing && chosen[1] == 2 && loadAttempts == 1,
        "retrying after 2-failure budget skips provider costumes and loads Bravo");
    failMask = 0u;
    std::memset(starred, 0, sizeof starred);

    /* On the DOAXBV row LT/RT change the hairstyle of the costume under the suit. */
    const unsigned hairSide = record(0)[0x18];
    setupNewMatch();
    stepList(1);
    check(std::strstr(stepList(0x100).suits[1].hint, "Hair") == nullptr, "one hairstyle offers no choice");
    int previews0 = stubPreviewEntryCalls;
    stepList(RT);
    check(stubPreviewEntryCalls == previews0, "RT does nothing with one hairstyle");
    stubHairs = 3u;
    check(std::strstr(stepList(RT).suits[1].hint, "LT/RT Hair 2/3") != nullptr && stubLastPreviewHair == 1 &&
        stubLastPreviewGroup == 0 && chosen[1] >= 0, "RT previews the next hairstyle and keeps the suit");
    const int hairSuit = chosen[1];
    stepList(LT);
    check(stubLastPreviewHair == 0 && stubHairOverride[hairSide] == 0,
        "LT back to the first hairstyle locks hair 0 instead of native buttons");
    check(std::strstr(stepList(LT).suits[1].hint, "Hair 3/3") != nullptr && stubLastPreviewHair == 2,
        "LT goes back over the wrap");
    stepList(0x400);
    for (int i = 0; i < 4 && chosen[1] >= 0; ++i) stepList(LT); // to a DOA2U, DOA3 or mod costume
    check(stubLastPreviewHair == costume_select::kNativeHair &&
        stubHairOverride[hairSide] == costume_select::kNativeHair &&
        chosen[1] == -1, "other costumes preview natively without locking hair");
    check(std::strstr(stepList(0x200).suits[1].hint, "Hair 3/3") != nullptr && stubLastPreviewHair == 2 &&
        stubHairOverride[hairSide] == 2 && chosen[1] == hairSuit, "Back from the browser restores the hairstyle and suit");
    stubFailRestore = true;
    check(std::strstr(stepList(RT).suits[1].hint, "Could not change hair") != nullptr, "a failed change is reported");
    stubFailRestore = false;
    check(std::strstr(stepList(0x40004u).suits[1].hint, "Hair 3/3") != nullptr, "a failed change keeps the hairstyle");
    previews0 = stubPreviewEntryCalls;
    stubConfirmHairOverride = -99;
    stepList(0x100);
    check(stubPreviewEntryCalls == previews0 && stubConfirmHairOverride == 2 &&
        stubHairOverride[hairSide] == costume_select::kNativeHair, "A confirms with the hairstyle worn and clears override");
    setupNewMatch();
    record(0)[0] = 0u;
    stepList(1);
    stepList(0x100);
    previews0 = stubPreviewEntryCalls;
    stubConfirmHairOverride = -99;
    stepList(0x100);
    check(stubPreviewEntryCalls == previews0 && stubConfirmHairOverride == 0 &&
        stubHairOverride[hairSide] == costume_select::kNativeHair,
        "confirming default hair on DOAXBV still locks hair 0 against native modifiers");
    setupNewMatch();
    record(0)[0] = 0u;
    stepList(1);
    stepList(0x100);
    stepList(RT);
    stepList(LT);
    previews0 = stubPreviewEntryCalls;
    stepList(2);
    check(stubPreviewEntryCalls == previews0 && stubHairOverride[hairSide] == costume_select::kNativeHair &&
        chosen[1] == -1, "leaving the row on hair 0 clears override without reloading the preview");
    setupNewMatch();
    record(0)[0] = 0u;
    stepList(1);
    stepList(0x100);
    stepList(RT);
    stepList(LT);
    previews0 = stubPreviewEntryCalls;
    stepList(0x200);
    check(stubPreviewEntryCalls == previews0 && stubHairOverride[hairSide] == costume_select::kNativeHair,
        "Back on hair 0 clears override without reloading the preview");
    setupNewMatch();
    record(0)[0] = 0u;
    stepList(1);
    stepList(0x100);
    stepList(RT);
    check(stubLastPreviewHair == 1, "the next pick starts from the first hairstyle");
    stepList(2);
    check(stubLastPreviewHair == costume_select::kNativeHair &&
        stubHairOverride[hairSide] == costume_select::kNativeHair &&
        chosen[1] == -1, "leaving the row puts the first hairstyle back and restores native buttons");
    /* If taken-variant fallback switches to a 1-hairstyle variant while on DOAXBV,
       the row drops the stale hairstyle hint and confirms hair 0 rather than 1. */
    setupNewMatch();
    record(0)[0] = 0u;
    stubSelectedVariant[hairSide] = 0u;
    stepList(1);
    stepList(0x100);
    stepList(RT);
    stubSelectedVariant[hairSide] = 1u;
    stubHairs = 1u;
    check(std::strstr(stepList(0u).suits[1].hint, "Hair") == nullptr && stubHairOverride[hairSide] == 0,
        "fallback to a 1-hair variant drops the hairstyle hint and clamps override to 0");
    stubConfirmHairOverride = -99;
    stepList(0x100);
    check(stubConfirmHairOverride == 0 && stubHairOverride[hairSide] == costume_select::kNativeHair,
        "confirm after variant fallback uses the clamped hairstyle");
    stubSelectedVariant[hairSide] = 0u;
    stubHairs = 1u;

    /* Online / Live still disables the browser completely. Pictures are kept by
       costume ID, and an online match's shared list gives the IDs to other costumes. */
    setupNewMatch();
    record(0)[0] = 0u;
    check(stepList(1).suits[1].browsing && wantedCount[1] != 0u, "the browser asks for pictures offline");
    recomp_select_memory_set_online(true);
    check(wantedCount[0] == 0u && wantedCount[1] == 0u, "going online asks for no more pictures");
    record(0)[0] = 0u;
    check(!stepList(1).suits[1].visible && record(0)[0] == 3u && wantedCount[1] == 0u,
        "online mode preserves native costume list without browser filters or pictures");
    recomp_select_memory_set_online(false);

    /* 3) Without DOAXBV suits, and for fighters who have none, it browses the costume list alone. */
    stubOutfitEntryCount = 4u;
    stubOutfitEntries[0] = {0u, 0u, 0u, costume_select::OutfitSource::Doa2u, "COS. 1"};
    stubOutfitEntries[1] = {1u, 0u, 1u, costume_select::OutfitSource::Doa2u, "COS. 2"};
    stubOutfitEntries[2] = {2u, 0u, 80u, costume_select::OutfitSource::Doa1, "COS. 3"};
    stubOutfitEntries[3] = {3u, 0u, 81u, costume_select::OutfitSource::Doa1u, "COS. 4"};
    for (const bool disc : {false, true}) {
        hasDisc = disc;
        setupNewMatch();
        costume_select::reset();
        openList(3u);
        costume_select::reset();
        chosen[1] = -1;
        record(0)[0] = 0u;
        record(0)[0x12] = nextCharacter = disc ? 6u : 5u;
        const auto plain = stepList(1).suits[1];
        check(shows(plain, "< DOA2U >", 2u, "COS. 1") && stubLastPreviewGroup == 0 &&
            std::strstr(plain.hint, "Star") == nullptr, "opens on the worn costume, with no hint for suits");
        const auto unchanged = stepList(0x400).suits[1];
        check(unchanged.browsing && shows(unchanged, "< DOA2U >", 2u, "COS. 1") && stepList(0x800).suits[1].browsing,
            "X and Y have no favorites to show");
        check(shows(stepList(RT).suits[1], "< DOA1/DOA1U >", 2u, "COS. 3"), "RT changes game; DOA1 and DOA1U share a group");
        const auto closed = stepList(0x200).suits[1];
        check(closed.visible && !closed.active && !closed.browsing && record(0)[0] == 0u &&
            std::strstr(closed.title, "All costumes") != nullptr, "Back returns to the costume worn before");
        check(stepList(1).suits[1].browsing, "Up from the first costume opens it again");
        stepList(RT);
        const auto picked = stepList(0x100).suits[1];
        check(!picked.active && !picked.browsing && record(0)[0] == 2u && chosen[1] == -1, "A wears the costume");
        record(0)[0] = 3u;
        const auto last = stepList(2).suits[1];
        check(shows(last, "< DOA1/DOA1U >", 2u, "COS. 3") && last.highlight == 1u, "Down from the last costume opens on it");
        check(!stepList(0x200).suits[1].browsing && record(0)[0] == 3u, "and Back returns to it");

        /* Another player may hold the costume worn. */
        record(0)[0] = 0u;
        stubTakenOutfitGroup = 0;
        const auto next = stepList(1).suits[1];
        check(shows(next, "< DOA2U >", 2u, "COS. 1") && next.highlight == 1u && record(0)[0] == 1u,
            "opens on the next free costume");
        check(!stepList(0x100).suits[1].active && record(0)[0] == 1u, "and A wears that one");
        for (unsigned i = 0u; i < 4u; ++i) stubOutfitEntries[i].group = i < 3u ? 0u : 3u;
        costume_select::reset();
        record(0)[0] = 0u;
        check(stepList(1).suits[1].browsing && record(0)[0] == 3u, "however many are taken");
        stepList(0x200);
        stubOutfitEntryCount = 1u;
        costume_select::reset();
        record(0)[0] = 0u;
        check(!stepList(1).suits[1].browsing, "nothing free to show");
        stubTakenOutfitGroup = -1;
        record(0)[0] = 0u;
        check(stepList(1).suits[1].browsing, "and it opens once the costume is free again");
        stepList(0x200);
        stubOutfitEntryCount = 4u;
        for (unsigned i = 0u; i < 4u; ++i) stubOutfitEntries[i].group = static_cast<uint8_t>(i);
    }

    costume_select::setOutfitProvider(nullptr);
    stubOutfitEntryCount = 0u;
    /* A background build can fail after its suit was picked. */
    suitOrigins[2] = suitOrigins[3] = 0; /* one group with another suit to step to */
    recomp_select_memory_install(nullptr, false);
    costume_select::setOutfitProvider(nullptr);
    openList(19);
    const int picked = chosen[1];
    brokenLater = failIndex = picked;
    stepList(0);
    const int fallback = chosen[1];
    check(picked >= 0 && fallback >= 0 && fallback != picked, "a suit that fails after being picked steps on");
    check(!stepList(0x200).suits[1].browsing && chosen[1] == fallback, "and Back closes the browser on the fallback");
    const int confirmed = confirmations;
    brokenLater = failIndex = fallback;
    const auto swapped = stepList(0x100).suits[1];
    check(swapped.active && confirmations == confirmed && chosen[1] >= 0 && chosen[1] != fallback,
        "A pressed on a suit that just failed does not confirm its replacement");
    brokenLater = chosen[1];
    failMask = 0xffffffffu;
    const auto none = stepList(0x100).suits[1];
    check(!none.active && !none.browsing && confirmations == confirmed && chosen[1] == -1 &&
        std::strstr(none.title, "Could not load suit") != nullptr, "with no suit left the picker goes back to stock");
    failMask = 0u;
    brokenLater = failIndex = -1;

    /* The suit Back returns to can fail while another group's is worn, or none. */
    suitOrigins[2] = 1;
    costume_select::reset();
    openList(19);
    stepList(0x100); /* accept, so the row keeps to this suit's group */
    stepList(0x400);
    const int left = chosen[1];
    for (int i = 0; i < 8 && chosen[1] != 2; ++i) stepList(RT);
    brokenLater = failIndex = left;
    const auto kept = stepList(0x200).suits[1];
    check(kept.active && !kept.browsing && chosen[1] == 2 && std::strstr(kept.title, "Bravo") != nullptr,
        "Back names the worn suit from another group");
    brokenLater = failIndex = -1;
    stubOutfitEntryCount = 1u;
    recomp_select_memory_install(nullptr, false);
#ifndef RECOMP_EXTRA_COSTUMES_HAS_SOURCE_METADATA
    costume_select::setOutfitProvider(&provider);
#endif
    openList(19);
    const int before = chosen[1];
    for (int i = 0; i < 8 && chosen[1] >= 0; ++i) stepList(RT);
    brokenLater = failIndex = before;
    const auto stock = stepList(0x200).suits[1];
    check(before >= 0 && !stock.active && !stock.browsing && chosen[1] == -1, "Back to a failed suit from stock stays on stock");
    brokenLater = failIndex = -1;
    stubOutfitEntryCount = 0u;
    costume_select::setOutfitProvider(nullptr);

    nextPickSlot = 0xffffffffu;
    hasDisc = false;
    return failures == 0;
}

bool test_preview_camera_framing()
{
    selectedMode = onlineFlag = 0u;
    hasDisc = true;
    std::memset(starred, 0, sizeof starred);
    confirmations = 0;
    stubConfirmCyclesNext = false;
    stubConfirmGroupTaken = false;
    takenGroup = -1;
    costume_select::setOutfitProvider(nullptr);
    recomp_select_memory_install(nullptr, false);

    auto callPreviewCamera = [](unsigned slot) {
        cameraSetupCalls = 0;
        lastCameraConfirmed = -1;
        lastCameraCharacter = -1;
        resetStack(PREVIEW_BASE + slot * PREVIEW_STRIDE);
        *recomp_memory_u32(STACK + 8u) = slot;
        recomp_select_memory_lookup_manual(0x0012ea40u)();
        check(recomp_runtime.registers.esp == STACK + 4u, "preview_setup_camera preserves cdecl");
    };

    struct Case {
        uint8_t character;
        uint8_t expectedFullBodyCharacter;
        unsigned slot;
    };
    const Case cases[] = {
        {0x01u, 0x05u, 0u}, /* Tina -> borrows Kasumi front-facing full-body camera */
        {0x07u, 0x05u, 0u}, /* Helena -> borrows Kasumi front-facing full-body camera */
        {0x01u, 0x05u, 1u}, /* Tina on P2 slot */
        {0x07u, 0x05u, 1u}, /* Helena on P2 slot */
        {0x05u, 0x05u, 0u}, /* Kasumi -> unchanged */
        {0x0cu, 0x0cu, 0u}, /* Lei Fang -> unchanged */
        {0x0du, 0x0du, 0u}, /* Ayane -> unchanged */
        {0x0eu, 0x0eu, 0u}, /* Hitomi alias -> unchanged */
        {0x14u, 0x14u, 0u}, /* Christie -> unchanged */
        {0x15u, 0x15u, 0u}, /* Hitomi -> unchanged */
    };

    for (const Case &c : cases) {
        setupNewMatch();
        freshRecords();
        record(0)[0x12] = nextCharacter = c.character;
        record(0)[0x14] = nextCursor = 0u;
        record(0)[0] = 0u;
        nextPickSlot = c.slot;
        sideSlots[3] = 0u;
        padSlots[0] = simulatedPad = 2u;
        groupCount = 10;

        uint8_t *slotObj = previews + c.slot * PREVIEW_STRIDE;
        *reinterpret_cast<uint32_t *>(slotObj) = c.slot;
        slotObj[0x0bu] = 0u; /* unconfirmed */
        slotObj[0x0cu] = 1u; /* visible */
        slotObj[0x0du] = c.character;
        bankLoaded[c.slot] = 1u;

        /* Stock unconfirmed preview uses the fighter's own close-up camera. */
        callPreviewCamera(c.slot);
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 0 &&
            lastCameraCharacter == c.character && slotObj[0x0du] == c.character &&
            slotObj[0x0bu] == 0u && *reinterpret_cast<uint16_t *>(slotObj + 0x08u) == 3u,
            "stock preview keeps character's own close-up camera");

        /* Entering DOAXBV switches to full-body idle preview, borrowing Kasumi
           for Tina and Helena while restoring obj+0x0d and keeping others intact. */
        cameraSetupCalls = 0;
        lastCameraConfirmed = -1;
        lastCameraCharacter = -1;
        auto entered = stepList(1).suits[c.slot];
        check(entered.active && entered.browsing && cameraSetupCalls == 1 &&
            lastCameraConfirmed == 1 && lastCameraCharacter == c.expectedFullBodyCharacter &&
            slotObj[0x0du] == c.character && slotObj[0x0bu] == 0u &&
            *reinterpret_cast<uint16_t *>(slotObj + 0x08u) == 3u,
            "DOAXBV entry uses expected full-body preview character and restores obj+0x0d");

        /* Async preview_setup_camera while DOAXBV is active applies the same framing. */
        callPreviewCamera(c.slot);
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 1 &&
            lastCameraCharacter == c.expectedFullBodyCharacter &&
            slotObj[0x0du] == c.character && slotObj[0x0bu] == 0u &&
            *reinterpret_cast<uint16_t *>(slotObj + 0x08u) == 3u,
            "async DOAXBV preview_setup_camera uses expected character and restores obj+0x0d");

        /* Leaving DOAXBV via Down restores the fighter's own close-up camera. */
        stepList(0x100); // accept suit -> compact DOAXBV row
        cameraSetupCalls = 0;
        lastCameraConfirmed = -1;
        lastCameraCharacter = -1;
        stepList(2); // Down -> leave DOAXBV to COS. 1
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 0 &&
            lastCameraCharacter == c.character && slotObj[0x0du] == c.character,
            "leaving DOAXBV via Down restores character's own close-up camera");

        /* Re-entering DOAXBV and backing out of the costume list also restores close-up. */
        stepList(1);     // enter DOAXBV
        stepList(0x200); // close browser -> compact DOAXBV row
        cameraSetupCalls = 0;
        lastCameraConfirmed = -1;
        lastCameraCharacter = -1;
        stepList(0x200); // Back out of costume list
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 0 &&
            lastCameraCharacter == c.character && slotObj[0x0du] == c.character,
            "backing out of DOAXBV restores character's own close-up camera");

        /* Normal confirm (obj+0x0b == 1) always uses the fighter's own confirm camera
           and confirm pose, even if invoked while DOAXBV is still marked active. */
        stepList(1); // enter DOAXBV
        slotObj[0x0bu] = 1u;
        callPreviewCamera(c.slot);
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 1 &&
            lastCameraCharacter == c.character && slotObj[0x0du] == c.character &&
            slotObj[0x0bu] == 1u && *reinterpret_cast<uint16_t *>(slotObj + 0x08u) == 99u,
            "normal confirm keeps character's own confirm camera and confirm motion");

        /* Confirming a DOAXBV swimsuit through the menu does not override confirm camera. */
        slotObj[0x0bu] = 0u;
        stepList(0x100); // accept suit -> compact row
        cameraSetupCalls = 0;
        lastCameraConfirmed = -1;
        lastCameraCharacter = -1;
        stepList(0x100); // confirm suit
        check(cameraSetupCalls == 0, "confirming DOAXBV suit lets DOA2U own confirm camera");
        slotObj[0x0bu] = 1u;
        callPreviewCamera(c.slot);
        check(cameraSetupCalls == 1 && lastCameraConfirmed == 1 &&
            lastCameraCharacter == c.character && *reinterpret_cast<uint16_t *>(slotObj + 0x08u) == 99u,
            "post-confirm camera setup keeps character's own confirm camera");
    }

    /* Online sessions keep preview_setup_camera completely untouched. */
    setupNewMatch();
    freshRecords();
    record(0)[0x12] = nextCharacter = 0x01u;
    record(0)[0x14] = nextCursor = 0u;
    record(0)[0] = 0u;
    nextPickSlot = 0u;
    sideSlots[3] = 0u;
    padSlots[0] = simulatedPad = 2u;
    groupCount = 10;
    *reinterpret_cast<uint32_t *>(previews) = 0u;
    previews[0x0bu] = 0u;
    previews[0x0cu] = 1u;
    previews[0x0du] = 0x01u;
    bankLoaded[0] = 1u;
    stepList(1); // enter DOAXBV offline
    recomp_select_memory_set_online(true);
    callPreviewCamera(0u);
    check(cameraSetupCalls == 1 && lastCameraConfirmed == 0 &&
        lastCameraCharacter == 0x01u && previews[0x0du] == 0x01u,
        "online mode does not override Tina's preview camera");
    recomp_select_memory_set_online(false);

    setupNewMatch();
    nextPickSlot = 0xffffffffu;
    hasDisc = false;
    return failures == 0;
}

bool test_christie_earn_mode_count()
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "doa2u-select-memory-christie-test.json";
    std::filesystem::remove(path);
    recomp_select_memory_install(path.string().c_str(), false);
    recomp_select_memory_set_enabled(true);
    freshRecords();
    const bool savedExtra = stubExtraInstalled;
    const int savedGroupCount = groupCount;
    const uint8_t savedSide0 = sideInUse[0];
    const uint8_t savedCostume = nextCostume;
    stubChristieHook = true;
    stubChristieCostumes = 5u;
    groupCount = 2; /* Kasumi's Earn count, shared via STAT_INDEX[20] == 0 */
    sideInUse[0] = 1u;
    nextPickSlot = 0u;

    /* Confirm Christie (20) stock costume 3 (s:3), then return to Character Select. */
    record(0)[0x18] = 0u;
    nextCharacter = 20u;
    nextCursor = 15u;
    nextCostume = 3u;
    confirmPad(0u);

    lastResolveStockUnlocked = 0xffffffffu;
    resetPad(0u, 0xffu);
    check(lastResolveStockUnlocked == 5u && record(0)[15u] == 3u && record(0)[0x13u] == 3u,
        "Christie stock pick uses her own unlocked count instead of Kasumi's Earn count");
    setupNewMatch();
    check(record(0)[15u] == 3u && record(0)[0x13u] == 3u,
        "setup_new_match preserves Christie stock pick on Earn profile");

    /* Confirm Christie extra costume 80 (stem "00"), then return to Character Select. */
    stubExtraInstalled = true;
    nextCharacter = 20u;
    nextCursor = 15u;
    nextCostume = 80u;
    confirmPad(0u);

    lastResolveStemUnlocked = 0xffffffffu;
    resetPad(0u, 0xffu);
    check(lastResolveStemUnlocked == 5u && record(0)[15u] == 5u && record(0)[0x13u] == 5u,
        "Christie extra pick uses her own unlocked count instead of Kasumi's Earn count");
    setupNewMatch();
    check(record(0)[15u] == 5u && record(0)[0x13u] == 5u,
        "setup_new_match preserves Christie extra pick on Earn profile");

    stubExtraInstalled = savedExtra;
    groupCount = savedGroupCount;
    sideInUse[0] = savedSide0;
    nextCostume = savedCostume;
    stubChristieHook = false;
    nextPickSlot = 0xffffffffu;
    std::filesystem::remove(path);
    return failures == 0;
}

bool test_native_variant_hint()
{
    selectedMode = onlineFlag = 0u;
    hasDisc = false;
    std::memset(stubSelectedVariant, 0, sizeof stubSelectedVariant);
    recomp_select_memory_install(nullptr, false);
    costume_select::reset();
    freshRecords();
    record(0)[0x12] = nextCharacter = 5u;
    record(0)[0x14] = nextCursor = 0u;
    record(0)[0] = 0u;
    nextPickSlot = 1u;
    sideSlots[3] = 0u;
    padSlots[0] = simulatedPad = 2u;
    groupCount = 2;

    stubOutfitEntryCount = 4u;
    stubOutfitEntries[0] = {0u, 0u, 0u, costume_select::OutfitSource::Doa2u, "COS. 1"};
    stubOutfitEntries[1] = {1u, 0u, 1u, costume_select::OutfitSource::Doa2u, "COS. 2"};
    stubOutfitEntries[2] = {1u, 1u, 80u, costume_select::OutfitSource::Doa3, "COS. 2/2"};
    stubOutfitEntries[3] = {1u, 2u, 81u, costume_select::OutfitSource::Doa4, "COS. 2/3"};
    const uint8_t hintSide = record(0)[0x18];
    stubSelectedVariant[hintSide] = 0u;

    const auto single = stepList(0u).suits[1];
    check(single.visible && !single.active && single.hint[0] == '\0',
        "single-variant COS. row shows no Left/Right variant hint");
    record(0)[0] = 1u;
    const auto multi0 = stepList(0u).suits[1];
    check(multi0.visible && !multi0.active &&
        std::strcmp(multi0.hint, "< Left/Right >   COS. 2   1/3") == 0,
        "multi-variant COS. row shows Left/Right count");
    stubSelectedVariant[hintSide] = 2u;
    const auto multi2 = stepList(0u).suits[1];
    check(std::strcmp(multi2.hint, "< Left/Right >   COS. 2   3/3") == 0,
        "multi-variant COS. hint tracks the selected variant");

    costume_select::reset();
    record(0)[0x12] = nextCharacter = 21u;
    stubOutfitEntryCount = 5u;
    stubOutfitEntries[4] = {1u, 3u, 82u, costume_select::OutfitSource::Doa4, "COS. 2/4", true};
    stubSelectedVariant[hintSide] = 3u;
    const auto pair = stepList(2).suits[1];
    check(pair.browsing && pair.tile_count == 1u && std::strcmp(pair.tiles[0].label, "COS. 2/3+4") == 0 &&
        stubLastPreviewVariant == 3, "one blue maid tile preserves the worn alternate");
    const auto accepted = stepList(0x100).suits[1];
    check(!accepted.active && std::strstr(accepted.hint, "4/4"), "the native row still cycles all four variants");
    stubTakenVariant = 3;
    check(stepList(2).suits[1].browsing && stubLastPreviewVariant == 2,
        "the shared tile previews its free variant in a mirror match");
    stubTakenVariant = -1;
    stepList(0x200);

    stubSelectedVariant[hintSide] = 0u;
    stubOutfitEntryCount = 0u;
    nextPickSlot = 0xffffffffu;
    return failures == 0;
}

} // namespace

int main()
{
    if (recomp_select_memory_lookup_manual(0x0011ee21u) != NULL) return 1;
    if (recomp_select_memory_lookup_manual(0x00123760u) != NULL) return 1;
    if (!test_opt_in_default_off()) return 1;
    if (!test_applies_pick()) return 1;
    if (!test_extra_costume()) return 1;
    if (!test_earned_only()) return 1;
    if (!test_christie_earn_mode_count()) return 1;
    if (!test_remembers_confirmation()) return 1;
    if (!test_online_stands_down()) return 1;
    if (!test_stage()) return 1;
    if (!test_virtual_row()) return 1;
    if (!test_browser_accessories()) return 1;
    if (!test_browser_filters()) return 1;
    if (!test_native_variant_hint()) return 1;
    if (!test_preview_camera_framing()) return 1;
    return failures == 0 ? 0 : 1;
}
