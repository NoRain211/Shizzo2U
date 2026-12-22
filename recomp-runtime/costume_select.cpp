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

struct Item {
    int index;
    const char *name;
    bool favorite;
};

struct Picker {
    int girl = -1;
    int index = -1;
    bool selected = false, browsing = false, peeking = false, favorites = false, typing = false;
    int beforeBrowse = -1;
    std::string search;
    std::vector<Item> items;
    std::vector<unsigned> matches;
    int position = 0;
    const char *notice = nullptr;
};

Picker pickers[RECOMP_COSTUME_BANKS];
int last[RECOMP_COSTUME_TEAMS][RECOMP_COSTUME_GIRLS]; // pack index + 1, zero before first choice
RecompOverlayText overlay;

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
        int owner = -1;
        bool favorite = false;
        if (recomp_costume_menu_item(static_cast<unsigned>(item.index), &owner, &favorite) &&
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

void filter(Picker &p)
{
    syncFavorites(p);
    p.matches.clear();
    p.position = 0;
    for (unsigned i = 0; i < p.items.size(); ++i) {
        const auto &item = p.items[i];
        if (p.favorites && !item.favorite) continue;
        if (!p.search.empty()) {
            const std::string name(item.name);
            if (std::search(name.begin(), name.end(), p.search.begin(), p.search.end(),
                    [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); })
                == name.end()) continue;
        }
        if (item.index == p.index) p.position = static_cast<int>(p.matches.size());
        p.matches.push_back(i);
    }
}

bool preview(unsigned slot, int offset, bool random)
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
    while (!p.matches.empty()) {
        const int index = p.items[p.matches[pos]].index;
        if (index == p.index) {
            p.position = pos;
            if (failures) {
                p.notice = "Could not load suit";
                return false;
            }
            return true;
        }
        if (recomp_costume_menu_select(slot % 2, p.girl, index)) {
            p.index = index;
            p.position = pos;
            return true;
        }
        // A failed preview must not label the worn suit with another name; skip to the next match.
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
        if (p.index < 0 && failures == 2) break;
        if (offset < 0) pos = (pos - 1 + n) % n;
        else if (pos >= n) pos = 0;
    }
    p.notice = p.index < 0 ? "Check DOAXBV disc" : "Could not load suit";
    return false;
}

/* Rebuild Favorites membership from the shared state and follow it with the
   preview, so the highlighted row and the worn suit stay in step. Returns
   whether the selected suit changed. */
bool refreshFavorites(unsigned slot)
{
    auto &p = pickers[slot];
    if (!p.browsing || !p.favorites) return false;
    const int before = p.index;
    filter(p);
    if (!p.matches.empty()) preview(slot, 0, false);
    return p.index != before;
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

} // namespace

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

bool enter(unsigned slot)
{
    auto &p = pickers[slot];
    if (p.matches.empty()) return false;
    p.index = -1;
    p.notice = nullptr;
    p.peeking = false;
    p.selected = preview(slot, 0, false);
    p.browsing = p.selected;
    p.beforeBrowse = p.index;
    syncPickerActive(slot % 2);
    return p.selected;
}

void leave(unsigned slot)
{
    auto &p = pickers[slot];
    recomp_costume_menu_select(slot % 2, p.girl, -1);
    p.selected = false;
    p.browsing = false;
    p.peeking = false;
    p.favorites = false;
    p.notice = nullptr;
    p.search.clear();
    filter(p);
    syncPickerActive(slot % 2);
}

void finish(unsigned slot, bool confirmed)
{
    auto &p = pickers[slot];
    const unsigned team = slot % 2;
    if (p.girl < 0) return;
    if (confirmed && p.selected) {
        recomp_costume_menu_select(team, p.girl, p.index);
        last[team][p.girl] = p.index + 1;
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
bool input(unsigned slot, uint8_t character, uint32_t pad, uint32_t pressed)
{
    auto &p = pickers[slot];
    const int girl = recomp_costume_menu_girl(character);
    if (girl < 0) return false;
    if (p.girl != girl) {
        finish(slot, false);
        p.girl = girl;
        const int remembered = last[slot % 2][girl] - 1;
        int preferred = -1;
        for (unsigned i = 0;; ++i) {
            int owner;
            bool favorite;
            const char *name = recomp_costume_menu_item(i, &owner, &favorite);
            if (!name) break;
            if (owner != girl) continue;
            if (static_cast<int>(i) == remembered || (preferred < 0 && favorite))
                preferred = static_cast<int>(p.items.size());
            p.items.push_back({static_cast<int>(i), name, favorite});
        }
        filter(p);
        if (preferred >= 0) p.position = preferred;
        /* Opening the costume list starts on a stock row; clear any worn
           swimsuit (from a cancelled pick or Start In Favorite) so regular
           costumes preview cleanly until the player enters DOAXBV. */
        recomp_costume_menu_select(slot % 2, girl, -1);
    }
    if (!p.browsing && pad == recomp_input_host_keyboard_port())
        recomp_input_keyboard_poll_key(0x71u); // discard F2 taps from outside the browser
    if (!p.selected) return false;
    constexpr unsigned up = 0x10001, down = 0x20002, left = 0x40004, right = 0x80008;
    constexpr unsigned accept = 0x110, back = 0x220, x = 0x400, y = 0x800, peek = 0x1000;
    bool refreshed = false;
    if (p.browsing && p.favorites && syncFavorites(p)) refreshed = refreshFavorites(slot);
    if (p.typing) {
        const auto before = p.search;
        textInput(p);
        if (p.search != before || !p.typing) p.notice = nullptr;
        if (p.search != before) {
            filter(p);
            preview(slot, 0, false);
        }
        return true;
    }
    if (p.browsing) {
        // Keep the browser open when refresh changes the highlighted suit,
        // so the replacement needs its own Accept or Star press.
        if (refreshed) pressed &= ~(accept | y);
        if (pressed) p.notice = nullptr;
        if ((pressed & back) || ((pressed & accept) && !p.matches.empty())) {
            if ((pressed & back) && p.beforeBrowse != p.index) {
                if (!recomp_costume_menu_select(slot % 2, p.girl, p.beforeBrowse)) {
                    p.notice = "Could not restore previous suit";
                    return true;
                }
                p.index = p.beforeBrowse;
            }
            p.browsing = p.peeking = p.favorites = false;
            p.search.clear();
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
        } else if (pressed & peek) {
            p.peeking = !p.peeking;
        } else if (pressed & x) {
            p.favorites = !p.favorites;
            filter(p);
            preview(slot, 0, false);
        } else if ((pressed & y) && !p.matches.empty()) {
            syncFavorites(p);
            const auto &item = p.items[p.matches[p.position]];
            if (!recomp_costume_menu_star(item.index)) {
                p.notice = "Could not save favorite";
            } else {
                filter(p);
                preview(slot, 0, false);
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
        p.beforeBrowse = p.index;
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
        if (p.matches.empty() || p.position < 0 || p.position >= static_cast<int>(p.matches.size())) {
            std::snprintf(out.title, sizeof out.title, "DOAXBV   No suits available");
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        } else {
            const auto &item = p.items[p.matches[p.position]];
            std::snprintf(out.title, sizeof out.title, "DOAXBV   < %s%s >   %d/%zu", item.name,
                item.favorite ? " *" : "", p.position + 1, p.matches.size());
            if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
            else std::snprintf(out.hint, sizeof out.hint, "%s Browse     %s Random     COS. %u base",
                button(RECOMP_INPUT_BIND_X), button(RECOMP_INPUT_BIND_Y), group + 1);
        }
    } else if (p.peeking) {
        const char *scope = p.favorites ? "Favorites" : "DOAXBV";
        if (p.matches.empty() || p.position < 0 || p.position >= static_cast<int>(p.matches.size())) {
            std::snprintf(out.title, sizeof out.title, "%s   No matches", scope);
        } else {
            const auto &item = p.items[p.matches[p.position]];
            std::snprintf(out.title, sizeof out.title, "%s   < %s%s >   %d/%zu", scope, item.name,
                item.favorite ? " *" : "", p.position + 1, p.matches.size());
        }
        if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else std::snprintf(out.hint, sizeof out.hint, "%s List   %s Pick   %s Back   %s %s   %s Star",
            button(RECOMP_INPUT_BIND_WHITE), button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B),
            button(RECOMP_INPUT_BIND_X), p.favorites ? "All" : "Favorites", button(RECOMP_INPUT_BIND_Y));
    } else {
        std::snprintf(out.title, sizeof out.title, "%s   %s%s   %zu",
            p.favorites ? "Favorites" : "DOAXBV", p.search.c_str(), p.typing ? "_" : "", p.matches.size());
        const int start = std::clamp(p.position - RECOMP_SUIT_ROWS / 2, 0,
            std::max(0, static_cast<int>(p.matches.size()) - RECOMP_SUIT_ROWS));
        out.highlight = p.position - start;
        for (int i = start; i < static_cast<int>(p.matches.size()) && out.row_count < RECOMP_SUIT_ROWS; ++i) {
            const auto &item = p.items[p.matches[i]];
            std::snprintf(out.rows[out.row_count++], sizeof out.rows[0], "%3d   %s%s", i + 1,
                item.name, item.favorite ? "  *" : "");
        }
        if (p.matches.empty()) {
            out.highlight = RECOMP_SUIT_ROWS;
            std::snprintf(out.rows[out.row_count++], sizeof out.rows[0], "No matches");
        }
        if (p.typing) std::snprintf(out.hint, sizeof out.hint, "Enter   Finish search     Esc   Clear");
        else if (p.notice) std::snprintf(out.hint, sizeof out.hint, "%s", p.notice);
        else std::snprintf(out.hint, sizeof out.hint, "%s Pick   %s Back   %s Hide   %s %s   %s Star   F2 Find",
            button(RECOMP_INPUT_BIND_A), button(RECOMP_INPUT_BIND_B), button(RECOMP_INPUT_BIND_WHITE),
            button(RECOMP_INPUT_BIND_X), p.favorites ? "All" : "Favorites", button(RECOMP_INPUT_BIND_Y));
    }
    recomp_overlay_publish(RECOMP_OVERLAY_COSTUME_SELECT, &overlay);
}
} // namespace costume_select
