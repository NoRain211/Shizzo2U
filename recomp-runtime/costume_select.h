/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_COSTUME_SELECT_H
#define DOA2U_RECOMP_COSTUME_SELECT_H

#include <cstdint>

/* Offline select hooks call these with the game's pick slot, before a
   confirmation can advance to the next partner or the opposing CPU. */
namespace costume_select {
void reset();
bool available(uint8_t character);
bool input(unsigned slot, uint8_t character, uint32_t pad, uint32_t pressed);
bool active(unsigned slot);
bool enter(unsigned slot);
void leave(unsigned slot);
void finish(unsigned slot, bool confirmed);
void cancelConfirmed(unsigned slot, uint8_t character);
void setNativeList(unsigned slot, bool visible);
void draw(unsigned slot, unsigned group);
}

#endif
