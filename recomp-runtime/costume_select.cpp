/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_select.h"

#include "costume_accessory.h"
#include "costume_menu.h"
#include "costume_picture.h"
#include "input_host_win32.h"
#include "input_keyboard_win32.h"
#include "overlay_text.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace costume_select {
namespace {

enum class ItemKind : uint8_t {
    Costume,
    Suit,
    Accessory, /* worn over either, so picking one leaves the costume and the browser as they are */
};

/* All is the compact row's scope; the browser shows the groups after it. */
enum class Filter : int {
    All = 0,
    Favorites,
    Doa2u,
    Doa1,
    Doa2hc,
    Doa3,
    Doa4,
    Doa5,
    Other,
    DoaxbvKasumi,
    DoaxbvAyane,
    DoaxbvHitomi,
    DoaxbvTina,
    DoaxbvHelena,
    DoaxbvLeiFang,
    DoaxbvChristie,
    DoaxbvLisa,
    Doax2,
    Headwear,
    Glasses,
    Wristwear,
    Footwear,
    Count,
};

constexpr uint32_t kUp = 0x10001u, kDown = 0x20002u, kLeft = 0x40004u, kRight = 0x80008u;
constexpr uint32_t kDirections = kUp | kDown | kLeft | kRight;

static_assert(static_cast<int>(RECOMP_OVERLAY_PICTURE_WIDTH) == static_cast<int>(RECOMP_COSTUME_PICTURE_WIDTH) &&
    static_cast<int>(RECOMP_OVERLAY_PICTURE_HEIGHT) == static_cast<int>(RECOMP_COSTUME_PICTURE_HEIGHT));

struct Item {
    ItemKind kind = ItemKind::Suit;
    int packIndex = -1;
    int origin = -1;
    int accessoryKind = -1;
    int16_t accessoryId = 0;
    uint8_t group = 0u, variant = 0u, rawId = 0u;
    OutfitSource source = OutfitSource::Unknown;
    std::string name;
    int alternateVariant = -1;
    bool favorite = false;
};

struct Picker {
    int girl = -1;
    uint8_t character = 0xffu;
    uint32_t menu = 0u, record = 0u;
    uint8_t side = 0u, baseGroup = 0u, baseVariant = 0u, hair = 0u;
    int activeItem = -1;
    int suitIndex = -1;
    int preferredItem = -1;
    int beforeBrowseSuit = -1;
    Filter filter = Filter::All;
    Filter beforeBrowseFilter = Filter::All;
    Filter beforeFavorites = Filter::All;
    bool selected = false, browsing = false, peeking = false, typing = false;
    bool previewingCostume = false, entryFailed = false;
    bool hasSuits = false; /* without DOAXBV suits it is only a browser of the costume list */
    bool scrolling = false; /* the cursor moved on while the worn costume stayed */
    std::string search;
    std::vector<Item> items;
    std::vector<unsigned> matches;
    int position = 0;
    const char *notice = nullptr;
};

OutfitProvider outfitProvider{};
Picker pickers[RECOMP_COSTUME_BANKS];
int last[RECOMP_COSTUME_TEAMS][RECOMP_COSTUME_GIRLS]; // pack index + 1, zero before first choice
RecompOverlayText overlay;

const char *filterLabel(Filter f)
{
    switch (f) {
    case Filter::Favorites: return "Favorites";
    case Filter::Doa2u: return "DOA2U";
    case Filter::Doa1: return "DOA1/DOA1U";
    case Filter::Doa2hc: return "DOA2 Hardcore";
    case Filter::Doa3: return "DOA3";
    case Filter::Doa4: return "DOA4";
    case Filter::Doa5: return "DOA5";
    case Filter::Other: return "Other";
    case Filter::DoaxbvKasumi: return "Kasumi's suits";
    case Filter::DoaxbvAyane: return "Ayane's suits";
    case Filter::DoaxbvHitomi: return "Hitomi's suits";
    case Filter::DoaxbvTina: return "Tina's suits";
    case Filter::DoaxbvHelena: return "Helena's suits";
    case Filter::DoaxbvLeiFang: return "Lei Fang's suits";
    case Filter::DoaxbvChristie: return "Christie's suits";
    case Filter::DoaxbvLisa: return "Lisa's suits";
    case Filter::Doax2: return "DOAX2";
    case Filter::Headwear:
    case Filter::Glasses:
    case Filter::Wristwear:
    case Filter::Footwear:
        return recomp_accessory_kind_name(static_cast<int>(f) - static_cast<int>(Filter::Headwear));
    default: return "DOAXBV";
    }
}

int filterSuitOrigin(Filter f)
{
    const int idx = static_cast<int>(f) - static_cast<int>(Filter::DoaxbvKasumi);
    return (idx >= 0 && idx < RECOMP_SUIT_ORIGIN_COUNT) ? idx : -1;
}

Filter groupOf(const Item &item)
{
    if (item.kind == ItemKind::Accessory)
        return static_cast<Filter>(static_cast<int>(Filter::Headwear) + item.accessoryKind);
    if (item.kind == ItemKind::Suit)
        return item.origin >= 0 && item.origin < RECOMP_SUIT_ORIGIN_COUNT
            ? static_cast<Filter>(static_cast<int>(Filter::DoaxbvKasumi) + item.origin) : Filter::Other;
    switch (item.source) {
    case OutfitSource::Doa2u: return Filter::Doa2u;
    case OutfitSource::Doa1:
    case OutfitSource::Doa1u: return Filter::Doa1;
    case OutfitSource::Doa2hc: return Filter::Doa2hc;
    case OutfitSource::Doa3: return Filter::Doa3;
    case OutfitSource::Doa4: return Filter::Doa4;
    case OutfitSource::Doa5: return Filter::Doa5;
    default: return Filter::Other;
    }
}

/* The name with its game, for places that mix groups. */
std::string fullName(const Item &item)
{
    const Filter group = groupOf(item);
    if (item.kind != ItemKind::Costume || group == Filter::Other) return item.name;
    return std::string(filterLabel(group)) + "  " + item.name;
}

void syncPickerActive(unsigned team)
{
    bool any = false;
    for (unsigned s = team; s < RECOMP_COSTUME_BANKS; s += RECOMP_COSTUME_TEAMS)
        any |= pickers[s].selected;
    recomp_costume_menu_set_picker_active(team, any);
}

bool isWorn(const Picker &p, const Item &item)
{
    const auto team = static_cast<unsigned>(&p - pickers) % RECOMP_COSTUME_TEAMS;
    return item.kind == ItemKind::Accessory && recomp_accessory_worn(team, p.girl, item.accessoryKind) == item.accessoryId;
}

bool syncFavorites(Picker &p)
{
    bool changed = false;
    for (auto &item : p.items) {
        if (item.kind != ItemKind::Suit) continue;
        int owner = -1;
        bool favorite = false;
        if (recomp_costume_menu_item(static_cast<unsigned>(item.packIndex), &owner, &favorite) &&
            item.favorite != favorite) {
            item.favorite = favorite;
            changed = true;
        }
    }
    return changed;
}

void stopTyping(Picker &p)
{
    if (p.typing) recomp_input_keyboard_want_text(false);
    p.typing = false;
}

int findSuitItem(const Picker &p, int packIndex)
{
    if (packIndex < 0) return -1;
    for (unsigned i = 0; i < p.items.size(); ++i) {
        if (p.items[i].kind == ItemKind::Suit && p.items[i].packIndex == packIndex)
            return static_cast<int>(i);
    }
    return -1;
}

bool restoreBaseCostume(Picker &p)
{
    if (!p.previewingCostume) return true;
    if (outfitProvider.preview != nullptr &&
        !outfitProvider.preview(p.menu, p.record, p.baseGroup, p.baseVariant, static_cast<int>(p.hair), false, false))
        return false;
    p.previewingCostume = false;
    return true;
}

unsigned hairCount(const Picker &p)
{
    return outfitProvider.hairs != nullptr ? outfitProvider.hairs(p.character, p.side, p.baseGroup, p.baseVariant) : 1u;
}

void syncBaseVariant(Picker &p)
{
    if (!p.selected || p.previewingCostume || outfitProvider.selectedVariant == nullptr) return;
    const uint8_t cur = outfitProvider.selectedVariant(p.side);
    if (cur == p.baseVariant) return;
    p.baseVariant = cur;
    if (p.hair >= hairCount(p)) p.hair = 0u;
}

/* The suit keeps the head of the stock costume under it, so its hairstyle is that costume's. */
bool wearHair(Picker &p, unsigned hair)
{
    const uint8_t hairBefore = p.hair;
    const bool previewingBefore = p.previewingCostume;
    if (p.hair != hair) p.previewingCostume = true;
    p.hair = static_cast<uint8_t>(hair);
    if (restoreBaseCostume(p)) return true;
    p.hair = hairBefore;
    p.previewingCostume = previewingBefore;
    return false;
}

void releaseHair(Picker &p)
{
    if (p.hair != 0u || p.previewingCostume) {
        if (outfitProvider.preview == nullptr ||
            outfitProvider.preview(p.menu, p.record, p.baseGroup, p.baseVariant, kNativeHair, false, false)) {
            p.hair = 0u;
            p.previewingCostume = false;
        }
    }
    if (outfitProvider.setHairOverride != nullptr)
        outfitProvider.setHairOverride(p.side, kNativeHair);
}

bool matchesItem(const Picker &p, const Item &item)
{
    if (!p.search.empty()) {
        const std::string label = fullName(item);
        return std::search(label.begin(), label.end(), p.search.begin(), p.search.end(),
            [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != label.end();
    }
    if (p.filter == Filter::All) return item.kind == ItemKind::Suit || (!p.hasSuits && item.kind == ItemKind::Costume);
    if (p.filter == Filter::Favorites) return item.favorite;
    return groupOf(item) == p.filter;
}

void filter(Picker &p)
{
    syncFavorites(p);
    p.matches.clear();
    p.position = 0;
    p.scrolling = false;
    for (unsigned i = 0; i < p.items.size(); ++i) {
        const auto &item = p.items[i];
        if (!matchesItem(p, item)) continue;
        if (static_cast<int>(i) == p.activeItem) p.position = static_cast<int>(p.matches.size());
        p.matches.push_back(i);
    }
}

void clearSuit(unsigned slot)
{
    if (pickers[slot].girl >= 0) recomp_costume_menu_select(slot % 2, pickers[slot].girl, -1);
}

bool preview(unsigned slot, int offset, bool random, bool entering = false)
{
    auto &p = pickers[slot];
    p.scrolling = false;
    int n = static_cast<int>(p.matches.size());
    if (!n) return false;
    int pos = (p.position + offset % n + n) % n;
    if (random && n > 1) {
        static std::mt19937 rng(std::random_device{}());
        pos = (p.position + std::uniform_int_distribution<int>(1, n - 1)(rng)) % n;
    }
    unsigned failures = 0;
    bool suit = true;
    while (!p.matches.empty()) {
        const unsigned itemIndex = p.matches[pos];
        const auto &item = p.items[itemIndex];
        suit = item.kind == ItemKind::Suit;
        if (item.kind == ItemKind::Accessory) { /* only Accept puts one on, and it cannot replace a failed suit */
            p.position = pos;
            return p.suitIndex >= 0 || p.previewingCostume;
        }
        if (suit) {
            if (p.suitIndex == item.packIndex && !p.previewingCostume) {
                p.position = pos;
                p.activeItem = static_cast<int>(itemIndex);
                if (failures) {
                    p.notice = "Could not load suit";
                    return false;
                }
                return true;
            }
            if (recomp_costume_menu_select(slot % 2, p.girl, item.packIndex)) {
                if (!restoreBaseCostume(p)) {
                    recomp_costume_menu_select(slot % 2, p.girl, p.suitIndex);
                    p.notice = "Could not restore previous costume";
                    return false;
                }
                p.suitIndex = item.packIndex;
                p.activeItem = static_cast<int>(itemIndex);
                p.position = pos;
                return true;
            }
        } else {
            if (p.previewingCostume && p.activeItem == static_cast<int>(itemIndex)) {
                p.position = pos;
                return true;
            }
            const auto tryVariant = [&](unsigned variant) {
                return outfitProvider.preview != nullptr &&
                    outfitProvider.preview(p.menu, p.record, item.group, variant, kNativeHair, true, false);
            };
            // Keep the worn variant on entry. A mirror opponent may have taken either one.
            int first = item.variant, alternate = item.alternateVariant;
            if (p.baseGroup == item.group && p.baseVariant == alternate) std::swap(first, alternate);
            if (tryVariant(first) || (alternate >= 0 && tryVariant(alternate))) {
                clearSuit(slot);
                p.suitIndex = -1;
                p.previewingCostume = true;
                p.activeItem = static_cast<int>(itemIndex);
                p.position = pos;
                return true;
            }
        }
        // A failed preview must not label the worn outfit with another name; skip to the next match.
        ++failures;
        p.matches.erase(p.matches.begin() + pos);
        if (p.position > pos) --p.position;
        n = static_cast<int>(p.matches.size());
        if (!n) {
            p.position = 0;
            break;
        }
        if (p.position >= n) p.position = 0;
        // Entry runs on the game thread. Try one fallback for a broken suit,
        // then let the next visit continue instead of reading the whole disc.
        if (entering && suit && p.suitIndex < 0 && failures == 2) break;
        if (offset < 0) pos = (pos - 1 + n) % n;
        else if (pos >= n) pos = 0;
    }
    if (entering && suit && p.suitIndex < 0) p.notice = "Check DOAXBV disc";
    else p.notice = suit ? "Could not load suit" : "Costume unavailable";
    return false;
}

/* Rebuild Favorites membership from the shared state and follow it with the
   preview, so the highlighted row and the worn suit stay in step. Returns
   whether the highlighted suit changed. */
bool refreshFavorites(unsigned slot)
{
    auto &p = pickers[slot];
    if (!p.browsing || p.filter != Filter::Favorites || !p.search.empty()) return false;
    const auto highlighted = [&p] { return p.matches.empty() ? -1 : static_cast<int>(p.matches[p.position]); };
    const int before = highlighted();
    filter(p);
    if (!p.matches.empty()) preview(slot, 0, false);
    return highlighted() != before;
}

uint32_t pictureKey(const Picker &p, const Item &item)
{
    if (item.kind == ItemKind::Accessory)
        return recomp_costume_picture_accessory_key(p.character, static_cast<unsigned>(item.packIndex));
    return item.kind == ItemKind::Suit
        ? recomp_costume_picture_suit_key(p.character, static_cast<unsigned>(item.packIndex))
        : recomp_costume_picture_costume_key(p.character, item.rawId);
}

bool copyPicture(uint32_t picture, uint8_t *rgba)
{
    return recomp_costume_picture_copy(picture, rgba) == RECOMP_COSTUME_PICTURE_READY;
}

/* A held direction only moves the cursor, so scrolling never waits for a
   model; the costume it stops on is worn when the direction is let go. */
void move(unsigned slot, int delta, bool wear)
{
    auto &p = pickers[slot];
    const int n = static_cast<int>(p.matches.size());
    if (!n || !delta) return;
    if (wear) {
        preview(slot, delta, false);
        return;
    }
    p.notice = nullptr;
    p.position = (p.position + delta % n + n) % n;
    p.scrolling = true;
}

/* The browser docks in the opposite portrait box unless that side uses it. */
int columns(unsigned slot)
{
    const auto &opposite = overlay.suits[(slot % 2) ^ 1u];
    return opposite.visible || opposite.native_list
        ? RECOMP_SUIT_TILE_COLUMNS_NARROW : RECOMP_SUIT_TILE_COLUMNS;
}

/* Up and Down stop at the first and last row; a short last row takes its end. */
int rowStep(const Picker &p, int width, bool up)
{
    if (up) return p.position >= width ? -width : 0;
    const int last = static_cast<int>(p.matches.size()) - 1;
    return p.position / width < last / width ? std::min(width, last - p.position) : 0;
}

/* Opens the next group that holds anything; the current one if none does. */
void stepGroup(Picker &p, int delta)
{
    constexpr int groups = static_cast<int>(Filter::Count) - 1;
    p.search.clear();
    for (int i = 0; i < groups; ++i) {
        p.filter = static_cast<Filter>(1 + (static_cast<int>(p.filter) - 1 + delta + groups) % groups);
        filter(p);
        if (!p.matches.empty()) return;
    }
}

/* The page on screen first, then the pages beside it. */
void wantPictures(unsigned slot, int page)
{
    const auto &p = pickers[slot];
    uint32_t keys[RECOMP_COSTUME_PICTURE_WANTED];
    unsigned count = 0;
    const int size = columns(slot) * RECOMP_SUIT_TILE_ROWS;
    for (const int start : {page, page + size, page - size})
        for (int i = start; i < start + size; ++i) {
            if (i < 0 || i >= static_cast<int>(p.matches.size())) continue;
            keys[count++] = pictureKey(p, p.items[p.matches[i]]);
        }
    recomp_costume_picture_want(slot % 2, keys, count);
}

const char *button(unsigned binding)
{
    const char *label = recomp_input_host_prompt_mode() == RECOMP_INPUT_PROMPT_KEYBOARD
        ? recomp_input_host_source_label(false, recomp_input_host_bound(binding, false))
        : recomp_input_host_binding_label(binding);
    return label ? label : "?";
}

void textInput(Picker &p)
{
    char chars[64];
    const auto count = recomp_input_keyboard_take_text(chars, sizeof chars);
    for (size_t i = 0; i < count; ++i) {
        const char ch = chars[i];
        if (ch == '\r' || ch == '\n' || ch == 27) {
            if (ch == 27) p.search.clear();
            stopTyping(p);
            break;
        }
        if (ch == '\b' && !p.search.empty()) p.search.pop_back();
        if (ch >= ' ' && ch <= '~' && p.search.size() < 24) p.search += ch;
    }
}

void formatHeaderTitle(const Picker &p, char *out, size_t size)
{
    const size_t count = p.matches.size();
    if (!p.search.empty() || p.typing)
        std::snprintf(out, size, "Find: %s%s   %zu", p.search.c_str(), p.typing ? "_" : "", count);
    else
        std::snprintf(out, size, "< %s >   %d/%zu", filterLabel(p.filter), count ? p.position + 1 : 0, count);
}

/* The highlighted costume by its full name, or why nothing is. */
std::string currentName(const Picker &p)
{
    if (p.matches.empty()) return p.search.empty() && p.filter == Filter::Favorites ? "No favorites yet" : "No matches";
    const auto &item = p.items[p.matches[p.position]];
    return fullName(item) + (item.favorite ? " *" : isWorn(p, item) ? " (on)" : "");
}

} // namespace

void setOutfitProvider(const OutfitProvider *provider)
{
    outfitProvider = provider != nullptr ? *provider : OutfitProvider{};
}

uint8_t selectedVariant(unsigned side)
{
    return outfitProvider.selectedVariant != nullptr ? outfitProvider.selectedVariant(side) : 0u;
}

void reset()
{
    for (auto &p : pickers) {
        if (p.selected && outfitProvider.setHairOverride != nullptr)
            outfitProvider.setHairOverride(p.side, kNativeHair);
        stopTyping(p);
        p = {};
    }
    for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) syncPickerActive(t);
    overlay = {};
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
    recomp_overlay_set_picture_source(copyPicture);
    for (unsigned side = 0; side < 2; ++side) recomp_costume_picture_want(side, nullptr, 0);
    recomp_costume_menu_reset_selection();
}

bool available(uint8_t character, uint8_t side)
{
    return (recomp_costume_menu_enabled() && recomp_costume_menu_girl(character) >= 0) ||
        (outfitProvider.list != nullptr && outfitProvider.list(character, side, nullptr, 0u) != 0u);
}

bool active(unsigned slot) { return pickers[slot].selected; }
bool hasSuits(unsigned slot) { return pickers[slot].hasSuits; }

bool enter(unsigned slot, uint32_t menu, uint32_t record, uint8_t side,
    uint8_t baseGroup, uint8_t baseVariant)
{
    auto &p = pickers[slot];
    p.menu = menu;
    p.record = record;
    p.side = side;
    p.baseGroup = baseGroup;
    p.baseVariant = baseVariant;
    p.hair = 0u;
    p.previewingCostume = false;
    p.activeItem = -1;
    p.suitIndex = -1;
    p.notice = nullptr;
    p.peeking = false;
    p.browsing = true;
    if (!p.entryFailed || !p.hasSuits) {
        p.filter = Filter::All;
        p.search.clear();
        filter(p);
        int start = p.preferredItem;
        for (unsigned i = 0; !p.hasSuits && i < p.items.size(); ++i) {
            const Item &item = p.items[i];
            if (item.group == baseGroup && (item.variant == baseVariant || item.alternateVariant == baseVariant))
                start = static_cast<int>(i);
        }
        if (start >= 0) {
            for (unsigned i = 0; i < p.matches.size(); ++i) {
                if (static_cast<int>(p.matches[i]) == start) {
                    p.position = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    if (p.matches.empty()) {
        p.browsing = false;
        return false;
    }
    p.selected = preview(slot, 0, false, true);
    p.browsing = p.selected;
    p.entryFailed = !p.selected;
    if (p.selected) {
        p.beforeBrowseSuit = p.suitIndex;
        p.beforeBrowseFilter = p.filter;
        p.filter = groupOf(p.items[p.activeItem]);
        filter(p);
    }
    syncPickerActive(slot % 2);
    return p.selected;
}

void leave(unsigned slot)
{
    auto &p = pickers[slot];
    releaseHair(p);
    p.hair = 0u;
    p.previewingCostume = false;
    clearSuit(slot);
    p.selected = false;
    p.browsing = false;
    p.peeking = false;
    p.entryFailed = false;
    p.activeItem = -1;
    p.suitIndex = -1;
    p.notice = nullptr;
    p.search.clear();
    p.filter = Filter::All;
    filter(p);
    syncPickerActive(slot % 2);
}

void finish(unsigned slot, bool confirmed)
{
    auto &p = pickers[slot];
    const unsigned team = slot % 2;
    if (p.character == 0xffu) return;
    if (p.selected && outfitProvider.setHairOverride != nullptr)
        outfitProvider.setHairOverride(p.side, kNativeHair);
    if (confirmed && p.selected && p.suitIndex >= 0) {
        recomp_costume_menu_select(team, p.girl, p.suitIndex);
        last[team][p.girl] = p.suitIndex + 1;
    } else if (p.girl >= 0) {
        recomp_costume_menu_select(team, p.girl, confirmed ? -1 : RECOMP_COSTUME_UNSET);
    }
    stopTyping(p);
    p = {};
    syncPickerActive(team);
    overlay.suits[team] = {};
    recomp_costume_picture_want(team, nullptr, 0);
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}

void cancelConfirmed(unsigned slot, uint8_t character)
{
    if (slot >= RECOMP_COSTUME_BANKS) return;
    const int girl = recomp_costume_menu_girl(character);
    if (girl >= 0) recomp_costume_menu_select(slot % 2, girl, RECOMP_COSTUME_UNSET);
    if (girl >= 0 ? pickers[slot].girl == girl : pickers[slot].character == character) finish(slot, false);
}

void setNativeList(unsigned slot, bool visible)
{
    if (slot >= RECOMP_COSTUME_BANKS) return;
    auto &out = overlay.suits[slot % 2];
    if (out.native_list == visible) return;
    if (visible) out = {};
    out.native_list = visible;
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}

/* X/Y are alternate costume columns on stock rows. Consume them only
   while the virtual row owns focus. A and Back otherwise reach DOA2U. */
bool input(unsigned slot, uint8_t character, uint32_t pad, const PadButtons &buttons,
    uint32_t menu, uint32_t record, uint8_t side)
{
    uint32_t pressed = buttons.pressed;
    auto &p = pickers[slot];
    const int girl = recomp_costume_menu_girl(character);
    if (p.girl != girl || p.character != character) {
        finish(slot, false);
        p.girl = girl;
        p.character = character;
        p.menu = menu;
        p.record = record;
        p.side = side;

        if (outfitProvider.list != nullptr) {
            const unsigned costumeCount = outfitProvider.list(character, side, nullptr, 0u);
            if (costumeCount > 0u) {
                std::vector<OutfitEntry> entries(costumeCount);
                const unsigned got = outfitProvider.list(character, side, entries.data(), costumeCount);
                const unsigned n = std::min(got, costumeCount);
                for (unsigned i = 0; i < n; ++i) {
                    if (entries[i].sharesPreviousTile && !p.items.empty()) {
                        p.items.back().alternateVariant = entries[i].variant;
                        p.items.back().name += "+" + std::to_string(entries[i].variant + 1u);
                        continue;
                    }
                    Item item{};
                    item.kind = ItemKind::Costume;
                    item.group = entries[i].group;
                    item.variant = entries[i].variant;
                    item.rawId = entries[i].rawId;
                    item.source = entries[i].source;
                    item.name = entries[i].label;
                    p.items.push_back(std::move(item));
                }
            }
        }

        const bool suits = girl >= 0 && recomp_costume_menu_enabled();
        const int remembered = suits ? last[slot % 2][girl] - 1 : -1;
        int firstSuit = -1;
        int preferred = -1;
        for (unsigned i = 0; suits; ++i) {
            int owner;
            bool favorite;
            const char *name = recomp_costume_menu_item(i, &owner, &favorite);
            if (!name) break;
            if (owner != girl) continue;
            const int itemIdx = static_cast<int>(p.items.size());
            if (firstSuit < 0) firstSuit = itemIdx;
            if (static_cast<int>(i) == remembered || (preferred < 0 && favorite))
                preferred = itemIdx;
            Item item{};
            item.kind = ItemKind::Suit;
            item.packIndex = static_cast<int>(i);
            item.origin = recomp_costume_menu_item_origin(i);
            item.name = name;
            item.favorite = favorite;
            p.items.push_back(std::move(item));
        }
        for (unsigned i = 0; suits; ++i) {
            int owner;
            Item item{};
            const char *name = recomp_accessory_item(i, &owner, &item.accessoryKind, &item.accessoryId);
            if (!name) break;
            if (owner != girl) continue;
            item.kind = ItemKind::Accessory;
            item.packIndex = static_cast<int>(i);
            item.name = name;
            p.items.push_back(std::move(item));
        }
        p.preferredItem = preferred >= 0 ? preferred : firstSuit;
        p.hasSuits = firstSuit >= 0;
        filter(p);
        /* Opening the costume list starts on a stock row; clear any worn
           swimsuit (from a cancelled pick or Start In Favorite) so regular
           costumes preview cleanly until the player enters DOAXBV. */
        if (girl >= 0) recomp_costume_menu_select(slot % 2, girl, -1);
    }
    p.menu = menu;
    p.record = record;
    p.side = side;

    if (!p.browsing && pad == recomp_input_host_keyboard_port())
        recomp_input_keyboard_poll_key(0x71u); // discard F2 taps from outside the browser
    if (!p.selected) return false;
    syncBaseVariant(p);
    constexpr unsigned accept = 0x110, back = 0x220, x = 0x400, y = 0x800, peek = 0x1000;
    constexpr unsigned prevFilter = 0x4000, nextFilter = 0x8000;
    /* A suit that failed to build in the background: step on to the next match,
       or back to stock without one. A press this frame was meant for the failed
       suit, so only Back still counts. */
    if (recomp_costume_menu_failed(p.suitIndex)) {
        p.suitIndex = -1;
        if (!preview(slot, 0, false)) {
            stopTyping(p);
            leave(slot);
            p.notice = "Could not load suit";
        }
        if (!p.selected || !(pressed & back)) return true;
    }
    bool refreshed = false;
    if (p.browsing && syncFavorites(p)) refreshed = refreshFavorites(slot);
    if (p.typing) {
        const auto before = p.search;
        textInput(p);
        if (p.search != before || !p.typing) p.notice = nullptr;
        if (p.search != before) {
            if (p.search.empty() && p.activeItem >= 0) p.filter = groupOf(p.items[p.activeItem]);
            filter(p);
            if (!p.matches.empty()) preview(slot, 0, false);
        }
        return true;
    }
    /* A tapped direction wears each costume at once; a held one repeats, but
       gives way to a new press, which the game may have to see. */
    const bool tapped = (pressed & kDirections) != 0;
    const uint32_t moves = pressed ? pressed : buttons.repeated;
    if (p.scrolling && !(pressed & back) && (!(buttons.held & kDirections) || (pressed & ~kDirections))) {
        const int target = static_cast<int>(p.matches[p.position]);
        preview(slot, 0, false);
        if (p.activeItem != target && p.items[target].kind != ItemKind::Accessory) return true; // never act on the stand-in for a broken one
    }
    if (p.browsing) {
        // Keep the browser open when refresh changes the highlighted suit,
        // so the replacement needs its own Accept or Star press.
        if (refreshed) pressed &= ~(accept | y);
        if (pressed) p.notice = nullptr;
        if (pressed & back) {
            // The suit to go back to failed to build after all: keep the one worn.
            if (recomp_costume_menu_failed(p.beforeBrowseSuit)) p.beforeBrowseSuit = p.suitIndex;
            if (p.previewingCostume || p.beforeBrowseSuit != p.suitIndex) {
                if (!restoreBaseCostume(p)) {
                    p.notice = "Could not restore previous costume";
                    return true;
                }
                if (p.beforeBrowseSuit >= 0 &&
                    !recomp_costume_menu_select(slot % 2, p.girl, p.beforeBrowseSuit)) {
                    p.notice = "Could not restore previous suit";
                    return true;
                }
                p.suitIndex = p.beforeBrowseSuit;
                p.activeItem = findSuitItem(p, p.suitIndex);
            }
            if (p.suitIndex < 0) { // stock: no DOAXBV row to go back to
                leave(slot);
                return true;
            }
            p.browsing = p.peeking = false;
            p.search.clear();
            p.filter = p.beforeBrowseFilter;
            // A suit kept in place of a failed one can be outside that scope.
            if (!matchesItem(p, p.items[p.activeItem])) p.filter = Filter::All;
            filter(p);
            return true;
        }
        if ((pressed & accept) && !p.matches.empty()) {
            const unsigned itemIdx = p.matches[p.position];
            const auto &item = p.items[itemIdx];
            if (item.kind == ItemKind::Accessory) {
                recomp_accessory_wear(slot % 2, p.girl, item.accessoryKind,
                    isWorn(p, item) ? int16_t{0} : item.accessoryId);
                return true;
            }
            if (item.kind == ItemKind::Costume) {
                if ((!p.previewingCostume || p.activeItem != static_cast<int>(itemIdx)) &&
                    !preview(slot, 0, false)) {
                    return true;
                }
                clearSuit(slot);
                if (outfitProvider.setHairOverride != nullptr)
                    outfitProvider.setHairOverride(p.side, kNativeHair);
                p.selected = false;
                p.browsing = false;
                p.peeking = false;
                p.previewingCostume = false;
                p.hair = 0u;
                p.entryFailed = false;
                p.activeItem = -1;
                p.suitIndex = -1;
                p.notice = nullptr;
                p.search.clear();
                p.filter = Filter::All;
                filter(p);
                syncPickerActive(slot % 2);
                return true;
            }
            if ((p.previewingCostume || p.suitIndex != item.packIndex) && !preview(slot, 0, false)) {
                return true;
            }
            p.browsing = p.peeking = false;
            p.search.clear();
            /* A search can find a suit outside the group it started in. */
            if (filterSuitOrigin(p.filter) < 0 || groupOf(p.items[p.activeItem]) != p.filter) p.filter = Filter::All;
            filter(p);
            return true;
        }
        if (pad == recomp_input_host_keyboard_port() && recomp_input_keyboard_poll_key(0x71u) &&
            !recomp_input_keyboard_text_wanted()) { // F2
            char discard[64];
            recomp_input_keyboard_take_text(discard, sizeof discard);
            p.notice = nullptr;
            p.peeking = false;
            p.typing = true;
            recomp_input_keyboard_want_text(true);
        } else if (pressed & (prevFilter | nextFilter)) {
            stepGroup(p, (pressed & prevFilter) ? -1 : 1);
            if (!p.matches.empty()) preview(slot, 0, false);
        } else if (pressed & peek) {
            p.peeking = !p.peeking;
        } else if ((pressed & x) && p.hasSuits) {
            const bool close = p.filter == Filter::Favorites && p.search.empty();
            if (!close && p.filter != Filter::Favorites) p.beforeFavorites = p.filter;
            p.filter = !close ? Filter::Favorites : p.beforeFavorites != Filter::All ? p.beforeFavorites
                : p.activeItem >= 0 ? groupOf(p.items[p.activeItem]) : Filter::Doa2u;
            p.search.clear();
            filter(p);
            if (!p.matches.empty()) preview(slot, 0, false);
        } else if ((pressed & y) && p.hasSuits && !p.matches.empty()) {
            syncFavorites(p);
            const auto &item = p.items[p.matches[p.position]];
            if (item.kind != ItemKind::Suit) {
                p.notice = "Favorites are for swimsuits";
            } else if (!recomp_costume_menu_star(item.packIndex)) {
                p.notice = "Could not save favorite";
            } else {
                filter(p);
                if (!p.matches.empty()) preview(slot, 0, false);
            }
        } else {
            const int delta = (moves & (kUp | kDown)) ? rowStep(p, columns(slot), (moves & kUp) != 0) :
                (moves & kLeft) ? -1 : (moves & kRight) ? 1 : 0;
            move(slot, delta, tapped);
        }
        return true;
    }
    if (pressed & x) {
        p.notice = nullptr;
        p.browsing = true;
        p.peeking = false;
        p.beforeBrowseSuit = p.suitIndex;
        p.beforeBrowseFilter = p.filter;
        if (p.activeItem >= 0) p.filter = groupOf(p.items[p.activeItem]);
        filter(p);
    } else if (pressed & y) {
        p.notice = nullptr;
        preview(slot, 1, true);
    } else if (moves & (kLeft | kRight)) {
        p.notice = nullptr;
        move(slot, (moves & kLeft) ? -1 : 1, tapped);
    } else if ((pressed & (prevFilter | nextFilter)) && hairCount(p) > 1u) {
        const unsigned n = hairCount(p);
        p.notice = wearHair(p, (p.hair + ((pressed & prevFilter) ? n - 1u : 1u)) % n) ? nullptr : "Could not change hair";
    } else {
        if (pressed & back) releaseHair(p);
        else if (outfitProvider.setHairOverride != nullptr)
            outfitProvider.setHairOverride(p.side, static_cast<int>(p.hair));
        return false;
    }
    return true;
}

void draw(unsigned slot, unsigned group)
{
    auto &p = pickers[slot];
    if (p.items.empty()) return;
    syncBaseVariant(p);
    if (syncFavorites(p)) refreshFavorites(slot);
    auto &out = overlay.suits[slot % 2];
    out = {};
    out.visible = true;
    out.active = p.selected;
    out.browsing = p.browsing && !p.peeking;
    out.costumes_only = !p.hasSuits;
    if (!out.browsing) recomp_costume_picture_want(slot % 2, nullptr, 0);
    if (!p.selected) {
        if (p.notice) std::snprintf(out.title, sizeof out.title, "%s", p.notice);
        else std::snprintf(out.title, sizeof out.title, "%s   %s", p.hasSuits ? "DOAXBV" : "All costumes",
            group == 0 ? "Up from COS. 1" : "After last costume");
        unsigned variants = 0u;
        for (const auto &item : p.items)
            if (item.kind == ItemKind::Costume && item.group == group) variants += item.alternateVariant >= 0 ? 2u : 1u;
        if (variants > 1u) {
            unsigned cur = outfitProvider.selectedVariant != nullptr ? outfitProvider.selectedVariant(p.side) : 0u;
            if (cur >= variants) cur = 0u;
            std::snprintf(out.hint, sizeof out.hint, "< Left/Right >   COS. %u   %u/%u",
                group + 1u, cur + 1u, variants);
        }
    } else if (!p.browsing) {
        const char *scope = filterLabel(p.filter);
        if (p.matches.empty() || p.position < 0 || p.position >= static_cast<int>(p.matches.size())) {
            std::snprintf(out.title, sizeof out.title, "%s   No suits available", scope);
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        } else {
            const auto &item = p.items[p.matches[p.position]];
            std::snprintf(out.title, sizeof out.title, "%s   < %s%s >   %d/%zu", scope, item.name.c_str(),
                item.favorite ? " *" : "", p.position + 1, p.matches.size());
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
            else if (const unsigned n = hairCount(p); n > 1u)
                std::snprintf(out.hint, sizeof out.hint, "%s Browse   %s Random   %s/%s Hair %u/%u",
                    button(RECOMP_INPUT_BIND_X), button(RECOMP_INPUT_BIND_Y),
                    button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG), p.hair + 1u, n);
            else std::snprintf(out.hint, sizeof out.hint, "%s Browse     %s Random     COS. %u base",
                button(RECOMP_INPUT_BIND_X), button(RECOMP_INPUT_BIND_Y), group + 1);
        }
    } else if (p.peeking) {
        char header[RECOMP_OVERLAY_LINE_SIZE];
        formatHeaderTitle(p, header, sizeof header);
        std::snprintf(out.title, sizeof out.title, "%s   %s", header, currentName(p).c_str());
        if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else if (!p.hasSuits) std::snprintf(out.hint, sizeof out.hint, "%s/%s Group  %s List  %s Pick  %s Back",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_WHITE), button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B));
        else std::snprintf(out.hint, sizeof out.hint, "%s/%s Group  %s List  %s Pick  %s Back  %s Star  %s Fav",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_WHITE), button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B),
            button(RECOMP_INPUT_BIND_Y), button(RECOMP_INPUT_BIND_X));
    } else {
        formatHeaderTitle(p, out.title, sizeof out.title);
        std::snprintf(out.current, sizeof out.current, "%s", currentName(p).c_str());
        out.columns = static_cast<unsigned>(columns(slot));
        const int size = columns(slot) * RECOMP_SUIT_TILE_ROWS;
        const int page = p.position / size * size;
        out.highlight = static_cast<unsigned>(p.position - page);
        for (int i = page; i < static_cast<int>(p.matches.size()) && i < page + size; ++i) {
            const auto &item = p.items[p.matches[i]];
            auto &tile = out.tiles[out.tile_count++];
            tile.picture = pictureKey(p, item);
            std::snprintf(tile.label, sizeof tile.label, "%s%s", item.name.c_str(),
                item.favorite ? " *" : isWorn(p, item) ? " (on)" : "");
        }
        wantPictures(slot, page);
        if (p.typing) std::snprintf(out.hint, sizeof out.hint, "Enter   Finish search     Esc   Clear");
        else if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else if (!p.hasSuits) std::snprintf(out.hint, sizeof out.hint, "%s/%s Group  %s Pick  %s Back  %s Hide  F2 Find",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B), button(RECOMP_INPUT_BIND_WHITE));
        else std::snprintf(out.hint, sizeof out.hint, "%s/%s Group  %s Pick  %s Back  %s Star  %s Fav  %s Hide  F2 Find",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B), button(RECOMP_INPUT_BIND_Y),
            button(RECOMP_INPUT_BIND_X), button(RECOMP_INPUT_BIND_WHITE));
    }
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}
} // namespace costume_select
