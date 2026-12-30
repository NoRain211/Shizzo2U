/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_SESSION_H
#define DOA2U_RECOMP_LIVE_SESSION_H

/* The rollback session of a Live fight (netplay_session.cpp, RollbackMode::Live)
   and the fight hooks that drive it (live_fight.c). */
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Read by live_transport.c and live_xapi.c. */
bool recomp_live_rollback_active(void);
bool recomp_live_rollback_hidden(void); /* a frame run again after a rewind */
/* True on hidden rollback rerun frames where audited pure-draw passes may skip:
   always in Live rollback; in Loopback only when RECOMP_ROLLBACK_SKIP_HIDDEN_DRAW=1. */
bool recomp_live_skip_hidden_draw(void);
/* The same choice for the whole session, hidden frame or not. */
bool recomp_live_skips_hidden_draws(void);
uint32_t recomp_live_rollback_frame(void);

/* live_fight.c -> netplay_session.cpp */
/* battle_online_round_start returned: start the session at the next frame boundary. */
void recomp_live_round_started(uint32_t opponent_ina);
/* The game asked to stop its lockstep (online_lockstep_request_stop): the
   request rides this side's next session pad. */
void recomp_live_request_stop(void);

/* A desynced match does not count: from the desync until the next match starts, the game's
   match-end ranking code puts the player's record back instead of writing a result each
   side may see differently. A desync found after the result was written cannot undo it. */
void recomp_live_match_started(void);
void recomp_live_match_result_written(void);
bool recomp_live_match_voided(void);

/* netplay_session.cpp -> live_fight.c, at the start of the frame whose pads carry the stop. */
void recomp_live_stop_lockstep(void);
/* netplay_session.cpp -> live_fight.c: the game asked to stop its lockstep, then
   the session ended before the stop pad ran; send the game's own request (0x293980). */
void recomp_live_send_lockstep_stop(void);

/* game_mode_match_update (0xdb030) reseeds the fight's Mersenne Twister every frame once
   g_lockstep_batch reaches 10, from the sum of these five words. */
typedef struct RecompLiveSeedInputs {
    uint32_t key0, key1; /* the session key, 0xf21cdc */
    uint32_t token;      /* the lockstep token, 0xf09b88 */
    uint32_t batch;      /* g_lockstep_batch, 0xf0a560 */
    uint32_t match_seq;  /* g_online_match_seq, 0xf19a57 (read as an unaligned word) */
    uint32_t setup;      /* not a seed: the hash of the fight's setup (live_match_setup.h), for the session id */
} RecompLiveSeedInputs;
/* netplay_session.cpp -> live_fight.c: the seed's inputs as guest RAM holds them now. */
RecompLiveSeedInputs recomp_live_seed_inputs(void);
/* netplay_session.cpp -> live_fight.c, at a session's start: zeroes g_lockstep_batch. */
void recomp_live_reset_lockstep_batch(void);

#ifdef __cplusplus
}
#endif

#endif
