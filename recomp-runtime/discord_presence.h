/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_DISCORD_PRESENCE_H
#define DOA2U_RECOMP_DISCORD_PRESENCE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Shows the two lines in the local Discord client's activity, from a thread of
   its own. Both must need no JSON escaping. Details must not be empty; an
   empty state is left out.
   Does nothing when RECOMP_DISCORD=0 or no Discord application is set. */
void recomp_discord_presence_set(const char *details, const char *state);

#ifdef __cplusplus
}
#endif

#endif
