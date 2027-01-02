/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LIVE_MATCH_SETUP_H
#define DOA2U_RECOMP_LIVE_MATCH_SETUP_H

/* What a Live fight loads, agreed by its two fighters before either loads it
   (docs/rollback-netcode.md, "Agreed match setup"). Each console works out both
   sides' picks for itself, from bytes that spectating, Story and the demos
   also write, so the two can disagree (#781). Here each player's own runner
   says what they picked, and the lower address says the stage. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RecompLiveMatchSetup {
    uint8_t mode, tag, stage;  /* g_battle_game_mode, g_game_tag_match, the stage's id */
    uint8_t picks[2][2][2];    /* side, place (1 is a Tag partner, else 0), character and costume */
} RecompLiveMatchSetup;

/* Content message (live_costumes.c lists the other kinds):
     setup [6][version][nonce u32][echo u32][side][mode][tag][stage][picks][done]
   Echo is the other's nonce, 0 before it is heard. Done is 1 once this side
   has heard its own nonce echoed, so a completed peer can re-echo a waiting
   peer's retries without starting a reply loop. A nonce is new for each fight,
   so an answer that echoes it cannot be from an earlier one. */
enum {
    RECOMP_LIVE_SETUP_MESSAGE = 6u,
    RECOMP_LIVE_SETUP_VERSION = 1u,
    RECOMP_LIVE_SETUP_BYTES = 23u,
};

typedef struct RecompLiveSetupExchange {
    uint32_t peer;         /* the opponent's virtual address; 0 before the first fight */
    uint32_t nonce, heard; /* this side's, and the other's newest */
    uint8_t side;
    bool stage_mine;       /* this side says the stage */
    bool done;             /* theirs answers this fight's nonce */
    uint8_t their_side;
    RecompLiveMatchSetup mine, theirs;
} RecompLiveSetupExchange;

void recomp_live_setup_begin(RecompLiveSetupExchange *exchange, uint32_t local, uint32_t peer, uint8_t side,
    uint32_t nonce, const RecompLiveMatchSetup *mine);
void recomp_live_setup_write(const RecompLiveSetupExchange *exchange, uint8_t out[RECOMP_LIVE_SETUP_BYTES]);
/* Takes one message; true when it needs this side's (recomp_live_setup_write) back. */
bool recomp_live_setup_take(RecompLiveSetupExchange *exchange, uint32_t from, const uint8_t *data, size_t size);
/* The setup both load; false until done, or when the two are not in the same kind of fight. */
bool recomp_live_setup_agreed(const RecompLiveSetupExchange *exchange, RecompLiveMatchSetup *out);

/* The setup as guest RAM holds it, and its hash for the rollback session id. */
void recomp_live_match_setup_read(RecompLiveMatchSetup *out);
uint32_t recomp_live_match_setup_hash(void);

/* On the game's battle task, before it loads the fight: waits for the opponent,
   letting frames run, and writes the agreed setup. Without an answer the game's
   own picks stay, and the session id keeps two different ones apart. */
void recomp_live_match_setup_agree(void);
/* live_costumes.c: a setup message arrived. */
void recomp_live_match_setup_receive(uint32_t from, const uint8_t *data, size_t size);

#ifdef __cplusplus
}
#endif

#endif
