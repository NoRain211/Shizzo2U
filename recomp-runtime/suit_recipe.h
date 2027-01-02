#ifndef DOA3_RECOMP_SUIT_RECIPE_H
#define DOA3_RECOMP_SUIT_RECIPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A DOAXBV swimsuit built for DOA3 from a recipe and the player's own DOAXBV
   disc. The recipe (.dxr) holds only numbers and disc locations: the suit's
   header, materials, bone bindings and masks, and for every piece where its
   bytes are in the disc's archives and the steps that turn them into the
   suit's (transform, welds onto a neighbouring piece, trimming to the used
   vertices, mirroring, re-binding to the chest). No game data ships.

   The result is the same DXC1 image the offline converter writes, which the
   costume injector loads as before. Plain functions: no runtime state. */

#ifdef __cplusplus
extern "C" {
#endif

/* The disc's two archives (datahdd.afs and datadvd.afs) from a directory. */
typedef struct RecompSuitDisc RecompSuitDisc;
RecompSuitDisc *recomp_suit_disc_open(const char *directory);
void recomp_suit_disc_close(RecompSuitDisc *disc);

/* A whole archive entry (arc 0 datahdd, 1 datadvd), malloc'd. */
bool recomp_suit_disc_entry(RecompSuitDisc *disc, uint32_t arc, uint32_t entry, uint8_t **bytes, size_t *size);

/* Builds a DXC1 image from a recipe. Returns false (and frees nothing the
   caller owns) if the recipe is malformed or the disc lacks a range; on
   success *image is malloc'd and owned by the caller. */
bool recomp_suit_recipe_build(const uint8_t *recipe, size_t recipe_size, RecompSuitDisc *disc,
    uint8_t **image, size_t *image_size);

/* The shipped pack of every girl's suit recipes (doaxbv-suits.pack): its
   tables stay in memory, a suit's recipe is read when asked for. */
typedef struct RecompSuitPack RecompSuitPack;
typedef struct RecompSuitPackGirl { char name[16]; float head_up, head_forward; /* cm */ } RecompSuitPackGirl;
typedef struct RecompSuitPackSuit { uint32_t girl, suit; char name[48]; } RecompSuitPackSuit;
RecompSuitPack *recomp_suit_pack_open(const char *path);
/* Adds another pack's suits and girls after pack's own, which keep their
   indices. A version 4 pack (doax2-suits.pack, tools/import_doax2_swimsuits.py)
   holds finished DXC1 images instead of recipes. One append per pack. */
bool recomp_suit_pack_append(RecompSuitPack *pack, const char *path);
void recomp_suit_pack_close(RecompSuitPack *pack);
uint32_t recomp_suit_pack_girl_count(const RecompSuitPack *pack);
const RecompSuitPackGirl *recomp_suit_pack_girl(const RecompSuitPack *pack, uint32_t index);
uint32_t recomp_suit_pack_suit_count(const RecompSuitPack *pack);
const RecompSuitPackSuit *recomp_suit_pack_suit(const RecompSuitPack *pack, uint32_t index);
/* The suit's recipe or DXC1 image, malloc'd; false if the pack cannot be read or the entry
   is a cross-character refit (use recomp_suit_pack_refit_sources). */
bool recomp_suit_pack_recipe(RecompSuitPack *pack, uint32_t index, uint8_t **recipe, size_t *size);
/* When pack[index] is a cross-character refit of a girl-exclusive suit,
   returns true and sets *body_source (native recipe for the target girl's
   body) and *suit_source (native recipe of the exclusive suit). */
bool recomp_suit_pack_refit_sources(const RecompSuitPack *pack, uint32_t index,
    uint32_t *body_source, uint32_t *suit_source);

/* Original DOAXBV owner character for a DOAXBV suit ID (1..328), DOAX2 for its
   importer's IDs, or -1 if outside both catalogs (never guessed):
   0 Kasumi (40..80), 1 Ayane (158..193), 2 Hitomi (194..247),
   3 Tina (1..39), 4 Helena (81..115), 5 Lei Fang (116..157),
   6 Christie (292..328), 7 Lisa (248..291). */
enum {
    RECOMP_SUIT_ORIGIN_DOAX2 = 8,
    RECOMP_SUIT_ORIGIN_COUNT = 9,
    RECOMP_SUIT_DOAX2_FIRST = 1000,
    RECOMP_SUIT_DOAX2_LAST = 1999
};
int recomp_suit_origin(uint32_t suit_id);
const char *recomp_suit_origin_name(int origin);

#ifdef __cplusplus
}
#endif

#endif
