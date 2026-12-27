#ifndef DOA2U_RECOMP_ROLLBACK_H
#define DOA2U_RECOMP_ROLLBACK_H

#include "input_model.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Input history and prediction for a two-player rollback session. Frames
   count from the session start. Each side's pads arrive in frame order; a
   remote frame that has not arrived runs with the last remote pad. */
enum {
    /* Frames the local side may run past the last remote pad. */
    RECOMP_ROLLBACK_WINDOW = 8u,
    RECOMP_ROLLBACK_HISTORY = 64u,
    /* One-shot session stop bit (matches RECOMP_LIVE_STOP_BUTTON); never predicted. */
    RECOMP_ROLLBACK_STOP_BUTTON = 0x8000u,
};
#define RECOMP_ROLLBACK_NONE UINT32_MAX

typedef struct RecompRollbackSession {
    uint32_t frame;        /* next frame to run */
    uint32_t local_count;  /* local pads known for frames [0, local_count) */
    uint32_t remote_count;
    uint32_t rewind_to;    /* earliest frame that ran with a wrong prediction */
    /* Frames the local side may run past the last remote pad, at most
       RECOMP_ROLLBACK_WINDOW; 0 is lockstep. */
    uint32_t window;
    RecompInputGamepad local[RECOMP_ROLLBACK_HISTORY];
    RecompInputGamepad remote[RECOMP_ROLLBACK_HISTORY];
    RecompInputGamepad used[RECOMP_ROLLBACK_HISTORY]; /* remote pad each frame ran with */
    /* Newly pressed buttons seen while queued pads drain after a delay drop;
       merged into the next pad queued by recomp_rollback_add_local. */
    uint16_t gap_buttons;
    uint8_t gap_analog[6];  /* face, Black, White; triggers (6..7) and sticks use the newest value */
    uint16_t prev_buttons;
    uint8_t prev_analog[6]; /* last sampled pad before merging gap presses */
} RecompRollbackSession;

/* Both sides must use the same input delay; its first frames are neutral.
   The window starts at RECOMP_ROLLBACK_WINDOW. */
void recomp_rollback_init(RecompRollbackSession *session, uint32_t input_delay);
/* False when the pad is too far ahead of the frame being run. Values the
   game reads as zero are stored as zero. */
bool recomp_rollback_add_local(RecompRollbackSession *session, const RecompInputGamepad *pad);
/* At a frame's start: true when the pad for frame + input_delay is due, so
   the caller reads one pad and adds it. Slots a larger delay opened are
   filled neutral first, never with extra reads of the local pad. */
bool recomp_rollback_local_due(RecompRollbackSession *session, uint32_t input_delay);
/* Samples a local pad during a delay-drop gap (when recomp_rollback_local_due
   is false): latches buttons newly pressed since the previous sample so
   recomp_rollback_add_local merges them into the next queued pad. Sticks and
   triggers are not latched and use the newest value. */
void recomp_rollback_note_local(RecompRollbackSession *session, const RecompInputGamepad *pad);
bool recomp_rollback_add_remote(RecompRollbackSession *session, const RecompInputGamepad *pad);
bool recomp_rollback_can_run(const RecompRollbackSession *session);
/* The frame to load and run again, or RECOMP_ROLLBACK_NONE. The session
   continues from that frame. */
uint32_t recomp_rollback_take_rewind(RecompRollbackSession *session);
/* The pads for the next frame; advances it. */
void recomp_rollback_run(RecompRollbackSession *session,
    RecompInputGamepad *local, RecompInputGamepad *remote);

#ifdef __cplusplus
}
#endif

#endif
