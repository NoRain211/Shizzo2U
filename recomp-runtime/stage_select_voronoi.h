/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_STAGE_SELECT_VORONOI_H
#define DOA2U_RECOMP_STAGE_SELECT_VORONOI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Deterministic Voronoi crystal-shard layout and 4-way spatial navigation for
   the Shattered Glass Stage Select UI. All coordinates are normalized to the
   active 16:9 HUD rectangle ([0, 1] x [0, 1]). */

enum {
    RECOMP_STAGE_SHARD_MAX = 32, /* 22 stages, 8 custom ones and Random */
    RECOMP_STAGE_SHARD_MAX_VERTS = 16,
};

typedef enum RecompStageNavDir {
    RECOMP_STAGE_NAV_UP = 0,
    RECOMP_STAGE_NAV_DOWN = 1,
    RECOMP_STAGE_NAV_LEFT = 2,
    RECOMP_STAGE_NAV_RIGHT = 3,
} RecompStageNavDir;

typedef struct RecompStageShard {
    float cx, cy;                                    /* shard centroid in [0, 1] x [0, 1] */
    float min_x, min_y, max_x, max_y;                /* tight bounding box */
    float verts_x[RECOMP_STAGE_SHARD_MAX_VERTS];     /* CCW polygon vertices */
    float verts_y[RECOMP_STAGE_SHARD_MAX_VERTS];
    uint8_t vert_count;
} RecompStageShard;

typedef struct RecompStageVoronoiLayout {
    uint8_t count;
    RecompStageShard shards[RECOMP_STAGE_SHARD_MAX];
} RecompStageVoronoiLayout;

/* Builds a deterministic shattered-glass Voronoi constellation for `count`
   stages (1..RECOMP_STAGE_SHARD_MAX). Dedicated hand-tuned clusters exist for
   23 (full list: 22 stages + Random), 7 (online tag: 5 + Miyama + Random) and
   6 (offline tag: 5 + Random); other counts get an automatic staggered layout. */
void recomp_stage_voronoi_build(uint8_t count, RecompStageVoronoiLayout *out);

/* Returns the neighboring shard index in `dir` from `current`, wrapping cleanly
   across the opposite edge of the constellation when moving past an outer rim. */
uint8_t recomp_stage_voronoi_neighbor(const RecompStageVoronoiLayout *layout,
    uint8_t current, RecompStageNavDir dir);

#ifdef __cplusplus
}
#endif

#endif
