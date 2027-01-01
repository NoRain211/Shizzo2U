/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV suit catalog, favorites persistence, pad/keyboard menu, and overlay. */
#include "costume_menu.h"

#include "costume_inject.h"
#include "costume_teams.h"
#include "free_camera_adapter.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"
#include "overlay_text.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <SDL3/SDL.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PADS = 4, GIRLS = 7 };

/* Pack girl names; indices match costume_teams and favorites file names. */
static const char *const girls[GIRLS] = {
    "christie", "hitomi", "tina", "kasumi", "helena", "leifang", "ayane"
};

static struct {
    bool configured, enabled, keep_head;
    RecompSuitPack *pack;
    RecompSuitDisc *disc; /* NULL without a DOAXBV disc: pack then has only DOAX2 suits */
    uint32_t count;
    int8_t *girl;
    bool *fav;
    bool *failed;
    RecompCostumeCache cache;
    RecompCostumeAsset *worn[RECOMP_COSTUME_FIGHTERS];
    int choice[RECOMP_COSTUME_FIGHTERS];
    int selected[RECOMP_COSTUME_TEAMS][GIRLS];
    int pending[RECOMP_COSTUME_FIGHTERS];
    uint64_t pending_ms[RECOMP_COSTUME_FIGHTERS];
    uint32_t key_present;
    uint64_t overlay_until;
    uint64_t favorite_save_failed_until;
    bool fav_only[RECOMP_COSTUME_TEAMS];
    char favorites_path[1024];
    int opacity[RECOMP_COSTUME_TEAMS];
    bool modifier_held;
    bool picker_active[RECOMP_COSTUME_TEAMS];
    int editable;
} menu = {.editable = -1};

static RecompCostumeTeams teams;
static struct { bool lb, rb, lt, rt, x, y, b, l3, r3, open, connected; } pad_state[PADS];

bool recomp_costume_menu_open_source(RecompSuitPack **pack, RecompSuitDisc **disc)
{
    const char *recipes = getenv("RECOMP_COSTUME_PACK"), *dir = getenv("RECOMP_DOAXBV_DISC");
    const char *doax2 = getenv("RECOMP_DOAX2_PACK");
    *disc = dir && *dir ? recomp_suit_disc_open(dir) : NULL;
    *pack = *disc && recipes && *recipes ? recomp_suit_pack_open(recipes) : NULL;
    if (!*pack) {
        recomp_suit_disc_close(*disc);
        *disc = NULL;
    }
    if (doax2 && *doax2) {
        if (!*pack) *pack = recomp_suit_pack_open(doax2);
        else recomp_suit_pack_append(*pack, doax2);
    }
    return *pack != NULL;
}

static const char *suit_label(int index)
{
    if (index < 0 || !menu.pack || (uint32_t)index >= menu.count) return "stock";
    return recomp_suit_pack_suit(menu.pack, (uint32_t)index)->name;
}

int recomp_costume_menu_girl(uint8_t ch)
{
    switch (ch) {
    case 0x01u: return 2; /* Tina */
    case 0x05u: return 3; /* Kasumi */
    case 0x07u: return 4; /* Helena */
    case 0x0cu: return 5; /* Lei Fang */
    case 0x0du: return 6; /* Ayane */
    case 0x0eu:           /* Hitomi (costume-install alias) */
    case 0x15u: return 1; /* Hitomi */
    case 0x14u: return 0; /* Christie */
    default: return -1;
    }
}

const char *recomp_costume_menu_item(unsigned index, int *girl, bool *favorite)
{
    if (index >= menu.count) return NULL;
    *girl = menu.girl[index];
    *favorite = menu.fav[index];
    return suit_label((int)index);
}

int recomp_costume_menu_item_origin(unsigned index)
{
    if (!menu.pack || index >= menu.count) return -1;
    return recomp_suit_origin(recomp_suit_pack_suit(menu.pack, index)->suit);
}

static RecompCostumeAsset *pool_get(int index)
{
    return recomp_costume_cache_get(&menu.cache, menu.pack, menu.disc, index,
        menu.failed, menu.worn, RECOMP_COSTUME_FIGHTERS);
}

static int bank_girl(unsigned bank)
{
    const int g = teams.bank_girl[bank];
    return g >= 0 ? g : teams.team_girl[bank % RECOMP_COSTUME_TEAMS];
}

static unsigned active_bank(unsigned team)
{
    const int g = teams.team_girl[team];
    if (g >= 0) {
        if (teams.bank_girl[team] == g) return team;
        if (teams.bank_girl[team + RECOMP_COSTUME_TEAMS] == g) return team + RECOMP_COSTUME_TEAMS;
    }
    return team;
}

/* The team a team's keys edit; RECOMP_COSTUME_TEAMS for none. */
static unsigned edited(unsigned team)
{
    return menu.editable < 0 ? team : (unsigned)menu.editable;
}

static void choose_bank(unsigned bank, int index)
{
    const unsigned team = bank % RECOMP_COSTUME_TEAMS;
    const int g = bank_girl(bank);
    RecompCostumeAsset *a = index >= 0 ? pool_get(index) : NULL;
    if (index >= 0 && !a) {
        /* Preserve the previously worn suit when a non-stock suit fails to load. */
        menu.pending[bank] = menu.choice[bank];
        fprintf(stderr, "recomp costume inject: P%u%s kept %s (%s failed to load)\n",
            team + 1u, bank < RECOMP_COSTUME_TEAMS ? "" : " partner",
            suit_label(menu.choice[bank]), suit_label(index));
        return;
    }
    menu.choice[bank] = menu.pending[bank] = index;
    if (g >= 0) {
        teams.choice[team][g] = index;
        if (!menu.picker_active[team]) menu.selected[team][g] = index;
    }
    for (unsigned f = team; f < RECOMP_COSTUME_FIGHTERS; f += RECOMP_COSTUME_TEAMS)
        if (f == bank || (g >= 0 && teams.bank_girl[f] == g)) {
            menu.worn[f] = a;
            menu.choice[f] = menu.pending[f] = index;
        }
    fprintf(stderr, "recomp costume inject: P%u%s -> %s\n",
        team + 1u, bank < RECOMP_COSTUME_TEAMS ? "" : " partner", suit_label(index));
}

static void scroll_bank(unsigned bank, int steps, uint64_t now)
{
    if (!steps) return;
    const unsigned team = bank % RECOMP_COSTUME_TEAMS;
    const int g = bank_girl(bank);
    if (g < 0) return;
    int total = 1, at = 0;
    for (uint32_t i = 0; i < menu.count; ++i)
        if (menu.girl[i] == g && (!menu.fav_only[team] || menu.fav[i])) {
            if ((int)i == menu.pending[bank]) at = total;
            ++total;
        }
    if (total == 1) { menu.overlay_until = now + 2000u; return; }
    const int target = ((at + steps) % total + total) % total;
    int pick = -1;
    if (target > 0) {
        int seen = 0;
        for (uint32_t i = 0; i < menu.count; ++i)
            if (menu.girl[i] == g && (!menu.fav_only[team] || menu.fav[i]) && ++seen == target) {
                pick = (int)i;
                break;
            }
    }
    menu.pending[bank] = pick;
    menu.pending_ms[bank] = now;
    menu.overlay_until = now + 2000u;
}

static void scroll_team(unsigned team, int steps, uint64_t now)
{
    const unsigned t = edited(team);
    if (t < RECOMP_COSTUME_TEAMS && !menu.picker_active[t]) scroll_bank(active_bank(t), steps, now);
}

static bool is_favorite(uint32_t i, const char *name, int id)
{
    return menu.girl[i] >= 0 && (int)recomp_suit_pack_suit(menu.pack, i)->suit == id &&
        strcmp(girls[menu.girl[i]], name) == 0;
}

/* Keeps the stars of suits whose disc or pack is not here now. */
static bool favorites_save_others(FILE *f)
{
    FILE *old = fopen(menu.favorites_path, "r");
    if (!old) return errno == ENOENT;
    char name[32];
    int id;
    bool ok = true;
    while (ok && fscanf(old, "%31s %d", name, &id) == 2) {
        bool here = false;
        for (uint32_t i = 0; i < menu.count && !here; ++i) here = is_favorite(i, name, id);
        if (!here) ok = fprintf(f, "%s %d\n", name, id) > 0;
    }
    if (ferror(old)) ok = false;
    fclose(old);
    return ok;
}

static bool favorites_save(void)
{
    if (!menu.favorites_path[0]) return false;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", menu.favorites_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = favorites_save_others(f);
    for (uint32_t i = 0; i < menu.count && ok; ++i)
        if (menu.fav[i] && menu.girl[i] >= 0)
            ok = fprintf(f, "%s %u\n", girls[menu.girl[i]], recomp_suit_pack_suit(menu.pack, i)->suit) > 0;
    if (ferror(f)) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        remove(tmp);
        return false;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp, menu.favorites_path, MOVEFILE_REPLACE_EXISTING)) {
        remove(tmp);
        return false;
    }
#else
    if (rename(tmp, menu.favorites_path) != 0) {
        remove(tmp);
        return false;
    }
#endif
    return true;
}

static void favorites_load(void)
{
    const char *named = getenv("RECOMP_COSTUME_FAVORITES"), *pack = getenv("RECOMP_COSTUME_PACK");
    if (!pack || !*pack) pack = getenv("RECOMP_DOAX2_PACK");
    if (named && *named) {
        snprintf(menu.favorites_path, sizeof menu.favorites_path, "%s", named);
    } else if (pack && *pack) {
        const char *slash = strrchr(pack, '/'), *bslash = strrchr(pack, '\\');
        if (bslash > slash) slash = bslash;
        snprintf(menu.favorites_path, sizeof menu.favorites_path, "%.*ssuit-favorites.txt",
            slash ? (int)(slash - pack + 1) : 0, pack);
    }
    FILE *f = menu.favorites_path[0] ? fopen(menu.favorites_path, "r") : NULL;
    if (!f) return;
    char name[32];
    int id;
    while (fscanf(f, "%31s %d", name, &id) == 2)
        for (uint32_t i = 0; i < menu.count; ++i)
            if (is_favorite(i, name, id)) menu.fav[i] = true;
    fclose(f);
}

static bool favorites_toggle(int index, bool keep_on_failure)
{
    if (index < 0 || (uint32_t)index >= menu.count || menu.girl[index] < 0) return false;
    menu.fav[index] = !menu.fav[index];
    if (favorites_save()) return true;
    fprintf(stderr, "recomp costume inject: failed to save favorites to %s\n",
        menu.favorites_path[0] ? menu.favorites_path : "(unset)");
    if (!keep_on_failure) menu.fav[index] = !menu.fav[index];
    return false;
}

bool recomp_costume_menu_star(int index)
{
    return favorites_toggle(index, false);
}

bool recomp_costume_menu_star_session(int index)
{
    return favorites_toggle(index, true);
}

static void toggle_favorite(unsigned team, uint64_t now)
{
    if (team >= RECOMP_COSTUME_TEAMS) return;
    const int i = menu.choice[active_bank(team)];
    menu.overlay_until = now + 2000u;
    if (i < 0 || menu.girl[i] < 0) return;
    const bool saved = recomp_costume_menu_star_session(i);
    menu.favorite_save_failed_until = saved ? 0u : now + 2000u;
    fprintf(stderr, "recomp costume inject: P%u %s %s%s\n", team + 1u, suit_label(i),
        menu.fav[i] ? "is a favorite" : "is no longer a favorite",
        saved ? "" : " (not saved)");
}

static void toggle_favorites_only(uint64_t now)
{
    if (menu.editable == RECOMP_COSTUME_TEAMS) return;
    menu.fav_only[0] = menu.fav_only[1] = !menu.fav_only[0];
    menu.overlay_until = now + 2000u;
}

static int first_favorite(int g)
{
    for (uint32_t i = 0; i < menu.count; ++i) if (menu.girl[i] == g && menu.fav[i]) return (int)i;
    return -1;
}

static int start_suit_for_girl(int g)
{
    const char *spec = getenv("RECOMP_COSTUME_START_SUIT");
    if (!spec || !*spec) return -1;
    char *end = NULL;
    const long nth = strtol(spec, &end, 10);
    if (end && *end == '\0' && nth >= 0) {
        long seen = 0;
        for (uint32_t i = 0; i < menu.count; ++i)
            if (menu.girl[i] == g && seen++ == nth) return (int)i;
        return -1;
    }
    for (uint32_t i = 0; i < menu.count; ++i)
        if (menu.girl[i] == g && strstr(suit_label((int)i), spec)) return (int)i;
    return -1;
}

typedef struct { bool down; uint64_t since, last; } Hold;
static int held_steps(Hold *h, bool down, uint64_t now)
{
    if (!down) { h->down = false; return 0; }
    if (!h->down) { h->down = true; h->since = h->last = now; return 1; }
    const uint64_t held = now - h->since;
    if (held < 350u || now - h->last < 60u) return 0;
    h->last = now;
    return held > 3500u ? 10 : held > 1500u ? 3 : 1;
}

static bool pad_hook(uint32_t port, const RecompInputGamepad *g)
{
    if (port >= PADS) return false;
    if (!g) {
        memset(&pad_state[port], 0, sizeof pad_state[port]);
        return false;
    }
    const bool connected = recomp_input_host_pad_connected(port);
    if (pad_state[port].connected && !connected) {
        memset(&pad_state[port], 0, sizeof pad_state[port]);
        return false;
    }
    pad_state[port].connected = connected;
    pad_state[port].lb = g->analog_buttons[RECOMP_INPUT_ANALOG_WHITE] != 0u;
    pad_state[port].rb = g->analog_buttons[RECOMP_INPUT_ANALOG_BLACK] != 0u;
    pad_state[port].lt = g->analog_buttons[RECOMP_INPUT_ANALOG_LTRIG] > 0x80u;
    pad_state[port].rt = g->analog_buttons[RECOMP_INPUT_ANALOG_RTRIG] > 0x80u;
    pad_state[port].x = g->analog_buttons[RECOMP_INPUT_ANALOG_X] != 0u;
    pad_state[port].y = g->analog_buttons[RECOMP_INPUT_ANALOG_Y] != 0u;
    pad_state[port].b = g->analog_buttons[RECOMP_INPUT_ANALOG_B] != 0u;
    const bool l3 = (g->buttons & 0x0040u) != 0;
    if (l3 && !pad_state[port].l3 && (pad_state[port].open || !recomp_free_camera_active()))
        pad_state[port].open = !pad_state[port].open;
    pad_state[port].l3 = l3;
    pad_state[port].r3 = (g->buttons & 0x0080u) != 0;
    return pad_state[port].open;
}

static void adjust_opacity(unsigned team, int steps)
{
    for (; steps > 0; --steps) menu.opacity[team] = menu.opacity[team] > 0 ? menu.opacity[team] - 25 : 100;
}

static void suit_line_bank(unsigned bank, char *line, size_t size)
{
    const unsigned team = bank % RECOMP_COSTUME_TEAMS;
    const int i = menu.pending[bank], g = bank_girl(bank);
    const bool is_pending = menu.pending[bank] != menu.choice[bank];
    const bool fav_only = menu.fav_only[team] && edited(team) == team;
    const char *tag = bank >= RECOMP_COSTUME_TEAMS && teams.bank_girl[bank] >= 0 &&
        teams.bank_girl[bank] != teams.team_girl[team] ? "b" : "";
    int pos = 0, total = 0;
    bool any = false;
    for (uint32_t k = 0; k < menu.count; ++k) {
        if (g < 0 || menu.girl[k] != g) continue;
        any = true;
        if (fav_only && !menu.fav[k]) continue;
        ++total;
        if ((int)k == i) pos = total;
    }
    const char *mode = fav_only ? " fav" : "";
    const char *pend = is_pending ? " ..." : "";
    if (!any) snprintf(line, size, "P%u%s  no suits for this fighter", team + 1u, tag);
    else if (!total) snprintf(line, size, "P%u%s%s  no favorites yet (X / B in the L3 menu)", team + 1u, tag, mode);
    else if (i < 0) snprintf(line, size, "P%u%s%s  stock%s", team + 1u, tag, mode, pend);
    else snprintf(line, size, "P%u%s%s  %d / %d  %s%s%s", team + 1u, tag, mode, pos, total, suit_label(i),
        menu.fav[i] ? "  *" : "", pend);
}

bool recomp_costume_menu_enabled(void)
{
    if (!menu.configured) {
        menu.configured = true;
        const char *suit = getenv("RECOMP_COSTUME_SUIT");
        menu.keep_head = !(suit && *suit == '0');
        const bool opened = recomp_costume_menu_open_source(&menu.pack, &menu.disc);
        const char *dir = getenv("RECOMP_DOAXBV_DISC");
        fprintf(stderr, "recomp costume inject: DOAXBV disc %s%s\n",
            dir ? dir : "(RECOMP_DOAXBV_DISC unset)", menu.disc ? "" : " not usable");
        if (opened) {
            menu.count = recomp_suit_pack_suit_count(menu.pack);
            menu.girl = malloc(menu.count ? menu.count : 1u);
            menu.fav = calloc(menu.count ? menu.count : 1u, sizeof *menu.fav);
            menu.failed = calloc(menu.count ? menu.count : 1u, sizeof *menu.failed);
            if (!menu.girl || !menu.fav || !menu.failed) {
                menu.count = 0u;
            } else {
                for (uint32_t i = 0; i < menu.count; ++i) {
                    const RecompSuitPackSuit *su = recomp_suit_pack_suit(menu.pack, i);
                    const RecompSuitPackGirl *gi = recomp_suit_pack_girl(menu.pack, su->girl);
                    menu.girl[i] = -1;
                    for (int g = 0; g < GIRLS; ++g)
                        if (strcmp(girls[g], gi->name) == 0) { menu.girl[i] = (int8_t)g; break; }
                }
            }
        }
        recomp_costume_teams_init(&teams);
        for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t)
            for (unsigned g = 0; g < GIRLS; ++g) menu.selected[t][g] = RECOMP_COSTUME_UNSET;
        for (unsigned b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b) menu.choice[b] = menu.pending[b] = -1;
        favorites_load();
        const char *opacity = getenv("RECOMP_COSTUME_OPACITY");
        menu.opacity[0] = menu.opacity[1] =
            opacity ? (atoi(opacity) < 0 ? 0 : atoi(opacity) > 100 ? 100 : atoi(opacity) / 25 * 25) : 100;
        const char *fav_only = getenv("RECOMP_COSTUME_FAVORITES_ONLY");
        if (fav_only && *fav_only == '1') menu.fav_only[0] = menu.fav_only[1] = true;
        menu.enabled = menu.count > 0u;
        if (menu.enabled) {
            recomp_input_host_set_combo_hook(pad_hook);
            fprintf(stderr, "recomp costume inject: %u suits available; 1 / 2 (Shift back), L3 menu\n",
                menu.count);
        }
    }
    return menu.enabled;
}

bool recomp_costume_menu_keep_head(void) { return menu.keep_head; }
int recomp_costume_menu_opacity(unsigned team) { return menu.opacity[team % RECOMP_COSTUME_TEAMS]; }
bool recomp_costume_inject_enabled(void) { return recomp_costume_menu_enabled(); }

bool recomp_costume_inject_menu_open(void)
{
    for (unsigned port = 0; port < PADS; ++port)
        if (pad_state[port].open) return true;
    return false;
}

void recomp_costume_inject_browse(unsigned bank, int steps)
{
    if (!steps || !recomp_costume_menu_enabled()) return;
    scroll_bank(bank % RECOMP_COSTUME_FIGHTERS, steps, SDL_GetTicks());
}

bool recomp_costume_inject_describe(unsigned bank, char *line, size_t size)
{
    if (!recomp_costume_menu_enabled() || size == 0u) return false;
    suit_line_bank(bank % RECOMP_COSTUME_FIGHTERS, line, size);
    return true;
}

bool recomp_costume_inject_pending(unsigned bank)
{
    if (!recomp_costume_menu_enabled()) return false;
    const unsigned b = bank % RECOMP_COSTUME_FIGHTERS;
    return menu.pending[b] != menu.choice[b];
}

void recomp_costume_menu_poll(uint32_t present)
{
    if (menu.key_present == present) return;
    menu.key_present = present;
    const uint64_t now = SDL_GetTicks();
    static const char *cycle_at, *fav_at;
    static bool hooks_read;
    static uint32_t fav_fired;
    if (!hooks_read) {
        hooks_read = true;
        cycle_at = getenv("RECOMP_COSTUME_CYCLE_AT");
        fav_at = getenv("RECOMP_COSTUME_FAVORITE_AT");
    }
    for (const char *c = cycle_at; c && *c;) {
        char *end;
        const unsigned long at = strtoul(c, &end, 10);
        if (end == c) break;
        if (at == present && edited(0) < RECOMP_COSTUME_TEAMS) {
            const unsigned b = active_bank(edited(0));
            scroll_bank(b, 1, now);
            choose_bank(b, menu.pending[b]);
        }
        c = *end == ',' ? end + 1 : end;
    }
    unsigned fav_n = 0;
    for (const char *c = fav_at; c && *c && fav_n < 32u; ++fav_n) {
        char *end;
        const unsigned long at = strtoul(c, &end, 10);
        if (end == c) break;
        if (at <= present && !(fav_fired & (1u << fav_n))) {
            fav_fired |= 1u << fav_n;
            toggle_favorite(edited(0), now);
        }
        c = *end == ',' ? end + 1 : end;
    }
#define KEY(name) recomp_input_host_key(RECOMP_INPUT_HOST_KEY_##name)
    static Hold keys_hold[RECOMP_COSTUME_TEAMS];
    static bool f_down, g_down;
    const bool shift = KEY(SHIFT);
    const bool cycle[RECOMP_COSTUME_TEAMS] = {KEY(1) || KEY(F5), KEY(2) || KEY(F6)};
    for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) {
        const int steps = (shift ? -1 : 1) * held_steps(&keys_hold[t], cycle[t], now);
        scroll_team(t, steps, now);
    }
    const bool f_key = KEY(F), g_key = KEY(G);
    if (f_key && !f_down) toggle_favorite(edited(shift ? 1u : 0u), now);
    if (g_key && !g_down) toggle_favorites_only(now);
    f_down = f_key;
    g_down = g_key;
#undef KEY
    static Hold suit_hold[PADS][4], opacity_hold[PADS][2];
    static bool star_down[PADS][RECOMP_COSTUME_TEAMS], y_down[PADS];
    menu.modifier_held = false;
    for (unsigned port = 0; port < PADS; ++port) {
        const bool held = pad_state[port].open, both = held && pad_state[port].r3;
        menu.modifier_held |= held;
        const bool all_held = both && pad_state[port].lt && pad_state[port].rt;
        adjust_opacity(0, held_steps(&opacity_hold[port][0], all_held && pad_state[port].lb, now));
        adjust_opacity(1, held_steps(&opacity_hold[port][1], all_held && pad_state[port].rb, now));
        const bool on = held && !both;
        const int p0 = held_steps(&suit_hold[port][0], on && pad_state[port].lb, now) -
            held_steps(&suit_hold[port][1], on && pad_state[port].lt, now);
        const int p1 = held_steps(&suit_hold[port][2], on && pad_state[port].rb, now) -
            held_steps(&suit_hold[port][3], on && pad_state[port].rt, now);
        scroll_team(0, p0, now);
        scroll_team(1, p1, now);
        for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) {
            const bool press = on && (t == 0u ? pad_state[port].x : pad_state[port].b);
            if (press && !star_down[port][t]) toggle_favorite(edited(t), now);
            star_down[port][t] = press;
        }
        const bool y = on && pad_state[port].y;
        if (y && !y_down[port]) toggle_favorites_only(now);
        y_down[port] = y;
    }
    for (unsigned b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b)
        if (!menu.picker_active[b % RECOMP_COSTUME_TEAMS] &&
            menu.pending[b] != menu.choice[b] && now - menu.pending_ms[b] >= 150u)
            choose_bank(b, menu.pending[b]);
    static bool shown;
    if (recomp_free_camera_active() && !menu.modifier_held) { shown = false; return; }
    const bool want_overlay = now < menu.overlay_until || menu.modifier_held;
    if (!want_overlay && !shown) return;
    RecompOverlayText text;
    recomp_overlay_clear(&text);
    if (want_overlay) {
        recomp_overlay_set_title(&text, menu.modifier_held ? "Swimsuits (L3 closes)" : "Swimsuit");
        for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) {
            char line[RECOMP_OVERLAY_LINE_SIZE];
            suit_line_bank(active_bank(t), line, sizeof line);
            recomp_overlay_add_line(&text, "%s", line);
        }
        if (now < menu.favorite_save_failed_until)
            recomp_overlay_add_line(&text, "Could not save favorites");
        if (menu.modifier_held)
            recomp_overlay_set_hint(&text, menu.editable == RECOMP_COSTUME_TEAMS ? "Only the fighters pick their swimsuits" :
                menu.editable >= 0 ?
                "LB / LT suit    X favorite\n"
                "Y:  favorites only / all suits\n"
                "Keys:  1 suit (Shift back)   F favorite   G favorites only" :
                "P1:  LB / LT suit    X favorite\n"
                "P2:  RB / RT suit    B favorite\n"
                "Y:  favorites only / all suits\n"
                "Keys:  1 / 2 suit (Shift back)   F favorite   G favorites only");
        recomp_overlay_publish(RECOMP_OVERLAY_FREE_CAMERA, &text);
        shown = true;
    } else if (shown) {
        recomp_overlay_publish(RECOMP_OVERLAY_FREE_CAMERA, &text);
        shown = false;
    }
}

/* A selection can precede the model load by many frames. Keep it across
   bank changes and invalidate an already drawn preview, even for stock. */
static void set_choice(unsigned team, int girl, int index)
{
    menu.selected[team][girl] = teams.choice[team][girl] = index;
    for (unsigned f = team; f < RECOMP_COSTUME_FIGHTERS; f += RECOMP_COSTUME_TEAMS) {
        if (teams.bank_girl[f] != girl) continue;
        teams.bank_girl[f] = -1;
        menu.worn[f] = NULL;
        menu.choice[f] = menu.pending[f] = -1;
    }
}

bool recomp_costume_menu_select(unsigned team, int girl, int index)
{
    if (team >= RECOMP_COSTUME_TEAMS || girl < 0 || girl >= GIRLS || index < RECOMP_COSTUME_UNSET)
        return false;
    if (index >= 0 && ((uint32_t)index >= menu.count || menu.girl[index] != girl || !pool_get(index)))
        return false;
    set_choice(team, girl, index);
    return true;
}

void recomp_costume_menu_set_editable(int team)
{
    menu.editable = team;
    memcpy(menu.pending, menu.choice, sizeof menu.pending); /* the fighter there may now be another player's */
}

void recomp_costume_menu_get_suits(unsigned team, int16_t suits[RECOMP_COSTUME_GIRLS])
{
    for (int g = 0; g < GIRLS; ++g) {
        const int at = teams.choice[team][g] != RECOMP_COSTUME_UNSET ? teams.choice[team][g] : menu.selected[team][g];
        suits[g] = (int16_t)(at < 0 ? at : (int)recomp_suit_pack_suit(menu.pack, (uint32_t)at)->suit);
    }
}

void recomp_costume_menu_wear_suits(unsigned team, const int16_t suits[RECOMP_COSTUME_GIRLS])
{
    for (int g = 0; g < GIRLS; ++g) {
        int index = suits[g] == RECOMP_COSTUME_UNSET ? RECOMP_COSTUME_UNSET : -1;
        for (uint32_t i = 0; suits[g] > 0 && index < 0 && i < menu.count; ++i)
            if (menu.girl[i] == g && recomp_suit_pack_suit(menu.pack, i)->suit == (uint32_t)suits[g]) index = (int)i;
        if (menu.selected[team][g] != index) set_choice(team, g, index);
    }
}

void recomp_costume_menu_set_picker_active(unsigned team, bool active)
{
    if (team < RECOMP_COSTUME_TEAMS) menu.picker_active[team] = active;
}

void recomp_costume_menu_reset_selection(void)
{
    if (!menu.enabled) return;
    for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t)
        for (int g = 0; g < GIRLS; ++g)
            if (menu.selected[t][g] != RECOMP_COSTUME_UNSET || teams.choice[t][g] != RECOMP_COSTUME_UNSET)
                recomp_costume_menu_select(t, g, RECOMP_COSTUME_UNSET);
}

RecompCostumeAsset *recomp_costume_menu_fighter_asset(unsigned f, unsigned slot,
    uint8_t ch, int girl, bool is_head, uint32_t present)
{
    const unsigned team = f % RECOMP_COSTUME_TEAMS;
    if (recomp_costume_teams_note(&teams, f, girl, -1, is_head, present)) {
        if (menu.selected[team][girl] != RECOMP_COSTUME_UNSET)
            teams.choice[team][girl] = menu.selected[team][girl];
        if (teams.choice[team][girl] == RECOMP_COSTUME_UNSET) {
            static int start_fav = -1;
            if (start_fav < 0) {
                const char *t = getenv("RECOMP_COSTUME_START_FAVORITE");
                start_fav = t && *t == '1';
            }
            int pick = start_suit_for_girl(girl);
            if (pick < 0 && start_fav) pick = first_favorite(girl);
            teams.choice[team][girl] = pick;
        }
        int pick = teams.choice[team][girl];
        RecompCostumeAsset *a = pick >= 0 ? pool_get(pick) : NULL;
        if (pick >= 0 && !a) pick = teams.choice[team][girl] = -1;
        menu.worn[f] = a;
        menu.choice[f] = menu.pending[f] = pick;
        fprintf(stderr, "recomp costume inject: P%u%s (slot %u char 0x%02x) is %s in %s\n",
            team + 1u, f < RECOMP_COSTUME_TEAMS ? "" : " partner", slot, ch, girls[girl],
            suit_label(pick));
    }
    if (girl >= 0 && teams.choice[team][girl] != RECOMP_COSTUME_UNSET &&
        menu.choice[f] != teams.choice[team][girl])
        menu.choice[f] = menu.pending[f] = teams.choice[team][girl];
    return menu.worn[f];
}
