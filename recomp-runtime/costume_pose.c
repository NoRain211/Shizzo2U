/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV skeleton retargeting, CPU skinning, neck carriage, wrist shift, and
   soft/skirt/chain physics. */
#include "costume_pose.h"

#include "d3d_draw_model.h"
#include "multi_cloth_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NECK_FOLLOW_SPAN_MM = 80,
    NECK_FOLLOW_RADIUS_FULL_MM = 55,
    NECK_FOLLOW_RADIUS_NONE_MM = 125,
    NECK_ALONE_DEGREES = 40,
    WRAP_NEAREST = 3,
    WRAP_RANGE_MM = 30,
    WRAP_REGION_MM = 200,
};

#define SKIRT_CARRY 0.8f
#define CHAIN_CARRY 0.4f
#define SETTLE_TICKS 6u
#define BODY_CLEARANCE 0.007f /* skirts and cloth bend only at their vertices, so they need room between them */
#define BODY_REACH 0.05f /* the deepest a vertex is moved out from; also the grid's cell size */
#define BODY_CELLS 4096u

static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }

void recomp_costume_mat_mul(const float a[16], const float b[16], float out[16])
{
    float r[16];
    for (unsigned i = 0; i < 4; ++i) {
        const float a0 = a[i * 4 + 0], a1 = a[i * 4 + 1], a2 = a[i * 4 + 2], a3 = a[i * 4 + 3];
        r[i * 4 + 0] = a0 * b[0] + a1 * b[4] + a2 * b[8]  + a3 * b[12];
        r[i * 4 + 1] = a0 * b[1] + a1 * b[5] + a2 * b[9]  + a3 * b[13];
        r[i * 4 + 2] = a0 * b[2] + a1 * b[6] + a2 * b[10] + a3 * b[14];
        r[i * 4 + 3] = a0 * b[3] + a1 * b[7] + a2 * b[11] + a3 * b[15];
    }
    memcpy(out, r, sizeof r);
}

static void invert_affine(const float m[16], float out[16])
{
    const float *a = m;
    double det = a[0] * (a[5] * a[10] - a[6] * a[9]) - a[1] * (a[4] * a[10] - a[6] * a[8]) +
        a[2] * (a[4] * a[9] - a[5] * a[8]);
    double inv = det != 0 ? 1.0 / det : 0;
    float r[16] = {0};
    r[0] = (float)((a[5] * a[10] - a[6] * a[9]) * inv);
    r[1] = (float)((a[2] * a[9] - a[1] * a[10]) * inv);
    r[2] = (float)((a[1] * a[6] - a[2] * a[5]) * inv);
    r[4] = (float)((a[6] * a[8] - a[4] * a[10]) * inv);
    r[5] = (float)((a[0] * a[10] - a[2] * a[8]) * inv);
    r[6] = (float)((a[2] * a[4] - a[0] * a[6]) * inv);
    r[8] = (float)((a[4] * a[9] - a[5] * a[8]) * inv);
    r[9] = (float)((a[1] * a[8] - a[0] * a[9]) * inv);
    r[10] = (float)((a[0] * a[5] - a[1] * a[4]) * inv);
    for (unsigned c = 0; c < 3; ++c)
        r[12 + c] = -(m[12] * r[c] + m[13] * r[4 + c] + m[14] * r[8 + c]);
    r[15] = 1.0f;
    memcpy(out, r, sizeof r);
}

static void swing(const float a[3], const float b[3], float m[16])
{
    memset(m, 0, 64);
    m[15] = 1.0f;
    double c = (double)a[0] * b[0] + (double)a[1] * b[1] + (double)a[2] * b[2];
    float axis[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    if (1.0 + c <= 1e-6) {
        unsigned least = 0;
        for (unsigned i = 1; i < 3; ++i) if (fabsf(a[i]) < fabsf(a[least])) least = i;
        float basis[3] = {0};
        basis[least] = 1.0f;
        float x[3] = {a[1] * basis[2] - a[2] * basis[1], a[2] * basis[0] - a[0] * basis[2],
            a[0] * basis[1] - a[1] * basis[0]};
        float l = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
        for (unsigned i = 0; i < 3; ++i) x[i] /= l;
        for (unsigned r = 0; r < 3; ++r)
            for (unsigned k = 0; k < 3; ++k) m[r * 4 + k] = 2.0f * x[r] * x[k] - (float)(r == k);
        return;
    }
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 3; ++k)
            m[r * 4 + k] = (float)((r == k ? c : 0.0) + (double)axis[r] * axis[k] / (1.0 + c));
    for (unsigned i = 0; i < 3; ++i) {
        unsigned u = (i + 1) % 3, v = (i + 2) % 3;
        m[u * 4 + v] += axis[i];
        m[v * 4 + u] -= axis[i];
    }
}

static void blend(const float a[16], const float b[16], float w, float out[16])
{
    float at[16] = {0}, rel[16], rot[16] = {0};
    for (unsigned r = 0; r < 3; ++r) for (unsigned c = 0; c < 3; ++c) at[r * 4 + c] = a[c * 4 + r];
    at[15] = 1.0f;
    recomp_costume_mat_mul(b, at, rel);
    float axis[3] = {rel[6] - rel[9], rel[8] - rel[2], rel[1] - rel[4]};
    float len = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
    if (len > 0.0f) for (unsigned i = 0; i < 3; ++i) axis[i] /= len;
    float cosine = (rel[10] + rel[5] + rel[0] - 1.0f) * 0.5f;
    double angle = atan2((double)len * 0.5, cosine) * w;
    float s = (float)sin(angle), c = (float)cos(angle);
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 3; ++k) rot[r * 4 + k] = (r == k ? c : 0.0f) + (1.0f - c) * axis[r] * axis[k];
    for (unsigned i = 0; i < 3; ++i) {
        unsigned u = (i + 1) % 3, v = (i + 2) % 3;
        rot[u * 4 + v] += s * axis[i];
        rot[v * 4 + u] -= s * axis[i];
    }
    rot[15] = 1.0f;
    float result[16];
    recomp_costume_mat_mul(rot, a, result);
    for (unsigned i = 12; i < 15; ++i) result[i] = (1.0f - w) * a[i] + w * b[i];
    result[15] = 1.0f;
    memcpy(out, result, sizeof result);
}

static void turn(const float v[3], const float k[3], float angle, float out[3])
{
    const float c = cosf(angle), s = sinf(angle), d = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
    const float x[3] = {k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
    for (unsigned i = 0; i < 3; ++i) out[i] = v[i] * c + x[i] * s + k[i] * d * (1.0f - c);
}

void recomp_costume_hand_shift(const float game_bone[16], const float doax_bone[16], float shift[3])
{
    for (unsigned i = 0; i < 3u; ++i) {
        const float *row = game_bone + 4u * i;
        float dot = 0.0f, len2 = 0.0f;
        for (unsigned c = 0; c < 3u; ++c) {
            dot += (doax_bone[12 + c] - game_bone[12 + c]) * row[c];
            len2 += row[c] * row[c];
        }
        shift[i] = len2 > 1e-12f ? dot / len2 : 0.0f;
    }
}

bool recomp_costume_part_is_head(const RecompCostumePart *p)
{
    const uint32_t b = p->bones[0];
    if (p->world_count == 1u && (b == 1u || b == 17u || b == 21u)) return true;
    return p->world_count == 1u && b == 0u && p->soft && p->soft_params[0] < 100.0f;
}

static bool is_body(const RecompCostumePart *p)
{
    const float *m = p->material;
    if (!p->has_material || (p->flags & 16u)) return false;
    for (unsigned c = 0; c < 3; ++c)
        if (fabsf(m[c] - 1.0f) > 0.01f || fabsf(m[4 + c] - 1.0f) > 0.01f || m[8 + c] > 0.2f) return false;
    return true;
}

bool recomp_costume_part_is_skin(const RecompCostumePart *p)
{
    static int match = -1;
    if (match < 0) { const char *t = getenv("RECOMP_COSTUME_SKIN_MATCH"); match = !(t && *t == '0'); }
    return match && is_body(p);
}

bool recomp_costume_part_is_foot(const RecompCostumePart *p)
{
    const uint32_t b = p->bones[0];
    return !(p->flags & 16u) && (b == 3u || b == 9u || b == 18u || b == 22u);
}

static bool env_default_on(int *cache, const char *name)
{
    if (*cache < 0) {
        const char *t = getenv(name);
        *cache = !(t && *t == '0');
    }
    return *cache != 0;
}

static bool chest_placement_enabled(void) { static int on = -1; return env_default_on(&on, "RECOMP_CHEST_PLACE"); }
static bool neck_follow_enabled(void) { static int on = -1; return env_default_on(&on, "RECOMP_NECK_FOLLOW"); }
/* The costume pictures pose suits on their own thread, beside the game. */
static bool skirt_physics_enabled(void) { static _Thread_local int on = -1; return env_default_on(&on, "RECOMP_SKIRT_PHYSICS"); }

static bool chest_to_head(RecompCostumeAsset *a, float out[16])
{
    if (!a->chest_to_head_state) {
        a->chest_to_head_state = -1;
        for (uint32_t i = 0; i < a->part_count && a->chest_to_head_state < 0; ++i) {
            const RecompCostumePart *p = &a->parts[i];
            int c = -1, h = -1;
            for (uint32_t k = 0; k < p->world_count; ++k) {
                if (p->bones[k] == 0u) c = (int)k;
                if (p->bones[k] == 1u) h = (int)k;
            }
            if (c < 0 || h < 0) continue;
            float inverse[16];
            invert_affine(p->offsets[c], inverse);
            recomp_costume_mat_mul(inverse, p->offsets[h], a->chest_to_head);
            a->chest_to_head_state = 1;
        }
    }
    if (a->chest_to_head_state > 0) memcpy(out, a->chest_to_head, sizeof a->chest_to_head);
    return a->chest_to_head_state > 0;
}

/* DOAXBV's 32-bone bank posed by DOA2U's skeleton: DOA2U shares DOAXBV's
   identity limb local axes, so bones 0..14 copy directly, then hierarchy and
   helper bones (16, 18, 19, 20, 22, 23, 24..31) are synthesized. */
static void doax_bank(const RecompCostumeAsset *a,
    const float game[RECOMP_COSTUME_DOAX_BONES][16], float b[RECOMP_COSTUME_DOAX_BONES][16])
{
    memset(b, 0, sizeof(float) * RECOMP_COSTUME_DOAX_BONES * 16);
    memcpy(b, game, 15u * sizeof b[0]);
    for (uint32_t h = 0; h < a->hierarchy_count; ++h) {
        const uint32_t bone = a->hierarchy_bone[h], parent = a->hierarchy_parent[h];
        int relative = -1, extra = -1;
        for (uint32_t i = 0; i < a->relative_count; ++i) {
            if (a->relative_bone[i] != bone) continue;
            if (a->relative_parent[i] == parent) relative = (int)i;
            else extra = (int)i;
        }
        if (relative >= 0) {
            if (extra < 0 && parent == 0u && (bone == 16u || bone == 20u)) {
                /* DOA2U's 15-bone palette omits clavicles (16, 20), and the
                   recipe's relative matrices capture arbitrary idle-frame tilts
                   while part offsets are pure translations. Keep each clavicle
                   aligned to the chest so shoulders do not drop or yaw across
                   suits and girls, and chest/clavicle seams stay aligned. */
                const float *t = a->relative[relative] + 12, *pm = b[parent];
                for (unsigned r = 0; r < 3; ++r)
                    memcpy(b[bone] + r * 4, pm + r * 4, 3 * sizeof(float));
                for (unsigned c = 0; c < 3; ++c)
                    b[bone][12 + c] = t[0] * pm[c] + t[1] * pm[4 + c] + t[2] * pm[8 + c] + pm[12 + c];
                b[bone][15] = 1.0f;
                continue;
            }
            recomp_costume_mat_mul(a->relative[relative], b[parent], b[bone]);
            static _Thread_local int neck = -1;
            if (neck < 0) { const char *t = getenv("RECOMP_COSTUME_NECK"); neck = t ? atoi(t) : 50; }
            if (extra >= 0 && a->relative_parent[extra] < 15u && neck > 0) {
                float carried[16], mid[16];
                recomp_costume_mat_mul(a->relative[extra], b[a->relative_parent[extra]], carried);
                blend(b[bone], carried, (float)neck / 100.0f, mid);
                memcpy(mid + 12, b[bone] + 12, 3 * sizeof(float));
                memcpy(b[bone], mid, sizeof mid);
            }
            continue;
        }
        const float *o = a->hierarchy_offset[h], *pm = b[parent];
        for (unsigned c = 0; c < 3; ++c)
            b[bone][12 + c] = o[0] * pm[c] + o[1] * pm[4 + c] + o[2] * pm[8 + c] + pm[12 + c];
    }
    for (uint32_t i = 0; i < a->relative_count; ++i) {
        bool placed = false;
        for (uint32_t h = 0; h < a->hierarchy_count; ++h) placed |= a->hierarchy_bone[h] == a->relative_bone[i];
        if (!placed) recomp_costume_mat_mul(a->relative[i], b[a->relative_parent[i]], b[a->relative_bone[i]]);
    }
    static const unsigned links[4][3] = {{26, 16, 8}, {27, 20, 14}, {24, 5, 4}, {25, 11, 10}};
    for (unsigned i = 0; i < 4; ++i) {
        float s[16];
        swing(b[links[i][1]], b[links[i][2]], s);
        recomp_costume_mat_mul(b[links[i][1]], s, b[links[i][0]]);
        memcpy(b[links[i][0]] + 12, b[links[i][2]] + 12, 4 * sizeof(float));
    }
    blend(b[8], b[26], 0.5f, b[30]);
    blend(b[14], b[27], 0.5f, b[31]);
    blend(b[4], b[24], 0.5f, b[4]);
    blend(b[10], b[25], 0.5f, b[10]);
    memcpy(b[24], b[4], 64);
    memcpy(b[25], b[10], 64);
    memcpy(b[28], b[24], 64);
    memcpy(b[29], b[25], 64);
    memcpy(b[28] + 12, b[5] + 12, 16);
    memcpy(b[29] + 12, b[11] + 12, 16);
}

static void attach_head(RecompCostumeAsset *a,
    const float game[RECOMP_COSTUME_DOAX_BONES][16], float b[RECOMP_COSTUME_DOAX_BONES][16])
{
    static int debug = -1;
    static bool has_up, has_forward;
    static float env_up, env_forward;
    if (debug < 0) {
        const char *t;
        debug = getenv("RECOMP_COSTUME_DEBUG") != NULL;
        t = getenv("RECOMP_COSTUME_HEAD_UP");
        if (t) { has_up = true; env_up = (float)atof(t) / 100.0f; }
        t = getenv("RECOMP_COSTUME_HEAD_FORWARD");
        if (t) { has_forward = true; env_forward = (float)atof(t) / 100.0f; }
    }
    if (debug) {
        float g = 0.0f;
        for (unsigned c = 0; c < 3; ++c)
            g += (game[1][12 + c] - b[1][12 + c]) * (game[1][12 + c] - b[1][12 + c]);
        static unsigned n;
        if (n++ % 300 == 0) fprintf(stderr, "recomp costume head gap: %.3f\n", sqrtf(g));
    }
    const float up = has_up ? env_up : a->head_up;
    const float forward = has_forward ? env_forward : a->head_forward;
    float natural[3];
    memcpy(natural, b[1] + 12, sizeof natural);
    for (unsigned c = 0; c < 3; ++c)
        b[1][12 + c] = game[1][12 + c] + up * game[1][4 + c] + forward * game[1][8 + c];
    static const unsigned upper[] = {0, 4, 5, 8, 10, 11, 14, 16, 17, 19, 20, 21, 24, 25, 26, 27, 28, 29, 30, 31};
    float j[16];
    if (chest_placement_enabled() && chest_to_head(a, j)) {
        float inverse_j[16];
        invert_affine(j, inverse_j);
        const float pivot[3] = {0.0f, -up, -forward};
        float in_chest[3], delta[3];
        for (unsigned c = 0; c < 3; ++c)
            in_chest[c] = pivot[0] * inverse_j[c] + pivot[1] * inverse_j[4 + c] +
                pivot[2] * inverse_j[8 + c] + inverse_j[12 + c];
        for (unsigned c = 0; c < 3; ++c)
            delta[c] = game[1][12 + c] -
                (in_chest[0] * b[0][c] + in_chest[1] * b[0][4 + c] + in_chest[2] * b[0][8 + c] + b[0][12 + c]);
        for (size_t i = 0; i < sizeof upper / sizeof upper[0]; ++i)
            for (unsigned c = 0; c < 3; ++c) b[upper[i]][12 + c] += delta[c];
        for (unsigned c = 0; c < 3; ++c) b[23][12 + c] += 0.5f * delta[c];
        return;
    }
    float w[3], rise = 0.0f;
    for (unsigned c = 0; c < 3; ++c) w[c] = b[1][12 + c] - natural[c];
    for (unsigned c = 0; c < 3; ++c) rise += w[c] * b[0][4 + c];
    static int torso = -1;
    if (!env_default_on(&torso, "RECOMP_COSTUME_TORSO_FIX")) return;
    rise = fminf(fmaxf(rise, 0.0f), 0.04f);
    for (size_t i = 0; i < sizeof upper / sizeof upper[0]; ++i)
        for (unsigned c = 0; c < 3; ++c) b[upper[i]][12 + c] += rise * b[0][4 + c];
    for (unsigned c = 0; c < 3; ++c) b[23][12 + c] += 0.5f * rise * b[0][4 + c];
}

static float smooth_ramp(float x, float none, float full)
{
    const float t = clamp01((x - none) / (full - none));
    return t * t * (3.0f - 2.0f * t);
}

static void neck_follow_amount(const float q[16], const float joint[3], const float pos[3],
    float h[3], float *twist)
{
    for (unsigned c = 0; c < 3; ++c)
        h[c] = pos[0] * q[c] + pos[1] * q[4 + c] + pos[2] * q[8 + c] + q[12 + c];
    const float x = h[0] - joint[0], z = h[2] - joint[2], r = sqrtf(x * x + z * z);
    *twist = smooth_ramp(h[1], joint[1] - NECK_FOLLOW_SPAN_MM / 1000.0f, joint[1]) *
        smooth_ramp(r, NECK_FOLLOW_RADIUS_NONE_MM / 1000.0f, NECK_FOLLOW_RADIUS_FULL_MM / 1000.0f);
}

static bool neck_frame(RecompCostumeAsset *a, const RecompCostumePart *p, float q[16])
{
    for (uint32_t k = 0; k < p->world_count; ++k)
        if (p->bones[k] == 1u) { memcpy(q, p->offsets[k], 64); return true; }
    float j[16];
    for (uint32_t k = 0; k < p->world_count; ++k)
        if (p->bones[k] == 0u && chest_to_head(a, j)) {
            recomp_costume_mat_mul(p->offsets[k], j, q);
            return true;
        }
    return false;
}

typedef struct NeckCarriage {
    float chest[16];
    float axis[3], angle, pivot[3], shift[3];
} NeckCarriage;

static bool neck_carriage(RecompCostumeAsset *a, const float bank[RECOMP_COSTUME_DOAX_BONES][16], NeckCarriage *n)
{
    float j[16], inverse_j[16], inverse_chest[16], rel[16];
    if (!chest_to_head(a, j)) return false;
    invert_affine(j, inverse_j);
    recomp_costume_mat_mul(inverse_j, bank[0], n->chest);
    invert_affine(n->chest, inverse_chest);
    recomp_costume_mat_mul(bank[1], inverse_chest, rel);
    const float c = fminf(fmaxf((rel[0] + rel[5] + rel[10] - 1.0f) * 0.5f, -1.0f), 1.0f);
    n->angle = acosf(c);
    float k[3] = {rel[6] - rel[9], rel[8] - rel[2], rel[1] - rel[4]};
    const float l = sqrtf(k[0] * k[0] + k[1] * k[1] + k[2] * k[2]);
    if (l > 1e-6f) for (unsigned i = 0; i < 3; ++i) n->axis[i] = k[i] / l;
    else { n->axis[0] = 1.0f; n->axis[1] = n->axis[2] = 0.0f; n->angle = 0.0f; }
    const float pivot[3] = {0.0f, -a->head_up, -a->head_forward};
    memcpy(n->pivot, pivot, sizeof pivot);
    for (unsigned i = 0; i < 3; ++i)
        n->shift[i] = pivot[0] * rel[i] + pivot[1] * rel[4 + i] + pivot[2] * rel[8 + i] + rel[12 + i] - pivot[i];
    return true;
}

static void turn_cs(const float v[3], const float k[3], float c, float s, float out[3])
{
    const float omc = 1.0f - c;
    const float d = k[0] * v[0] + k[1] * v[1] + k[2] * v[2];
    const float x[3] = {k[1] * v[2] - k[2] * v[1], k[2] * v[0] - k[0] * v[2], k[0] * v[1] - k[1] * v[0]};
    for (unsigned i = 0; i < 3; ++i) out[i] = v[i] * c + x[i] * s + k[i] * d * omc;
}

static void carry_both(const NeckCarriage *n, const float h[3], const float hn[3], float twist,
    float turned[3], float turned_n[3], float chest[3], float chest_n[3])
{
    const float ang = twist * n->angle;
    const float c = cosf(ang), s = sinf(ang);
    const float v[3] = {h[0] - n->pivot[0], h[1] - n->pivot[1], h[2] - n->pivot[2]};
    float t[3], tn[3];
    turn_cs(v, n->axis, c, s, t);
    for (unsigned i = 0; i < 3; ++i) t[i] += n->pivot[i] + twist * n->shift[i];
    turn_cs(hn, n->axis, c, s, tn);
    const float *m = n->chest;
    for (unsigned i = 0; i < 3; ++i) {
        turned[i] = t[0] * m[i] + t[1] * m[4 + i] + t[2] * m[8 + i] + m[12 + i];
        turned_n[i] = tn[0] * m[i] + tn[1] * m[4 + i] + tn[2] * m[8 + i];
        chest[i] = h[0] * m[i] + h[1] * m[4 + i] + h[2] * m[8 + i] + m[12 + i];
        chest_n[i] = hn[0] * m[i] + hn[1] * m[4 + i] + hn[2] * m[8 + i];
    }
}

static float neck_twist_factor(const NeckCarriage *n, float base_twist, float neck)
{
    if (n->angle <= 1e-4f) return base_twist;
    const float alone = fminf(n->angle, (float)NECK_ALONE_DEGREES * 3.14159265f / 180.0f);
    return (alone * neck + (n->angle - alone) * base_twist) / n->angle;
}

static void apply_neck_follow_entry(const NeckCarriage *n, const RecompCostumePart *p,
    const float h[3], const float hn[3], float base_twist, float neck,
    const float pos[3], const float nrm[3], const float wt[RECOMP_COSTUME_MAX_WORLDS],
    uint32_t weights, const float m[RECOMP_COSTUME_MAX_WORLDS][16], float out[6])
{
    const float twist = neck_twist_factor(n, base_twist, neck);
    if (twist <= 0.0f) return;
    float turned[3], turned_n[3], chest[3], chest_n[3];
    carry_both(n, h, hn, twist, turned, turned_n, chest, chest_n);
    for (uint32_t k = 0; k <= weights && p->world_count > 1u; ++k) {
        if (p->bones[k] != 19u && p->bones[k] != 1u) continue;
        const float *a = m[k];
        for (unsigned i = 0; i < 3; ++i) {
            out[i] += wt[k] * (chest[i] - (pos[0] * a[i] + pos[1] * a[4 + i] + pos[2] * a[8 + i] + a[12 + i]));
            out[3 + i] += wt[k] * (chest_n[i] - (nrm[0] * a[i] + nrm[1] * a[4 + i] + nrm[2] * a[8 + i]));
        }
    }
    if (p->world_count == 1u && (p->bones[0] == 19u || p->bones[0] == 1u)) {
        memcpy(out, chest, sizeof chest);
        memcpy(out + 3, chest_n, sizeof chest_n);
    }
    for (unsigned i = 0; i < 3; ++i) {
        out[i] += turned[i] - chest[i];
        out[3 + i] += turned_n[i] - chest_n[i];
    }
}

static void neck_follow(const NeckCarriage *n, const float q[16], const RecompCostumePart *p,
    const float pos[3], const float nrm[3], const float wt[RECOMP_COSTUME_MAX_WORLDS],
    uint32_t weights, const float m[RECOMP_COSTUME_MAX_WORLDS][16], float out[6])
{
    if (p->flags & 16u) return;
    float h[3], hn[3], base_twist;
    neck_follow_amount(q, n->pivot, pos, h, &base_twist);
    float share = 0.0f;
    if (p->world_count == 1u) share = p->bones[0] == 19u || p->bones[0] == 1u ? 1.0f : 0.0f;
    else for (uint32_t k = 0; k <= weights; ++k) if (p->bones[k] == 19u || p->bones[k] == 1u) share += wt[k];
    share = clamp01(share);
    const float neck = share * share * (3.0f - 2.0f * share);
    if (base_twist <= 0.0f && neck <= 0.0f) return;
    for (unsigned i = 0; i < 3; ++i) hn[i] = nrm[0] * q[i] + nrm[1] * q[4 + i] + nrm[2] * q[8 + i];
    apply_neck_follow_entry(n, p, h, hn, base_twist, neck, pos, nrm, wt, weights, m, out);
}

static void build_follow_cache(RecompCostumeAsset *a, RecompCostumePart *p,
    const float q[16], const RecompD3dVertexLayout *layout, uint32_t weights)
{
    p->follow_cached = true;
    p->follow_count = 0u;
    p->follow_list = NULL;
    if ((p->flags & 16u) || !p->vertex_count) return;
    const float pivot[3] = {0.0f, -a->head_up, -a->head_forward};
    RecompCostumeFollowVertex *tmp = NULL;
    uint32_t count = 0u, cap = 0u;
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        const uint8_t *src = p->vertices + (size_t)v * p->stride;
        float pos[3], nrm[3] = {0, 0, 0}, wt[RECOMP_COSTUME_MAX_WORLDS] = {1, 0, 0, 0};
        memcpy(pos, src, 12);
        if (layout->normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(nrm, src + layout->normal_offset, 12);
        if (weights) {
            float rest = 1.0f;
            memcpy(wt, src + 12, weights * 4u);
            for (uint32_t k = 0; k < weights; ++k) rest -= wt[k];
            wt[weights] = rest;
        }
        float h[3], base_twist;
        neck_follow_amount(q, pivot, pos, h, &base_twist);
        float share = 0.0f;
        if (p->world_count == 1u) share = p->bones[0] == 19u || p->bones[0] == 1u ? 1.0f : 0.0f;
        else for (uint32_t k = 0; k <= weights; ++k) if (p->bones[k] == 19u || p->bones[k] == 1u) share += wt[k];
        share = clamp01(share);
        const float neck = share * share * (3.0f - 2.0f * share);
        if (base_twist <= 0.0f && neck <= 0.0f) continue;
        if (count == cap) {
            const uint32_t next_cap = cap ? cap * 2u : 64u;
            RecompCostumeFollowVertex *grown = realloc(tmp, (size_t)next_cap * sizeof *grown);
            if (!grown) {
                free(tmp);
                p->follow_cached = false;
                return;
            }
            tmp = grown;
            cap = next_cap;
        }
        RecompCostumeFollowVertex *e = &tmp[count++];
        e->vertex = v;
        e->base_twist = base_twist;
        e->neck = neck;
        memcpy(e->h, h, sizeof h);
        for (unsigned i = 0; i < 3; ++i)
            e->hn[i] = nrm[0] * q[i] + nrm[1] * q[4 + i] + nrm[2] * q[8 + i];
    }
    if (count > 0u) {
        RecompCostumeFollowVertex *shrunk = realloc(tmp, (size_t)count * sizeof *shrunk);
        p->follow_list = shrunk ? shrunk : tmp;
        p->follow_count = count;
    } else {
        free(tmp);
    }
}

static const float *part_chest_bind(const RecompCostumePart *p)
{
    for (uint32_t k = 0u; k < p->world_count; ++k)
        if (p->bones[k] == 0u) return p->offsets[k];
    return NULL;
}

static void eval_breast_morph(const float delta[6][3], float chest_x,
    const float weights[2][3], float out[3])
{
    float t = clamp01((chest_x + 0.03f) / 0.06f);
    t = t * t * (3.0f - 2.0f * t);
    float w[3];
    for (unsigned c = 0u; c < 3u; ++c)
        w[c] = (1.0f - t) * weights[0][c] + t * weights[1][c];
    out[0] = out[1] = out[2] = 0.0f;
    for (unsigned ax = 0u; ax < 3u; ++ax) {
        if (w[ax] > 0.0f) {
            const float *d = delta[ax * 2u];
            for (unsigned c = 0u; c < 3u; ++c) out[c] += w[ax] * d[c];
        } else if (w[ax] < 0.0f) {
            const float *d = delta[ax * 2u + 1u];
            for (unsigned c = 0u; c < 3u; ++c) out[c] -= w[ax] * d[c];
        }
    }
}

static void skin_part(RecompCostumeAsset *a, RecompCostumePart *p,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], const float *soft_offset,
    const float (*breast_weights)[3],
    const NeckCarriage *carriage, const float hand_weights[2],
    const RecompCostumeHandBind *hand_bind, const float *hand_delta)
{
    RecompD3dVertexLayout layout;
    if (!recomp_d3d_fvf_layout(p->fvf, &layout)) { p->vertex_count = 0; return; }
    float m[RECOMP_COSTUME_MAX_WORLDS][16];
    float inverse[RECOMP_COSTUME_MAX_WORLDS][16]; /* its transpose turns normals, also on a stretched bone */
    for (uint32_t w = 0; w < p->world_count; ++w) {
        recomp_costume_mat_mul(p->offsets[w], bank[p->bones[w]], m[w]);
        invert_affine(m[w], inverse[w]);
    }
    const uint32_t weights = layout.blend_weight_count < p->world_count ? layout.blend_weight_count : p->world_count - 1u;
    float hang_axis[3] = {0, 0, 0}, hang_angle = 0.0f;
    if (p->soft && p->hang && p->world_count == 1u && p->soft_params[0] < 100.0f) {
        const float *r = bank[p->bones[0]], *q = p->source_rotation;
        float now[3] = {r[1], r[5], r[9]}, then[3] = {q[1], q[4], q[7]};
        float ln = sqrtf(now[0] * now[0] + now[1] * now[1] + now[2] * now[2]);
        if (ln > 0.0f) for (unsigned c = 0; c < 3; ++c) now[c] /= ln;
        hang_axis[0] = then[1] * now[2] - then[2] * now[1];
        hang_axis[1] = then[2] * now[0] - then[0] * now[2];
        hang_axis[2] = then[0] * now[1] - then[1] * now[0];
        float sine = sqrtf(hang_axis[0] * hang_axis[0] + hang_axis[1] * hang_axis[1] + hang_axis[2] * hang_axis[2]);
        float cosine = then[0] * now[0] + then[1] * now[1] + then[2] * now[2];
        hang_angle = atan2f(sine, cosine);
        if (sine > 1e-6f) for (unsigned c = 0; c < 3; ++c) hang_axis[c] /= sine;
        else hang_angle = 0.0f;
    }
    float neck_q[16];
    const bool follow = carriage != NULL && neck_frame(a, p, neck_q);
    const bool use_follow_cache = follow && !p->joint && !p->leg_count && !p->fist && !p->breast_morph_count;
    if (use_follow_cache && !p->follow_cached)
        build_follow_cache(a, p, neck_q, &layout, weights);
    const bool apply_sparse = use_follow_cache && p->follow_cached;
    const bool need_follow_delta = follow && !(p->flags & 16u) && (!apply_sparse || p->follow_count > 0u);
    if (need_follow_delta && !p->follow_delta)
        p->follow_delta = calloc((size_t)p->vertex_count * 3u + 3u, sizeof(float));
    if (!need_follow_delta && p->follow_delta && p->follow_delta_dirty) {
        memset(p->follow_delta, 0, (size_t)p->vertex_count * 3u * sizeof(float));
        p->follow_delta_dirty = false;
    }
    if (need_follow_delta) p->follow_delta_dirty = true;
    const float *chest_bind = breast_weights && p->breast_morph_count ? part_chest_bind(p) : NULL;
    float fallback_bind_x = 0.0f;
    if (breast_weights && p->breast_morph_count && !chest_bind && p->world_count) {
        float rest[RECOMP_COSTUME_DOAX_BONES][3];
        recomp_costume_rest_bones(a, rest);
        fallback_bind_x = p->offsets[0][12] + rest[p->bones[0]][0] - rest[0][0];
    }
    uint32_t fi = 0u, bi = 0u;
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        const uint8_t *src = p->vertices + (size_t)v * p->stride;
        float pos[3], nrm[3] = {0, 0, 0}, uv[2] = {0, 0}, wt[RECOMP_COSTUME_MAX_WORLDS] = {1, 0, 0, 0};
        memcpy(pos, src, 12);
        if (breast_weights && bi < p->breast_morph_count && p->breast_morph[bi].vertex == v) {
            /* Normals stay at rest, matching DOAX2's position-only morph streams and DOAXBV soft parts. */
            const float cx = chest_bind
                ? pos[0] * chest_bind[0] + pos[1] * chest_bind[4] + pos[2] * chest_bind[8] + chest_bind[12]
                : (p->world_count
                    ? pos[0] * p->offsets[0][0] + pos[1] * p->offsets[0][4] + pos[2] * p->offsets[0][8] + fallback_bind_x
                    : pos[0]);
            float md[3];
            eval_breast_morph(p->breast_morph[bi].delta, cx, breast_weights, md);
            for (unsigned c = 0u; c < 3u; ++c) pos[c] += md[c];
            ++bi;
        }
        if (hand_bind && hand_delta) {
            const RecompCostumeHandBind *hb = &hand_bind[v];
            for (unsigned j = 0u; j < RECOMP_COSTUME_HAND_K; ++j) {
                const float w = hb->w[j];
                if (w == 0.0f) break;
                const float *d = hand_delta + 3u * hb->idx[j];
                for (unsigned c = 0u; c < 3u; ++c) pos[c] += w * d[c];
            }
        } else if (p->fist) {
            for (unsigned c = 0; c < 3; ++c)
                pos[c] += hand_weights[0] * p->fist[3u * v + c] + hand_weights[1] * p->flat[3u * v + c];
        }
        if (layout.normal_offset != RECOMP_D3D_FVF_ABSENT) memcpy(nrm, src + layout.normal_offset, 12);
        if (layout.texcoord_offset != RECOMP_D3D_FVF_ABSENT) memcpy(uv, src + layout.texcoord_offset, 8);
        if (weights) {
            float rest = 1.0f;
            memcpy(wt, src + 12, weights * 4u);
            for (uint32_t k = 0; k < weights; ++k) rest -= wt[k];
            wt[weights] = rest;
        }
        float *out = p->skinned + (size_t)v * 8u;
        memset(out, 0, 6 * sizeof(float));
        for (uint32_t k = 0; k <= weights; ++k) {
            const float *mk = m[k], *ik = inverse[k];
            for (unsigned c = 0; c < 3; ++c) {
                out[c] += wt[k] * (pos[0] * mk[c] + pos[1] * mk[4 + c] + pos[2] * mk[8 + c] + mk[12 + c]);
                out[3 + c] += wt[k] * (nrm[0] * ik[c * 4] + nrm[1] * ik[c * 4 + 1] + nrm[2] * ik[c * 4 + 2]);
            }
        }
        if (p->soft && p->world_count > 1u && soft_offset && p->mask[v] > 0.0f) {
            const float *r = bank[0], w = p->mask[v];
            for (unsigned c = 0; c < 3; ++c)
                out[c] += w * (soft_offset[0] * r[c] + soft_offset[1] * r[4 + c] + soft_offset[2] * r[8 + c]);
        } else if (p->soft && p->world_count == 1u && p->mask[v] > 0.0f) {
            const float w = p->mask[v];
            const float *o = p->offsets[0], *r = bank[p->bones[0]];
            float local[3], ln[3];
            for (unsigned c = 0; c < 3; ++c) {
                local[c] = pos[0] * o[c] + pos[1] * o[4 + c] + pos[2] * o[8 + c] + o[12 + c];
                ln[c] = nrm[0] * o[c] + nrm[1] * o[4 + c] + nrm[2] * o[8 + c];
            }
            if (hang_angle > 1e-3f) {
                float d[3] = {local[0] - p->anchor[0], local[1] - p->anchor[1], local[2] - p->anchor[2]};
                float td[3], tn[3];
                turn(d, hang_axis, hang_angle * w, td);
                turn(ln, hang_axis, hang_angle * w, tn);
                memcpy(ln, tn, sizeof ln);
                for (unsigned c = 0; c < 3; ++c) local[c] = p->anchor[c] + td[c];
            }
            if (soft_offset)
                for (unsigned c = 0; c < 3; ++c) local[c] += w * soft_offset[c];
            for (unsigned c = 0; c < 3; ++c) {
                out[c] = local[0] * r[c] + local[1] * r[4 + c] + local[2] * r[8 + c] + r[12 + c];
                out[3 + c] = ln[0] * r[c] + ln[1] * r[4 + c] + ln[2] * r[8 + c];
            }
        }
        if (follow) {
            if (apply_sparse) {
                if (fi < p->follow_count && p->follow_list[fi].vertex == v) {
                    const RecompCostumeFollowVertex *fe = &p->follow_list[fi++];
                    const float before[3] = {out[0], out[1], out[2]};
                    apply_neck_follow_entry(carriage, p, fe->h, fe->hn, fe->base_twist, fe->neck,
                        pos, nrm, wt, weights, m, out);
                    if (p->follow_delta)
                        for (unsigned c = 0; c < 3; ++c) p->follow_delta[3u * v + c] = out[c] - before[c];
                }
            } else {
                const float before[3] = {out[0], out[1], out[2]};
                neck_follow(carriage, neck_q, p, pos, nrm, wt, weights, m, out);
                if (p->follow_delta)
                    for (unsigned c = 0; c < 3; ++c) p->follow_delta[3u * v + c] = out[c] - before[c];
            }
        }
        const float l = sqrtf(out[3] * out[3] + out[4] * out[4] + out[5] * out[5]);
        if (l > 0.0f) for (unsigned c = 3; c < 6; ++c) out[c] /= l;
        out[6] = uv[0];
        out[7] = uv[1];
    }
}

/* The bind that puts a chest-physics part's vertices in the chest bone's space,
   or NULL for any other part. */
static const float *soft_chest_bind(const RecompCostumePart *p)
{
    if (!p->soft || !p->mask || p->soft_params[0] < 100.0f) return NULL;
    for (uint32_t k = 0; k < p->world_count; ++k) if (p->bones[k] == 0u) return p->offsets[k];
    return NULL;
}

static void rest_position(const RecompCostumePart *p, const float bind[16], uint32_t v, float out[3])
{
    float pos[3];
    memcpy(pos, p->vertices + (size_t)v * p->stride, 12);
    for (unsigned c = 0; c < 3; ++c)
        out[c] = pos[0] * bind[c] + pos[1] * bind[4 + c] + pos[2] * bind[8 + c] + bind[12 + c];
}

/* The recipes' softness masks were captured per part, so skin can swing further
   than the fabric over it and show through. Fabric within 1 cm of the skin
   takes the skin's softness, fading back to its own at 2 cm. */
static bool match_chest_softness(RecompCostumeAsset *a)
{
    enum { NEAREST = 6 };
    size_t count = 0;
    for (uint32_t i = 0; i < a->part_count; ++i)
        if (!(a->parts[i].flags & 16u) && soft_chest_bind(&a->parts[i])) count += a->parts[i].vertex_count;
    float (*skin)[4] = count ? malloc(count * sizeof *skin) : NULL;
    if (count && !skin) return false;
    if (!skin) return true;
    count = 0;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        const float *bind = soft_chest_bind(p);
        if ((p->flags & 16u) || !bind) continue;
        for (uint32_t v = 0; v < p->vertex_count; ++v, ++count) {
            rest_position(p, bind, v, skin[count]);
            skin[count][3] = p->mask[v];
        }
    }
    for (uint32_t i = 0; i < a->part_count; ++i) {
        RecompCostumePart *p = &a->parts[i];
        const float *bind = soft_chest_bind(p);
        if (!(p->flags & 16u) || !bind) continue;
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            float at[3], best[NEAREST], soft[NEAREST] = {0};
            rest_position(p, bind, v, at);
            for (unsigned k = 0; k < NEAREST; ++k) best[k] = INFINITY;
            for (size_t s = 0; s < count; ++s) {
                const float x = skin[s][0] - at[0], y = skin[s][1] - at[1], z = skin[s][2] - at[2];
                const float d = x * x + y * y + z * z;
                if (d >= best[NEAREST - 1]) continue;
                unsigned k = NEAREST - 1;
                for (; k > 0 && d < best[k - 1]; --k) { best[k] = best[k - 1]; soft[k] = soft[k - 1]; }
                best[k] = d;
                soft[k] = skin[s][3];
            }
            const float share = clamp01((0.02f - sqrtf(best[0])) / 0.01f);
            if (share == 0.0f) continue;
            float sum = 0.0f, total = 0.0f;
            for (unsigned k = 0; k < NEAREST && best[k] < INFINITY; ++k) {
                const float w = 1.0f / (best[k] + 1e-8f);
                sum += w * soft[k];
                total += w;
            }
            p->mask[v] += share * (sum / total - p->mask[v]);
        }
    }
    free(skin);
    return true;
}

typedef struct ChestMorphSample {
    float pos[3];
    float delta[6][3];
} ChestMorphSample;

/* Inverse-distance weighted 6-target skin morph sample within `reach` of `at`.
   Returns the nearest squared distance (or INFINITY if none in range) and writes
   the weighted delta and its peak absolute component when found. */
static float sample_chest_morph(const ChestMorphSample *skin, size_t count,
    const float at[3], float reach, float out[6][3], float *peak_out)
{
    enum { NEAREST = 6 };
    float best[NEAREST];
    size_t idx[NEAREST] = {0};
    for (unsigned k = 0; k < NEAREST; ++k) best[k] = INFINITY;
    for (size_t s = 0; s < count; ++s) {
        const float x = skin[s].pos[0] - at[0], y = skin[s].pos[1] - at[1], z = skin[s].pos[2] - at[2];
        const float d = x * x + y * y + z * z;
        if (d >= best[NEAREST - 1]) continue;
        unsigned k = NEAREST - 1;
        for (; k > 0 && d < best[k - 1]; --k) { best[k] = best[k - 1]; idx[k] = idx[k - 1]; }
        best[k] = d;
        idx[k] = s;
    }
    const float reach2 = reach * reach;
    if (best[0] >= reach2) return INFINITY;
    float sum[6][3] = {{0}}, total = 0.0f, peak = 0.0f;
    for (unsigned k = 0; k < NEAREST && best[k] < reach2; ++k) {
        const float w = 1.0f / (best[k] + 1e-8f);
        for (unsigned t = 0; t < 6u; ++t)
            for (unsigned c = 0; c < 3u; ++c)
                sum[t][c] += w * skin[idx[k]].delta[t][c];
        total += w;
    }
    for (unsigned t = 0; t < 6u; ++t)
        for (unsigned c = 0; c < 3u; ++c) {
            const float v = sum[t][c] / total;
            out[t][c] = v;
            if (fabsf(v) > peak) peak = fabsf(v);
        }
    if (peak_out) *peak_out = peak;
    return best[0];
}

/* Keeps DOAX2 suit cloth vertices (including sparse-omitted and unmorphed chest
   trim) locked to the underlying chest skin within 1 cm (fading back to their
   own morph at 2 cm), and binds chest-anchored chains, tied rope endpoints, and
   bone-0 MULTI_CLOTH pins to the nearest morphed chest point. */
static bool match_chest_morphs(RecompCostumeAsset *a)
{
    size_t count = 0;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (!(p->flags & 16u) && p->breast_morph_count && part_chest_bind(p)) count += p->vertex_count;
    }
    ChestMorphSample *skin = count ? calloc(count, sizeof *skin) : NULL;
    if (count && !skin) return false;
    if (!skin) return true;
    float m_lo[3] = {INFINITY, INFINITY, INFINITY}, m_hi[3] = {-INFINITY, -INFINITY, -INFINITY};
    count = 0;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        const float *bind = part_chest_bind(p);
        if ((p->flags & 16u) || !p->breast_morph_count || !bind) continue;
        uint32_t bi = 0u;
        for (uint32_t v = 0; v < p->vertex_count; ++v, ++count) {
            rest_position(p, bind, v, skin[count].pos);
            if (bi < p->breast_morph_count && p->breast_morph[bi].vertex == v) {
                memcpy(skin[count].delta, p->breast_morph[bi].delta, sizeof skin[count].delta);
                for (unsigned c = 0u; c < 3u; ++c) {
                    if (skin[count].pos[c] < m_lo[c]) m_lo[c] = skin[count].pos[c];
                    if (skin[count].pos[c] > m_hi[c]) m_hi[c] = skin[count].pos[c];
                }
                ++bi;
            }
        }
    }
    /* Stage all cloth morph buffers and pin bindings so OOM retries never double-blend. */
    RecompCostumeBreastMorph **staged = a->part_count ? calloc(a->part_count, sizeof *staged) : NULL;
    uint32_t *staged_count = a->part_count ? calloc(a->part_count, sizeof *staged_count) : NULL;
    bool *staged_same = a->part_count ? calloc(a->part_count, sizeof *staged_same) : NULL;
    bool ok = !a->part_count || (staged && staged_count && staged_same);
    for (uint32_t i = 0; i < a->part_count && ok; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        const float *bind = part_chest_bind(p);
        if (!(p->flags & 16u) || !bind || !p->vertex_count) continue;
        RecompCostumeBreastMorph *rebuilt = malloc((size_t)p->vertex_count * sizeof *rebuilt);
        if (!rebuilt) { ok = false; break; }
        uint32_t bi = 0u, kept = 0u;
        bool same_indices = true;
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            const bool had = bi < p->breast_morph_count && p->breast_morph[bi].vertex == v;
            float d[6][3] = {{0}};
            if (had) {
                memcpy(d, p->breast_morph[bi].delta, sizeof d);
                ++bi;
            }
            float at[3];
            rest_position(p, bind, v, at);
            const bool in_box = at[0] >= m_lo[0] - 0.02f && at[0] <= m_hi[0] + 0.02f &&
                at[1] >= m_lo[1] - 0.02f && at[1] <= m_hi[1] + 0.02f &&
                at[2] >= m_lo[2] - 0.02f && at[2] <= m_hi[2] + 0.02f;
            if (had || in_box) {
                float sd[6][3];
                const float d2 = sample_chest_morph(skin, count, at, 0.02f, sd, NULL);
                if (d2 < INFINITY) {
                    const float share = clamp01((0.02f - sqrtf(d2)) / 0.01f);
                    for (unsigned t = 0; t < 6u; ++t)
                        for (unsigned c = 0; c < 3u; ++c)
                            d[t][c] += share * (sd[t][c] - d[t][c]);
                }
            }
            float peak = 0.0f;
            for (unsigned t = 0; t < 6u; ++t)
                for (unsigned c = 0; c < 3u; ++c)
                    if (fabsf(d[t][c]) > peak) peak = fabsf(d[t][c]);
            if (peak > 1e-4f || had) {
                if (kept >= p->breast_morph_count || p->breast_morph[kept].vertex != v)
                    same_indices = false;
                rebuilt[kept].vertex = v;
                memcpy(rebuilt[kept].delta, d, sizeof d);
                ++kept;
            }
        }
        if (kept) {
            RecompCostumeBreastMorph *shrunk = (kept == p->breast_morph_count && same_indices)
                ? rebuilt : realloc(rebuilt, (size_t)kept * sizeof *rebuilt);
            staged[i] = shrunk ? shrunk : rebuilt;
            staged_count[i] = kept;
            staged_same[i] = (kept == p->breast_morph_count && same_indices);
        } else {
            free(rebuilt);
        }
    }
    RecompCostumeClothPinMorph *pin_list = NULL;
    uint32_t pin_count = 0u;
    if (ok && a->cloth) {
        uint32_t pin_cap = 0u;
        for (uint32_t li = 0u; li < a->cloth->layer_count; ++li)
            for (uint32_t pi = 0u; pi < a->cloth->layers[li].pin_count; ++pi)
                if (a->cloth->layers[li].pins[pi].bone == 0u) ++pin_cap;
        if (pin_cap) {
            pin_list = malloc((size_t)pin_cap * sizeof *pin_list);
            if (!pin_list) {
                ok = false;
            } else {
                for (uint32_t li = 0u; li < a->cloth->layer_count; ++li) {
                    const McLayer *l = &a->cloth->layers[li];
                    for (uint32_t pi = 0u; pi < l->pin_count; ++pi) {
                        if (l->pins[pi].bone != 0u) continue;
                        float delta[6][3], peak = 0.0f;
                        if (sample_chest_morph(skin, count, l->pins[pi].local, 0.025f, delta, &peak) < INFINITY &&
                            peak > 1e-4f) {
                            pin_list[pin_count].layer = li;
                            pin_list[pin_count].pin = pi;
                            memcpy(pin_list[pin_count].rest_local, l->pins[pi].local, sizeof pin_list[pin_count].rest_local);
                            memcpy(pin_list[pin_count].delta, delta, sizeof pin_list[pin_count].delta);
                            ++pin_count;
                        }
                    }
                }
                if (pin_count) {
                    RecompCostumeClothPinMorph *shrunk = realloc(pin_list, (size_t)pin_count * sizeof *pin_list);
                    if (shrunk) pin_list = shrunk;
                } else {
                    free(pin_list);
                    pin_list = NULL;
                }
            }
        }
    }
    if (ok) {
        for (uint32_t i = 0; i < a->part_count; ++i) {
            if (!staged[i]) continue;
            RecompCostumePart *p = &a->parts[i];
            if (staged_same[i]) {
                memcpy(p->breast_morph, staged[i], (size_t)staged_count[i] * sizeof *staged[i]);
                free(staged[i]);
            } else {
                free(p->breast_morph);
                p->breast_morph = staged[i];
                p->breast_morph_count = staged_count[i];
            }
            staged[i] = NULL;
        }
        for (uint32_t i = 0; i < a->chain_count; ++i) {
            RecompCostumeAssetChain *ch = &a->chains[i];
            ch->chest_morph = false;
            ch->rope_chest_morph = false;
            if (ch->shape.bone == 0u) {
                float peak = 0.0f;
                if (sample_chest_morph(skin, count, ch->shape.root, 0.025f, ch->chest_morph_delta, &peak) < INFINITY &&
                    peak > 1e-4f) {
                    ch->chest_morph = true;
                    ch->chest_morph_x = ch->shape.root[0];
                }
            }
            if (ch->tied && ch->rope.bone == 0u) {
                float peak = 0.0f;
                if (sample_chest_morph(skin, count, ch->rope.end, 0.025f, ch->rope_chest_morph_delta, &peak) < INFINITY &&
                    peak > 1e-4f) {
                    ch->rope_chest_morph = true;
                    ch->rope_chest_morph_x = ch->rope.end[0];
                }
            }
        }
        free(a->cloth_pin_morph);
        a->cloth_pin_morph = pin_list;
        a->cloth_pin_morph_count = pin_count;
    } else {
        for (uint32_t i = 0; staged && i < a->part_count; ++i) free(staged[i]);
        free(pin_list);
    }
    free(staged);
    free(staged_count);
    free(staged_same);
    free(skin);
    return ok;
}

static bool step_breast_morph(RecompCostumeFighterPose *pose, const RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present, bool cut,
    float weights[2][3])
{
    bool has_morph = false;
    for (uint32_t i = 0; i < a->part_count && !has_morph; ++i)
        if (a->parts[i].breast_morph_count) has_morph = true;
    if (!has_morph) return false;

    static const float centre[2][3] = {{-0.065f, 0.085f, 0.115f}, {0.065f, 0.085f, 0.115f}};
    const float *chest = bank[0];
    float pt[2][3];
    for (unsigned side = 0u; side < 2u; ++side)
        for (unsigned c = 0u; c < 3u; ++c)
            pt[side][c] = centre[side][0] * chest[c] + centre[side][1] * chest[4 + c] +
                centre[side][2] * chest[8 + c] + chest[12 + c];

    bool reset = cut || pose->breast_present == 0u || present <= pose->breast_present ||
        present - pose->breast_present > 4u;
    if (!reset && pose->breast_history_count >= 1u) {
        for (unsigned side = 0u; side < 2u && !reset; ++side) {
            float jump = 0.0f;
            for (unsigned c = 0u; c < 3u; ++c) {
                const float d = pt[side][c] - pose->breast_history[side][1][c];
                jump += d * d;
            }
            if (jump > 0.25f * 0.25f) reset = true;
        }
    }
    if (!reset && pose->breast_present + 1u != present)
        pose->breast_history_count = 0u;

    float inv_row[3];
    for (unsigned c = 0u; c < 3u; ++c) {
        const float *row = chest + c * 4u;
        const float r2 = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
        inv_row[c] = r2 > 1e-12f ? 1.0f / sqrtf(r2) : 0.0f;
    }

    const float dt = 1.0f / 60.0f;
    const float k = 480.0f, damping = 6.0f, gain = 0.228f, g_gain = 0.35f, limit = 0.045f;
    static const float scale[3] = {0.030f, 0.045f, 0.025f};
    if (reset) {
        /* Start at static gravity equilibrium so camera cuts onto lying/leaning poses don't wobble. */
        float eq[3];
        for (unsigned c = 0u; c < 3u; ++c) {
            const float g_local = -9.81f * chest[c * 4u + 1u] * inv_row[c];
            const float dg = g_local - (c == 1u ? -9.81f : 0.0f);
            eq[c] = (g_gain * dg) / k;
        }
        const float elen = sqrtf(eq[0] * eq[0] + eq[1] * eq[1] + eq[2] * eq[2]);
        if (elen > limit) for (unsigned c = 0u; c < 3u; ++c) eq[c] *= limit / elen;
        for (unsigned side = 0u; side < 2u; ++side) {
            memcpy(pose->breast_state[side], eq, sizeof eq);
            pose->breast_state[side][3] = pose->breast_state[side][4] = pose->breast_state[side][5] = 0.0f;
        }
        pose->breast_history_count = 0u;
    }
    for (unsigned side = 0u; side < 2u; ++side) {
        float accel[3] = {0.0f, 0.0f, 0.0f}, force[3];
        if (pose->breast_history_count >= 2u) {
            for (unsigned c = 0u; c < 3u; ++c)
                accel[c] = (pt[side][c] - 2.0f * pose->breast_history[side][1][c] +
                    pose->breast_history[side][0][c]) / (dt * dt);
            const float amag = sqrtf(accel[0] * accel[0] + accel[1] * accel[1] + accel[2] * accel[2]);
            if (amag > 80.0f) for (unsigned c = 0u; c < 3u; ++c) accel[c] *= 80.0f / amag;
        }
        for (unsigned c = 0u; c < 3u; ++c) {
            const float *row = chest + c * 4u;
            const float local = (accel[0] * row[0] + accel[1] * row[1] + accel[2] * row[2]) * inv_row[c];
            const float g_local = -9.81f * row[1] * inv_row[c];
            const float dg = g_local - (c == 1u ? -9.81f : 0.0f);
            force[c] = -gain * local + g_gain * dg;
        }
        float *s = pose->breast_state[side], *v = s + 3;
        if (!reset) {
            for (unsigned step = 0u; step < 2u; ++step) {
                const float t = dt * 0.5f;
                for (unsigned c = 0u; c < 3u; ++c) {
                    v[c] += (-k * s[c] - damping * v[c] + force[c]) * t;
                    s[c] += v[c] * t;
                }
            }
            const float len = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
            if (len > limit) for (unsigned c = 0u; c < 3u; ++c) { s[c] *= limit / len; v[c] *= 0.5f; }
        }

        float wmag2 = 0.0f;
        for (unsigned c = 0u; c < 3u; ++c) {
            weights[side][c] = s[c] / scale[c];
            wmag2 += weights[side][c] * weights[side][c];
        }
        if (wmag2 > 1.0f) {
            const float inv = 1.0f / sqrtf(wmag2);
            for (unsigned c = 0u; c < 3u; ++c) weights[side][c] *= inv;
        }
        memcpy(pose->breast_history[side][0], pose->breast_history[side][1], sizeof pt[side]);
        memcpy(pose->breast_history[side][1], pt[side], sizeof pt[side]);
    }
    if (pose->breast_history_count < 2u) ++pose->breast_history_count;
    pose->breast_present = present;
    return true;
}

static void step_soft(RecompCostumeFighterPose *pose, const RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present)
{
    if (!pose->soft_state) pose->soft_state = calloc((size_t)a->part_count * 6u + 6u, sizeof(float));
    if (!pose->soft_state) return;
    if (pose->history_present + 1u != present) pose->history_count = 0u;
    float (*h)[RECOMP_COSTUME_DOAX_BONES][3] = pose->history;
    if (pose->history_count >= 1u) {
        float jump = 0.0f;
        for (unsigned c = 0; c < 3; ++c)
            jump += (bank[2][12 + c] - h[1][2][c]) * (bank[2][12 + c] - h[1][2][c]);
        if (jump > 0.25f * 0.25f) {
            pose->history_count = 0u;
            memset(pose->soft_state, 0, ((size_t)a->part_count * 6u + 6u) * sizeof(float));
        }
    }
    const float dt = 1.0f / 60.0f;
    const float chest_k = 480.0f, chest_c = 6.0f, chest_gain = 0.228f;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (!p->soft) continue;
        float *s = pose->soft_state + i * 6u, *v = s + 3;
        uint32_t b = p->bones[0];
        for (uint32_t k = 1; k < p->world_count; ++k) if (p->bones[k] == 0u) b = 0u;
        float accel[3] = {0, 0, 0}, local[3];
        if (pose->history_count >= 2u)
            for (unsigned c = 0; c < 3; ++c)
                accel[c] = (bank[b][12 + c] - 2.0f * h[1][b][c] + h[0][b][c]) / (dt * dt);
        const float amag = sqrtf(accel[0] * accel[0] + accel[1] * accel[1] + accel[2] * accel[2]);
        if (amag > 80.0f) for (unsigned c = 0; c < 3; ++c) accel[c] *= 80.0f / amag;
        for (unsigned c = 0; c < 3; ++c)
            local[c] = accel[0] * bank[b][c * 4] + accel[1] * bank[b][c * 4 + 1] + accel[2] * bank[b][c * 4 + 2];
        const bool chest = p->soft_params[0] >= 100.0f;
        const float k = chest ? chest_k : p->soft_params[0];
        const float damping = chest ? chest_c : p->soft_params[1];
        const float gain = chest ? chest_gain * p->soft_params[2] / 0.32f : p->soft_params[2] * 0.35f;
        const float limit = p->soft_params[3];
        for (unsigned step = 0; step < 2; ++step) {
            const float t = dt * 0.5f;
            for (unsigned c = 0; c < 3; ++c) {
                v[c] += (-k * s[c] - damping * v[c] - gain * local[c]) * t;
                s[c] += v[c] * t;
            }
        }
        const float len = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
        if (len > limit) for (unsigned c = 0; c < 3; ++c) { s[c] *= limit / len; v[c] *= 0.5f; }
    }
    memcpy(h[0], h[1], sizeof h[0]);
    for (unsigned b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) memcpy(h[1][b], bank[b] + 12, 3 * sizeof(float));
    if (pose->history_count < 2u) ++pose->history_count;
    pose->history_present = present;
}

static void bend_joint(RecompCostumePart *p, const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    RecompD3dVertexLayout layout;
    if (!recomp_d3d_fvf_layout(p->fvf, &layout) || layout.normal_offset == RECOMP_D3D_FVF_ABSENT) return;
    float inverse_a[16], relative[16];
    invert_affine(bank[p->joint->bone_a], inverse_a);
    recomp_costume_mat_mul(bank[p->joint->bone_b], inverse_a, relative);
    recomp_suit_joint_bend(p->joint, relative, p->vertices, p->stride, layout.normal_offset, p->vertex_count);
}

static void place_leg(const RecompCostumeAsset *a, RecompCostumePart *p,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    const unsigned s = p->leg_foot == 3u ? 0u : 1u;
    const uint32_t foot = p->leg_foot, shin = foot == 3u ? 7u : 13u;
    if (!a->leg_fitted[s]) return;
    RecompD3dVertexLayout layout;
    if (!recomp_d3d_fvf_layout(p->fvf, &layout) || layout.normal_offset == RECOMP_D3D_FVF_ABSENT) return;
    float foot_inverse[16], shin_in_foot[16], motion[16], gate;
    invert_affine(bank[foot], foot_inverse);
    recomp_costume_mat_mul(bank[shin], foot_inverse, shin_in_foot);
    recomp_suit_leg_motion(a->leg_rest[s], shin_in_foot, motion, &gate);
    if (gate <= 0.0f && !p->leg_moved) return;
    p->leg_moved = gate > 0.0f;
    float to_part[16];
    if (p->leg_on_shin) {
        float foot_to_shin[16];
        invert_affine(shin_in_foot, foot_to_shin);
        recomp_costume_mat_mul(foot_to_shin, p->leg_inverse, to_part);
    } else {
        memcpy(to_part, p->leg_inverse, sizeof to_part);
    }
    for (uint32_t i = 0; i < p->leg_count; ++i) {
        const RecompSuitLegVertex *v = &p->leg[i];
        if (gate <= 0.0f && v->follows_shin && !p->leg_on_shin) continue;
        float pf[3], nf[3], q[3], n[3];
        recomp_suit_leg_place(v, motion, gate, pf, nf);
        for (unsigned c = 0; c < 3; ++c) {
            q[c] = pf[0] * to_part[c] + pf[1] * to_part[4 + c] + pf[2] * to_part[8 + c] + to_part[12 + c];
            n[c] = nf[0] * to_part[c] + nf[1] * to_part[4 + c] + nf[2] * to_part[8 + c];
        }
        uint8_t *dst = p->vertices + (size_t)v->vertex * p->stride;
        memcpy(dst, q, 12);
        memcpy(dst + layout.normal_offset, n, 12);
    }
}

static bool body_part(const RecompCostumePart *p)
{
    return !(p->flags & 16u) && !recomp_costume_part_is_head(p);
}

static bool near_neck(const RecompCostumeAsset *a, const float h[3])
{
    const float x = h[0], y = h[1] + a->head_up, z = h[2] + a->head_forward, r = WRAP_REGION_MM / 1000.0f;
    return x * x + y * y + z * z < r * r;
}

typedef struct BindBodyVertex {
    float h[3];
    uint32_t packed;
} BindBodyVertex;

static void bind_cloth(RecompCostumeAsset *a)
{
    _Static_assert(WRAP_NEAREST == 3, "RecompCostumeWrapVertex assumes WRAP_NEAREST == 3");
    a->cloth_bound = true;
    bool any_cloth = false;
    for (uint32_t c = 0; c < a->part_count; ++c) {
        if ((a->parts[c].flags & 16u) && a->parts[c].vertex_count) { any_cloth = true; break; }
    }
    if (!any_cloth) return;
    const float body_r = (WRAP_REGION_MM + WRAP_RANGE_MM) / 1000.0f;
    const float body_r2 = body_r * body_r;
    const float range2 = (WRAP_RANGE_MM / 1000.0f) * (WRAP_RANGE_MM / 1000.0f);
    BindBodyVertex *body = NULL;
    uint32_t body_count = 0u, body_cap = 0u;
    for (uint32_t s = 0; s < a->part_count && s < 65536u; ++s) {
        const RecompCostumePart *sp = &a->parts[s];
        float qs[16];
        if (!body_part(sp) || sp->vertex_count > 65536u || !neck_frame(a, sp, qs)) continue;
        for (uint32_t u = 0; u < sp->vertex_count; ++u) {
            float sv[3], sh[3];
            memcpy(sv, sp->vertices + (size_t)u * sp->stride, 12);
            for (unsigned i = 0; i < 3; ++i)
                sh[i] = sv[0] * qs[i] + sv[1] * qs[4 + i] + sv[2] * qs[8 + i] + qs[12 + i];
            const float x = sh[0], y = sh[1] + a->head_up, z = sh[2] + a->head_forward;
            if (x * x + y * y + z * z >= body_r2) continue;
            if (body_count == body_cap) {
                const uint32_t next_cap = body_cap ? body_cap * 2u : 256u;
                BindBodyVertex *grown = realloc(body, (size_t)next_cap * sizeof *grown);
                if (!grown) { free(body); return; }
                body = grown;
                body_cap = next_cap;
            }
            BindBodyVertex *bv = &body[body_count++];
            memcpy(bv->h, sh, sizeof sh);
            bv->packed = (s << 16) | u;
        }
    }
    if (!body_count) { free(body); return; }
    for (uint32_t c = 0; c < a->part_count; ++c) {
        RecompCostumePart *cp = &a->parts[c];
        float qc[16];
        if (!(cp->flags & 16u) || !cp->vertex_count || !neck_frame(a, cp, qc)) continue;
        RecompCostumeWrapVertex *tmp = NULL;
        uint32_t count = 0u, cap = 0u;
        for (uint32_t v = 0; v < cp->vertex_count; ++v) {
            float pos[3], h[3], best[WRAP_NEAREST];
            uint32_t which[WRAP_NEAREST];
            memcpy(pos, cp->vertices + (size_t)v * cp->stride, 12);
            for (unsigned i = 0; i < 3; ++i)
                h[i] = pos[0] * qc[i] + pos[1] * qc[4 + i] + pos[2] * qc[8 + i] + qc[12 + i];
            if (!near_neck(a, h)) continue;
            for (unsigned k = 0; k < WRAP_NEAREST; ++k) {
                best[k] = range2;
                which[k] = UINT32_MAX;
            }
            for (uint32_t bi = 0; bi < body_count; ++bi) {
                const float *sh = body[bi].h;
                const float dx = sh[0] - h[0], dy = sh[1] - h[1], dz = sh[2] - h[2];
                const float d = dx * dx + dy * dy + dz * dz;
                if (d >= best[WRAP_NEAREST - 1]) continue;
                unsigned k = WRAP_NEAREST - 1;
                while (k > 0 && d < best[k - 1]) {
                    best[k] = best[k - 1];
                    which[k] = which[k - 1];
                    --k;
                }
                best[k] = d;
                which[k] = body[bi].packed;
            }
            if (which[0] == UINT32_MAX) continue;
            float total = 0.0f;
            float inv_d[WRAP_NEAREST] = {0};
            for (unsigned k = 0; k < WRAP_NEAREST; ++k) {
                if (which[k] != UINT32_MAX) {
                    inv_d[k] = 1.0f / (sqrtf(best[k]) + 1e-4f);
                    total += inv_d[k];
                }
            }
            if (count == cap) {
                const uint32_t next_cap = cap ? cap * 2u : 64u;
                RecompCostumeWrapVertex *grown = realloc(tmp, (size_t)next_cap * sizeof *grown);
                if (!grown) { free(tmp); tmp = NULL; count = 0u; break; }
                tmp = grown;
                cap = next_cap;
            }
            RecompCostumeWrapVertex *wv = &tmp[count++];
            wv->vertex = v;
            for (unsigned k = 0; k < WRAP_NEAREST; ++k) {
                wv->src[k] = which[k];
                wv->weight[k] = which[k] != UINT32_MAX ? inv_d[k] / total : 0.0f;
            }
        }
        if (count > 0u) {
            RecompCostumeWrapVertex *shrunk = realloc(tmp, (size_t)count * sizeof *shrunk);
            cp->wrap_list = shrunk ? shrunk : tmp;
            cp->wrap_count = count;
        } else {
            free(tmp);
        }
    }
    free(body);
}

static void wrap_cloth(RecompCostumeAsset *a)
{
    if (!a->cloth_bound) bind_cloth(a);
    for (uint32_t c = 0; c < a->part_count; ++c) {
        RecompCostumePart *cp = &a->parts[c];
        if (!cp->wrap_count) continue;
        for (uint32_t idx = 0; idx < cp->wrap_count; ++idx) {
            const RecompCostumeWrapVertex *wv = &cp->wrap_list[idx];
            float *out = cp->skinned + (size_t)wv->vertex * 8u;
            for (unsigned k = 0; k < WRAP_NEAREST; ++k) {
                const uint32_t w = wv->src[k];
                if (w == UINT32_MAX) continue;
                const RecompCostumePart *sp = &a->parts[w >> 16];
                if (!sp->follow_delta) continue;
                const float *d = sp->follow_delta + 3u * (w & 0xffffu), share = wv->weight[k];
                for (unsigned i = 0; i < 3; ++i) out[i] += share * d[i];
            }
        }
    }
}

static void moved_normals(RecompCostumeFighterPose *pose, RecompCostumePart *p)
{
    const size_t needed = (size_t)p->vertex_count * 3u + 3u;
    if (needed > pose->normal_scratch_cap) {
        float *grown = realloc(pose->normal_scratch, needed * sizeof(float));
        if (!grown) return;
        pose->normal_scratch = grown;
        pose->normal_scratch_cap = needed;
    }
    float *n = pose->normal_scratch;
    memset(n, 0, needed * sizeof(float));
    const uint16_t *x = p->indices;
    const uint32_t step = p->primitive == 5u ? 3u : 1u;
    for (uint32_t t = 0; t + 2u < p->index_count; t += step) {
        uint32_t i0 = x[t], i1 = x[t + 1u], i2 = x[t + 2u];
        if (p->primitive == 6u && (t & 1u)) { const uint32_t q = i1; i1 = i2; i2 = q; }
        if (i0 == i1 || i1 == i2 || i0 == i2 || i0 >= p->vertex_count ||
            i1 >= p->vertex_count || i2 >= p->vertex_count) continue;
        const float *a = p->skinned + (size_t)i0 * 8u, *b = p->skinned + (size_t)i1 * 8u,
            *c = p->skinned + (size_t)i2 * 8u;
        const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]},
            v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const float f[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        for (unsigned k = 0; k < 3u; ++k) {
            n[3u * i0 + k] += f[k];
            n[3u * i1 + k] += f[k];
            n[3u * i2 + k] += f[k];
        }
    }
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        float *out = p->skinned + (size_t)v * 8u, *m = n + 3u * v;
        const float l = sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        if (l < 1e-12f) continue;
        const float sign = m[0] * out[3] + m[1] * out[4] + m[2] * out[5] < 0.0f ? -1.0f : 1.0f;
        for (unsigned k = 0; k < 3u; ++k) out[3 + k] = sign * m[k] / l;
    }
}

/* The lowest point of the body as posed: the ground under a fighter who stands or lies, and out of
   the way of her skirt in the air. Heels bring their own feet, so her shins stand in for them. */
static float body_floor(const RecompCostumeAsset *a, bool skip_hands, bool heels)
{
    float low = INFINITY;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (!is_body(p) || recomp_costume_part_is_head(p) || (skip_hands && p->fist) ||
            (heels && recomp_costume_part_is_foot(p))) continue;
        for (uint32_t v = 0; v < p->vertex_count; ++v) low = fminf(low, p->skinned[8u * v + 1u]);
    }
    return low < INFINITY ? low : -1e9f;
}

static void move_chains(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], float floor_y,
    const float (*breast_weights)[3])
{
    for (uint32_t i = 0; i < a->chain_count; ++i) {
        const RecompCostumeAssetChain *k = &a->chains[i];
        RecompSuitChain *c = &pose->chain[i];
        float moved[16];
        memcpy(moved, bank[k->shape.bone], sizeof moved);
        if (k->chest_morph && breast_weights) {
            float o[3];
            eval_breast_morph(k->chest_morph_delta, k->chest_morph_x, breast_weights, o);
            const float *r = bank[k->shape.bone];
            for (unsigned q = 0; q < 3u; ++q)
                moved[12 + q] += o[0] * r[q] + o[1] * r[4 + q] + o[2] * r[8 + q];
        } else if (k->ref_count && pose->soft_state) {
            const uint32_t part = k->ref[0].part;
            const RecompCostumePart *p = &a->parts[part];
            if (p->soft && p->soft_params[0] >= 100.0f) {
                const float *o = pose->soft_state + part * 6u, *r = bank[k->shape.bone];
                for (unsigned q = 0; q < 3u; ++q)
                    moved[12 + q] += o[0] * r[q] + o[1] * r[4 + q] + o[2] * r[8 + q];
            }
        }
        const float *bone = moved;
        const float jump = (bone[12] - c->bone[12]) * (bone[12] - c->bone[12]) +
            (bone[13] - c->bone[13]) * (bone[13] - c->bone[13]) +
            (bone[14] - c->bone[14]) * (bone[14] - c->bone[14]);
        if (k->tied) {
            if (jump > 0.25f * 0.25f) c->started = false;
            RecompSuitRope rope = k->rope;
            if (k->rope_chest_morph && breast_weights) {
                float ro[3];
                eval_breast_morph(k->rope_chest_morph_delta, k->rope_chest_morph_x, breast_weights, ro);
                for (unsigned q = 0; q < 3u; ++q) rope.end[q] += ro[q];
            }
            recomp_suit_rope_step(c, &k->shape, &rope, bone, bank, floor_y, CHAIN_CARRY);
        } else if (!c->started || jump > 0.25f * 0.25f) {
            recomp_suit_chain_reset(c, &k->shape, bone, bank, floor_y);
        } else {
            recomp_suit_chain_carry(c, &k->shape, bone, CHAIN_CARRY);
            recomp_suit_chain_step(c, &k->shape, bone, bank, floor_y);
        }
        float frame[RECOMP_SUIT_CHAIN_NODES][16];
        recomp_suit_chain_frames(c, &k->shape, bone, frame);
        for (uint32_t r = 0; r < k->ref_count; ++r) {
            const RecompSuitChainVertex *v = &k->ref[r];
            const float *m = frame[v->node];
            float local[3];
            for (unsigned q = 0; q < 3u; ++q)
                local[q] = v->point[0] * m[q] + v->point[1] * m[4 + q] + v->point[2] * m[8 + q] + m[12 + q];
            float *out = a->parts[v->part].skinned + (size_t)v->vertex * 8u;
            for (unsigned q = 0; q < 3u; ++q)
                out[q] = local[0] * bone[q] + local[1] * bone[4 + q] + local[2] * bone[8 + q] + bone[12 + q];
        }
    }
}

static void move_skirts(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], float floor_y,
    const float (*breast_weights)[3])
{
    if ((!a->skirt_count && !a->chain_count) || !skirt_physics_enabled()) return;
    if (!pose->skirt || !pose->chain || pose->skirt_serial != a->serial ||
        pose->skirt_asset != a || pose->skirt_count != a->skirt_count ||
        pose->chain_count != a->chain_count) {
        free(pose->skirt);
        free(pose->chain);
        pose->skirt = calloc(a->skirt_count + 1u, sizeof *pose->skirt);
        pose->chain = calloc(a->chain_count + 1u, sizeof *pose->chain);
        if (!pose->skirt || !pose->chain) {
            free(pose->skirt);
            free(pose->chain);
            pose->skirt = NULL;
            pose->chain = NULL;
            pose->skirt_serial = 0u;
            pose->skirt_asset = NULL;
            pose->skirt_count = pose->chain_count = 0u;
            return;
        }
        pose->skirt_serial = a->serial;
        pose->skirt_asset = a;
        pose->skirt_count = a->skirt_count;
        pose->chain_count = a->chain_count;
    }
    move_chains(pose, a, bank, floor_y, breast_weights);
    for (uint32_t i = 0; i < a->skirt_count; ++i) {
        const RecompCostumeAssetSkirt *k = &a->skirts[i];
        RecompSuitSkirt *s = &pose->skirt[i];
        const float *bone = bank[k->shape.bone];
        float root[3];
        for (unsigned c = 0; c < 3u; ++c)
            root[c] = k->shape.root[0][0] * bone[c] + k->shape.root[0][1] * bone[4 + c] +
                k->shape.root[0][2] * bone[8 + c] + bone[12 + c];
        const float *was = s->point[0][0];
        const float jump = (root[0] - was[0]) * (root[0] - was[0]) +
            (root[1] - was[1]) * (root[1] - was[1]) +
            (root[2] - was[2]) * (root[2] - was[2]);
        if (!s->started || jump > 0.25f * 0.25f) {
            const uint32_t count = k->shape.cols * k->shape.rows;
            float (*points)[3] = calloc((size_t)count + 1u, 12u);
            bool *placed = calloc((size_t)count + 1u, sizeof *placed);
            if (points && placed)
                for (uint32_t r = 0; r < k->ref_count; ++r) {
                    const RecompSuitSkirtVertex *v = &k->ref[r];
                    const float *q = a->parts[v->part].skinned + (size_t)v->vertex * 8u;
                    for (unsigned c = 0; c < 3u; ++c)
                        points[v->point][c] = q[c] -
                            (v->offset[0] * bone[c] + v->offset[1] * bone[4 + c] + v->offset[2] * bone[8 + c]);
                    placed[v->point] = true;
                }
            for (uint32_t c = 0; points && placed && c < k->shape.cols; ++c)
                for (uint32_t r = 0; r < k->shape.rows; ++r) {
                    const uint32_t at = c * k->shape.rows + r;
                    if (placed[at]) continue;
                    float above[3], down[3], l = 0.0f;
                    const float *rt = k->shape.root[c], *rest = k->shape.rest[c];
                    for (unsigned q = 0; q < 3u; ++q) {
                        above[q] = r ? points[at - 1u][q] :
                            rt[0] * bone[q] + rt[1] * bone[4 + q] + rt[2] * bone[8 + q] + bone[12 + q];
                        down[q] = rest[0] * bone[q] + rest[1] * bone[4 + q] + rest[2] * bone[8 + q];
                        l += down[q] * down[q];
                    }
                    l = l > 1e-12f ? k->shape.length[c] / sqrtf(l) : 0.0f;
                    for (unsigned q = 0; q < 3u; ++q) points[at][q] = above[q] + down[q] * l;
                }
            recomp_suit_skirt_reset(s, &k->shape, bone, points && placed ? (const float (*)[3])points : NULL);
            free(points);
            free(placed);
        } else {
            recomp_suit_skirt_carry(s, &k->shape, bone, SKIRT_CARRY);
            recomp_suit_skirt_step(s, &k->shape, bone, bank, floor_y);
        }
        for (uint32_t r = 0; r < k->ref_count; ++r) {
            const RecompSuitSkirtVertex *v = &k->ref[r];
            const uint32_t c = v->point / k->shape.rows, row = v->point % k->shape.rows + 1u;
            float *out = a->parts[v->part].skinned + (size_t)v->vertex * 8u;
            for (unsigned q = 0; q < 3u; ++q)
                out[q] = s->point[c][row][q] + v->offset[0] * bone[q] + v->offset[1] * bone[4 + q] +
                    v->offset[2] * bone[8 + q];
        }
    }
}

static void skirt_normals(RecompCostumeFighterPose *pose, RecompCostumeAsset *a)
{
    if (!skirt_physics_enabled()) return;
    bool moved[256] = {false};
    for (uint32_t i = 0; i < a->skirt_count; ++i)
        for (uint32_t r = 0; r < a->skirts[i].ref_count; ++r)
            if (a->skirts[i].ref[r].part < 256u) moved[a->skirts[i].ref[r].part] = true;
    for (uint32_t i = 0; i < a->part_count && i < 256u; ++i) if (moved[i]) moved_normals(pose, &a->parts[i]);
}

static void free_cloth(RecompCostumeFighterPose *pose)
{
    if (pose->cloth) mc_free(pose->cloth);
    free(pose->cloth);
    pose->cloth = NULL;
    pose->cloth_asset = NULL;
    pose->cloth_serial = 0u;
}

static void move_cloth(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], float floor_y,
    const float (*breast_weights)[3])
{
    if (!a->cloth || !skirt_physics_enabled()) return;
    if (!pose->cloth || pose->cloth_asset != a || pose->cloth_serial != a->serial) {
        free_cloth(pose);
        pose->cloth = mc_clone(a->cloth);
        if (!pose->cloth) return;
        pose->cloth_asset = a;
        pose->cloth_serial = a->serial;
    }
    for (uint32_t i = 0u; i < a->cloth_pin_morph_count; ++i) {
        const RecompCostumeClothPinMorph *pm = &a->cloth_pin_morph[i];
        McPin *pin = &pose->cloth->layers[pm->layer].pins[pm->pin];
        if (breast_weights) {
            float md[3];
            eval_breast_morph(pm->delta, pm->rest_local[0], breast_weights, md);
            for (unsigned c = 0u; c < 3u; ++c) pin->local[c] = pm->rest_local[c] + md[c];
        } else {
            memcpy(pin->local, pm->rest_local, sizeof pin->local);
        }
    }
    pose->cloth->floor_y = floor_y;
    static const float world[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    float inverse[RECOMP_COSTUME_DOAX_BONES][16];
    for (uint32_t b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) invert_affine(bank[b], inverse[b]);
    mc_step(pose->cloth, bank, inverse, false, false);
    for (uint32_t i = 0; i < pose->cloth->layer_count; ++i) {
        const McLayer *l = &pose->cloth->layers[i];
        for (uint32_t w = 0; w < l->write_count; ++w) {
            const McWrite *wr = &l->writes[w];
            float vertex[6];
            if (mc_vertex(l, wr, world, vertex))
                memcpy(a->parts[wr->obj].skinned + (size_t)(wr->vb_offset & 0x7fffffffu) / 32u * 8u, vertex, sizeof vertex);
        }
    }
}

/* `bank` with the legs turned only `share` of the way from hanging straight. */
static void ease_legs(const float bank[RECOMP_COSTUME_DOAX_BONES][16], float share,
    float out[RECOMP_COSTUME_DOAX_BONES][16])
{
    static const uint8_t legs[6][2] = {{6, 2}, {7, 6}, {3, 7}, {12, 2}, {13, 12}, {9, 13}}; /* bone, parent */
    static const float straight[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(out, bank, sizeof(float) * RECOMP_COSTUME_DOAX_BONES * 16);
    for (unsigned i = 0; i < 6u; ++i) {
        float inverse[16], local[16], eased[16];
        invert_affine(bank[legs[i][1]], inverse);
        recomp_costume_mat_mul(bank[legs[i][0]], inverse, local);
        blend(straight, local, share, eased);
        memcpy(eased + 12, local + 12, 3 * sizeof(float));
        recomp_costume_mat_mul(eased, out[legs[i][1]], out[legs[i][0]]);
    }
}

/* Starts the skirts, chains and cloth over after a cut or a new suit. A skirt starts as it was
   modelled, on straight legs, and raised ones would start on its wrong side; so they rise under it. */
static void settle_physics(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], float floor_y,
    const float (*breast_weights)[3])
{
    for (uint32_t i = 0; pose->skirt && i < pose->skirt_count; ++i) pose->skirt[i].started = false;
    for (uint32_t i = 0; pose->chain && i < pose->chain_count; ++i) pose->chain[i].started = false;
    for (uint32_t i = 0; pose->cloth && i < pose->cloth->layer_count; ++i) pose->cloth->layers[i].initialized = false;
    for (uint32_t t = 0; t < SETTLE_TICKS; ++t) {
        float eased[RECOMP_COSTUME_DOAX_BONES][16];
        ease_legs(bank, (float)t / (float)SETTLE_TICKS, eased);
        move_skirts(pose, a, eased, floor_y, breast_weights);
        move_cloth(pose, a, eased, floor_y, breast_weights);
    }
}

void recomp_costume_rest_bones(const RecompCostumeAsset *a, float rest[RECOMP_COSTUME_DOAX_BONES][3])
{
    bool known[RECOMP_COSTUME_DOAX_BONES];
    memset(rest, 0, sizeof(float) * RECOMP_COSTUME_DOAX_BONES * 3u);
    memset(known, 0, sizeof known);
    known[2] = true;
    for (unsigned pass = 0; pass < 16u; ++pass) {
        bool progressed = false;
        for (uint32_t i = 0; i < a->hierarchy_count; ++i) {
            const uint32_t b = a->hierarchy_bone[i];
            const uint32_t p = a->hierarchy_parent[i];
            if (b < RECOMP_COSTUME_DOAX_BONES && p < RECOMP_COSTUME_DOAX_BONES && known[p] && !known[b]) {
                for (unsigned c = 0; c < 3u; ++c) rest[b][c] = rest[p][c] + a->hierarchy_offset[i][c];
                known[b] = true;
                progressed = true;
            }
        }
        for (uint32_t i = 0; i < a->relative_count; ++i) {
            const uint32_t b = a->relative_bone[i];
            const uint32_t p = a->relative_parent[i];
            if (b < RECOMP_COSTUME_DOAX_BONES && p < RECOMP_COSTUME_DOAX_BONES && known[p] && !known[b]) {
                for (unsigned c = 0; c < 3u; ++c) rest[b][c] = rest[p][c] + a->relative[i][12u + c];
                known[b] = true;
                progressed = true;
            }
        }
        if (!progressed) break;
    }
    /* Mirror helper arm/twist bones from their parent bone when not explicitly
       listed in the hierarchy (matches doax_bank). */
    static const uint8_t alias[][2] = {
        {26u, 8u}, {30u, 8u}, {27u, 14u}, {31u, 14u},
        {24u, 4u}, {25u, 10u}, {28u, 5u}, {29u, 11u},
    };
    for (size_t i = 0; i < sizeof alias / sizeof alias[0]; ++i) {
        const uint32_t b = alias[i][0], src = alias[i][1];
        if (!known[b] && known[src]) {
            memcpy(rest[b], rest[src], sizeof rest[b]);
            known[b] = true;
        }
    }
}

static bool is_arm(const RecompCostumePart *p)
{
    static const uint32_t arms = 1u << 4 | 1u << 5 | 1u << 8 | 1u << 10 | 1u << 11 | 1u << 14 | 0xff000000u;
    for (uint32_t i = 0; i < p->world_count; ++i) if (!(arms >> p->bones[i] & 1u)) return false;
    return p->world_count != 0u;
}

static uint32_t body_cell(int x, int y, int z)
{
    return ((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u) % BODY_CELLS;
}

/* Clamped, as cloth that blew up may be anywhere or NaN. */
static int cell_at(float x) { return (int)fminf(fmaxf(floorf(x / BODY_REACH), -1e6f), 1e6f); }

static void sort_body(RecompCostumeAsset *a, int32_t cells[BODY_CELLS])
{
    memset(cells, -1, BODY_CELLS * sizeof *cells);
    for (uint32_t i = 0; i < a->body_count; ++i) {
        RecompCostumeBodyVertex *b = &a->body[i];
        memcpy(b->at, a->parts[b->part].skinned + (size_t)b->vertex * 8u, sizeof b->at);
        int32_t *cell = &cells[body_cell(cell_at(b->at[0]), cell_at(b->at[1]), cell_at(b->at[2]))];
        b->next = *cell;
        *cell = (int32_t)i;
    }
}

/* How far outside the body `at` is, along the `normal` of the nearest vertex; INFINITY with none in reach. */
static float body_distance(const RecompCostumeAsset *a, const int32_t cells[BODY_CELLS], const float at[3],
    const float **normal)
{
    const int x = cell_at(at[0]), y = cell_at(at[1]), z = cell_at(at[2]);
    const RecompCostumeBodyVertex *near = NULL;
    float best = BODY_REACH * BODY_REACH;
    for (int k = 0; k < 27; ++k)
        for (int32_t i = cells[body_cell(x + k % 3 - 1, y + k / 3 % 3 - 1, z + k / 9 - 1)]; i >= 0; i = a->body[i].next) {
            const float *b = a->body[i].at, d[3] = {at[0] - b[0], at[1] - b[1], at[2] - b[2]};
            const float square = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
            if (square < best) { best = square; near = &a->body[i]; }
        }
    if (!near) return INFINITY;
    const float *n = *normal = a->parts[near->part].skinned + (size_t)near->vertex * 8u + 3;
    return (at[0] - near->at[0]) * n[0] + (at[1] - near->at[1]) * n[1] + (at[2] - near->at[2]) * n[2];
}

static int by_point(const void *a, const void *b)
{
    const RecompCostumeClothVertex *x = a, *y = b;
    if (x->point != y->point) return x->point < y->point ? -1 : 1;
    if (x->part != y->part) return x->part < y->part ? -1 : 1;
    return x->vertex < y->vertex ? -1 : x->vertex > y->vertex;
}

/* Lists what skirts and cloth move, each vertex of a point once. */
static bool list_draped(RecompCostumeAsset *a)
{
    uint32_t count = 0u, first = 0u, kept = 0u;
    for (uint32_t i = 0; i < a->skirt_count; ++i) count += a->skirts[i].ref_count;
    for (uint32_t i = 0; a->cloth && i < a->cloth->layer_count; ++i) count += a->cloth->layers[i].write_count;
    RecompCostumeClothVertex *list = a->draped = malloc(((size_t)count + 1u) * sizeof *list);
    if (!list) return false;
    count = 0u;
    for (uint32_t i = 0; i < a->skirt_count; ++i) {
        const RecompCostumeAssetSkirt *k = &a->skirts[i];
        for (uint32_t r = 0; r < k->ref_count; ++r)
            list[count++] = (RecompCostumeClothVertex){first + k->ref[r].point, k->ref[r].part, k->ref[r].vertex, 0.0f};
        first += k->shape.cols * k->shape.rows;
    }
    for (uint32_t i = 0; a->cloth && i < a->cloth->layer_count; ++i) {
        const McLayer *l = &a->cloth->layers[i];
        for (uint32_t w = 0; w < l->write_count; ++w)
            list[count++] = (RecompCostumeClothVertex){first + l->writes[w].node, l->writes[w].obj,
                (l->writes[w].vb_offset & 0x7fffffffu) / 32u, 0.0f};
        first += l->node_count;
    }
    qsort(list, count, sizeof *list, by_point);
    for (uint32_t i = 0; i < count; ++i)
        if (!kept || by_point(&list[kept - 1u], &list[i]) != 0) list[kept++] = list[i];
    a->draped_count = kept;
    return kept != 0u;
}

static uint32_t point_end(const RecompCostumeAsset *a, uint32_t at)
{
    const uint32_t point = a->draped[at].point;
    while (at < a->draped_count && a->draped[at].point == point) ++at;
    return at;
}

static float *draped_vertex(const RecompCostumeAsset *a, uint32_t i)
{
    return a->parts[a->draped[i].part].skinned + (size_t)a->draped[i].vertex * 8u;
}

/* Finds the parts whose every vertex has one beside it on the same point that faces the other way. */
static void find_linings(RecompCostumeAsset *a)
{
    for (uint32_t i = 0; i < a->draped_count; ++i) a->parts[a->draped[i].part].one_sided = true;
    for (uint32_t i = 0, end; i < a->draped_count; i = end) {
        end = point_end(a, i);
        for (uint32_t v = i; v < end; ++v) {
            const float *p = draped_vertex(a, v);
            bool lined = false;
            for (uint32_t u = i; u < end && !lined; ++u) {
                const float *q = draped_vertex(a, u);
                lined = fabsf(p[0] - q[0]) + fabsf(p[1] - q[1]) + fabsf(p[2] - q[2]) < 0.01f &&
                    p[3] * q[3] + p[4] * q[4] + p[5] * q[5] < -0.5f;
            }
            if (!lined) a->parts[a->draped[v].part].one_sided = false;
        }
    }
}

/* Finds the body under skirts and cloth and how near it they may come: BODY_CLEARANCE, or as near as
   they were modelled, which keeps what lies under a belt or on a seam there. A point's outer layers
   stay as far outside its innermost as they were. Leaves the parts posed at rest. */
static void bind_body(RecompCostumeAsset *a)
{
    a->body_bound = true;
    uint32_t count = 0u;
    for (uint32_t i = 0; i < a->part_count; ++i) count += a->parts[i].vertex_count;
    bool *hangs = calloc((size_t)a->part_count + 1u, sizeof *hangs);
    a->body = malloc(((size_t)count + 1u) * sizeof *a->body);
    if (!hangs || !a->body || !list_draped(a)) { free(hangs); return; }
    for (uint32_t i = 0; i < a->draped_count; ++i) hangs[a->draped[i].part] = true;
    for (uint32_t c = 0; c < a->chain_count; ++c)
        for (uint32_t r = 0; r < a->chains[c].ref_count; ++r) hangs[a->chains[c].ref[r].part] = true;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (hangs[i] || !p->index_count || p->fist || is_arm(p) || recomp_costume_part_is_head(p) || recomp_costume_part_is_foot(p)) continue;
        for (uint32_t v = 0; v < p->vertex_count; ++v)
            a->body[a->body_count++] = (RecompCostumeBodyVertex){.part = i, .vertex = v};
    }
    free(hangs);
    float rest[RECOMP_COSTUME_DOAX_BONES][3], still[RECOMP_COSTUME_DOAX_BONES][16] = {{0}},
        bank[RECOMP_COSTUME_DOAX_BONES][16];
    recomp_costume_rest_bones(a, rest);
    for (uint32_t b = 0; b < RECOMP_COSTUME_DOAX_BONES; ++b) {
        for (unsigned c = 0; c < 4u; ++c) still[b][5u * c] = 1.0f;
        memcpy(still[b] + 12, rest[b], sizeof rest[b]);
    }
    doax_bank(a, still, bank);
    recomp_costume_pose_accessory(a, bank);
    find_linings(a);
    int32_t cells[BODY_CELLS];
    sort_body(a, cells);
    for (uint32_t i = 0, end; i < a->draped_count; i = end) {
        float innermost = INFINITY;
        end = point_end(a, i);
        for (uint32_t v = i; v < end; ++v) {
            const float *normal;
            a->draped[v].clearance = fminf(BODY_REACH, body_distance(a, cells, draped_vertex(a, v), &normal));
            innermost = fminf(innermost, a->draped[v].clearance);
        }
        for (uint32_t v = i; v < end; ++v) a->draped[v].clearance -= fmaxf(0.0f, innermost - BODY_CLEARANCE);
    }
}

/* Moves skirts and cloth out of the body as posed. Their own colliders are only roughly her shape. */
static void clear_body(RecompCostumeAsset *a)
{
    if (!a->draped_count || !a->body_count || !skirt_physics_enabled()) return;
    int32_t cells[BODY_CELLS];
    sort_body(a, cells);
    for (uint32_t i = 0, end; i < a->draped_count; i = end) {
        end = point_end(a, i);
        for (unsigned pass = 0; pass < 2u; ++pass) { /* out of one leg can be into the other */
            float inside = 0.0f;
            const float *out = NULL;
            for (uint32_t v = i; v < end; ++v) {
                const float *normal;
                const float deep = a->draped[v].clearance - body_distance(a, cells, draped_vertex(a, v), &normal);
                if (deep > inside) { inside = deep; out = normal; }
            }
            if (!out) break;
            for (uint32_t v = i; v < end; ++v)
                for (unsigned c = 0; c < 3u; ++c) draped_vertex(a, v)[c] += inside * out[c];
        }
    }
}

static bool hand_vertex_morphed(const RecompCostumePart *p, uint32_t v)
{
    const float *fi = p->fist + 3u * v;
    const float *fl = p->flat + 3u * v;
    return fi[0] != 0.0f || fi[1] != 0.0f || fi[2] != 0.0f ||
           fl[0] != 0.0f || fl[1] != 0.0f || fl[2] != 0.0f;
}

static void free_hand_map(RecompCostumeHandMap *hm)
{
    free(hm->part_offsets);
    free(hm->binds);
    memset(hm, 0, sizeof *hm);
}

static RecompCostumeHandBind fit_hand_vertex(const float pos[3], const float *rest, uint32_t count)
{
    RecompCostumeHandBind bind;
    memset(&bind, 0, sizeof bind);
    float best_d2[RECOMP_COSTUME_HAND_K];
    uint16_t best_idx[RECOMP_COSTUME_HAND_K];
    unsigned found = 0u;
    for (unsigned k = 0u; k < RECOMP_COSTUME_HAND_K; ++k) {
        best_d2[k] = INFINITY;
        best_idx[k] = 0u;
    }
    for (uint32_t m = 0u; m < count; ++m) {
        const float *r = rest + 3u * m;
        const float dx = pos[0] - r[0], dy = pos[1] - r[1], dz = pos[2] - r[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (!isfinite(d2)) continue;
        if (found == RECOMP_COSTUME_HAND_K && d2 >= best_d2[RECOMP_COSTUME_HAND_K - 1u]) continue;
        unsigned slot = found < RECOMP_COSTUME_HAND_K ? found++ : RECOMP_COSTUME_HAND_K - 1u;
        while (slot > 0u && d2 < best_d2[slot - 1u]) {
            best_d2[slot] = best_d2[slot - 1u];
            best_idx[slot] = best_idx[slot - 1u];
            --slot;
        }
        best_d2[slot] = d2;
        best_idx[slot] = (uint16_t)m;
    }
    if (found == 0u) return bind;
    const float d0 = sqrtf(best_d2[0]);
    /* Exact bare-hand match (< 0.5 mm): 1-NN preserves every DOA2U pose exactly. */
    if (d0 < 0.0005f) {
        bind.idx[0] = best_idx[0];
        bind.w[0] = 1.0f;
        return bind;
    }
    /* Close gloved hand (0.5..12 mm): inverse-distance K-NN within a 3 mm band so
       adjacent fingers never blend together, gated smoothly to 0 past bulky pads
       (e.g. Hitomi's padded karate back-of-hand). */
    if (!(d0 < 0.012f)) return bind;
    const float gate = clamp01((0.012f - d0) / (0.012f - 0.004f));
    float sum = 0.0f;
    unsigned out_n = 0u;
    for (unsigned j = 0u; j < found; ++j) {
        const float dj = sqrtf(best_d2[j]);
        if (dj > d0 + 0.003f) break;
        const float w = 1.0f / (dj + 0.0005f);
        bind.idx[out_n] = best_idx[j];
        bind.w[out_n] = w;
        sum += w;
        ++out_n;
    }
    if (sum > 0.0f) {
        const float scale = gate / sum;
        for (unsigned j = 0u; j < out_n; ++j) bind.w[j] *= scale;
    }
    return bind;
}

static bool hand_bind_strong(const RecompCostumeHandBind *b)
{
    float total = 0.0f;
    for (unsigned j = 0u; j < RECOMP_COSTUME_HAND_K; ++j) total += b->w[j];
    return total >= 0.5f;
}

/* Reject swap-mesh hand channels (such as DOA1U imports) that merge several
   discrete hand variants and hide inactive ones collapsed at a single wrist
   point; switching variants would pull mapped fingertips into the wrist.
   Three Misra-Gries candidate slots guarantee detecting any coordinate at or
   above exact one-third frequency (exact * 3 >= count). */
static bool rest_cloud_collapsed(const float *rest, uint32_t count)
{
    if (count < 16u) return false;
    enum { CANDS = 3u };
    float cand[CANDS][3] = {{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}};
    uint32_t votes[CANDS] = {0u, 0u, 0u};
    for (uint32_t m = 0u; m < count; ++m) {
        const float *r = rest + 3u * m;
        unsigned free_slot = CANDS;
        bool matched = false;
        for (unsigned k = 0u; k < CANDS; ++k) {
            if (votes[k] > 0u && r[0] == cand[k][0] && r[1] == cand[k][1] && r[2] == cand[k][2]) {
                ++votes[k];
                matched = true;
                break;
            }
            if (votes[k] == 0u && free_slot == CANDS) free_slot = k;
        }
        if (matched) continue;
        if (free_slot < CANDS) {
            memcpy(cand[free_slot], r, sizeof cand[free_slot]);
            votes[free_slot] = 1u;
        } else {
            for (unsigned k = 0u; k < CANDS; ++k) --votes[k];
        }
    }
    for (unsigned k = 0u; k < CANDS; ++k) {
        if (votes[k] == 0u) continue;
        uint32_t exact = 0u;
        for (uint32_t m = 0u; m < count; ++m) {
            const float *r = rest + 3u * m;
            if (r[0] == cand[k][0] && r[1] == cand[k][1] && r[2] == cand[k][2]) ++exact;
        }
        if ((uint64_t)exact * 3u >= (uint64_t)count) return true;
    }
    return false;
}

static bool ensure_hand_map(RecompCostumeHandMap *hm, const RecompCostumeAsset *a,
    unsigned hand_idx, const RecompCostumeHandMorph *morph)
{
    if (!morph || morph->count == 0u || morph->count > UINT16_MAX || !morph->rest || !morph->delta)
        return false;
    if (hm->built && hm->asset_serial == a->serial && hm->asset == a &&
        hm->asset_part_count == a->part_count && hm->source_key == morph->source_key &&
        hm->source_count == morph->count)
        return hm->usable;

    free_hand_map(hm);
    hm->asset_serial = a->serial;
    hm->asset = a;
    hm->asset_part_count = a->part_count;
    hm->source_key = morph->source_key;
    hm->source_count = morph->count;

    if (rest_cloud_collapsed(morph->rest, morph->count)) {
        hm->built = true;
        return false;
    }

    uint32_t total_verts = 0u;
    uint32_t ref_part_idx = UINT32_MAX;
    uint32_t ref_max_verts = 0u;
    for (uint32_t i = 0u; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (!p->fist || !p->flat || !p->vertex_count || !p->vertices || p->stride < 12u) continue;
        if ((p->hand_bone == 11u ? 1u : 0u) != hand_idx) continue;
        if (p->vertex_count > UINT32_MAX - total_verts) {
            hm->built = true;
            return false;
        }
        total_verts += p->vertex_count;
        if (p->vertex_count > ref_max_verts) {
            ref_max_verts = p->vertex_count;
            ref_part_idx = i;
        }
    }
    if (total_verts == 0u || ref_part_idx == UINT32_MAX) {
        hm->built = true;
        return false;
    }

    hm->part_offsets = malloc((size_t)a->part_count * sizeof *hm->part_offsets);
    hm->binds = calloc(total_verts, sizeof *hm->binds);
    if (!hm->part_offsets || !hm->binds) {
        free_hand_map(hm);
        return false;
    }
    uint32_t cursor = 0u;
    for (uint32_t i = 0u; i < a->part_count; ++i) {
        const RecompCostumePart *p = &a->parts[i];
        if (p->fist && p->flat && p->vertex_count && p->vertices && p->stride >= 12u &&
            (p->hand_bone == 11u ? 1u : 0u) == hand_idx) {
            hm->part_offsets[i] = cursor;
            cursor += p->vertex_count;
        } else {
            hm->part_offsets[i] = UINT32_MAX;
        }
    }

    /* Fit the largest hand part first so sibling material slices sharing the
       same vertex prefix reuse its correspondence in O(1). */
    uint32_t morphed_total = 0u, matched_total = 0u;
    const RecompCostumePart *ref_part = &a->parts[ref_part_idx];
    const uint32_t ref_off = hm->part_offsets[ref_part_idx];
    for (uint32_t v = 0u; v < ref_part->vertex_count; ++v) {
        if (!hand_vertex_morphed(ref_part, v)) continue;
        ++morphed_total;
        float pos[3];
        memcpy(pos, ref_part->vertices + (size_t)v * ref_part->stride, sizeof pos);
        hm->binds[ref_off + v] = fit_hand_vertex(pos, morph->rest, morph->count);
        if (hand_bind_strong(&hm->binds[ref_off + v])) ++matched_total;
    }
    for (uint32_t i = 0u; i < a->part_count; ++i) {
        if (i == ref_part_idx || hm->part_offsets[i] == UINT32_MAX) continue;
        const RecompCostumePart *p = &a->parts[i];
        const uint32_t off = hm->part_offsets[i];
        for (uint32_t v = 0u; v < p->vertex_count; ++v) {
            if (!hand_vertex_morphed(p, v)) continue;
            const uint8_t *src = p->vertices + (size_t)v * p->stride;
            if (v < ref_part->vertex_count &&
                hand_vertex_morphed(ref_part, v) &&
                memcmp(src, ref_part->vertices + (size_t)v * ref_part->stride, 12u) == 0) {
                hm->binds[off + v] = hm->binds[ref_off + v];
                continue;
            }
            ++morphed_total;
            float pos[3];
            memcpy(pos, src, sizeof pos);
            hm->binds[off + v] = fit_hand_vertex(pos, morph->rest, morph->count);
            if (hand_bind_strong(&hm->binds[off + v])) ++matched_total;
        }
    }
    hm->built = true;
    /* Require at least 75% of morphed vertices to have strong (>= 0.5) transfer
       weight so poorly aligned imported hand meshes fall back to fist/flat. */
    hm->usable = morphed_total > 0u &&
        (uint64_t)matched_total * 4u >= (uint64_t)morphed_total * 3u;
    return hm->usable;
}

/* Heels reach further below the ankle than a bare foot. Shortens the thighs and
   shins to lift the ankles by that, so her soles stay on the floor and her hips
   and every joint's bend as they were. */
static void stand_on_heels(float b[RECOMP_COSTUME_DOAX_BONES][16])
{
    static const float HEEL = 0.042f;
    static const unsigned legs[2][4] = {{6, 7, 3, 18}, {12, 13, 9, 22}};
    for (unsigned s = 0; s < 2u; ++s) {
        float *thigh = b[legs[s][0]], *shin = b[legs[s][1]], *foot = b[legs[s][2]], *toes = b[legs[s][3]];
        float from[3], to[3], knee[3], from_length = 0.0f, to_length = 0.0f, turn[16];
        for (unsigned c = 0; c < 3u; ++c) {
            from[c] = foot[12 + c] - thigh[12 + c];
            to[c] = from[c] + HEEL * foot[4 + c];
            knee[c] = shin[12 + c] - thigh[12 + c];
            from_length += from[c] * from[c];
            to_length += to[c] * to[c];
        }
        from_length = sqrtf(from_length);
        to_length = sqrtf(to_length);
        if (!(from_length > 0.1f) || !(to_length > 0.1f)) continue;
        for (unsigned c = 0; c < 3u; ++c) {
            from[c] /= from_length;
            to[c] /= to_length;
        }
        swing(from, to, turn);
        const float scale = to_length / from_length;
        const float hip[3] = {thigh[12], thigh[13], thigh[14]};
        recomp_costume_mat_mul(thigh, turn, thigh);
        recomp_costume_mat_mul(shin, turn, shin);
        for (unsigned c = 0; c < 3u; ++c) {
            thigh[4 + c] *= scale;
            shin[4 + c] *= scale;
            thigh[12 + c] = hip[c];
            shin[12 + c] = hip[c] + scale * (knee[0] * turn[c] + knee[1] * turn[4 + c] + knee[2] * turn[8 + c]);
            foot[12 + c] += HEEL * foot[4 + c];
            toes[12 + c] += HEEL * foot[4 + c];
        }
    }
}

void recomp_costume_pose_reset(RecompCostumeFighterPose *pose)
{
    free(pose->soft_state);
    pose->soft_state = NULL;
    pose->history_count = 0u;
    memset(pose->breast_state, 0, sizeof pose->breast_state);
    pose->breast_history_count = 0u;
    pose->breast_present = 0u;
    for (unsigned h = 0u; h < 2u; ++h) free_hand_map(&pose->hand_map[h]);
}

void recomp_costume_pose_free(RecompCostumeFighterPose *pose)
{
    recomp_costume_pose_reset(pose);
    free(pose->skirt);
    free(pose->chain);
    free(pose->normal_scratch);
    free_cloth(pose);
    pose->skirt = NULL;
    pose->chain = NULL;
    pose->normal_scratch = NULL;
    pose->normal_scratch_cap = 0u;
    pose->skirt_serial = 0u;
    pose->skirt_asset = NULL;
    pose->skirt_count = pose->chain_count = 0u;
}

void recomp_costume_pose_fighter(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float game_bones[RECOMP_COSTUME_DOAX_BONES][16], uint32_t present,
    bool keep_head, bool keep_native_hands,
    const float hand_fist[2], const float hand_flat[2],
    const RecompCostumeHandMorph hand_morph[2])
{
    float bank[RECOMP_COSTUME_DOAX_BONES][16];
    doax_bank(a, game_bones, bank);
    if (keep_head) attach_head(a, game_bones, bank);
    if (pose->heels) stand_on_heels(bank);
    float moved = 0.0f;
    for (unsigned c = 0; c < 3u; ++c) moved += (bank[2][12 + c] - pose->bank[2][12 + c]) * (bank[2][12 + c] - pose->bank[2][12 + c]);
    const bool cut = moved > 0.25f * 0.25f || pose->settled != a || pose->settled_serial != a->serial;
    pose->settled = a;
    pose->settled_serial = a->serial;
    memcpy(pose->bank, bank, sizeof pose->bank);
    recomp_costume_hand_shift(game_bones[5], bank[5], pose->hand_shift[0]);
    recomp_costume_hand_shift(game_bones[11], bank[11], pose->hand_shift[1]);
    if (!a->chest_matched) a->chest_matched = match_chest_softness(a);
    if (!a->chest_morph_matched) a->chest_morph_matched = match_chest_morphs(a);
    if (!a->body_bound && (a->skirt_count || a->cloth)) bind_body(a);
    step_soft(pose, a, bank, present);
    float breast_w[2][3] = {{0}};
    const float (*breast_weights)[3] = step_breast_morph(pose, a, bank, present, cut, breast_w)
        ? (const float (*)[3])breast_w : NULL;

    const bool skip_doax_hands = keep_head && keep_native_hands;
    bool use_hand_morph[2] = {false, false};
    if (!skip_doax_hands && hand_morph) {
        for (unsigned h = 0u; h < 2u; ++h)
            use_hand_morph[h] = ensure_hand_map(&pose->hand_map[h], a, h, &hand_morph[h]);
    }
    const bool follow_on = keep_head && neck_follow_enabled();
    NeckCarriage carriage;
    const NeckCarriage *carriage_ptr = (follow_on && neck_carriage(a, bank, &carriage)) ? &carriage : NULL;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        RecompCostumePart *p = &a->parts[i];
        if (!p->vertex_count || !p->index_count) continue;
        if (keep_head && recomp_costume_part_is_head(p)) continue;
        if (skip_doax_hands && p->fist) continue;
        if (pose->heels && recomp_costume_part_is_foot(p)) continue;
        if (p->joint) bend_joint(p, bank);
        if (p->leg_count) place_leg(a, p, bank);
        float hw[2] = {0.0f, 0.0f};
        const RecompCostumeHandBind *hand_bind = NULL;
        const float *hand_delta = NULL;
        if (p->fist) {
            const unsigned h = p->hand_bone == 11u ? 1u : 0u;
            if (use_hand_morph[h] && i < pose->hand_map[h].asset_part_count &&
                pose->hand_map[h].part_offsets[i] != UINT32_MAX) {
                hand_bind = pose->hand_map[h].binds + pose->hand_map[h].part_offsets[i];
                hand_delta = hand_morph[h].delta;
            } else if (hand_fist && hand_flat) {
                hw[0] = hand_fist[h];
                hw[1] = hand_flat[h];
            }
        }
        skin_part(a, p, bank, p->soft && pose->soft_state ? pose->soft_state + i * 6u : NULL,
            breast_weights, carriage_ptr, hw, hand_bind, hand_delta);
    }
    if (carriage_ptr != NULL) wrap_cloth(a);
    if (!a->skirt_count && !a->chain_count && !a->cloth) return;
    const float floor_y = body_floor(a, skip_doax_hands, pose->heels);
    if (cut) settle_physics(pose, a, bank, floor_y, breast_weights);
    move_skirts(pose, a, bank, floor_y, breast_weights);
    move_cloth(pose, a, bank, floor_y, breast_weights);
    clear_body(a);
    skirt_normals(pose, a);
}

void recomp_costume_pose_accessory(RecompCostumeAsset *a, const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    static const float open_hand[2] = {0.0f, 0.0f};
    for (uint32_t i = 0; i < a->part_count; ++i) {
        if (a->parts[i].joint) bend_joint(&a->parts[i], bank);
        skin_part(a, &a->parts[i], bank, NULL, NULL, NULL, open_hand, NULL, NULL);
    }
}
