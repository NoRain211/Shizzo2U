/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_SPARRING_RECORD_H
#define DOA2U_RECOMP_SPARRING_RECORD_H

#include "input_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Record and play back the Sparring dummy's inputs. F9 or Back + White (LB)
   records: the player's pad drives the dummy while their own fighter stands
   still. F2 or Back + Black (RB) plays the take back on the dummy. The take is
   the game's own pad records, one per fight input frame, kept in host memory,
   each with the camera side it was made on: left and right swap on the other. */
enum {
    RECOMP_SPARRING_RECORD_FRAMES = 600, /* 10 s */
    RECOMP_SPARRING_RECORD_PAD = 0x30,   /* one g_player_pads record */
};

void recomp_sparring_record_set_loop(bool loop);
/* Once per Swap: polls the keys, drops the take outside an offline Sparring
   fight and publishes the status pill. controls is false while a menu, a
   prompt or the free camera has the controls. */
void recomp_sparring_record_frame(bool controls);
/* Each host pad sample; NULL for an unplugged pad or while a prompt holds it.
   Back alone resets positions in Sparring, so a held Back reaches the game
   when it is let go, and only if it was not used for a shortcut. */
void recomp_sparring_record_filter_pad(uint32_t port, RecompInputGamepad *gamepad);
/* One fight input frame, over both sides' pad records; camera_side is which
   fighter the game shows on the left. True when the dummy's record was filled
   in; while recording the player's is cleared too. */
bool recomp_sparring_record_step(uint8_t *player, uint8_t *dummy, uint8_t camera_side);

#ifdef __cplusplus
}
#endif

#endif
