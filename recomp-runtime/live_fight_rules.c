/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "live_fight_rules.h"

#include "game_rollback_config.h"
#include "runtime.h" /* RECOMP_XBOX_RAM_SIZE */

#include <string.h>

/* A virtual address is 10.x.y.z in network order. Reading it as a host number
   would order the octets backwards on a little-endian host, so compare the
   stored bytes as the number they spell, on any host. */
static uint32_t address_number(uint32_t ina)
{
    uint8_t b[4];
    memcpy(b, &ina, sizeof b);
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

unsigned recomp_live_player_index(uint32_t local_ina, uint32_t opponent_ina)
{
    return address_number(local_ina) < address_number(opponent_ina) ? 0u : 1u;
}

uint16_t recomp_live_pad_add_stop(uint16_t buttons)
{
    return (uint16_t)(buttons | RECOMP_LIVE_STOP_BUTTON);
}

uint16_t recomp_live_pad_mask_stop(uint16_t buttons)
{
    return (uint16_t)(buttons & (uint16_t)~RECOMP_LIVE_STOP_BUTTON);
}

bool recomp_live_pads_carry_stop(uint16_t local, uint16_t remote)
{
    return ((local | remote) & RECOMP_LIVE_STOP_BUTTON) != 0u;
}

uint32_t recomp_live_window(bool round_live, bool save_overlay, uint32_t frame)
{
    /* Wait for the title's lockstep start threshold (e.g. batch 10 in DOA2U,
       where the fight holds still and a rematch saves meanwhile). */
    const uint32_t min_frame = recomp_game_rollback_config()->fight.window_start_frame;
    return round_live && !save_overlay && frame >= min_frame ? RECOMP_ROLLBACK_WINDOW : 0u;
}

void recomp_live_lockstep_shape(int32_t asked, uint32_t *frames, uint32_t *delay)
{
    const uint32_t want = asked < 2 ? 2u : (uint32_t)asked;
    uint32_t f = 1u;
    while (f < 4u && 7u * f - (f - 1u) < want) ++f;
    const uint32_t d = (want + 2u * f - 2u) / f; /* ceil((want + f - 1) / f) */
    *frames = f;
    *delay = d > 7u ? 7u : d;
}

void recomp_live_hash_spans(const RecompRamRange **kept_spans, size_t *kept_count,
    const RecompRamRange **own_spans, size_t *own_count)
{
    const RecompGameRollbackConfig *cfg = recomp_game_rollback_config();
    *kept_spans = cfg->fight.hash_kept;
    *kept_count = cfg->fight.hash_kept_count;
    *own_spans = cfg->fight.hash_own;
    *own_count = cfg->fight.hash_own_count;
}

size_t recomp_live_hash_ignored(RecompRamRange *ignored, size_t capacity)
{
    const RecompRamRange *kept = NULL, *own = NULL;
    size_t kept_count = 0u, own_count = 0u;
    recomp_live_hash_spans(&kept, &kept_count, &own, &own_count);
    if (ignored == NULL || capacity < kept_count + 1u + own_count) return 0u;
    size_t count = 0u, from = 0u, next_own = 0u;
    for (size_t i = 0u; i < kept_count; ++i) {
        if (kept[i].start > from) ignored[count++] = (RecompRamRange){from, kept[i].start};
        while (next_own < own_count && own[next_own].start < kept[i].stop) ignored[count++] = own[next_own++];
        from = kept[i].stop;
    }
    if (from < RECOMP_XBOX_RAM_SIZE) ignored[count++] = (RecompRamRange){from, RECOMP_XBOX_RAM_SIZE};
    return count;
}

const char *recomp_live_end_stop_id(RecompLiveEnd end)
{
    switch (end) {
    case RECOMP_LIVE_END_DESYNC: return "rollback:desync";
    case RECOMP_LIVE_END_TIMEOUT: return "rollback:peer-timeout";
    case RECOMP_LIVE_END_REWIND: return "rollback:unrestorable";
    case RECOMP_LIVE_END_PEER_LEFT: return "rollback:peer-left";
    case RECOMP_LIVE_END_PEER_ENDED: return "rollback:peer-ended";
    case RECOMP_LIVE_END_SAVE: return "rollback:save-mispredicted";
    }
    return "rollback:end";
}

const char *recomp_live_end_reason_id(uint8_t reason)
{
    return reason != 0u && reason - 1u <= RECOMP_LIVE_END_SAVE
        ? recomp_live_end_stop_id((RecompLiveEnd)(reason - 1u)) : "reason unknown";
}

bool recomp_live_end_leaves(RecompLiveEnd end)
{
    return end == RECOMP_LIVE_END_TIMEOUT || end == RECOMP_LIVE_END_PEER_LEFT;
}

bool recomp_live_end_session(bool live, RecompLiveEnd end, const RecompLiveEndOps *ops)
{
    if (!live) {
        /* Every other session keeps its own ending: the runner stops, as before. */
        if (ops != NULL && ops->stop_runner != NULL) ops->stop_runner(ops->context, recomp_live_end_stop_id(end));
        return false;
    }
    /* Live: the game's own Live messages and lockstep carry the fight from
       here, so nothing stops the runner. Tell the other player first, while the
       session's route is still bound, unless the end came from them. */
    const bool theirs = end == RECOMP_LIVE_END_PEER_LEFT || end == RECOMP_LIVE_END_PEER_ENDED;
    if (!theirs && ops != NULL && ops->tell_opponent != NULL)
        ops->tell_opponent(ops->context, end);
    if (ops != NULL && ops->hand_back != NULL) ops->hand_back(ops->context, recomp_live_end_stop_id(end));
    return true;
}
