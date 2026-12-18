/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_SPARRING_DUMMY_H
#define DOA2U_RECOMP_SPARRING_DUMMY_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Offline Sparring reads the CPU/2P choice and the first free controller
   on each fight input pass. Character select stays single-player. */
void recomp_sparring_dummy_set_enabled(bool on);
void recomp_sparring_dummy_set_online(bool online);
RecompFunction recomp_sparring_dummy_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
