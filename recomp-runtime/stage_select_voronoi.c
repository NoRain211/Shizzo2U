/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select_voronoi.h"

#include <math.h>
#include <string.h>

/* Work in isotropic 16:9 coordinates where x in [0, 16/9], y in [0, 1], so
   Voronoi bisectors, edge insets, and spatial navigation distances are
   geometrically uniform without horizontal stretch. */
#define ASPECT (16.0f / 9.0f)
#define MAX_CLIP_VERTS 32

typedef struct Vec2 {
    float x, y;
} Vec2;

/* Hand-tuned organic seeds in normalized [0, 1] x [0, 1] HUD space for the
   23-stage constellation (staggered 4-5-5-5-4 shattered diamond on the right,
   keeping x in [0, 0.41] open for the live 3D arena and stage typography).
   Index 22 (Random) sits dead center as the impact core of the shatter. */
static const float SEEDS_23[23][2] = {
    /* Row 0 (4 shards): 0..3 (Prairie, Crimson, Yozakura, Burai Zenin) */
    {0.535f, 0.175f}, {0.635f, 0.145f}, {0.740f, 0.165f}, {0.840f, 0.195f},
    /* Row 1 (5 shards): 4..8 (Aerial Gardens, DOATEC Germany, Koku An, Dragon Hill, White Storm) */
    {0.485f, 0.335f}, {0.590f, 0.315f}, {0.695f, 0.330f}, {0.795f, 0.310f}, {0.895f, 0.355f},
    /* Row 2 (4 outer shards around Random): 9..12 (Great Opera, Demon's Church, [Random], Shrine, Suspension Bridge) */
    {0.460f, 0.505f}, {0.565f, 0.485f},                   {0.785f, 0.480f}, {0.895f, 0.515f},
    /* Row 3 (5 shards): 13..17 (Safari, Great Wall, Island, Dangerzone, Cyclotron) */
    {0.495f, 0.665f}, {0.600f, 0.655f}, {0.705f, 0.670f}, {0.805f, 0.645f}, {0.905f, 0.675f},
    /* Row 4 (4 shards): 18..21 (Downtown, Ray House, Aquarium, Miyama) */
    {0.555f, 0.820f}, {0.665f, 0.835f}, {0.775f, 0.815f}, {0.880f, 0.825f},
    /* Center core (index 22): Random */
    {0.675f, 0.500f},
};

/* 7-stage constellation (Online Tag: 6 outer crystal petals around Random at index 6). */
static const float SEEDS_7[7][2] = {
    {0.610f, 0.255f}, {0.795f, 0.240f},
    {0.540f, 0.495f},                   {0.870f, 0.500f},
    {0.615f, 0.745f}, {0.800f, 0.735f},
    /* Center core (index 6): Random */
    {0.705f, 0.495f},
};

/* 6-stage constellation (Offline Tag: 5 outer crystal petals around Random at index 5). */
static const float SEEDS_6[6][2] = {
    {0.715f, 0.235f},
    {0.865f, 0.415f},
    {0.810f, 0.720f},
    {0.605f, 0.730f},
    {0.555f, 0.430f},
    /* Center core (index 5): Random */
    {0.710f, 0.500f},
};

/* Clips convex polygon `in` (n vertices) against half-plane nx*x + ny*y <= d. */
static int clip_half_plane(const Vec2 *in, int n, float nx, float ny, float d, Vec2 *out)
{
    if (n <= 0) return 0;
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const Vec2 a = in[i];
        const Vec2 b = in[(i + 1) % n];
        const float da = nx * a.x + ny * a.y - d;
        const float db = nx * b.x + ny * b.y - d;
        const bool ina = da <= 1e-6f;
        const bool inb = db <= 1e-6f;
        if (ina && m < MAX_CLIP_VERTS) out[m++] = a;
        if (ina != inb && m < MAX_CLIP_VERTS) {
            const float denom = da - db;
            const float t = fabsf(denom) > 1e-8f ? da / denom : 0.5f;
            Vec2 p = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            out[m++] = p;
        }
    }
    return m;
}

/* Insets a CCW convex polygon inward by `gap` along each edge normal. */
static int inset_polygon(const Vec2 *in, int n, float gap, Vec2 *out)
{
    if (n < 3) return 0;
    Vec2 buf_a[MAX_CLIP_VERTS], buf_b[MAX_CLIP_VERTS];
    int cur_n = n < MAX_CLIP_VERTS ? n : MAX_CLIP_VERTS;
    memcpy(buf_a, in, (size_t)cur_n * sizeof(Vec2));

    for (int i = 0; i < n && cur_n >= 3; ++i) {
        const Vec2 a = in[i];
        const Vec2 b = in[(i + 1) % n];
        const float ex = b.x - a.x;
        const float ey = b.y - a.y;
        const float len = sqrtf(ex * ex + ey * ey);
        if (len < 1e-6f) continue;
        /* Outward normal for a CCW polygon in screen space (y down? Wait:
           we build the outer hull in standard math CCW then check signed area!). */
        const float nx = ey / len;
        const float ny = -ex / len;
        const float d = nx * a.x + ny * a.y - gap;
        cur_n = clip_half_plane(buf_a, cur_n, nx, ny, d, buf_b);
        memcpy(buf_a, buf_b, (size_t)cur_n * sizeof(Vec2));
    }
    if (cur_n < 3) {
        memcpy(out, in, (size_t)n * sizeof(Vec2));
        return n;
    }
    memcpy(out, buf_a, (size_t)cur_n * sizeof(Vec2));
    return cur_n;
}

static float polygon_signed_area(const Vec2 *pts, int n)
{
    float sum = 0.0f;
    for (int i = 0; i < n; ++i) {
        const Vec2 a = pts[i];
        const Vec2 b = pts[(i + 1) % n];
        sum += a.x * b.y - b.x * a.y;
    }
    return 0.5f * sum;
}

static void ensure_ccw(Vec2 *pts, int n)
{
    if (polygon_signed_area(pts, n) < 0.0f) {
        for (int i = 0; i < n / 2; ++i) {
            Vec2 tmp = pts[i];
            pts[i] = pts[n - 1 - i];
            pts[n - 1 - i] = tmp;
        }
    }
}

/* Removes nearly duplicate consecutive vertices after clipping. */
static int dedup_verts(Vec2 *pts, int n)
{
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const Vec2 prev = pts[(i + n - 1) % n];
        const float dx = pts[i].x - prev.x;
        const float dy = pts[i].y - prev.y;
        if (dx * dx + dy * dy > 1e-7f) pts[m++] = pts[i];
    }
    return m;
}

/* Generates an organic 8-sided crystal outer boundary enclosing `seeds`. */
static int build_outer_hull(const Vec2 *seeds, uint8_t count, float pad, Vec2 *hull)
{
    float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
    for (uint8_t i = 0; i < count; ++i) {
        if (seeds[i].x < min_x) min_x = seeds[i].x;
        if (seeds[i].y < min_y) min_y = seeds[i].y;
        if (seeds[i].x > max_x) max_x = seeds[i].x;
        if (seeds[i].y > max_y) max_y = seeds[i].y;
    }
    const float cx = 0.5f * (min_x + max_x);
    const float cy = 0.5f * (min_y + max_y);
    const float rx = 0.5f * (max_x - min_x) + pad * 1.18f;
    const float ry = 0.5f * (max_y - min_y) + pad * 1.15f;

    /* Slightly irregular 10-gon crystal silhouette around the constellation. */
    static const float RAD_SCALE[10] = {
        1.04f, 1.00f, 1.06f, 0.98f, 1.03f, 1.05f, 0.99f, 1.06f, 1.01f, 1.04f
    };
    const float pi2 = 6.28318530718f;
    for (int i = 0; i < 10; ++i) {
        const float angle = (float)i * (pi2 / 10.0f) + 0.14f;
        hull[i].x = cx + cosf(angle) * rx * RAD_SCALE[i];
        hull[i].y = cy + sinf(angle) * ry * RAD_SCALE[i];
    }
    ensure_ccw(hull, 10);
    return 10;
}

static void generate_seeds(uint8_t count, Vec2 *seeds)
{
    if (count == 23u) {
        for (uint8_t i = 0; i < 23u; ++i) {
            seeds[i].x = SEEDS_23[i][0] * ASPECT;
            seeds[i].y = SEEDS_23[i][1];
        }
        return;
    }
    if (count == 7u) {
        for (uint8_t i = 0; i < 7u; ++i) {
            seeds[i].x = SEEDS_7[i][0] * ASPECT;
            seeds[i].y = SEEDS_7[i][1];
        }
        return;
    }
    if (count == 6u) {
        for (uint8_t i = 0; i < 6u; ++i) {
            seeds[i].x = SEEDS_6[i][0] * ASPECT;
            seeds[i].y = SEEDS_6[i][1];
        }
        return;
    }

    /* Generic staggered organic cluster for any other count (1..24). */
    const unsigned cols = count <= 4u ? count : (count <= 9u ? 3u : (count <= 16u ? 4u : 5u));
    const unsigned rows = (count + cols - 1u) / cols;
    const float x0 = 0.48f, x1 = 0.91f;
    const float y0 = 0.18f, y1 = 0.82f;
    for (uint8_t i = 0; i < count; ++i) {
        const unsigned r = i / cols;
        const unsigned row_start = r * cols;
        const unsigned in_row = (count - row_start) < cols ? (count - row_start) : cols;
        const unsigned c = i - row_start;
        const float fx = in_row > 1u ? (float)c / (float)(in_row - 1u) : 0.5f;
        const float fy = rows > 1u ? (float)r / (float)(rows - 1u) : 0.5f;
        const float stagger = (r & 1u) ? 0.022f : -0.012f;
        /* Deterministic subtle organic jitter so facets stay irregular. */
        const float jx = sinf((float)i * 2.39996f) * 0.012f;
        const float jy = cosf((float)i * 1.61803f) * 0.014f;
        seeds[i].x = (x0 + fx * (x1 - x0) + stagger + jx) * ASPECT;
        seeds[i].y = y0 + fy * (y1 - y0) + jy;
    }
    /* Keep the final entry (Random) at the center of the cluster. */
    if (count >= 5u) {
        const uint8_t mid = (uint8_t)(count / 2u);
        const Vec2 tmp = seeds[mid];
        seeds[mid] = seeds[count - 1u];
        seeds[count - 1u] = tmp;
    }
}

void recomp_stage_voronoi_build(uint8_t count, RecompStageVoronoiLayout *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof *out);
    if (count == 0u) return;
    if (count > RECOMP_STAGE_SHARD_MAX) count = RECOMP_STAGE_SHARD_MAX;
    out->count = count;

    Vec2 seeds[RECOMP_STAGE_SHARD_MAX];
    generate_seeds(count, seeds);

    const float pad = count <= 8u ? 0.145f : 0.095f;
    const float max_radius = count <= 8u ? 0.165f : 0.108f;
    const float fracture_gap = count <= 8u ? 0.0055f : 0.0044f;

    Vec2 hull[10];
    const int hull_n = build_outer_hull(seeds, count, pad, hull);

    for (uint8_t i = 0; i < count; ++i) {
        Vec2 poly_a[MAX_CLIP_VERTS], poly_b[MAX_CLIP_VERTS];
        int n = hull_n;
        memcpy(poly_a, hull, (size_t)n * sizeof(Vec2));

        /* Clip against perpendicular bisector of every other seed. */
        for (uint8_t j = 0; j < count && n >= 3; ++j) {
            if (i == j) continue;
            const float dx = seeds[j].x - seeds[i].x;
            const float dy = seeds[j].y - seeds[i].y;
            const float len = sqrtf(dx * dx + dy * dy);
            if (len < 1e-5f) continue;
            const float nx = dx / len;
            const float ny = dy / len;
            const float mx = 0.5f * (seeds[i].x + seeds[j].x);
            const float my = 0.5f * (seeds[i].y + seeds[j].y);
            const float d = nx * mx + ny * my;
            n = clip_half_plane(poly_a, n, nx, ny, d, poly_b);
            memcpy(poly_a, poly_b, (size_t)n * sizeof(Vec2));
        }

        /* Bound outer rim shards with a crisp rotated 6-sided crystal limit so
           perimeter shards never stretch out into huge awkward wedges. */
        const float base_ang = 0.25f + (float)i * 0.41f;
        for (int k = 0; k < 6 && n >= 3; ++k) {
            const float ang = base_ang + (float)k * (6.28318530718f / 6.0f);
            const float nx = cosf(ang);
            const float ny = sinf(ang);
            const float r = max_radius * (0.94f + 0.10f * sinf((float)(i * 7 + k * 3)));
            const float d = nx * seeds[i].x + ny * seeds[i].y + r;
            n = clip_half_plane(poly_a, n, nx, ny, d, poly_b);
            memcpy(poly_a, poly_b, (size_t)n * sizeof(Vec2));
        }

        ensure_ccw(poly_a, n);
        n = dedup_verts(poly_a, n);

        /* Inset along edge normals for crisp dark fracture channels between shards. */
        Vec2 inset[MAX_CLIP_VERTS];
        n = inset_polygon(poly_a, n, fracture_gap, inset);
        n = dedup_verts(inset, n);
        if (n > RECOMP_STAGE_SHARD_MAX_VERTS) n = RECOMP_STAGE_SHARD_MAX_VERTS;

        RecompStageShard *s = &out->shards[i];
        s->vert_count = (uint8_t)n;
        float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
        float sum_x = 0.0f, sum_y = 0.0f;
        for (int v = 0; v < n; ++v) {
            const float x = inset[v].x / ASPECT;
            const float y = inset[v].y;
            s->verts_x[v] = x;
            s->verts_y[v] = y;
            if (x < min_x) min_x = x;
            if (y < min_y) min_y = y;
            if (x > max_x) max_x = x;
            if (y > max_y) max_y = y;
            sum_x += x;
            sum_y += y;
        }
        if (n > 0) {
            s->cx = sum_x / (float)n;
            s->cy = sum_y / (float)n;
            s->min_x = min_x;
            s->min_y = min_y;
            s->max_x = max_x;
            s->max_y = max_y;
        }
    }
}

uint8_t recomp_stage_voronoi_neighbor(const RecompStageVoronoiLayout *layout,
    uint8_t current, RecompStageNavDir dir)
{
    if (layout == NULL || layout->count <= 1u) return 0u;
    if (current >= layout->count) current = 0u;

    static const float DIR_VEC[4][2] = {
        {0.0f, -1.0f}, /* UP */
        {0.0f,  1.0f}, /* DOWN */
        {-1.0f, 0.0f}, /* LEFT */
        { 1.0f, 0.0f}, /* RIGHT */
    };
    const float ux = DIR_VEC[dir][0];
    const float uy = DIR_VEC[dir][1];
    const float cx = layout->shards[current].cx * ASPECT;
    const float cy = layout->shards[current].cy;

    int best = -1;
    float best_score = 1e9f;

    /* Pass 1: find best neighbor within directional forward cone. */
    for (uint8_t i = 0; i < layout->count; ++i) {
        if (i == current) continue;
        const float dx = layout->shards[i].cx * ASPECT - cx;
        const float dy = layout->shards[i].cy - cy;
        const float proj = dx * ux + dy * uy;
        if (proj <= 0.035f) continue;
        const float perp = fabsf(dx * uy - dy * ux);
        /* Reject candidates outside ~58-degree directional cone. */
        if (perp > proj * 1.65f) continue;
        const float dist = sqrtf(dx * dx + dy * dy);
        const float score = dist * (1.0f + 1.45f * (perp / proj));
        if (score < best_score) {
            best_score = score;
            best = (int)i;
        }
    }
    if (best >= 0) return (uint8_t)best;

    /* Pass 2: wrap smoothly to the opposite rim along the closest aligned band. */
    float wrap_best_score = 1e9f;
    for (uint8_t i = 0; i < layout->count; ++i) {
        if (i == current) continue;
        const float dx = layout->shards[i].cx * ASPECT - cx;
        const float dy = layout->shards[i].cy - cy;
        const float proj = dx * ux + dy * uy; /* negative = opposite side */
        if (proj >= -0.01f) continue;
        const float perp = fabsf(dx * uy - dy * ux);
        /* Favor shards closely aligned with our row/column and farthest back. */
        const float score = perp * 3.5f + proj; /* more negative proj -> smaller score */
        if (score < wrap_best_score) {
            wrap_best_score = score;
            best = (int)i;
        }
    }
    if (best >= 0) return (uint8_t)best;

    /* Fallback: step sequentially. */
    if (dir == RECOMP_STAGE_NAV_LEFT || dir == RECOMP_STAGE_NAV_UP)
        return (uint8_t)((current + layout->count - 1u) % layout->count);
    return (uint8_t)((current + 1u) % layout->count);
}
