// SPDX-License-Identifier: GPL-3.0-or-later
#include "d3d_shadow.h"
#include "d3d_presenter_capture.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

// Stand in for the renderer's setting and its notification to the guest.
static uint32_t shadow_mode = RECOMP_D3D_SHADOWS_MAP;
static bool shadow_available = true;
uint32_t recomp_d3d_draw_shadows_mode() { return shadow_mode; }
void recomp_d3d_publish_shadow_map(bool ready) { shadow_available = ready; }

int main()
{
    RecompShadowScene scene;
    RecompD3dPresenterDrawCommand draw{};
    RecompD3dVertexLayout layout{};
    layout.position_offset = 0u;
    layout.normal_offset = 12u;
    layout.stride = 24u;

    struct Vert { float p[3]; float n[3]; };
    const Vert cube[4] = {
        {{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
        {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
        {{0.0f, 2.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
        {{0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}},
    };
    const uint16_t indices[6] = {0, 1, 2, 0, 2, 3};
    const float identity[16] = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1
    };
    const float persp[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.01f, 1.0f,
        0.0f, 0.0f, -0.1f, 0.0f
    };

    draw.has_transform = true;
    draw.primitive_type = 5u;
    draw.depth.depth_test_enable = true;
    draw.depth.depth_write_enable = true;
    draw.vertex_bytes = cube;
    draw.vertex_count = 4u;
    draw.vertex_stride = sizeof(Vert);
    draw.index_bytes = indices;
    draw.index_count = 6u;
    std::memcpy(draw.view_projection, persp, sizeof persp);
    std::memcpy(draw.projection, persp, sizeof persp);
    draw.directional.enabled = true;
    draw.directional.count = 1u;
    std::memcpy(draw.directional.world_transforms[0], identity, sizeof identity);
    draw.directional.directions[0][0] = 0.3f;
    draw.directional.directions[0][1] = 0.9f;
    draw.directional.directions[0][2] = 0.3f;
    draw.directional.colors[0][0] = 1.0f;
    draw.directional.colors[0][1] = 0.95f;
    draw.directional.colors[0][2] = 0.85f;

    recomp_shadow_record_draw(scene, draw, layout, 1920u, 1080u, 720u, 480u);
    if (!scene.has_scene || !scene.has_sun || !scene.has_focus) return 1;
    if (scene.vertices.size() != 12u || scene.indices.size() != 6u) return 2;

    RecompShadowConstants constants{};
    if (!recomp_shadow_prepare(scene, 1920u, 1080u, false, constants)) return 3;
    for (int i = 0; i < 16; ++i) {
        if (!std::isfinite(constants.light_vp[i]) || !std::isfinite(constants.inv_vp[i])) return 4;
    }

    /* Reuse path preserves the 60 Hz shadow map on interpolated sub-frames. */
    scene.vertices.clear();
    scene.indices.clear();
    RecompShadowConstants reused{};
    if (!recomp_shadow_prepare(scene, 1920u, 1080u, true, reused)) return 5;
    if (std::memcmp(reused.light_vp, constants.light_vp, sizeof reused.light_vp) != 0) return 6;

    /* A scene drawn into the left half of the target: its middle pixel is the middle of its own view. */
    {
        RecompD3dPresenterDrawCommand half = draw;
        const float left[6] = {0.0f, 0.0f, 360.0f, 480.0f, 0.25f, 0.75f};
        std::copy(std::begin(left), std::end(left), half.viewport);
        RecompShadowScene part;
        recomp_shadow_record_draw(part, half, layout, 1920u, 1080u, 720u, 480u);
        RecompShadowConstants split{};
        if (!recomp_shadow_prepare(part, 1920u, 1080u, false, split)) return 90;
        // Full-target clip (-0.5, 0) at depth 0.5 against the view's own (0, 0, 0.5).
        for (int i = 0; i < 4; ++i) {
            const float seen = -0.5f * split.inv_vp[i] + 0.5f * split.inv_vp[8 + i] + split.inv_vp[12 + i];
            const float own = 0.5f * constants.inv_vp[8 + i] + constants.inv_vp[12 + i];
            if (std::fabs(seen - own) > 1e-4f * std::max(1.0f, std::fabs(own))) return 91;
        }
    }

    /* A jittered frame: the picture moved by the jitter, so the moved pixel is still the view's middle. */
    {
        const float jitter[2] = {0.25f, -0.5f};
        RecompShadowScene moved;
        recomp_shadow_record_draw(moved, draw, layout, 1920u, 1080u, 720u, 480u, true, jitter);
        RecompShadowConstants shifted{};
        if (!recomp_shadow_prepare(moved, 1920u, 1080u, false, shifted)) return 92;
        const float x = 2.0f * jitter[0] / 1920.0f, y = -2.0f * jitter[1] / 1080.0f;
        for (int i = 0; i < 4; ++i) {
            const float seen = x * shifted.inv_vp[i] + y * shifted.inv_vp[4 + i] +
                0.5f * shifted.inv_vp[8 + i] + shifted.inv_vp[12 + i];
            const float own = 0.5f * constants.inv_vp[8 + i] + constants.inv_vp[12 + i];
            if (std::fabs(seen - own) > 1e-5f * std::max(1.0f, std::fabs(own))) return 93;
        }
    }

    /* Reject huge unlit stage shells and skyboxes. */
    scene.reset();
    const Vert sky[3] = {
        {{-200.0f, 0.0f, 0.0f}, {0, 1, 0}},
        {{200.0f, 0.0f, 0.0f}, {0, 1, 0}},
        {{0.0f, 200.0f, 0.0f}, {0, 1, 0}},
    };
    const uint16_t sky_idx[3] = {0, 1, 2};
    draw.vertex_bytes = sky;
    draw.vertex_count = 3u;
    draw.index_bytes = sky_idx;
    draw.index_count = 3u;
    draw.directional.enabled = false;
    draw.has_interp_transforms = true;
    std::memcpy(draw.interp_world[0], identity, sizeof identity);
    recomp_shadow_record_draw(scene, draw, layout, 1920u, 1080u, 720u, 480u);
    if (!scene.vertices.empty() || !scene.indices.empty()) return 7;

    /* Interpolated sub-frame collect_casters=false updates camera without transforming vertices. */
    scene.reset();
    draw.vertex_bytes = cube;
    draw.vertex_count = 4u;
    draw.index_bytes = indices;
    draw.index_count = 6u;
    draw.directional.enabled = true;
    recomp_shadow_record_draw(scene, draw, layout, 1920u, 1080u, 720u, 480u, false);
    if (!scene.has_scene || !scene.camera.valid || !scene.vertices.empty() || !scene.indices.empty()) return 8;

    /* Rigid draw (draw.blend_weight_count == 0) on a blended FVF must ignore world_transforms[1]. */
    scene.reset();
    struct BlendedVert { float p[3]; float w; float n[3]; };
    const BlendedVert rigid_on_blended[3] = {
        {{0.0f, 0.0f, 0.0f}, 0.25f, {0, 1, 0}},
        {{1.0f, 0.0f, 0.0f}, 0.25f, {0, 1, 0}},
        {{0.0f, 1.0f, 0.0f}, 0.25f, {0, 1, 0}},
    };
    RecompD3dVertexLayout blended_layout{};
    blended_layout.position_offset = 0u;
    blended_layout.blend_weight_count = 1u;
    blended_layout.normal_offset = 16u;
    blended_layout.stride = sizeof(BlendedVert);
    draw.vertex_bytes = rigid_on_blended;
    draw.vertex_count = 3u;
    draw.vertex_stride = sizeof(BlendedVert);
    draw.index_bytes = sky_idx;
    draw.index_count = 3u;
    draw.blend_weight_count = 0u;
    std::memcpy(draw.directional.world_transforms[1], identity, sizeof identity);
    draw.directional.world_transforms[1][12] = 500.0f;
    recomp_shadow_record_draw(scene, draw, blended_layout, 1920u, 1080u, 720u, 480u);
    if (scene.vertices.size() != 9u || std::fabs(scene.vertices[0]) > 1e-4f) return 9;

    /* Lit fighter draws with alpha-test enabled still capture sun + cast shadows, while
       alpha-mask cutouts and unlit blended stage effects are excluded from depth-only casters. */
    scene.reset();
    draw.depth.alpha_test_enable = true;
    draw.depth.alpha_ref = 1u;
    recomp_shadow_record_draw(scene, draw, blended_layout, 1920u, 1080u, 720u, 480u);
    if (!scene.has_sun || scene.vertices.size() != 9u) return 10;
    scene.reset();
    draw.has_alpha_mask = true;
    recomp_shadow_record_draw(scene, draw, blended_layout, 1920u, 1080u, 720u, 480u);
    if (!scene.has_sun || !scene.vertices.empty()) return 11;
    scene.reset();
    draw.has_alpha_mask = false;
    draw.depth.alpha_test_enable = false;
    draw.directional.enabled = false;
    draw.blend.blend_enable = true;
    draw.has_interp_transforms = true;
    std::memcpy(draw.interp_world[0], identity, sizeof identity);
    recomp_shadow_record_draw(scene, draw, blended_layout, 1920u, 1080u, 720u, 480u);
    if (!scene.vertices.empty()) return 12;

    /* A stage draw is unlit and rigid with an interpolation world; a fighter is a lit one-weight skinned
       draw. Both copy `draw` as it stands where they are called. */
    const auto make_stage = [&](const void *verts, uint32_t vertex_count, const uint16_t *idx,
                                uint32_t index_count, uint32_t address) {
        auto stage = draw;
        stage.blend.blend_enable = false;
        stage.has_alpha_mask = false;
        stage.directional.enabled = false;
        stage.has_interp_transforms = true;
        stage.blend_weight_count = 0u;
        std::memcpy(stage.interp_world[0], identity, sizeof identity);
        stage.vertex_bytes = verts;
        stage.vertex_count = vertex_count;
        stage.vertex_stride = sizeof(Vert);
        stage.index_bytes = idx;
        stage.index_count = index_count;
        stage.interp_source.vertex_address = address;
        return stage;
    };
    const auto make_fighter = [&](const BlendedVert (&verts)[3]) {
        auto fighter = draw;
        fighter.blend.blend_enable = false;
        fighter.has_alpha_mask = false;
        fighter.directional.enabled = true;
        fighter.blend_weight_count = 1u;
        std::memcpy(fighter.directional.world_transforms[0], identity, sizeof identity);
        std::memcpy(fighter.directional.world_transforms[1], identity, sizeof identity);
        fighter.vertex_bytes = verts;
        fighter.vertex_count = 3u;
        fighter.vertex_stride = sizeof(BlendedVert);
        fighter.index_bytes = sky_idx;
        fighter.index_count = 3u;
        return fighter;
    };
    const BlendedVert skinned_at_origin[3] = {
        {{0.0f, 0.0f, 0.0f}, 1.0f, {0, 1, 0}},
        {{1.0f, 0.0f, 0.0f}, 1.0f, {0, 1, 0}},
        {{0.0f, 1.8f, 0.0f}, 1.0f, {0, 1, 0}},
    };

    /* Fighter-first budget: stage draws listed before the fighter cannot take its room. */
    {
        RecompShadowScene budget;
        std::vector<Vert> big(kRecompShadowStageMaxVertices);
        for (uint32_t i = 0u; i < big.size(); ++i) {
            big[i] = {{(i % 10u) * 0.1f, ((i / 10u) % 10u) * 0.1f + 0.5f, (i / 100u % 10u) * 0.1f}, {0, 1, 0}};
        }
        std::vector<uint16_t> dense(big.size());
        for (uint32_t i = 0u; i < dense.size(); ++i) dense[i] = static_cast<uint16_t>(i);
        const auto stage = make_stage(big.data(), kRecompShadowStageMaxVertices, dense.data(),
            kRecompShadowStageMaxVertices, 0u);
        const BlendedVert skinned[3] = {
            {{3.0f, 0.0f, 3.0f}, 1.0f, {0, 1, 0}},
            {{4.0f, 0.0f, 3.0f}, 1.0f, {0, 1, 0}},
            {{3.0f, 1.8f, 3.0f}, 1.0f, {0, 1, 0}},
        };
        const auto fighter = make_fighter(skinned);
        std::vector<RecompShadowPacketDraw> packet(
            kRecompShadowMaxVertices / kRecompShadowStageMaxVertices + 1u, RecompShadowPacketDraw{&stage, layout});
        packet.push_back({&fighter, blended_layout});
        recomp_shadow_collect_casters(budget, packet.data(), packet.size());
        if (!budget.has_skinned || budget.vertices.size() < 9u || budget.vertices[0] != 3.0f ||
            budget.vertices.size() / 3u > kRecompShadowMaxVertices) return 13;
        // The focus anchors on the skinned fighter, not the stage.
        float focus[3], span = 0.0f;
        if (!recomp_shadow_focus(budget, focus, span) || std::fabs(focus[0] - 3.5f) > 1e-4f) return 14;

        // Church meshes share a large buffer across sparse material draws.
        // An unrelated vertex in the gap must not affect the bounds or budget.
        big[2].p[0] = 200.0f;
        const uint16_t sparse[] = {0u, 1u, 6u, static_cast<uint16_t>(kRecompShadowStageMaxVertices - 1u)};
        auto prop = make_stage(big.data(), kRecompShadowStageMaxVertices, sparse, 4u, 0x80123400u);
        const RecompShadowPacketDraw pair[] = {{&prop, layout}, {&fighter, blended_layout}};
        for (uint32_t type : {6u, 7u}) {
            RecompShadowScene cached;
            prop.primitive_type = type;
            const auto expected = type == 6u
                ? std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 4, 6, 5}
                : std::vector<uint32_t>{0, 1, 2, 3, 4, 5, 3, 5, 6};
            recomp_shadow_collect_casters(cached, pair, 2u);
            if (cached.stage_cache_vertices != 4u || cached.vertices.size() != 21u ||
                cached.indices != expected) return 63;
            recomp_shadow_collect_casters(cached, pair + 1, 1u);
            if (cached.indices != expected) return 66;
        }
    }

    /* half_ext tiers grow at once and shrink only after 30 frames asking. */
    {
        RecompShadowScene tiers;
        tiers.last_half_ext = 12.0f;
        if (recomp_shadow_quantize_half_ext(tiers, 15.0f) != 16.0f) return 15;
        for (uint32_t i = 1u; i < kRecompShadowShrinkFrames; ++i) {
            if (recomp_shadow_quantize_half_ext(tiers, 7.6f) != 16.0f) return 16;
        }
        if (recomp_shadow_quantize_half_ext(tiers, 7.6f) != 8.0f) return 17;
        recomp_shadow_quantize_half_ext(tiers, 11.0f);  // grows to 12
        recomp_shadow_quantize_half_ext(tiers, 7.6f);
        recomp_shadow_quantize_half_ext(tiers, 11.5f);  // asking for the current tier restarts the count
        for (uint32_t i = 1u; i < kRecompShadowShrinkFrames; ++i) recomp_shadow_quantize_half_ext(tiers, 7.6f);
        if (tiers.last_half_ext != 12.0f) return 18;
    }

    /* Sun hysteresis: keep the last light unless another is 1.25x brighter; keep it on a dark frame. */
    {
        RecompShadowScene sun;
        RecompD3dPresenterDrawCommand lights{};
        lights.directional.enabled = true;
        lights.directional.count = 2u;
        const float a[3] = {0.0f, 1.0f, 0.0f}, b[3] = {0.8f, 0.6f, 0.0f};
        std::memcpy(lights.directional.directions[0], a, sizeof a);
        std::memcpy(lights.directional.directions[1], b, sizeof b);
        lights.directional.colors[0][0] = lights.directional.colors[0][1] = lights.directional.colors[0][2] = 1.0f;
        lights.directional.colors[1][0] = lights.directional.colors[1][1] = lights.directional.colors[1][2] = 0.5f;
        float sun_true[3], cam[3];
        recomp_shadow_note_lights(sun, lights);
        if (!recomp_shadow_pick_sun(sun, sun_true, cam) || std::fabs(sun_true[1] - 1.0f) > 1e-4f) return 19;
        sun.clearFrameCasters();
        lights.directional.colors[1][0] = lights.directional.colors[1][1] = lights.directional.colors[1][2] = 1.2f;
        recomp_shadow_note_lights(sun, lights);
        if (!recomp_shadow_pick_sun(sun, sun_true, cam) || std::fabs(sun_true[1] - 1.0f) > 1e-4f) return 20;
        sun.clearFrameCasters();
        lights.directional.colors[1][0] = lights.directional.colors[1][1] = lights.directional.colors[1][2] = 1.3f;
        recomp_shadow_note_lights(sun, lights);
        if (!recomp_shadow_pick_sun(sun, sun_true, cam) || std::fabs(sun_true[0] - 0.8f) > 1e-4f) return 21;
        sun.clearFrameCasters();
        if (!recomp_shadow_pick_sun(sun, sun_true, cam) || std::fabs(sun_true[0] - 0.8f) > 1e-4f) return 22;
        // A grazing light keeps its own direction forward; only the shadow camera rises.
        RecompShadowScene low;
        const float g[3] = {0.995f, 0.0998f, 0.0f};
        std::memcpy(lights.directional.directions[0], g, sizeof g);
        lights.directional.count = 1u;
        recomp_shadow_note_lights(low, lights);
        if (!recomp_shadow_pick_sun(low, sun_true, cam) || sun_true[1] > 0.11f ||
            std::fabs(cam[1] - kRecompShadowMinElevation) > 1e-4f ||
            std::fabs(cam[0] * cam[0] + cam[1] * cam[1] + cam[2] * cam[2] - 1.0f) > 1e-4f) return 23;
    }

    /* Lightning: shadows fade out before the map changes light, then fade in; steady lights never fade. */
    {
        RecompShadowScene storm;
        RecompD3dPresenterDrawCommand lights{};
        lights.directional.enabled = true;
        const float steady[3] = {0.59f, 0.1f, 0.8f}, flash[3] = {-0.68f, 0.29f, 0.68f};
        std::memcpy(lights.directional.directions[0], steady, sizeof steady);
        std::memcpy(lights.directional.directions[1], flash, sizeof flash);
        const auto frame = [&](float steady_luma, float flash_luma, uint32_t count) {
            for (int c = 0; c < 3; ++c) {
                lights.directional.colors[0][c] = steady_luma;
                lights.directional.colors[1][c] = flash_luma;
            }
            lights.directional.count = count;
            float sun_true[3], cam[3];
            storm.clearFrameCasters();
            recomp_shadow_note_lights(storm, lights);
            recomp_shadow_pick_sun(storm, sun_true, cam);
            storm.has_last_map = true;
            return sun_true[0] < 0.0f;  // the flash holds the map
        };
        for (int i = 0; i < 60; ++i)
            if (frame(0.51f, 0.49f + 0.002f * static_cast<float>(i), 2u) || storm.strength != 1.0f) return 82;
        // Frames until the other light has the map at full strength; 0 if it took the map before a full fade.
        const auto change = [&](float steady_luma, float flash_luma) {
            const bool from = frame(steady_luma, flash_luma, 2u);
            bool now = from;
            for (int i = 2; i < 100; ++i) {
                const bool next = frame(steady_luma, flash_luma, 2u);
                if (next != now && storm.strength != 0.0f) return 0;
                now = next;
                if (now != from && storm.strength == 1.0f) return i;
            }
            return 0;
        };
        const int strike = change(0.2f, 0.9f);
        if (strike < 4 || strike > 8) return 83;
        // A one-frame gap in the flash barely shows.
        if (!frame(0.51f, 0.0f, 2u) || storm.strength < 0.9f || !frame(0.2f, 0.9f, 2u)) return 84;
        if (change(0.42f, 0.3f) < 30) return 85;
        // The guest can drop the flash before its shadows are gone: the steady light goes on from there.
        change(0.2f, 0.9f);
        for (int i = 0; i < 10; ++i) frame(0.42f, 0.3f, 2u);
        if (frame(0.42f, 0.0f, 1u) || storm.strength > 0.6f) return 86;
        // Both receivers fade together.
        storm.strength = 0.0f;
        float lighting[kRecompD3dDrawLightingFloats];
        recomp_shadow_forward_constants(storm, true, lighting + kRecompD3dDrawShadowOffset);
        storm.has_scene = storm.camera.valid = true;
        std::memcpy(storm.camera.view_projection, persp, sizeof persp);
        RecompShadowConstants faded{};
        if (!recomp_shadow_prepare(storm, 1920u, 1080u, true, faded) || faded.sun_dir[3] != 1.0f ||
            lighting[kRecompD3dDrawShadowOffset + 23u] != 1.0f) return 87;
        // A new map (a stage change) starts at full strength.
        storm.has_last_map = false;
        frame(0.51f, 0.0f, 1u);
        if (storm.strength != 1.0f) return 88;
        // A light that darkens (negative colour) does not outshine itself.
        for (int i = 0; i < 40; ++i) frame(-0.2f, 0.0f, 1u);
        if (storm.strength != 1.0f) return 89;
    }

    {
        uint8_t bytes[100] = {};
        const uint64_t clean = recomp_shadow_hash(bytes, sizeof bytes);
        for (uint8_t &byte : bytes) {
            byte = 1u;
            if (recomp_shadow_hash(bytes, sizeof bytes) == clean) return 72;
            byte = 0u;
        }
    }

    {
        RecompShadowScene moving;
        auto fighter = make_fighter(skinned_at_origin);
        auto stage = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        stage.interp_source.index_address = 0x80200000u;
        const RecompShadowPacketDraw pair[] = {{&stage, layout}, {&fighter, blended_layout}};
        for (int i = 0; i < 5; ++i) {
            stage.interp_world[0][12] = 0.4f * static_cast<float>(i);
            recomp_shadow_collect_casters(moving, pair, 2u);
            if (moving.indices.size() != 9u || moving.stage_cache.size() != 1u ||
                moving.vertices[9] != stage.interp_world[0][12]) return 48;
        }
        auto other = stage;
        other.interp_world[0][12] = 7.0f;
        const RecompShadowPacketDraw instances[] = {{&stage, layout}, {&other, layout}, {&fighter, blended_layout}};
        recomp_shadow_collect_casters(moving, instances, 3u);
        if (moving.indices.size() != 15u || moving.stage_cache.size() != 2u) return 49;

        // Only the second instance is on screen. The first must still cast.
        recomp_shadow_collect_casters(moving, instances + 1, 2u);
        if (moving.indices.size() != 15u || moving.stage_cache.size() != 2u) return 56;

        // Koku An's pillars are one mesh. Turning from one copy to another must
        // not drop the first. A prop that shows each pose once leaves none behind.
        RecompShadowScene pillars, prop_flight;
        auto pillar = stage;
        const RecompShadowPacketDraw seen[] = {{&pillar, layout}, {&fighter, blended_layout}};
        for (float x : {5.0f, 9.0f, 13.0f}) {
            pillar.interp_world[0][12] = x;
            for (int frame = 0; frame < 3; ++frame) recomp_shadow_collect_casters(pillars, seen, 2u);
            recomp_shadow_collect_casters(prop_flight, seen, 2u);
        }
        if (pillars.stage_cache.size() != 3u || prop_flight.stage_cache.size() != 1u) return 71;
        // A prop that rested still leaves nothing behind when it takes a short step.
        pillar.interp_world[0][12] = 13.4f;
        recomp_shadow_collect_casters(pillars, seen, 2u);
        if (pillars.stage_cache.size() != 3u || pillars.stage_cache[2].bmin[0] != 13.4f) return 80;
        // An unlit fighter part moves with her and is never kept.
        RecompShadowScene accessory;
        pillar.fighter = RECOMP_D3D_FIGHTER_DRAW;
        recomp_shadow_collect_casters(accessory, seen, 2u);
        if (accessory.indices.size() != 9u || !accessory.stage_cache.empty()) return 81;

        const uint16_t alternate[] = {0, 1, 3, 1, 2, 3};
        other = stage;
        other.index_bytes = alternate;
        stage.interp_source.index_address = other.interp_source.index_address = 0u;
        RecompShadowScene inline_indices;
        recomp_shadow_collect_casters(inline_indices, instances, 3u);
        if (inline_indices.indices.size() != 15u || inline_indices.stage_cache.size() != 2u) return 57;

        stage.interp_source.index_address = 0x80200000u;
        other.interp_source.index_address = 0x80300000u;
        RecompShadowScene shared;
        recomp_shadow_collect_casters(shared, instances, 3u);
        if (shared.indices.size() != 15u || shared.stage_cache.size() != 2u) return 50;
        recomp_shadow_release(shared, 0x300000u, 0x100u);
        if (shared.stage_cache.size() != 1u) return 51;
        const uint16_t fewer[] = {0, 1, 2};
        stage.index_bytes = fewer;  // same allocation, rewritten indices
        stage.vertex_count = stage.index_count = 3u;
        recomp_shadow_collect_casters(shared, pair, 2u);
        if (shared.indices.size() != 6u || shared.vertices.size() != 18u) return 52;

        D3dCapturePacket packet;
        RecompD3dPresenterCommand mesh{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        mesh.data.draw = stage;
        mesh.data.draw.fvf = 0x12u;
        mesh.data.draw.triangle_count = 1u;
        RecompD3dPresenterCommand clear{RECOMP_D3D_PRESENTER_COMMAND_CLEAR};
        clear.data.clear.clear_color = clear.data.clear.clear_depth = true;
        clear.data.clear.z = 1.0f;
        if (packet.add(mesh) != RECOMP_D3D_PRESENTER_OK || packet.add(clear) != RECOMP_D3D_PRESENTER_OK) return 53;
        mesh.data.draw = other;
        mesh.data.draw.fvf = 0x12u;
        mesh.data.draw.triangle_count = 2u;
        if (packet.add(mesh) != RECOMP_D3D_PRESENTER_OK) return 54;
        packet.seal();
        if (!recomp_shadow_collect_packet(shared, packet, true) || shared.packet_draws.size() != 1u ||
            !shared.stage_cache.empty() || shared.packet_draws[0].draw->interp_source.index_address != 0x80300000u)
            return 55;

        // A failed allocation must restore the stencil and stop retrying
        // until the user changes quality or turns maps off and back on.
        struct Presenter {
            RecompShadowScene shadow_scene;
            bool shadow_map_ready = true, shadow_packet_prepared = false, shadow_failed = false;
        } presenter;
        // A scene restart applies once on the authentic pass. Earlier
        // subframes still sample the resident map and need its stage cache.
        presenter.shadow_scene = moving;
        presenter.shadow_scene.has_last_map = true;
        for (unsigned sub = 0; sub < 3; ++sub) {
            recomp_shadow_prepare_packet(presenter, packet, false, true,
                [] { return false; }, [](const RecompShadowConstants &) { return false; });
            if (!presenter.shadow_map_ready || !presenter.shadow_scene.has_last_map ||
                presenter.shadow_scene.stage_cache.size() != 2u ||
                presenter.shadow_scene.packet_draws.size() != 1u) return 64;
        }
        // Fighters in another area do not take the last one's map, on an earlier subframe either.
        {
            Presenter elsewhere = presenter;
            D3dCapturePacket moved;
            mesh.data.draw.fighter = RECOMP_D3D_FIGHTER_DRAW;
            mesh.data.draw.stage_area = 0x100u;
            if (moved.add(mesh) != RECOMP_D3D_PRESENTER_OK) return 102;
            moved.seal();
            recomp_shadow_prepare_packet(elsewhere, moved, false, true,
                [] { return false; }, [](const RecompShadowConstants &) { return false; });
            if (elsewhere.shadow_map_ready || !elsewhere.shadow_scene.stage_cache.empty()) return 103;
            // Nor does the guest's own shadow come back until the final one.
            shadow_available = true;
            recomp_shadow_run(elsewhere, [] { return false; });
            if (!shadow_available) return 104;
        }
        unsigned attempts = 0u;
        const auto fail = [&] {
            recomp_shadow_prepare_packet(presenter, packet, true, false,
                [&] { ++attempts; return false; }, [](const RecompShadowConstants &) { return true; });
        };
        fail();
        if (presenter.shadow_scene.has_last_map || !presenter.shadow_scene.stage_cache.empty()) return 65;
        fail();
        if (!presenter.shadow_failed || shadow_available || presenter.shadow_map_ready || attempts != 1u) return 58;
        shadow_mode = RECOMP_D3D_SHADOWS_ORIGINAL;
        fail();
        if (presenter.shadow_failed || shadow_available) return 59;
        shadow_mode = RECOMP_D3D_SHADOWS_MAP;
        fail();
        if (attempts != 2u) return 60;
        // Running out of memory falls back the same way.
        presenter.shadow_failed = false;
        recomp_shadow_prepare_packet(presenter, packet, true, false,
            []() -> bool { throw std::bad_alloc{}; }, [](const RecompShadowConstants &) { return true; });
        if (!presenter.shadow_failed || presenter.shadow_packet_prepared || presenter.shadow_map_ready) return 95;
    }

    // Moving to another area of the stage (White Storm's cave, or back) leaves the first one's walls
    // and light behind, however near the fighters land.
    {
        RecompShadowScene cache;
        auto stage = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        auto fighter = make_fighter(skinned_at_origin);
        fighter.fighter = RECOMP_D3D_FIGHTER_DRAW;
        const RecompShadowPacketDraw both[] = {{&stage, layout}, {&fighter, blended_layout}};
        recomp_shadow_collect_casters(cache, both, 2u);
        recomp_shadow_collect_casters(cache, both + 1, 1u);
        if (cache.stage_cache.size() != 1u || !cache.has_last_sun) return 99;
        cache.has_last_map = true;
        fighter.stage_area = 0x100u;
        fighter.directional.directions[0][0] = -fighter.directional.directions[0][0];
        recomp_shadow_collect_casters(cache, both + 1, 1u);
        if (!cache.stage_cache.empty() || cache.has_last_map || cache.indices.size() != 3u ||
            std::memcmp(cache.last_sun_true, cache.sun_dir, sizeof cache.sun_dir) != 0) return 100;
        recomp_shadow_collect_casters(cache, both, 2u);
        if (cache.stage_cache.size() != 1u) return 101;
    }

    // A smashed prop's shadow goes some time after it stops being drawn in full view, and
    // debris's sooner. Off screen, partly in view, before the fighters or drawn again, it keeps casting.
    const struct { float size; uint32_t drawn, limit; } props[] = {
        {0.4f, 1u, kRecompShadowDebrisGoneFrames}, {0.4f, 20u, kRecompShadowGoneFrames},
        {3.0f, 1u, kRecompShadowGoneFrames}};
    for (const auto &prop : props) {
        RecompShadowScene cache;
        auto stage = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        auto fighter = make_fighter(skinned_at_origin);
        // Looking along +z from z = -10, with w = z + 10.
        const float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 9.5f, 10};
        std::memcpy(fighter.view_projection, view, sizeof view);
        fighter.has_transform = true;
        for (int i = 0; i < 3; ++i) stage.interp_world[0][i * 5] = prop.size;
        stage.interp_world[0][14] = 2.0f;
        const RecompShadowPacketDraw both[] = {{&stage, layout}, {&fighter, blended_layout}};
        const auto frames = [&](uint32_t count, float x, float side = 1.0f) {
            fighter.view_projection[12] = x;
            fighter.view_projection[10] = fighter.view_projection[11] = side;  // -1 looks from beyond the prop
            for (uint32_t i = 0u; i < count; ++i) recomp_shadow_collect_casters(cache, both + 1, 1u);
            return cache.stage_cache.size();
        };
        for (uint32_t i = 0u; i < prop.drawn; ++i) recomp_shadow_collect_casters(cache, both, 2u);
        if (frames(300u, 30.0f) != 1u || frames(300u, 12.0f) != 1u ||
            frames(300u, 0.0f, -1.0f) != 1u) return 96;
        if (frames(prop.limit - 1u, 0.0f) != 1u) return 97;
        recomp_shadow_collect_casters(cache, both, 2u);
        if (frames(prop.limit - 1u, 0.0f) != 1u || frames(1u, 0.0f) != 0u || cache.stage_cache_vertices != 0u ||
            cache.indices.size() != 3u) return 98;
    }

    /* Persistent static stage cache: off-screen stage casters stay near the fighters,
       and a focus jump or a released range drops them. */
    {
        RecompShadowScene cache;
        auto stage = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        auto fighter = make_fighter(skinned_at_origin);
        const RecompShadowPacketDraw both[2] = {{&stage, layout}, {&fighter, blended_layout}};
        recomp_shadow_collect_casters(cache, both, 2u);
        if (cache.stage_cache.size() != 1u || cache.vertices.size() != 21u) return 24;
        // The stage leaves the screen: its cached casters still enter the batch.
        recomp_shadow_collect_casters(cache, both + 1, 1u);
        if (cache.vertices.size() != 21u || cache.indices.size() != 9u) return 25;
        // Seen again, it comes from the cache once, not twice.
        recomp_shadow_collect_casters(cache, both, 2u);
        if (cache.stage_cache.size() != 1u || cache.vertices.size() != 21u) return 26;
        // A released vertex range drops its entry, and only that.
        recomp_shadow_release(cache, 0x00200000u, 0x1000u);
        if (cache.stage_cache.size() != 1u) return 27;
        // One that leads a packet drops it before the packet's map is built.
        D3dCapturePacket freed;
        RecompD3dPresenterCommand overlay{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        overlay.data.draw = stage;
        overlay.data.draw.fvf = 0x12u;
        overlay.data.draw.triangle_count = 2u;
        overlay.data.draw.depth.depth_write_enable = false;  // draws first, but is no part of the scene
        if (freed.add(overlay) != RECOMP_D3D_PRESENTER_OK) return 94;
        freed.addRelease(0x80123000u, 0x1000u);
        freed.seal();
        recomp_shadow_collect_packet(cache, freed, true);
        if (!cache.stage_cache.empty() || cache.stage_cache_vertices != 0u) return 94;
        recomp_shadow_collect_casters(cache, both, 2u);
        if (cache.stage_cache.size() != 1u) return 28;
        // The fighters jump 20 m (a new stage): the cache empties.
        std::memcpy(fighter.directional.world_transforms[0], identity, sizeof identity);
        fighter.directional.world_transforms[0][12] = 20.0f;
        fighter.directional.world_transforms[1][12] = 20.0f;
        recomp_shadow_collect_casters(cache, both + 1, 1u);
        if (!cache.stage_cache.empty() || cache.vertices.size() != 9u) return 29;
    }

    /* Forward constants: the light's own direction and floor once a map is ready, zero before. */
    {
        float lighting[kRecompD3dDrawLightingFloats];
        std::fill(std::begin(lighting), std::end(lighting), 5.0f);
        RecompShadowScene none;
        recomp_shadow_forward_constants(none, true, lighting + kRecompD3dDrawShadowOffset);
        if (lighting[kRecompD3dDrawShadowOffset + 16u] != 0.0f || lighting[kRecompD3dDrawShadowOffset - 1u] != 5.0f) return 30;
        RecompShadowScene ready;
        ready.has_last_map = true;
        ready.last_half_ext = 8.0f;
        recomp_shadow_forward_constants(ready, true, lighting + kRecompD3dDrawShadowOffset);
        if (lighting[kRecompD3dDrawShadowOffset + 16u] != 1.0f ||
            std::fabs(lighting[kRecompD3dDrawShadowOffset + 18u] - 16.0f / kRecompShadowMapSize) > 1e-7f ||
            lighting[kRecompD3dDrawShadowOffset + 23u] != kRecompShadowForwardFloor) return 31;
    }

    // A lit stage prop still casts when the camera turns away. Rigid
    // fighter pieces use the same format but must never stay behind.
    {
        RecompShadowScene room;
        auto fighter = make_fighter(skinned_at_origin);
        auto prop = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        prop.directional.enabled = true;
        std::memcpy(prop.directional.world_transforms[0], identity, sizeof identity);
        prop.directional.world_transforms[0][12] = 3.0f;
        auto rigid = prop;
        rigid.interp_source.vertex_address = 0x80200000u;
        rigid.directional.world_transforms[0][12] = 0.0f;
        const RecompShadowPacketDraw draws[] = {{&prop, layout}, {&rigid, layout}, {&fighter, blended_layout}};
        room.stage_lit_draws = 1u;
        for (int pass = 0; pass < 2; ++pass) {
            recomp_shadow_collect_casters(room, draws, 3u);
            if (room.stage_cache.size() != 1u || room.indices.size() != 15u ||
                !room.has_focus || room.focus_max[0] != 4.0f) return 67;
        }
        prop.directional.world_transforms[0][12] = 3.4f;
        recomp_shadow_collect_casters(room, draws, 3u);
        if (room.indices.size() != 15u || room.stage_cache[0].bmin[0] != 3.4f) return 68;
        room.stage_lit_draws = 0u;
        recomp_shadow_collect_casters(room, draws + 2, 1u);
        if (room.indices.size() != 9u || room.vertices[9] != 3.4f) return 69;

        // The guest marks its fighter draws, so a prop drawn after them is a
        // prop too, and the stage ends at the first marked draw.
        RecompShadowScene marked;
        auto marked_rigid = rigid, marked_fighter = fighter;
        marked_rigid.fighter = marked_fighter.fighter = RECOMP_D3D_FIGHTER_DRAW;
        marked.packet_draws = {{&prop, layout}, {&marked_rigid, layout}, {&marked_fighter, blended_layout}, {&prop, layout}};
        recomp_shadow_find_fighters(marked);
        if (marked.stage_lit_draws != 1u) return 73;
        recomp_shadow_collect_casters(marked, marked.packet_draws.data() + 1, 3u);
        if (marked.stage_cache.size() != 1u || marked.indices.size() != 15u) return 74;
        recomp_shadow_collect_casters(marked, marked.packet_draws.data() + 1, 2u);
        if (marked.indices.size() != 15u) return 75;
        // A brighter light on a prop coming into view does not turn the shadows.
        marked_rigid.directional.count = 0u;
        marked_fighter.directional.count = prop.directional.count = 1u;
        const float overhead[3] = {0.0f, 1.0f, 0.0f}, low[3] = {0.8f, 0.6f, 0.0f};
        std::memcpy(marked_fighter.directional.directions[0], overhead, sizeof overhead);
        std::memcpy(prop.directional.directions[0], low, sizeof low);
        marked_fighter.directional.colors[0][1] = 0.5f;
        prop.directional.colors[0][1] = 1.0f;
        recomp_shadow_collect_casters(marked, marked.packet_draws.data(), 4u);
        if (!marked.has_sun || marked.sun_dir[1] != 1.0f) return 76;
        // Skinned scenery is not a fighter: it must not pull the map's centre.
        auto plant = fighter;
        plant.directional.world_transforms[0][12] = plant.directional.world_transforms[1][12] = 30.0f;
        const RecompShadowPacketDraw scenery[] = {{&marked_fighter, blended_layout}, {&plant, blended_layout}};
        recomp_shadow_collect_casters(marked, scenery, 2u);
        if (marked.skinned_max[0] > 10.0f) return 78;
        plant.fighter = RECOMP_D3D_FIGHTER_QUEUE;
        recomp_shadow_collect_casters(marked, scenery, 2u);
        if (marked.skinned_max[0] > 10.0f) return 79;
        // The queue flush after the fighters: her parts cast, the stage's do not.
        auto queued = rigid, glass = rigid, lamp = rigid;
        queued.fighter = glass.fighter = lamp.fighter = RECOMP_D3D_FIGHTER_QUEUE;
        queued.directional.world_transforms[0][12] = 0.5f;
        lamp.directional.world_transforms[0][12] = 9.0f;
        const RecompShadowPacketDraw flush[] = {
            {&marked_fighter, blended_layout}, {&queued, layout}, {&glass, layout}, {&lamp, layout}};
        RecompShadowScene queue;
        recomp_shadow_collect_casters(queue, flush, 4u);
        if (queue.indices.size() != 9u || !queue.stage_cache.empty()) return 77;

        // Two copies of a gear share the mesh. Rotating one in place
        // replaces its own pose, not the other gear outside the view.
        auto gear = prop;
        gear.directional.world_transforms[0][12] = -4.0f;
        const RecompShadowPacketDraw gears[] = {{&prop, layout}, {&gear, layout}, {&fighter, blended_layout}};
        room.stage_lit_draws = 2u;
        recomp_shadow_collect_casters(room, gears, 3u);
        room.stage_lit_draws = 1u;
        gear.directional.world_transforms[0][0] = gear.directional.world_transforms[0][10] = -1.0f;
        recomp_shadow_collect_casters(room, gears + 1, 2u);
        if (room.stage_cache.size() != 2u || room.indices.size() != 15u) return 70;
    }

    /* Stage cache LRU, flat-sheet filter and slant-aware reach share one fighter at the origin. */
    {
        auto fighter = make_fighter(skinned_at_origin);
        auto stage = make_stage(cube, 4u, indices, 6u, 0x80123400u);
        const RecompShadowPacketDraw both[2] = {{&stage, layout}, {&fighter, blended_layout}};

        // A full cache keeps an entry this pass emitted, then evicts the oldest for a new stage draw.
        RecompShadowScene lru;
        RecompShadowStageEntry filler;
        filler.vertex_address = 0x80200000u;
        filler.vertices.resize(static_cast<size_t>(kRecompShadowCacheVertices - 2u) * 3u);
        filler.indices = {0u, 1u, 2u};
        filler.emitted_frame = lru.caster_frame + 1u;  // the coming pass
        lru.stage_cache.push_back(filler);
        lru.stage_cache_vertices = kRecompShadowCacheVertices - 2u;
        lru.stage_cache_indices = 3u;
        recomp_shadow_collect_casters(lru, both, 2u);
        if (lru.stage_cache.size() != 1u || lru.stage_cache[0].vertex_address != 0x80200000u) return 32;
        recomp_shadow_collect_casters(lru, both, 2u);
        if (lru.stage_cache.size() != 1u || lru.stage_cache[0].vertex_address != 0x80123400u ||
            lru.stage_cache_vertices != 4u || lru.stage_cache_indices != 6u) return 33;

        // A flat sheet 3 m above the fighters' feet casts; the same sheet at their feet does not.
        Vert sheet[4] = {
            {{-2.5f, 3.0f, -2.5f}, {0, 1, 0}},
            {{2.5f, 3.0f, -2.5f}, {0, 1, 0}},
            {{2.5f, 3.0f, 2.5f}, {0, 1, 0}},
            {{-2.5f, 3.0f, 2.5f}, {0, 1, 0}},
        };
        RecompD3dPresenterDrawCommand flat = stage;
        flat.vertex_bytes = sheet;
        flat.interp_source.vertex_address = 0u;
        const RecompShadowPacketDraw sheets[2] = {{&flat, layout}, {&fighter, blended_layout}};
        RecompShadowScene ceiling;
        recomp_shadow_collect_casters(ceiling, sheets, 2u);
        if (ceiling.vertices.size() != 21u) return 34;
        for (Vert &v : sheet) v.p[1] = 0.0f;
        RecompShadowScene ground;
        recomp_shadow_collect_casters(ground, sheets, 2u);
        if (ground.vertices.size() != 9u) return 35;

        // A low sun from +x: a tall pole 14 m out (past the 12 m x/z reach) shades the fighters,
        // while a box 20 m to the side, outside the light's footprint, stays out.
        const auto cached = [](float x0, float x1, float y1, float z0, float z1) {
            RecompShadowStageEntry entry;
            entry.vertex_address = 0x80300000u;
            entry.bmin[0] = x0; entry.bmin[1] = 0.0f; entry.bmin[2] = z0;
            entry.bmax[0] = x1; entry.bmax[1] = y1; entry.bmax[2] = z1;
            entry.vertices = {x0, 0.0f, z0, x1, 0.0f, z0, x0, y1, z1};
            entry.indices = {0u, 1u, 2u};
            return entry;
        };
        RecompShadowScene slant;
        slant.last_half_ext = 8.0f;
        slant.stage_cache.push_back(cached(14.0f, 15.0f, 20.0f, 0.0f, 1.0f));
        slant.stage_cache.push_back(cached(0.0f, 1.0f, 2.0f, 20.0f, 21.0f));
        const float sun[3] = {2.0f, 1.0f, 0.0f}, focus[3] = {0.5f, 0.9f, 0.0f};
        // Without a light of its own, the pass falls back to the last map's.
        RecompD3dPresenterDrawCommand lit_fighter = fighter;
        lit_fighter.directional.count = 0u;
        const RecompShadowPacketDraw relit{&lit_fighter, blended_layout};
        recomp_shadow_collect_casters(slant, &relit, 1u);
        if (slant.vertices.size() != 9u) return 36;  // no map yet: the x/z reach drops both
        if (!recomp_shadow_build_light_vp(sun, focus, slant.last_half_ext, slant.last_light_vp)) return 37;
        slant.has_last_map = true;
        recomp_shadow_collect_casters(slant, &relit, 1u);
        if (slant.vertices.size() != 18u || slant.vertices[9] != 14.0f) return 38;

        // The light changes from overhead to that low sun: the pole joins the first map of the new light.
        const float overhead[3] = {0.0f, 1.0f, 0.0f};
        if (!recomp_shadow_build_light_vp(overhead, focus, slant.last_half_ext, slant.last_light_vp)) return 92;
        lit_fighter.directional.count = 1u;
        std::memcpy(lit_fighter.directional.directions[0], sun, sizeof sun);
        for (float &c : lit_fighter.directional.colors[0]) c = 1.0f;
        recomp_shadow_collect_casters(slant, &relit, 1u);
        if (slant.vertices.size() != 18u || slant.vertices[9] != 14.0f) return 93;
    }

    {
        /* Koku An interleaves lit props with unlit stage draws, then draws
           rigid fighter pieces before the first skinned one. */
        RecompD3dPresenterDrawCommand lit = draw;
        lit.blend_weight_count = 0u;
        lit.target = {};
        lit.directional.enabled = true;
        RecompD3dPresenterDrawCommand unlit = lit;
        unlit.directional.enabled = false;
        RecompD3dPresenterDrawCommand skinned = lit;
        skinned.blend_weight_count = 2u;
        RecompD3dPresenterDrawCommand translucent = lit;
        translucent.depth.depth_write_enable = false;
        RecompShadowScene order;
        order.packet_draws = {{&unlit, layout}, {&lit, layout}, {&unlit, layout}, {&lit, layout},
            {&translucent, layout}, {&unlit, layout}, {&lit, layout}, {&lit, layout}, {&skinned, blended_layout}};
        for (int pass = 0; pass < 2; ++pass) {
            recomp_shadow_find_fighters(order);
            if (order.stage_lit_draws != 3u) return 39;
            order.reset();  // main target clear during replay
            for (size_t i = 0; i < order.packet_draws.size(); ++i) {
                const bool fighter = i >= 6u;
                if (recomp_shadow_note_lit_draw(order, *order.packet_draws[i].draw) != fighter) return 40;
                if (recomp_shadow_fighters_drawing(order) != fighter) return 41;
            }
        }
        // With no skinned draw the first lit draw still ends the stage.
        order.packet_draws.resize(4u);
        recomp_shadow_find_fighters(order);
        if (order.stage_lit_draws != 0u || !recomp_shadow_note_lit_draw(order, lit)) return 42;
    }

    {
        // Even if lit props and fighters fill their batch, a wall still fits.
        RecompShadowScene full;
        full.vertices.resize(kRecompShadowLitVertices * 3u);
        full.indices.resize(kRecompShadowLitIndices);
        const auto wall = make_stage(cube, 4u, indices, 6u, 0u);
        recomp_shadow_collect_caster(full, wall, layout);
        if (full.indices.size() != kRecompShadowLitIndices + 6u ||
            full.indices.back() != kRecompShadowLitVertices + 3u) return 43;

        // A wide room needs the far wall inside the map even when the
        // fighters stand close together. Its props cannot shift their focus.
        full.has_focus = full.has_skinned = full.has_sun = true;
        full.stage_lit_draws = 1u;
        full.skinned_min[0] = -7.0f;
        full.skinned_max[0] = -5.0f;
        full.focus_min[0] = -12.0f;
        full.focus_max[0] = 20.0f;
        if (!recomp_shadow_prepare_map(full) || full.last_half_ext != 24.0f ||
            full.last_focus[0] != -6.0f) return 44;
        // A rotating or hidden prop must not rescale the grid during the fight.
        full.stage_lit_draws = 0u;
        if (!recomp_shadow_prepare_map(full) || full.last_half_ext != 24.0f) return 45;
        for (uint32_t i = 1; i < kRecompShadowShrinkFrames; ++i)
            if (!recomp_shadow_prepare_map(full)) return 46;
        if (full.last_half_ext != 24.0f) return 47;
        full.clearStageCache();
        for (uint32_t i = 0; i < kRecompShadowShrinkFrames; ++i)
            if (!recomp_shadow_prepare_map(full)) return 61;
        if (full.last_half_ext != 8.0f) return 62;
    }

    std::puts("PASS shadow map: caster capture, light selection, texel-snapped frustum, reuse, rigid-on-blended, "
        "cutout rejection, fighter-first budget, half-extent and sun hysteresis, static stage cache, forward constants, "
        "stage cache eviction, flat ceilings, slant-aware reach, fighter-group stage boundary, wide stage coverage");
    return 0;
}
