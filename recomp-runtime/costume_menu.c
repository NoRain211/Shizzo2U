/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV suit catalog, favorites persistence, pad/keyboard menu, and overlay. */
#include "costume_menu.h"

#include "costume_accessory.h"
#include "costume_inject.h"
#include "costume_teams.h"
#include "free_camera_adapter.h"
#include "game_state.h"
#include "input_host_win32.h"
#include "input_pulse_source.h"
#include "overlay_text.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PADS = 4, GIRLS = 7 };

typedef struct PreservedFavorite {
    char girl[32];
    uint32_t suit;
} PreservedFavorite;

static struct {
    bool configured, enabled, keep_head;
    RecompSuitPack *pack;
    RecompSuitDisc *disc; /* NULL without a DOAXBV disc: pack then has only DOAX2 suits */
    uint32_t count;
    int8_t *girl;
    bool *fav;
    bool *failed;
    PreservedFavorite *preserved_favs;
    uint32_t preserved_fav_count;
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
    bool fighting[RECOMP_COSTUME_FIGHTERS]; /* the bank's last draw was in a fight */
    int row; /* what the L3 menu changes: 0 the suit, else an accessory kind + 1 */
} menu = {.editable = -1};

static RecompCostumeTeams teams;
static struct { bool lb, rb, lt, rt, x, y, b, l3, r3, up, down, open, connected; } pad_state[PADS];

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

bool recomp_costume_menu_item_id(unsigned index, char girl_name[16], uint32_t *suit_id)
{
    if (!menu.pack || index >= menu.count || !girl_name || !suit_id) return false;
    const RecompSuitPackSuit *su = recomp_suit_pack_suit(menu.pack, index);
    const RecompSuitPackGirl *gi = su ? recomp_suit_pack_girl(menu.pack, su->girl) : NULL;
    if (!gi || !gi->name[0]) return false;
    snprintf(girl_name, 16u, "%s", gi->name);
    *suit_id = su->suit;
    return true;
}

int recomp_costume_menu_item_origin(unsigned index)
{
    if (!menu.pack || index >= menu.count) return -1;
    return recomp_suit_origin(recomp_suit_pack_suit(menu.pack, index)->suit);
}

static bool pack_entry_matches(const RecompSuitPack *pack, uint32_t index,
    const char *girl_name, uint32_t suit_id)
{
    const RecompSuitPackSuit *su = recomp_suit_pack_suit(pack, index);
    if (!su || su->suit != suit_id) return false;
    const RecompSuitPackGirl *gi = recomp_suit_pack_girl(pack, su->girl);
    return gi != NULL && strcmp(gi->name, girl_name) == 0;
}

static bool resolve_pack_index(const RecompSuitPack *pack, uint32_t hint,
    const char *girl_name, uint32_t suit_id, uint32_t *out)
{
    if (!pack || !girl_name || !girl_name[0]) return false;
    const uint32_t count = recomp_suit_pack_suit_count(pack);
    if (hint < count && pack_entry_matches(pack, hint, girl_name, suit_id)) {
        *out = hint;
        return true;
    }
    for (uint32_t i = 0u; i < count; ++i)
        if (pack_entry_matches(pack, i, girl_name, suit_id)) {
            *out = i;
            return true;
        }
    return false;
}

/* A suit takes tens to hundreds of ms to build, so one thread builds them with
   its own pack and disc handles. The game thread alone touches the cache. */
static struct {
    SDL_Thread *thread;
    SDL_Mutex *lock;
    SDL_Condition *wake;
    bool quit;
    int building;                        /* -1 none */
    int want[RECOMP_COSTUME_FIGHTERS];   /* each bank's latest request, -1 none */
    char want_girl[RECOMP_COSTUME_FIGHTERS][16];
    uint32_t want_suit[RECOMP_COSTUME_FIGHTERS];
    int done[RECOMP_COSTUME_FIGHTERS];   /* built for that bank, not yet cached; -1 none */
    RecompCostumeAsset *built[RECOMP_COSTUME_FIGHTERS]; /* NULL: it failed */
} loader;

static int loader_run(void *unused)
{
    (void)unused;
    RecompSuitPack *pack = NULL;
    RecompSuitDisc *disc = NULL;
    recomp_costume_menu_open_source(&pack, &disc);
    SDL_LockMutex(loader.lock);
    while (!loader.quit) {
        int bank = 0;
        while (bank < RECOMP_COSTUME_FIGHTERS && loader.want[bank] < 0) ++bank;
        if (bank == RECOMP_COSTUME_FIGHTERS) {
            SDL_WaitCondition(loader.wake, loader.lock);
            continue;
        }
        const int index = loader.building = loader.want[bank];
        char girl_name[16];
        memcpy(girl_name, loader.want_girl[bank], sizeof girl_name);
        const uint32_t suit_id = loader.want_suit[bank];
        for (int b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b)
            if (loader.want[b] == index) loader.want[b] = -1;
        SDL_UnlockMutex(loader.lock);
        uint32_t worker_index = 0u;
        RecompCostumeAsset *a =
            resolve_pack_index(pack, (uint32_t)index, girl_name, suit_id, &worker_index)
            ? calloc(1, sizeof *a) : NULL;
        if (a && !recomp_costume_asset_load(pack, worker_index, 0u, disc, a)) {
            recomp_costume_asset_free(a);
            a = NULL;
        }
        SDL_LockMutex(loader.lock);
        recomp_costume_asset_free(loader.built[bank]); /* superseded before anyone collected it */
        loader.built[bank] = a;
        loader.done[bank] = index;
        loader.building = -1;
    }
    SDL_UnlockMutex(loader.lock);
    recomp_suit_pack_close(pack);
    recomp_suit_disc_close(disc);
    return 0;
}

static void loader_stop(void)
{
    if (!loader.thread) return;
    SDL_LockMutex(loader.lock);
    loader.quit = true;
    SDL_SignalCondition(loader.wake);
    SDL_UnlockMutex(loader.lock);
    SDL_WaitThread(loader.thread, NULL);
    loader.thread = NULL;
    for (int b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b) {
        recomp_costume_asset_free(loader.built[b]);
        loader.built[b] = NULL;
    }
}

static bool loader_start(void)
{
    if (loader.thread) return true;
    if (!loader.lock) loader.lock = SDL_CreateMutex();
    if (!loader.wake) loader.wake = SDL_CreateCondition();
    if (!loader.lock || !loader.wake) return false;
    loader.quit = false;
    loader.building = -1;
    for (int b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b) loader.want[b] = loader.done[b] = -1;
    loader.thread = SDL_CreateThread(loader_run, "suit loader", NULL);
    if (loader.thread) atexit(loader_stop);
    return loader.thread != NULL;
}

/* Replaces what bank asked for before (-1 asks for nothing), so scrolling
   builds only the suit it stops on. */
static void loader_want(unsigned bank, int index)
{
    if (!loader.thread) return;
    char girl_name[16] = "";
    uint32_t suit_id = 0u;
    if (index >= 0 && !recomp_costume_menu_item_id((unsigned)index, girl_name, &suit_id)) index = -1;
    SDL_LockMutex(loader.lock);
    for (int b = 0; b < RECOMP_COSTUME_FIGHTERS && index >= 0; ++b)
        if (loader.done[b] == index) index = -1;
    loader.want[bank] = index == loader.building ? -1 : index;
    if (loader.want[bank] >= 0) {
        memcpy(loader.want_girl[bank], girl_name, sizeof loader.want_girl[bank]);
        loader.want_suit[bank] = suit_id;
    }
    SDL_SignalCondition(loader.wake);
    SDL_UnlockMutex(loader.lock);
}

/* Moves finished builds into the cache. */
static void loader_collect(void)
{
    if (!loader.thread) return;
    for (int b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b) {
        SDL_LockMutex(loader.lock);
        const int index = loader.done[b];
        RecompCostumeAsset *a = loader.built[b];
        loader.done[b] = -1;
        loader.built[b] = NULL;
        SDL_UnlockMutex(loader.lock);
        if (index < 0) continue;
        /* pool_get may have built it here meanwhile. Either build is enough. */
        const bool built = recomp_costume_cache_find(&menu.cache, menu.pack, menu.disc, index) != NULL;
        menu.failed[index] = !a && !built;
        if (built) {
            recomp_costume_asset_free(a);
        } else if (!a) {
            fprintf(stderr, "recomp costume inject: failed to load %s\n", suit_label(index));
        } else {
            recomp_costume_cache_put(&menu.cache, menu.pack, menu.disc, index, a,
                menu.worn, RECOMP_COSTUME_FIGHTERS);
        }
    }
}

/* The suit if it is built; NULL while it builds in the background, or once it
   has failed (menu.failed). `block` builds it here and now instead. */
static RecompCostumeAsset *pool_get(unsigned bank, int index, bool block)
{
    loader_collect();
    if (menu.failed[index]) return NULL;
    RecompCostumeAsset *a = recomp_costume_cache_find(&menu.cache, menu.pack, menu.disc, index);
    if (a) return a;
    if (!block && loader_start()) {
        loader_want(bank, index);
        return NULL;
    }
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

static void choose_bank(unsigned bank, int index, bool block)
{
    const unsigned team = bank % RECOMP_COSTUME_TEAMS;
    const int g = bank_girl(bank);
    RecompCostumeAsset *a = index >= 0 ? pool_get(bank, index, block) : NULL;
    if (index < 0) loader_want(bank, -1);
    if (index >= 0 && !a) {
        if (!menu.failed[index]) return; /* still building: the poll asks again */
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
    if (t >= RECOMP_COSTUME_TEAMS || menu.picker_active[t]) return;
    if (menu.row > 0) recomp_accessory_step(t, teams.team_girl[t], menu.row - 1, steps);
    else scroll_bank(active_bank(t), steps, now);
}

static bool favorites_save(void)
{
    if (!menu.favorites_path[0]) return false;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", menu.favorites_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    bool ok = true;
    for (uint32_t i = 0; i < menu.count && ok; ++i)
        if (menu.fav[i] && menu.girl[i] >= 0)
            ok = fprintf(f, "%s %u\n", recomp_costume_girl_names[menu.girl[i]], recomp_suit_pack_suit(menu.pack, i)->suit) > 0;
    for (uint32_t i = 0; i < menu.preserved_fav_count && ok; ++i)
        ok = fprintf(f, "%s %u\n", menu.preserved_favs[i].girl, menu.preserved_favs[i].suit) > 0;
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
    while (fscanf(f, "%31s %d", name, &id) == 2) {
        bool matched = false;
        for (uint32_t i = 0; i < menu.count; ++i)
            if (menu.girl[i] >= 0 && (int)recomp_suit_pack_suit(menu.pack, i)->suit == id &&
                strcmp(recomp_costume_girl_names[menu.girl[i]], name) == 0) {
                menu.fav[i] = true;
                matched = true;
            }
        /* Keep favorites belonging to a pack that is temporarily absent (e.g. DOAXBV
           or DOAX2 disconnected) so saving favorites in the other catalog does not drop them. */
        if (!matched && id >= 0) {
            bool seen = false;
            for (uint32_t p = 0; p < menu.preserved_fav_count; ++p)
                if (menu.preserved_favs[p].suit == (uint32_t)id &&
                    strcmp(menu.preserved_favs[p].girl, name) == 0) {
                    seen = true;
                    break;
                }
            if (!seen) {
                PreservedFavorite *grown = realloc(menu.preserved_favs,
                    ((size_t)menu.preserved_fav_count + 1u) * sizeof *grown);
                if (grown) {
                    menu.preserved_favs = grown;
                    snprintf(menu.preserved_favs[menu.preserved_fav_count].girl,
                        sizeof menu.preserved_favs[0].girl, "%s", name);
                    menu.preserved_favs[menu.preserved_fav_count].suit = (uint32_t)id;
                    ++menu.preserved_fav_count;
                }
            }
        }
    }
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

/* Active fighters in an online match must not have an accidental L3 stick
   click open the swimsuit menu and swallow gameplay inputs. */
static bool online_player_fighting(void)
{
    return menu.editable >= 0 && menu.editable < RECOMP_COSTUME_TEAMS && recomp_game_in_fight();
}

static void close_pad_menus(void)
{
    for (unsigned port = 0; port < PADS; ++port) pad_state[port].open = false;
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
    pad_state[port].up = (g->buttons & 0x0001u) != 0;
    pad_state[port].down = (g->buttons & 0x0002u) != 0;
    const bool l3 = (g->buttons & 0x0040u) != 0;
    if (online_player_fighting()) {
        pad_state[port].open = false;
    } else if (l3 && !pad_state[port].l3 && (pad_state[port].open || !recomp_free_camera_active())) {
        pad_state[port].open = !pad_state[port].open;
    }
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
    for (uint32_t k = 0; k < menu.count; ++k)
        if (g >= 0 && menu.girl[k] == g && (!fav_only || menu.fav[k])) {
            ++total;
            if ((int)k == i) pos = total;
        }
    const char *mode = fav_only ? " fav" : "";
    const char *pend = is_pending ? " ..." : "";
    if (g < 0) snprintf(line, size, "P%u%s  no suits for this fighter", team + 1u, tag);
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
                        if (strcmp(recomp_costume_girl_names[g], gi->name) == 0) { menu.girl[i] = (int8_t)g; break; }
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
    if (online_player_fighting()) return false;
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
    loader_collect();
    if (!recomp_costume_inject_menu_open()) menu.row = 0; /* the keyboard's 1 and 2 change suits */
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
            choose_bank(b, menu.pending[b], false);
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
    static bool star_down[PADS][RECOMP_COSTUME_TEAMS], y_down[PADS], row_down[PADS];
    if (online_player_fighting()) close_pad_menus();
    menu.modifier_held = false;
    for (unsigned port = 0; port < PADS; ++port) {
        const bool held = pad_state[port].open, both = held && pad_state[port].r3;
        menu.modifier_held |= held;
        const bool all_held = both && pad_state[port].lt && pad_state[port].rt;
        adjust_opacity(0, held_steps(&opacity_hold[port][0], all_held && pad_state[port].lb, now));
        adjust_opacity(1, held_steps(&opacity_hold[port][1], all_held && pad_state[port].rb, now));
        const bool on = held && !both;
        const int row = on && recomp_accessory_enabled() ? (int)pad_state[port].down - (int)pad_state[port].up : 0;
        if (row != 0 && !row_down[port])
            menu.row = (menu.row + row + RECOMP_ACCESSORY_KINDS + 1) % (RECOMP_ACCESSORY_KINDS + 1);
        row_down[port] = row != 0;
        const int p0 = held_steps(&suit_hold[port][0], on && pad_state[port].lb, now) -
            held_steps(&suit_hold[port][1], on && pad_state[port].lt, now);
        const int p1 = held_steps(&suit_hold[port][2], on && pad_state[port].rb, now) -
            held_steps(&suit_hold[port][3], on && pad_state[port].rt, now);
        scroll_team(0, p0, now);
        scroll_team(1, p1, now);
        for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) {
            const bool press = on && menu.row == 0 && (t == 0u ? pad_state[port].x : pad_state[port].b);
            if (press && !star_down[port][t]) toggle_favorite(edited(t), now);
            star_down[port][t] = press;
        }
        const bool y = on && menu.row == 0 && pad_state[port].y;
        if (y && !y_down[port]) toggle_favorites_only(now);
        y_down[port] = y;
    }
    for (unsigned b = 0; b < RECOMP_COSTUME_FIGHTERS; ++b)
        if (!menu.picker_active[b % RECOMP_COSTUME_TEAMS] &&
            menu.pending[b] != menu.choice[b] && now - menu.pending_ms[b] >= 150u)
            choose_bank(b, menu.pending[b], false);
    static bool shown;
    if (recomp_free_camera_active() && !menu.modifier_held) { shown = false; return; }
    const bool want_overlay = now < menu.overlay_until || menu.modifier_held;
    if (!want_overlay && !shown) return;
    RecompOverlayText text;
    recomp_overlay_clear(&text);
    if (want_overlay) {
        const bool accessories = menu.modifier_held && recomp_accessory_enabled();
        if (menu.row > 0) {
            char title[RECOMP_OVERLAY_LINE_SIZE];
            snprintf(title, sizeof title, "%s (L3 closes)", recomp_accessory_kind_name(menu.row - 1));
            recomp_overlay_set_title(&text, title);
        } else {
            recomp_overlay_set_title(&text, menu.modifier_held ? "Swimsuits (L3 closes)" : "Swimsuit");
        }
        for (unsigned t = 0; t < RECOMP_COSTUME_TEAMS; ++t) {
            char line[RECOMP_OVERLAY_LINE_SIZE];
            if (menu.row > 0) recomp_accessory_describe(t, teams.team_girl[t], menu.row - 1, line, sizeof line);
            else suit_line_bank(active_bank(t), line, sizeof line);
            recomp_overlay_add_line(&text, "%s", line);
        }
        if (accessories) recomp_overlay_add_line(&text, "D-Pad up / down:  swimsuits, headwear, glasses, wrists, feet");
        if (now < menu.favorite_save_failed_until)
            recomp_overlay_add_line(&text, "Could not save favorites");
        if (menu.row > 0 && menu.editable != RECOMP_COSTUME_TEAMS)
            recomp_overlay_set_hint(&text, menu.editable >= 0 ? "LB / LT:  next / previous" :
                "P1:  LB / LT next / previous\nP2:  RB / RT next / previous");
        else if (menu.modifier_held)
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
   bank changes; recomp_costume_menu_fighter_asset swaps it in once built.
   RECOMP_COSTUME_UNSET starts the fighter over. */
static void set_choice(unsigned team, int girl, int index)
{
    const bool changed = teams.choice[team][girl] != index;
    menu.selected[team][girl] = teams.choice[team][girl] = index;
    for (unsigned f = team; f < RECOMP_COSTUME_FIGHTERS; f += RECOMP_COSTUME_TEAMS) {
        if (teams.bank_girl[f] != girl) continue;
        if (changed || index == RECOMP_COSTUME_UNSET) {
            loader_want(f, -1);
            menu.pending[f] = menu.choice[f]; /* over a shortcut's pick still building */
        }
        if (index != RECOMP_COSTUME_UNSET) continue;
        teams.bank_girl[f] = -1;
        menu.worn[f] = NULL;
        menu.choice[f] = menu.pending[f] = -1;
    }
}

bool recomp_costume_menu_failed(int index)
{
    return index >= 0 && (uint32_t)index < menu.count && menu.failed[index];
}

bool recomp_costume_menu_select(unsigned team, int girl, int index)
{
    if (team >= RECOMP_COSTUME_TEAMS || girl < 0 || girl >= GIRLS || index < RECOMP_COSTUME_UNSET)
        return false;
    if (index >= 0 && ((uint32_t)index >= menu.count || menu.girl[index] != girl || menu.failed[index]))
        return false;
    set_choice(team, girl, index);
    return true;
}

void recomp_costume_menu_set_editable(int team)
{
    menu.editable = team;
    if (online_player_fighting()) close_pad_menus();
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
        menu.worn[f] = NULL; /* what the bank wore fits another girl */
        menu.choice[f] = menu.pending[f] = -1;
        menu.fighting[f] = false;
        loader_want(f, -1);
        fprintf(stderr, "recomp costume inject: P%u%s (slot %u char 0x%02x) is %s in %s\n",
            team + 1u, f < RECOMP_COSTUME_TEAMS ? "" : " partner", slot, ch, recomp_costume_girl_names[girl],
            suit_label(teams.choice[team][girl]));
    }
    const bool fighting = recomp_game_in_fight();
    /* A fight does not open on a stand-in: its first draw builds here, a
       shortcut's pick that is still loading included. */
    const bool opening = fighting && !menu.fighting[f];
    if (opening && girl >= 0 && !menu.picker_active[team] && menu.pending[f] != menu.choice[f])
        choose_bank(f, menu.pending[f], true);
    const int want = girl >= 0 ? teams.choice[team][girl] : RECOMP_COSTUME_UNSET;
    if (want != RECOMP_COSTUME_UNSET && menu.choice[f] != want) {
        /* Outside that draw the fighter keeps her suit until the new one is built. */
        RecompCostumeAsset *a = want >= 0 ? pool_get(f, want, opening) : NULL;
        if (want < 0 || a) {
            menu.worn[f] = a;
            menu.choice[f] = menu.pending[f] = want;
        } else if (menu.failed[want]) {
            if (menu.selected[team][girl] == want) menu.selected[team][girl] = menu.choice[f];
            teams.choice[team][girl] = menu.choice[f];
        }
    }
    menu.fighting[f] = fighting;
    return menu.worn[f];
}
