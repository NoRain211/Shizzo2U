/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_COSTUME_SELECT_H
#define DOA2U_RECOMP_COSTUME_SELECT_H

#include <cstdint>

/* Offline select hooks call these with the game's pick slot, before a
   confirmation can advance to the next partner or the opposing CPU. */
namespace costume_select {

enum class OutfitSource : uint8_t {
    Unknown = 0,
    Doa2u = 1,
    Doa3 = 2,
    Doa4 = 3,
    Doa1u = 4,
    Doa5 = 5,
    Doa1 = 6,
    Doa2hc = 7,
};

struct OutfitEntry {
    uint8_t group = 0u;
    uint8_t variant = 0u;
    uint8_t rawId = 0u;
    OutfitSource source = OutfitSource::Unknown;
    char label[32] = {};
    bool sharesPreviousTile = false;
};

/* Optional provider supplying verified DOA2U/DOA1/DOA1U/DOA2HC/DOA3/DOA4/DOA5/mod outfits and live
   offline preview switching (wired to extra_costumes when that stack is
   present). Without a provider their groups stay hidden, while the DOAXBV
   groups work in full. */
constexpr int kNativeHair = -1;

struct OutfitProvider {
    unsigned (*list)(unsigned character, unsigned side, OutfitEntry *out, unsigned cap) = nullptr;
    uint8_t (*selectedVariant)(unsigned side) = nullptr;
    bool (*preview)(uint32_t menu, uint32_t state, unsigned group, unsigned variant, int hair,
        bool checkTaken, bool playSfx) = nullptr;
    unsigned (*hairs)(unsigned character, unsigned side, unsigned group, unsigned variant) = nullptr;
    void (*setHairOverride)(unsigned side, int hair) = nullptr;
};

/* One frame of the game's pad record. A held direction appears in repeated
   again and again after a short wait. */
struct PadButtons {
    uint32_t held, pressed, repeated;
};

void setOutfitProvider(const OutfitProvider *provider);
uint8_t selectedVariant(unsigned side);
void reset();
bool available(uint8_t character, uint8_t side);
bool input(unsigned slot, uint8_t character, uint32_t pad, const PadButtons &buttons,
    uint32_t menu, uint32_t record, uint8_t side);
bool active(unsigned slot);
bool hasSuits(unsigned slot);
bool enter(unsigned slot, uint32_t menu, uint32_t record, uint8_t side,
    uint8_t baseGroup, uint8_t baseVariant);
void leave(unsigned slot);
void finish(unsigned slot, bool confirmed);
void cancelConfirmed(unsigned slot, uint8_t character);
void setNativeList(unsigned slot, bool visible);
void draw(unsigned slot, unsigned group);
}

#endif
