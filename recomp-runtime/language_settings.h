/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_LANGUAGE_SETTINGS_H
#define DOA2U_RECOMP_LANGUAGE_SETTINGS_H

#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Persists Options -> Language choices (menu language, subtitle language and
   subtitles on/off) in <disc_root>/.recomp-storage/language.json. The game
   keeps g_language (0x878393) and g_subtitle_language (0x49b1fd) outside
   ups.dat and resets them from XGetLanguage() on boot
   (profile_main_reset_settings, 0x227d0); restoring the saved choices there
   keeps them across restarts while leaving ups.dat untouched and Options ->
   Language -> Default working. When disabled is true (SyncTest / Loopback),
   the hooks stand down. */
void recomp_language_settings_install(const char *disc_root, bool disabled);
RecompFunction recomp_language_settings_lookup_manual(uint32_t guest_address);

#ifdef __cplusplus
}
#endif

#endif
