/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "accessory_fall.h"

#include "costume_pose.h"

#include <math.h>
#include <string.h>

#define GRAVITY (9.8f / 3600.0f)
#define MAX_SPEED 0.075f /* the game's own limit for the items it throws */
#define KICK 0.03f       /* upwards, so it clears the head */
#define BOUNCE 0.35f
#define SOFT_LANDING 0.012f /* slower than this it no longer bounces */
#define FRICTION 0.5f
#define TOUCH 0.003f     /* vertices this near its lowest one carry it */
#define STEP_UP 0.5f     /* ground this far above it is a wall */
#define STILL_FRAMES 20u

static float dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static void cross(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

void recomp_accessory_fall_pose(const RecompAccessoryFall *f, RecompCostumeAsset *a)
{
    float bank[RECOMP_COSTUME_DOAX_BONES][16] = {{0}};
    memcpy(bank[1], f->bone, sizeof bank[1]); /* all headwear and glasses ride the head */
    recomp_costume_pose_accessory(a, bank);
}

void recomp_accessory_fall_start(RecompAccessoryFall *f, RecompCostumeAsset *a,
    const float head[16], const float speed[3], float floor)
{
    memset(f, 0, sizeof *f);
    f->off = true;
    f->floor = floor;
    memcpy(f->bone, head, sizeof f->bone);
    recomp_accessory_fall_pose(f, a);
    float count = 0.0f, square = 0.0f;
    for (uint32_t i = 0; i < a->part_count; ++i)
        for (uint32_t v = 0; v < a->parts[i].vertex_count; ++v, ++count)
            for (unsigned c = 0; c < 3u; ++c) {
                const float d = a->parts[i].skinned[8u * v + c] - head[12 + c];
                f->centre[c] += d;
                square += d * d;
            }
    count = fmaxf(count, 1.0f);
    for (unsigned c = 0; c < 3u; ++c) f->centre[c] /= count;
    f->gyration = fmaxf(square / count - dot(f->centre, f->centre), 1e-4f);
    for (unsigned c = 0; c < 3u; ++c) f->centre[c] += head[12 + c];

    const float fast = sqrtf(dot(speed, speed));
    const float share = fast > MAX_SPEED ? MAX_SPEED / fast : 1.0f;
    for (unsigned c = 0; c < 3u; ++c) f->speed[c] = speed[c] * share;
    f->speed[1] += KICK;
    /* It tumbles the way it flies. */
    f->spin[0] = 2.0f * f->speed[2] + 0.05f * head[0];
    f->spin[1] = 0.04f;
    f->spin[2] = -2.0f * f->speed[0] + 0.05f * head[2];
}

/* Turns `v` by the frame's spin. */
static void turn(const float spin[3], float v[3])
{
    const float angle = sqrtf(dot(spin, spin));
    if (angle < 1e-6f) return;
    const float axis[3] = {spin[0] / angle, spin[1] / angle, spin[2] / angle};
    const float s = sinf(angle), c = cosf(angle), along = dot(axis, v) * (1.0f - c);
    float side[3];
    cross(axis, v, side);
    for (unsigned i = 0; i < 3u; ++i) v[i] = v[i] * c + side[i] * s + axis[i] * along;
}

/* Pushes it by `push` along `way` at `arm` from its centre. */
static void shove(RecompAccessoryFall *f, const float arm[3], const float way[3], float push)
{
    float twist[3];
    cross(arm, way, twist);
    for (unsigned c = 0; c < 3u; ++c) {
        f->speed[c] += way[c] * push;
        f->spin[c] += twist[c] * push / f->gyration;
    }
}

/* What stops a unit of speed along `way` at `arm`. */
static float heft(const RecompAccessoryFall *f, const float arm[3], const float way[3])
{
    float twist[3];
    cross(arm, way, twist);
    return 1.0f / (1.0f + dot(twist, twist) / f->gyration);
}

static void speed_at(const RecompAccessoryFall *f, const float arm[3], float out[3])
{
    cross(f->spin, arm, out);
    for (unsigned c = 0; c < 3u; ++c) out[c] += f->speed[c];
}

static void land(RecompAccessoryFall *f, const RecompCostumeAsset *a)
{
    float low = INFINITY, arm[3] = {0.0f}, count = 0.0f;
    for (uint32_t i = 0; i < a->part_count; ++i)
        for (uint32_t v = 0; v < a->parts[i].vertex_count; ++v) low = fminf(low, a->parts[i].skinned[8u * v + 1u]);
    if (!(low < f->floor)) { f->still = 0u; return; }
    for (uint32_t i = 0; i < a->part_count; ++i)
        for (uint32_t v = 0; v < a->parts[i].vertex_count; ++v) {
            const float *p = a->parts[i].skinned + 8u * v;
            if (p[1] > low + TOUCH) continue;
            for (unsigned c = 0; c < 3u; ++c) arm[c] += p[c] - f->centre[c];
            ++count;
        }
    for (unsigned c = 0; c < 3u; ++c) arm[c] /= count;
    f->bone[13] += f->floor - low;
    f->centre[1] += f->floor - low;

    static const float up[3] = {0.0f, 1.0f, 0.0f};
    float at[3];
    speed_at(f, arm, at);
    if (at[1] < 0.0f) {
        const float push = -at[1] * (at[1] < -SOFT_LANDING ? 1.0f + BOUNCE : 1.0f) * heft(f, arm, up);
        shove(f, arm, up, push);
        speed_at(f, arm, at);
        const float slide = sqrtf(at[0] * at[0] + at[2] * at[2]);
        if (slide > 1e-6f) {
            const float back[3] = {-at[0] / slide, 0.0f, -at[2] / slide};
            shove(f, arm, back, fminf(FRICTION * push, slide * heft(f, arm, back)));
        }
    }
    for (unsigned c = 0; c < 3u; ++c) f->spin[c] *= 0.92f;
    /* Less and less strictly, or some round hats rock forever. */
    const float calm = 1e-4f * (float)f->age;
    f->still = dot(f->speed, f->speed) < calm * calm && dot(f->spin, f->spin) < 25.0f * calm * calm ? f->still + 1u : 0u;
}

/* shortcut: it passes through fighters and is not picked up again; use their bone capsules, as 0x53680 does, if that shows. */
void recomp_accessory_fall_step(RecompAccessoryFall *f, RecompCostumeAsset *a, RecompAccessoryGround *ground)
{
    if (f->still >= STILL_FRAMES) return;
    ++f->age;
    f->speed[1] -= GRAVITY;
    const float under = ground(f->centre[0] + f->speed[0], f->centre[2] + f->speed[2]);
    if (under < f->centre[1] + STEP_UP) f->floor = under;
    else {
        /* Back the way it came: the ground does not say how the wall faces. */
        f->speed[0] *= -BOUNCE;
        f->speed[2] *= -BOUNCE;
    }
    for (unsigned r = 0; r < 3u; ++r) turn(f->spin, f->bone + 4u * r);
    float from_centre[3];
    for (unsigned c = 0; c < 3u; ++c) from_centre[c] = f->bone[12 + c] - f->centre[c];
    turn(f->spin, from_centre);
    for (unsigned c = 0; c < 3u; ++c) {
        f->centre[c] += f->speed[c];
        f->bone[12 + c] = f->centre[c] + from_centre[c];
    }
    recomp_accessory_fall_pose(f, a);
    land(f, a);
}
