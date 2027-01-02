/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Cross-character DOAXBV swimsuit refitting: composes a target girl's bare
   body with another girl's exclusive suit, warping suit meshes, normals,
   bind offsets, soft-cloth anchors, physics chains, skirts, and colliders
   via a cached 3D biharmonic RBF fitted from the two bodies' shared skin UVs. */
#ifndef DOA2U_RECOMP_SUIT_REFIT_H
#define DOA2U_RECOMP_SUIT_REFIT_H

#include "costume_asset.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Composes target girl's bare body from body_src with suit_src's suit pieces
   (parts with flags & 16u) into out (zero-initialized by the caller).
   slot assigns synthetic texture addresses matching recomp_costume_asset_load.
   Safe to call concurrently from the game and costume-picture threads. */
bool recomp_suit_refit_compose(const RecompCostumeAsset *body_src,
    const RecompCostumeAsset *suit_src, unsigned slot, RecompCostumeAsset *out);

/* Clears cached body-pair RBF warps (intended for tests and teardown). */
void recomp_suit_refit_clear_cache(void);

#ifdef __cplusplus
}
#endif

#endif
