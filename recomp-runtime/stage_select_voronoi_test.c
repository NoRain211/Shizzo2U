/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select_voronoi.h"

#include <math.h>
#include <stdio.h>

static float cross2(float ax, float ay, float bx, float by, float cx, float cy)
{
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static int check_layout(uint8_t count)
{
    RecompStageVoronoiLayout layout;
    recomp_stage_voronoi_build(count, &layout);
    if (layout.count != count) {
        fprintf(stderr, "FAIL voronoi count=%u got=%u\n", count, layout.count);
        return 0;
    }
    for (uint8_t i = 0u; i < count; ++i) {
        const RecompStageShard *s = &layout.shards[i];
        if (s->vert_count < 3u || s->vert_count > RECOMP_STAGE_SHARD_MAX_VERTS) {
            fprintf(stderr, "FAIL voronoi count=%u shard=%u verts=%u\n", count, i, s->vert_count);
            return 0;
        }
        if (s->cx <= 0.35f || s->cx >= 1.0f || s->cy <= 0.0f || s->cy >= 1.0f) {
            fprintf(stderr, "FAIL voronoi count=%u shard=%u centroid=(%.3f,%.3f) out of bounds\n",
                count, i, s->cx, s->cy);
            return 0;
        }
        /* Every shard polygon must be strictly CCW convex with positive area. */
        float area2 = 0.0f;
        for (uint8_t v = 0u; v < s->vert_count; ++v) {
            const uint8_t v1 = (uint8_t)((v + 1u) % s->vert_count);
            const uint8_t v2 = (uint8_t)((v + 2u) % s->vert_count);
            area2 += s->verts_x[v] * s->verts_y[v1] - s->verts_x[v1] * s->verts_y[v];
            const float c = cross2(s->verts_x[v], s->verts_y[v],
                s->verts_x[v1], s->verts_y[v1], s->verts_x[v2], s->verts_y[v2]);
            if (c < -1e-4f) {
                fprintf(stderr, "FAIL voronoi count=%u shard=%u non-convex turn %.6f\n",
                    count, i, c);
                return 0;
            }
        }
        if (area2 <= 1e-4f) {
            fprintf(stderr, "FAIL voronoi count=%u shard=%u degenerate area %.6f\n",
                count, i, area2);
            return 0;
        }
    }
    /* Every 4-way navigation step from every shard must reach a valid other shard. */
    if (count > 1u) {
        for (uint8_t i = 0u; i < count; ++i) {
            for (int d = 0; d < 4; ++d) {
                const uint8_t next = recomp_stage_voronoi_neighbor(&layout, i, (RecompStageNavDir)d);
                if (next >= count || next == i) {
                    fprintf(stderr, "FAIL voronoi nav count=%u from=%u dir=%d -> %u\n",
                        count, i, d, next);
                    return 0;
                }
            }
        }
    }
    return 1;
}

static int test_directional_sanity(void)
{
    RecompStageVoronoiLayout layout;
    recomp_stage_voronoi_build(23u, &layout);
    /* Shard 22 (Random, center of row 2) must move strictly up/down/left/right. */
    const RecompStageShard *c = &layout.shards[22];
    const uint8_t up = recomp_stage_voronoi_neighbor(&layout, 22u, RECOMP_STAGE_NAV_UP);
    const uint8_t dn = recomp_stage_voronoi_neighbor(&layout, 22u, RECOMP_STAGE_NAV_DOWN);
    const uint8_t lt = recomp_stage_voronoi_neighbor(&layout, 22u, RECOMP_STAGE_NAV_LEFT);
    const uint8_t rt = recomp_stage_voronoi_neighbor(&layout, 22u, RECOMP_STAGE_NAV_RIGHT);
    if (!(layout.shards[up].cy < c->cy &&
          layout.shards[dn].cy > c->cy &&
          layout.shards[lt].cx < c->cx &&
          layout.shards[rt].cx > c->cx)) {
        fprintf(stderr, "FAIL voronoi directional sanity from center shard 22 (Random)\n");
        return 0;
    }
    /* Pressing Right from the rightmost shard on row 2 (shard 12) wraps back left. */
    const uint8_t wrap_r = recomp_stage_voronoi_neighbor(&layout, 12u, RECOMP_STAGE_NAV_RIGHT);
    if (!(layout.shards[wrap_r].cx < layout.shards[12].cx)) {
        fprintf(stderr, "FAIL voronoi wrap right from shard 12 -> %u\n", wrap_r);
        return 0;
    }
    return 1;
}

int main(void)
{
    const uint8_t counts[] = {1u, 3u, 6u, 7u, 12u, 22u, 23u, 24u, 30u, 31u};
    for (unsigned i = 0u; i < sizeof counts / sizeof counts[0]; ++i) {
        if (!check_layout(counts[i])) return 1;
    }
    if (!test_directional_sanity()) return 1;
    puts("stage select voronoi: ok");
    return 0;
}
