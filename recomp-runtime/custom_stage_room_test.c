/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_room.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            ++failures;                                                          \
        }                                                                        \
    } while (0)

/* A room of 5 by 6 m, as DOA4's Kyoto Room has it. */
static const CustomRoomWall ROOM[4] = {{-2, -3.5f, -2, 2.5f}, {-2, 2.5f, 3, 2.5f}, {3, 2.5f, 3, -3.5f}, {3, -3.5f, -2, -3.5f}};
static const float FIGHTER[3] = {0.0f, 0.0f, 0.0f};

static bool in_room(const float at[3])
{
    return at[0] > -2.0f && at[0] < 3.0f && at[2] > -3.5f && at[2] < 2.5f;
}

static float level(const float a[3], const float b[3]) { return hypotf(a[0] - b[0], a[2] - b[2]); }

static void test_a_view_that_fits_stays(void)
{
    CustomRoomCamera c = {0};
    float eye[3] = {2.0f, 1.7f, 0.0f}, fov = 0.62f;
    const float target[3] = {-0.5f, 1.6f, 0.0f};
    custom_room_camera_fit(&c, ROOM, 4u, 3.7f, FIGHTER, eye, target, &fov);
    CHECK(fabsf(eye[0] - 2.0f) < 1e-4f && fabsf(eye[1] - 1.7f) < 1e-4f && fabsf(eye[2]) < 1e-4f && fov == 0.62f);
}

/* A replay asks for 10 m at 22 degrees. The room is too small, but it must not look down from right above. */
static void test_a_far_view_keeps_its_tilt(void)
{
    CustomRoomCamera c = {0};
    float eye[3] = {9.0f, 5.6f, 4.0f}, fov = 0.47f;
    const float target[3] = {0.0f, 1.6f, 0.0f}, tilt = (eye[1] - target[1]) / level(eye, target);
    custom_room_camera_fit(&c, ROOM, 4u, 3.7f, FIGHTER, eye, target, &fov);
    CHECK(in_room(eye) && level(eye, target) > 2.5f && eye[1] <= 3.7f);
    CHECK(fabsf((eye[1] - target[1]) / level(eye, target) - tilt) < 1e-3f);
    CHECK(fov > 0.47f && fov <= 0.9f);
}

/* The game looks at points behind a wall, for one who lies against it. */
static void test_a_target_in_a_wall(void)
{
    CustomRoomCamera c = {0};
    float eye[3] = {6.0f, 1.3f, 0.5f}, fov = 0.47f;
    const float target[3] = {-2.15f, 1.9f, -1.7f};
    custom_room_camera_fit(&c, ROOM, 4u, 3.7f, FIGHTER, eye, target, &fov);
    CHECK(in_room(eye) && level(eye, target) > 2.5f);
}

/* The asked view goes around fighters who move through the room: never outside, never close for long, few cuts. */
static void test_a_turning_view(void)
{
    CustomRoomCamera c = {0};
    float last[3] = {0};
    unsigned cuts = 0u, close = 0u;
    enum { UPDATES = 6000 };
    for (unsigned n = 0u; n < UPDATES; ++n) {
        const float t = (float)n, yaw = 0.01f * t, fighter[3] = {0.5f + 1.8f * sinf(0.004f * t), 0.0f, -0.5f + 2.2f * cosf(0.003f * t)};
        const float target[3] = {fighter[0], 1.7f, fighter[2]};
        float eye[3] = {target[0] + 3.5f * sinf(yaw), 1.7f, target[2] + 3.5f * cosf(yaw)}, fov = 0.62f;
        custom_room_camera_fit(&c, ROOM, 4u, 3.7f, fighter, eye, target, &fov);
        CHECK(in_room(eye));
        if (failures != 0) return;
        cuts += n != 0u && level(eye, last) > 0.6f;
        close += level(eye, target) < 1.5f;
        for (unsigned k = 0u; k < 3u; ++k) last[k] = eye[k];
    }
    CHECK(cuts <= 6u);
    CHECK(close < UPDATES / 20);
}

int main(void)
{
    test_a_view_that_fits_stays();
    test_a_far_view_keeps_its_tilt();
    test_a_target_in_a_wall();
    test_a_turning_view();
    return failures != 0;
}
