/* SPDX-License-Identifier: GPL-3.0-or-later */
/* DOAXBV skeleton retargeting, CPU skinning, neck carriage, wrist shift, and
   soft/skirt/chain physics. */
#include "costume_pose.h"

#include "d3d_draw_model.h"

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

bool recomp_costume_part_is_skin(const RecompCostumePart *p)
{
    static int match = -1;
    if (match < 0) { const char *t = getenv("RECOMP_COSTUME_SKIN_MATCH"); match = !(t && *t == '0'); }
    const float *m = p->material;
    if (!match || !p->has_material || (p->flags & 16u)) return false;
    for (unsigned c = 0; c < 3; ++c)
        if (fabsf(m[c] - 1.0f) > 0.01f || fabsf(m[4 + c] - 1.0f) > 0.01f || m[8 + c] > 0.2f) return false;
    return true;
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
static bool skirt_physics_enabled(void) { static int on = -1; return env_default_on(&on, "RECOMP_SKIRT_PHYSICS"); }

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
            static int neck = -1;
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

static void skin_part(RecompCostumeAsset *a, RecompCostumePart *p,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16], const float *soft_offset,
    const NeckCarriage *carriage, const float hand_weights[2])
{
    RecompD3dVertexLayout layout;
    if (!recomp_d3d_fvf_layout(p->fvf, &layout)) { p->vertex_count = 0; return; }
    float m[RECOMP_COSTUME_MAX_WORLDS][16];
    for (uint32_t w = 0; w < p->world_count; ++w) recomp_costume_mat_mul(p->offsets[w], bank[p->bones[w]], m[w]);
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
    const bool use_follow_cache = follow && !p->joint && !p->leg_count && !p->fist;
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
    uint32_t fi = 0u;
    for (uint32_t v = 0; v < p->vertex_count; ++v) {
        const uint8_t *src = p->vertices + (size_t)v * p->stride;
        float pos[3], nrm[3] = {0, 0, 0}, uv[2] = {0, 0}, wt[RECOMP_COSTUME_MAX_WORLDS] = {1, 0, 0, 0};
        memcpy(pos, src, 12);
        if (p->fist) {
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
            const float *mk = m[k];
            for (unsigned c = 0; c < 3; ++c) {
                out[c] += wt[k] * (pos[0] * mk[c] + pos[1] * mk[4 + c] + pos[2] * mk[8 + c] + mk[12 + c]);
                out[3 + c] += wt[k] * (nrm[0] * mk[c] + nrm[1] * mk[4 + c] + nrm[2] * mk[8 + c]);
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

static void move_chains(RecompCostumeFighterPose *pose, RecompCostumeAsset *a,
    const float bank[RECOMP_COSTUME_DOAX_BONES][16])
{
    for (uint32_t i = 0; i < a->chain_count; ++i) {
        const RecompCostumeAssetChain *k = &a->chains[i];
        RecompSuitChain *c = &pose->chain[i];
        float moved[16];
        memcpy(moved, bank[k->shape.bone], sizeof moved);
        if (k->ref_count && pose->soft_state) {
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
        if (!c->started || jump > 0.25f * 0.25f) {
            recomp_suit_chain_reset(c, &k->shape, bone, bank, -1e9f);
        } else {
            recomp_suit_chain_carry(c, &k->shape, bone, CHAIN_CARRY);
            recomp_suit_chain_step(c, &k->shape, bone, bank, -1e9f);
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
    const float bank[RECOMP_COSTUME_DOAX_BONES][16])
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
    move_chains(pose, a, bank);
    bool moved[256] = {false};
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
            recomp_suit_skirt_step(s, &k->shape, bone, bank, -1e9f);
        }
        for (uint32_t r = 0; r < k->ref_count; ++r) {
            const RecompSuitSkirtVertex *v = &k->ref[r];
            const uint32_t c = v->point / k->shape.rows, row = v->point % k->shape.rows + 1u;
            float *out = a->parts[v->part].skinned + (size_t)v->vertex * 8u;
            for (unsigned q = 0; q < 3u; ++q)
                out[q] = s->point[c][row][q] + v->offset[0] * bone[q] + v->offset[1] * bone[4 + q] +
                    v->offset[2] * bone[8 + q];
            if (v->part < 256u) moved[v->part] = true;
        }
    }
    for (uint32_t i = 0; i < a->part_count && i < 256u; ++i) if (moved[i]) moved_normals(pose, &a->parts[i]);
}

void recomp_costume_pose_reset(RecompCostumeFighterPose *pose)
{
    free(pose->soft_state);
    pose->soft_state = NULL;
    pose->history_count = 0u;
}

void recomp_costume_pose_free(RecompCostumeFighterPose *pose)
{
    recomp_costume_pose_reset(pose);
    free(pose->skirt);
    free(pose->chain);
    free(pose->normal_scratch);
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
    const float hand_fist[2], const float hand_flat[2])
{
    float bank[RECOMP_COSTUME_DOAX_BONES][16];
    doax_bank(a, game_bones, bank);
    if (keep_head) attach_head(a, game_bones, bank);
    recomp_costume_hand_shift(game_bones[5], bank[5], pose->hand_shift[0]);
    recomp_costume_hand_shift(game_bones[11], bank[11], pose->hand_shift[1]);
    step_soft(pose, a, bank, present);

    const bool skip_doax_hands = keep_head && keep_native_hands;
    const bool follow_on = keep_head && neck_follow_enabled();
    NeckCarriage carriage;
    const NeckCarriage *carriage_ptr = (follow_on && neck_carriage(a, bank, &carriage)) ? &carriage : NULL;
    for (uint32_t i = 0; i < a->part_count; ++i) {
        RecompCostumePart *p = &a->parts[i];
        if (!p->vertex_count || !p->index_count) continue;
        if (keep_head && recomp_costume_part_is_head(p)) continue;
        if (skip_doax_hands && p->fist) continue;
        if (p->joint) bend_joint(p, bank);
        if (p->leg_count) place_leg(a, p, bank);
        float hw[2] = {0.0f, 0.0f};
        if (p->fist && hand_fist && hand_flat) {
            const unsigned h = p->hand_bone == 11u ? 1u : 0u;
            hw[0] = hand_fist[h];
            hw[1] = hand_flat[h];
        }
        skin_part(a, p, bank, p->soft && pose->soft_state ? pose->soft_state + i * 6u : NULL, carriage_ptr, hw);
    }
    if (carriage_ptr != NULL) wrap_cloth(a);
    move_skirts(pose, a, bank);
}
