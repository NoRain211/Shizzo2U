/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_select.h"

#include "costume_menu.h"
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
};

enum class Filter : int {
    All = 0,
    Doa2u,
    Doa1u,
    Doa3,
    Doa4,
    DoaxbvAll,
    DoaxbvKasumi,
    DoaxbvAyane,
    DoaxbvHitomi,
    DoaxbvTina,
    DoaxbvHelena,
    DoaxbvLeiFang,
    DoaxbvChristie,
    DoaxbvLisa,
    Count,
};

struct Item {
    ItemKind kind = ItemKind::Suit;
    int packIndex = -1;
    int origin = -1;
    uint8_t group = 0u, variant = 0u, rawId = 0u;
    OutfitSource source = OutfitSource::Unknown;
    std::string name;
    bool favorite = false;
};

struct Picker {
    int girl = -1;
    uint8_t character = 0xffu;
    uint32_t menu = 0u, record = 0u;
    uint8_t side = 0u, baseGroup = 0u, baseVariant = 0u;
    int activeItem = -1;
    int suitIndex = -1;
    int preferredItem = -1;
    int beforeBrowseSuit = -1;
    Filter filter = Filter::All;
    Filter beforeBrowseFilter = Filter::All;
    bool selected = false, browsing = false, peeking = false, favorites = false, typing = false;
    bool previewingCostume = false, entryFailed = false;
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
    case Filter::All: return "ALL";
    case Filter::Doa2u: return "DOA2U";
    case Filter::Doa1u: return "DOA1U";
    case Filter::Doa3: return "DOA3";
    case Filter::Doa4: return "DOA4";
    case Filter::DoaxbvAll: return "DOAXBV";
    case Filter::DoaxbvKasumi: return "DOAXBV Kasumi";
    case Filter::DoaxbvAyane: return "DOAXBV Ayane";
    case Filter::DoaxbvHitomi: return "DOAXBV Hitomi";
    case Filter::DoaxbvTina: return "DOAXBV Tina";
    case Filter::DoaxbvHelena: return "DOAXBV Helena";
    case Filter::DoaxbvLeiFang: return "DOAXBV Lei Fang";
    case Filter::DoaxbvChristie: return "DOAXBV Christie";
    case Filter::DoaxbvLisa: return "DOAXBV Lisa";
    default: return "ALL";
    }
}

int filterSuitOrigin(Filter f)
{
    const int idx = static_cast<int>(f) - static_cast<int>(Filter::DoaxbvKasumi);
    return (idx >= 0 && idx < RECOMP_SUIT_ORIGIN_COUNT) ? idx : -1;
}

bool isSuitOnlyFilter(Filter f)
{
    return static_cast<int>(f) >= static_cast<int>(Filter::DoaxbvAll);
}

const char *sourceTag(OutfitSource source)
{
    switch (source) {
    case OutfitSource::Doa2u: return "DOA2U";
    case OutfitSource::Doa1u: return "DOA1U";
    case OutfitSource::Doa3: return "DOA3";
    case OutfitSource::Doa4: return "DOA4";
    default: return nullptr;
    }
}

std::string displayLabel(const Item &item, Filter f)
{
    if (item.kind == ItemKind::Suit) return item.name;
    if (f == Filter::All) {
        if (const char *tag = sourceTag(item.source)) return std::string(tag) + "  " + item.name;
    }
    return item.name;
}

void syncPickerActive(unsigned team)
{
    bool any = false;
    for (unsigned s = team; s < RECOMP_COSTUME_BANKS; s += RECOMP_COSTUME_TEAMS)
        any |= pickers[s].selected;
    recomp_costume_menu_set_picker_active(team, any);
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
        !outfitProvider.preview(p.menu, p.record, p.baseGroup, p.baseVariant, false, false))
        return false;
    p.previewingCostume = false;
    return true;
}

bool matchesItem(const Picker &p, const Item &item)
{
    if (!p.browsing) {
        if (item.kind != ItemKind::Suit) return false;
        const int wantOrigin = filterSuitOrigin(p.filter);
        if (wantOrigin >= 0 && item.origin != wantOrigin) return false;
        return true;
    }
    switch (p.filter) {
    case Filter::All:
        break;
    case Filter::Doa2u:
        if (item.kind != ItemKind::Costume || item.source != OutfitSource::Doa2u) return false;
        break;
    case Filter::Doa1u:
        if (item.kind != ItemKind::Costume || item.source != OutfitSource::Doa1u) return false;
        break;
    case Filter::Doa3:
        if (item.kind != ItemKind::Costume || item.source != OutfitSource::Doa3) return false;
        break;
    case Filter::Doa4:
        if (item.kind != ItemKind::Costume || item.source != OutfitSource::Doa4) return false;
        break;
    case Filter::DoaxbvAll:
        if (item.kind != ItemKind::Suit) return false;
        break;
    default: {
        const int wantOrigin = filterSuitOrigin(p.filter);
        if (item.kind != ItemKind::Suit || item.origin != wantOrigin) return false;
        break;
    }
    }
    if (p.favorites && (item.kind != ItemKind::Suit || !item.favorite)) return false;
    if (!p.search.empty()) {
        const std::string label = displayLabel(item, p.filter);
        if (std::search(label.begin(), label.end(), p.search.begin(), p.search.end(),
                [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); })
            == label.end()) return false;
    }
    return true;
}

void filter(Picker &p)
{
    syncFavorites(p);
    p.matches.clear();
    p.position = 0;
    for (unsigned i = 0; i < p.items.size(); ++i) {
        const auto &item = p.items[i];
        if (!matchesItem(p, item)) continue;
        if (static_cast<int>(i) == p.activeItem) p.position = static_cast<int>(p.matches.size());
        p.matches.push_back(i);
    }
}

bool preview(unsigned slot, int offset, bool random, bool suitsOnly = false)
{
    auto &p = pickers[slot];
    int n = static_cast<int>(p.matches.size());
    if (!n) return false;
    int pos = (p.position + offset % n + n) % n;
    if (random && n > 1) {
        static std::mt19937 rng(std::random_device{}());
        pos = (p.position + std::uniform_int_distribution<int>(1, n - 1)(rng)) % n;
    }
    unsigned failures = 0;
    unsigned skipped = 0;
    while (!p.matches.empty()) {
        const unsigned itemIndex = p.matches[pos];
        const auto &item = p.items[itemIndex];
        if (suitsOnly && item.kind != ItemKind::Suit) {
            if (++skipped >= p.matches.size()) break;
            pos = offset < 0 ? (pos - 1 + n) % n : (pos + 1) % n;
            continue;
        }
        skipped = 0;
        if (item.kind == ItemKind::Suit) {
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
            if (outfitProvider.preview != nullptr &&
                outfitProvider.preview(p.menu, p.record, item.group, item.variant, true, false)) {
                recomp_costume_menu_select(slot % 2, p.girl, -1);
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
        if (suitsOnly && p.suitIndex < 0 && failures == 2) break;
        if (offset < 0) pos = (pos - 1 + n) % n;
        else if (pos >= n) pos = 0;
    }
    if (suitsOnly && p.suitIndex < 0) p.notice = "Check DOAXBV disc";
    else p.notice = p.filter != Filter::All && !isSuitOnlyFilter(p.filter)
        ? "Costume unavailable" : "Could not load suit";
    return false;
}

/* Rebuild Favorites membership from the shared state and follow it with the
   preview, so the highlighted row and the worn suit stay in step. Returns
   whether the selected suit changed. */
bool refreshFavorites(unsigned slot)
{
    auto &p = pickers[slot];
    if (!p.browsing || !p.favorites) return false;
    const int before = p.activeItem;
    filter(p);
    if (!p.matches.empty()) preview(slot, 0, false);
    return p.activeItem != before;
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
    const char *label = filterLabel(p.filter);
    const bool hasSearch = !p.search.empty() || p.typing;
    if (p.favorites) {
        if (p.filter == Filter::All || p.filter == Filter::DoaxbvAll) {
            std::snprintf(out, size, "Favorites   %s%s   %zu",
                p.search.c_str(), p.typing ? "_" : "", p.matches.size());
        } else if (hasSearch) {
            std::snprintf(out, size, "Fav: %s   %s%s   %zu",
                label, p.search.c_str(), p.typing ? "_" : "", p.matches.size());
        } else {
            std::snprintf(out, size, "Fav: %s   %zu", label, p.matches.size());
        }
        return;
    }
    if (hasSearch) {
        std::snprintf(out, size, "< %s >   %s%s   %zu",
            label, p.search.c_str(), p.typing ? "_" : "", p.matches.size());
    } else {
        std::snprintf(out, size, "< %s >   %zu", label, p.matches.size());
    }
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
        stopTyping(p);
        p = {};
    }
    for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) syncPickerActive(t);
    overlay = {};
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
    recomp_costume_menu_reset_selection();
}

bool available(uint8_t character)
{
    return recomp_costume_menu_enabled() && recomp_costume_menu_girl(character) >= 0;
}

bool active(unsigned slot) { return pickers[slot].selected; }

bool enter(unsigned slot, uint32_t menu, uint32_t record, uint8_t side,
    uint8_t baseGroup, uint8_t baseVariant)
{
    auto &p = pickers[slot];
    p.menu = menu;
    p.record = record;
    p.side = side;
    p.baseGroup = baseGroup;
    p.baseVariant = baseVariant;
    p.previewingCostume = false;
    p.activeItem = -1;
    p.suitIndex = -1;
    p.notice = nullptr;
    p.peeking = false;
    p.browsing = true;
    if (!p.entryFailed) {
        p.filter = Filter::All;
        p.favorites = false;
        p.search.clear();
        filter(p);
        if (p.preferredItem >= 0) {
            for (unsigned i = 0; i < p.matches.size(); ++i) {
                if (static_cast<int>(p.matches[i]) == p.preferredItem) {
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
    }
    syncPickerActive(slot % 2);
    return p.selected;
}

void leave(unsigned slot)
{
    auto &p = pickers[slot];
    (void)restoreBaseCostume(p);
    p.previewingCostume = false;
    recomp_costume_menu_select(slot % 2, p.girl, -1);
    p.selected = false;
    p.browsing = false;
    p.peeking = false;
    p.favorites = false;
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
    if (p.girl < 0) return;
    if (confirmed && p.selected && p.suitIndex >= 0) {
        recomp_costume_menu_select(team, p.girl, p.suitIndex);
        last[team][p.girl] = p.suitIndex + 1;
    } else {
        recomp_costume_menu_select(team, p.girl, confirmed ? -1 : RECOMP_COSTUME_UNSET);
    }
    stopTyping(p);
    p = {};
    syncPickerActive(team);
    overlay.suits[team] = {};
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}

void cancelConfirmed(unsigned slot, uint8_t character)
{
    if (slot >= RECOMP_COSTUME_BANKS) return;
    const int girl = recomp_costume_menu_girl(character);
    if (girl < 0) return;
    const unsigned team = slot % 2;
    recomp_costume_menu_select(team, girl, RECOMP_COSTUME_UNSET);
    if (pickers[slot].girl == girl) finish(slot, false);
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
bool input(unsigned slot, uint8_t character, uint32_t pad, uint32_t pressed,
    uint32_t menu, uint32_t record, uint8_t side)
{
    auto &p = pickers[slot];
    const int girl = recomp_costume_menu_girl(character);
    if (girl < 0) return false;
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

        const int remembered = last[slot % 2][girl] - 1;
        int firstSuit = -1;
        int preferred = -1;
        for (unsigned i = 0;; ++i) {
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
        p.preferredItem = preferred >= 0 ? preferred : firstSuit;
        filter(p);
        /* Opening the costume list starts on a stock row; clear any worn
           swimsuit (from a cancelled pick or Start In Favorite) so regular
           costumes preview cleanly until the player enters DOAXBV. */
        recomp_costume_menu_select(slot % 2, girl, -1);
    }
    p.menu = menu;
    p.record = record;
    p.side = side;

    if (!p.browsing && pad == recomp_input_host_keyboard_port())
        recomp_input_keyboard_poll_key(0x71u); // discard F2 taps from outside the browser
    if (!p.selected) return false;
    constexpr unsigned up = 0x10001, down = 0x20002, left = 0x40004, right = 0x80008;
    constexpr unsigned accept = 0x110, back = 0x220, x = 0x400, y = 0x800, peek = 0x1000;
    constexpr unsigned prevFilter = 0x4000, nextFilter = 0x8000;
    bool refreshed = false;
    if (p.browsing && p.favorites && syncFavorites(p)) refreshed = refreshFavorites(slot);
    if (p.typing) {
        const auto before = p.search;
        textInput(p);
        if (p.search != before || !p.typing) p.notice = nullptr;
        if (p.search != before) {
            filter(p);
            if (!p.matches.empty()) preview(slot, 0, false);
        }
        return true;
    }
    if (p.browsing) {
        // Keep the browser open when refresh changes the highlighted suit,
        // so the replacement needs its own Accept or Star press.
        if (refreshed) pressed &= ~(accept | y);
        if (pressed) p.notice = nullptr;
        if (pressed & back) {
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
            p.browsing = p.peeking = p.favorites = false;
            p.search.clear();
            p.filter = p.beforeBrowseFilter;
            filter(p);
            return true;
        }
        if ((pressed & accept) && !p.matches.empty()) {
            const unsigned itemIdx = p.matches[p.position];
            const auto &item = p.items[itemIdx];
            if (item.kind == ItemKind::Costume) {
                if ((!p.previewingCostume || p.activeItem != static_cast<int>(itemIdx)) &&
                    !preview(slot, 0, false)) {
                    return true;
                }
                recomp_costume_menu_select(slot % 2, p.girl, -1);
                p.selected = false;
                p.browsing = false;
                p.peeking = false;
                p.favorites = false;
                p.previewingCostume = false;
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
            p.browsing = p.peeking = p.favorites = false;
            p.search.clear();
            if (p.filter != Filter::All && !isSuitOnlyFilter(p.filter)) p.filter = Filter::All;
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
            const int count = static_cast<int>(Filter::Count);
            const int delta = (pressed & prevFilter) ? -1 : 1;
            p.filter = static_cast<Filter>((static_cast<int>(p.filter) + delta + count) % count);
            filter(p);
            if (!p.matches.empty()) preview(slot, 0, false);
        } else if (pressed & peek) {
            p.peeking = !p.peeking;
        } else if (pressed & x) {
            p.favorites = !p.favorites;
            filter(p);
            if (!p.matches.empty()) preview(slot, 0, false);
        } else if ((pressed & y) && !p.matches.empty()) {
            syncFavorites(p);
            const auto &item = p.items[p.matches[p.position]];
            if (item.kind != ItemKind::Suit) {
                p.notice = "Favorites are for DOAXBV suits";
            } else if (!recomp_costume_menu_star(item.packIndex)) {
                p.notice = "Could not save favorite";
            } else {
                filter(p);
                if (!p.matches.empty()) preview(slot, 0, false);
            }
        } else {
            const int delta = (pressed & up) ? -1 : (pressed & down) ? 1 :
                (pressed & left) ? -RECOMP_SUIT_ROWS : (pressed & right) ? RECOMP_SUIT_ROWS : 0;
            if (delta) preview(slot, delta, false);
        }
        return true;
    }
    if (pressed & x) {
        p.notice = nullptr;
        p.browsing = true;
        p.peeking = false;
        p.beforeBrowseSuit = p.suitIndex;
        p.beforeBrowseFilter = p.filter;
        filter(p);
    } else if (pressed & (left | right | y)) {
        p.notice = nullptr;
        preview(slot, (pressed & left) ? -1 : 1, (pressed & y) != 0);
    } else return false;
    return true;
}

void draw(unsigned slot, unsigned group)
{
    auto &p = pickers[slot];
    if (p.items.empty()) return;
    if (syncFavorites(p) && p.browsing && p.favorites) refreshFavorites(slot);
    auto &out = overlay.suits[slot % 2];
    out = {};
    out.visible = true;
    out.active = p.selected;
    out.browsing = p.browsing && !p.peeking;
    if (!p.selected) {
        std::snprintf(out.title, sizeof out.title, "%s", p.notice ? p.notice :
            (group == 0 ? "DOAXBV   Up from COS. 1" : "DOAXBV   After last costume"));
    } else if (!p.browsing) {
        const char *scope = filterSuitOrigin(p.filter) >= 0 ? filterLabel(p.filter) : "DOAXBV";
        if (p.matches.empty() || p.position < 0 || p.position >= static_cast<int>(p.matches.size())) {
            std::snprintf(out.title, sizeof out.title, "%s   No suits available", scope);
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        } else {
            const auto &item = p.items[p.matches[p.position]];
            std::snprintf(out.title, sizeof out.title, "%s   < %s%s >   %d/%zu", scope, item.name.c_str(),
                item.favorite ? " *" : "", p.position + 1, p.matches.size());
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
            else std::snprintf(out.hint, sizeof out.hint, "%s Browse     %s Random     COS. %u base",
                button(RECOMP_INPUT_BIND_X), button(RECOMP_INPUT_BIND_Y), group + 1);
        }
    } else if (p.peeking) {
        char scope[48];
        if (p.favorites) {
            if (p.filter == Filter::All || p.filter == Filter::DoaxbvAll) std::snprintf(scope, sizeof scope, "Favorites");
            else std::snprintf(scope, sizeof scope, "Fav: %s", filterLabel(p.filter));
        } else {
            std::snprintf(scope, sizeof scope, "%s", filterLabel(p.filter));
        }
        if (p.matches.empty() || p.position < 0 || p.position >= static_cast<int>(p.matches.size())) {
            std::snprintf(out.title, sizeof out.title, "< %s >   No matches", scope);
        } else {
            const auto &item = p.items[p.matches[p.position]];
            const std::string label = displayLabel(item, p.filter);
            std::snprintf(out.title, sizeof out.title, "< %s >   < %s%s >   %d/%zu", scope, label.c_str(),
                item.favorite ? " *" : "", p.position + 1, p.matches.size());
        }
        if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else std::snprintf(out.hint, sizeof out.hint, "%s/%s Filter  %s List  %s Pick  %s Back  %s %s  %s Star",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_WHITE), button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B),
            button(RECOMP_INPUT_BIND_X), p.favorites ? "All" : "Fav", button(RECOMP_INPUT_BIND_Y));
    } else {
        formatHeaderTitle(p, out.title, sizeof out.title);
        const int start = std::clamp(p.position - RECOMP_SUIT_ROWS / 2, 0,
            std::max(0, static_cast<int>(p.matches.size()) - RECOMP_SUIT_ROWS));
        out.highlight = p.position - start;
        for (int i = start; i < static_cast<int>(p.matches.size()) && out.row_count < RECOMP_SUIT_ROWS; ++i) {
            const auto &item = p.items[p.matches[i]];
            const std::string label = displayLabel(item, p.filter);
            std::snprintf(out.rows[out.row_count++], sizeof out.rows[0], "%3d   %s%s", i + 1,
                label.c_str(), item.favorite ? "  *" : "");
        }
        if (p.matches.empty()) {
            out.highlight = RECOMP_SUIT_ROWS;
            std::snprintf(out.rows[out.row_count++], sizeof out.rows[0], "No matches");
        }
        if (p.typing) std::snprintf(out.hint, sizeof out.hint, "Enter   Finish search     Esc   Clear");
        else if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else std::snprintf(out.hint, sizeof out.hint, "%s/%s Filter  %s Pick  %s Back  %s Hide  %s %s  %s Star  F2 Find",
            button(RECOMP_INPUT_BIND_LTRIG), button(RECOMP_INPUT_BIND_RTRIG),
            button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B), button(RECOMP_INPUT_BIND_WHITE),
            button(RECOMP_INPUT_BIND_X), p.favorites ? "All" : "Fav", button(RECOMP_INPUT_BIND_Y));
    }
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}
} // namespace costume_select
