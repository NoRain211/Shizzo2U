/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_SPARRING_DUMMY_H
#define DOA2U_RECOMP_SPARRING_DUMMY_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* PC SETTINGS' Sparring Dummy row (CPU/2P): with a second controller
   connected, offline Sparring gives the dummy side to that pad. The choice
   takes effect on the next Sparring match (sparring_dummy.c). */
void recomp_sparring_dummy_set_enabled(bool on);
void recomp_sparring_dummy_set_online(bool online);
RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
