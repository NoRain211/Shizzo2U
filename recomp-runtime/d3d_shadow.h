// SPDX-License-Identifier: GPL-3.0-or-later
/* Opt-in dynamic directional shadow map (RECOMP_D3D_SHADOWS=map), shared by
   the SDL_GPU (Vulkan, Direct3D 12, Metal) and Direct3D 11 presenters: caster
   collection, light and frustum choice, scene-lighting boundaries, constants
   and HLSL. The map is a depth target of two 2048x2048 tiles, all casters and
   those near the fighters, with a texel-snapped frustum on the fighters, built
   once per authentic 60 Hz frame; interpolated sub-frames reuse it. Lit fighters
   sample it in their forward pixel shader (recomp_char_shadow). The screen-space
   stage pass uses the same 3x3 PCF. */
#ifndef DOA2U_RECOMP_D3D_SHADOW_H
#define DOA2U_RECOMP_D3D_SHADOW_H

#include "d3d_scene.h"
#include "d3d_draw_shader.h"
#include "d3d_motion.h"
#include "d3d_presenter.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

constexpr uint32_t kRecompShadowMapSize = 2048u;
constexpr float kRecompShadowDist = 24.0f;
constexpr float kRecompShadowNear = 1.0f;
constexpr float kRecompShadowFar = 49.0f;
/* A shadow fades out between these distances (metres) from its caster (RECOMP_SHADOW_PCF_HLSL). The
   guest's light on a fighter can be level and blocked by nothing: without a limit the house beside
   Koku An's yard shades all of it from the moment the camera has seen it. */
constexpr float kRecompShadowFadeNear = 8.0f, kRecompShadowFadeFar = 14.0f;
/* The map's first tile holds every caster. The second leaves out those over kRecompShadowFadeNear from
   the fighters towards the light, so a faded wall cannot hide a nearer caster's shadow. */
constexpr uint32_t kRecompShadowTiles = 2u;
// Unlit stage casters: vertex cap and largest extent (sky domes and shells are bigger).
constexpr uint32_t kRecompShadowStageMaxVertices = 12288u;
constexpr float kRecompShadowStageMaxExtent = 45.0f;
// Persistent static stage caster cache budget.
constexpr uint32_t kRecompShadowCacheVertices = 262144u;
constexpr uint32_t kRecompShadowCacheIndices = 524288u;
// Fighters (strips expanded) have their own budget beside a full stage cache.
constexpr uint32_t kRecompShadowLitVertices = 65536u;
constexpr uint32_t kRecompShadowLitIndices = 196608u;
constexpr uint32_t kRecompShadowMaxVertices = kRecompShadowLitVertices + kRecompShadowCacheVertices;
constexpr uint32_t kRecompShadowMaxIndices = kRecompShadowLitIndices + kRecompShadowCacheIndices;
// A fighter focus jump beyond this (metres) is a new stage or camera cut: drop the cache.
constexpr float kRecompShadowCacheJump = 15.0f;
// A mesh reappearing this close (metres) to a cached copy is that copy, moved.
constexpr float kRecompShadowPropStep = 0.5f;
// A mesh undrawn for this many frames in plain view is gone (recomp_shadow_gone). Debris, small
// (metres) and drawn for few frames, is given less time.
constexpr uint32_t kRecompShadowGoneFrames = 120u, kRecompShadowDebrisGoneFrames = 30u;
constexpr uint32_t kRecompShadowDebrisDrawnFrames = 10u;
constexpr float kRecompShadowDebrisSize = 1.0f;
// Shadow frustum half extents; a smaller tier waits this many frames before it shrinks.
constexpr float kRecompShadowHalfExtTiers[] = {8.0f, 12.0f, 16.0f, 24.0f};
constexpr uint32_t kRecompShadowShrinkFrames = 30u;
// The sun's diffuse and specular keep this much light in a fighter's shadow.
constexpr float kRecompShadowForwardFloor = 0.22f;
// Least shadow strength gained or lost per authentic frame while the light changes: 17 frames each
// way, as Burai Zenin can drop a dying flash's light that soon after the steady one outshines it.
constexpr float kRecompShadowFadeStep = 0.06f;
// Lowest shadow camera elevation (y of the toward-light direction).
constexpr float kRecompShadowMinElevation = 0.22f;
// Both backends' caster depth bias; the constant is in units of 2^-24, one step of a
// D32_FLOAT (near the far plane) or D24 map.
constexpr int32_t kRecompShadowDepthBias = 16000;
constexpr float kRecompShadowSlopeBias = 3.5f;
constexpr float kRecompShadowBiasClamp = 0.01f;
static_assert(kRecompD3dDrawShadowFloats == 24u,
    "forward shadow constants are the last 24 lighting floats");

struct RecompShadowConstants {
    float inv_vp[16];
    float light_vp[16];
    float sun_dir[4];    // xyz toward light, w shadow floor brightness
    float screen[4];     // x least depth in the tile, y unused; z 1/map size, w world units per shadow texel
    float depth_map[4];  // x, y unused; depth size (z, w)
    float fog[4];        // RecompSceneFog encoding
    float fog_depth[4];  // x fog_depth[1], y 1/(far - near) bias scale, z P22, w 1/P32 (for linear z)
};

/* One stage draw's world-space caster triangles, kept across
   frames so stage casters stay in the map when the camera turns off them. */
struct RecompShadowStageEntry {
    uint32_t vertex_address = 0u, vertex_count = 0u, index_count = 0u;
    uint32_t index_address = 0u;
    uint64_t topology = 0u, mesh_hash = 0u, world_hash = 0u, pivot_hash = 0u;
    float pivot[3]{};
    uint32_t superseded_frame = 0u;
    uint32_t drawn_frames = 1u;  // authentic frames the guest drew this pose in
    uint32_t missing_frames = 0u;  // frames since then with it wholly in view
    float bmin[3]{}, bmax[3]{};
    std::vector<float> vertices;    // xyz world positions
    std::vector<uint32_t> indices;  // triangle list, 0-based
    uint32_t emitted_frame = 0u;
};

// A packet draw with its decoded layout (recomp_shadow_collect_casters).
struct RecompShadowPacketDraw {
    const RecompD3dPresenterDrawCommand *draw;
    RecompD3dVertexLayout layout;
};

struct RecompShadowScene {
    std::vector<float> vertices;     // packed xyz world positions (3 floats/vertex)
    std::vector<uint32_t> indices;   // triangle list indices
    std::vector<uint32_t> vertex_remap; // scratch for sparse indexed draws
    RecompMotionCamera camera{};
    int camera_rank = -1;            // recomp_shadow_record_scene_camera
    float projection[16]{};
    bool has_projection = false;
    RecompSceneFog fog{};
    bool has_scene = false;
    bool has_stage = false;          // an unlit opaque stage draw since the frame began
    bool done = false;
    // This frame's brightest above-horizon light, and whether one matches last_sun_true.
    float sun_dir[3]{0.35f, 0.85f, 0.39f};
    float sun_luma = -1.0f;
    bool has_sun = false;
    float match_luma = -1.0f;
    bool has_match = false;
    bool fighter_sun = false;        // the fighters gave a light, so props coming into view cannot change it
    // Fighters anchor the map. Compact lit props can widen its coverage.
    float skinned_min[3]{}, skinned_max[3]{};
    bool has_skinned = false;
    float focus_min[3]{0.0f, 0.0f, 0.0f};
    float focus_max[3]{0.0f, 0.0f, 0.0f};
    bool has_focus = false;
    float last_light_vp[16]{};
    float last_sun_dir[3]{0.35f, 0.85f, 0.39f};   // shadow camera direction (elevation clamped)
    float last_sun_true[3]{0.35f, 0.85f, 0.39f};  // the light's own direction, for forward matching
    bool has_last_sun = false;
    float strength = 1.0f;           // below 1 only while the shadows change light (recomp_shadow_pick_sun)
    float last_focus[3]{0.0f, 0.8f, 0.0f};
    bool has_last_focus = false;
    float stage_reach = 0.0f;
    float last_half_ext = 12.0f;
    uint32_t shrink_frames = 0u;
    bool has_last_map = false;
    bool map_selected = false;       // this pass chose its light and focus (recomp_shadow_select_map)
    std::vector<RecompShadowStageEntry> stage_cache;
    uint32_t stage_cache_vertices = 0u, stage_cache_indices = 0u;
    float stage_anchor[3]{};
    bool has_stage_anchor = false;
    uint16_t stage_area = 0u;  // the fighters' (RecompD3dPresenterDrawCommand::stage_area)
    uint32_t caster_frame = 0u;
    std::vector<RecompShadowPacketDraw> packet_draws;
    // The packet predicts the final scene's boundary. A main clear restarts the replay count.
    uint32_t stage_lit_draws = 0u;   // lit main draws before the fighter group
    uint32_t lit_draws_seen = 0u;

    void clearFrameCasters()
    {
        vertices.clear();
        indices.clear();
        sun_luma = -1.0f;
        has_sun = false;
        match_luma = -1.0f;
        has_match = false;
        fighter_sun = false;
        has_skinned = false;
        has_focus = false;
        map_selected = false;
    }

    void reset()
    {
        clearFrameCasters();
        camera = {};
        camera_rank = -1;
        has_projection = false;
        fog = {};
        has_scene = false;
        has_stage = false;
        done = false;
    }

    // Starts a packet's caster walk: this frame's casters, lights and focus begin empty.
    void beginCasterPass()
    {
        clearFrameCasters();
        ++caster_frame;
    }

    void clearStageCache()
    {
        stage_cache.clear();
        stage_cache_vertices = stage_cache_indices = 0u;
        has_stage_anchor = false;
        stage_reach = 0.0f;
    }
};

inline bool recomp_shadow_parse_sun_override(float out[3])
{
    const char *env = std::getenv("RECOMP_D3D_SUN_DIR");
    if (env == nullptr || env[0] == '\0') return false;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (std::sscanf(env, "%f,%f,%f", &x, &y, &z) != 3) return false;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    // RECOMP_D3D_SUN_DIR specifies light travel direction (match doaxbv-re); negate to toward-light.
    x = -x; y = -y; z = -z;
    const float len = std::sqrt(x * x + y * y + z * z);
    if (len < 1e-5f) return false;
    out[0] = x / len;
    out[1] = y / len;
    out[2] = z / len;
    return true;
}

inline void recomp_shadow_mul_mat4(const float a[16], const float b[16], float out[16])
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            out[r * 4 + c] =
                a[r * 4 + 0] * b[0 * 4 + c] +
                a[r * 4 + 1] * b[1 * 4 + c] +
                a[r * 4 + 2] * b[2 * 4 + c] +
                a[r * 4 + 3] * b[3 * 4 + c];
        }
    }
}

inline bool recomp_shadow_build_light_vp(
    const float sun_toward[3],
    const float focus[3],
    float half_extent,
    float light_vp[16])
{
    const float len = std::sqrt(sun_toward[0] * sun_toward[0] + sun_toward[1] * sun_toward[1] +
        sun_toward[2] * sun_toward[2]);
    if (!std::isfinite(len) || len < 1e-5f) return false;
    const float lx = sun_toward[0] / len, ly = sun_toward[1] / len, lz = sun_toward[2] / len;
    // Left-handed look-at basis matching D3D row-vector convention: forward points from light toward focus (-L).
    const float fx = -lx, fy = -ly, fz = -lz;
    float ux = 0.0f, uy = 1.0f, uz = 0.0f;
    if (std::fabs(fy) > 0.98f) { ux = 0.0f; uy = 0.0f; uz = 1.0f; }
    // right = normalize(cross(up, forward))
    float rx = uy * fz - uz * fy;
    float ry = uz * fx - ux * fz;
    float rz = ux * fy - uy * fx;
    const float rlen = std::sqrt(rx * rx + ry * ry + rz * rz);
    if (rlen < 1e-5f) return false;
    rx /= rlen; ry /= rlen; rz /= rlen;
    // true up = cross(forward, right)
    ux = fy * rz - fz * ry;
    uy = fz * rx - fx * rz;
    uz = fx * ry - fy * rx;

    const float ex = focus[0] + lx * kRecompShadowDist;
    const float ey = focus[1] + ly * kRecompShadowDist;
    const float ez = focus[2] + lz * kRecompShadowDist;

    float view[16] = {
        rx, ux, fx, 0.0f,
        ry, uy, fy, 0.0f,
        rz, uz, fz, 0.0f,
        -(rx * ex + ry * ey + rz * ez),
        -(ux * ex + uy * ey + uz * ez),
        -(fx * ex + fy * ey + fz * ez),
        1.0f
    };
    const float inv_ext = 1.0f / std::max(half_extent, 1.0f);
    const float inv_depth = 1.0f / (kRecompShadowFar - kRecompShadowNear);
    float proj[16] = {
        inv_ext, 0.0f, 0.0f, 0.0f,
        0.0f, inv_ext, 0.0f, 0.0f,
        0.0f, 0.0f, inv_depth, 0.0f,
        0.0f, 0.0f, -kRecompShadowNear * inv_depth, 1.0f
    };
    recomp_shadow_mul_mat4(view, proj, light_vp);

    // Snap world origin in shadow NDC space to shadow texels to eliminate shimmer.
    const float half_map = static_cast<float>(kRecompShadowMapSize) * 0.5f;
    const float sx = light_vp[12] * half_map;
    const float sy = light_vp[13] * half_map;
    light_vp[12] += (std::floor(sx + 0.5f) - sx) / half_map;
    light_vp[13] += (std::floor(sy + 0.5f) - sy) / half_map;
    return true;
}

/* Records the scene camera, projection and fog the screen-space pass rebuilds
   world positions with. Unlit stage draws with a standard perspective outrank
   everything else, and within a rank the draw with the most indices wins, so a
   skybox or an orthographic overlay cannot take inv_vp from the stage. jitter
   is the frame's (d3d_motion.h), in host pixels. */
inline void recomp_shadow_record_scene_camera(
    RecompShadowScene &scene,
    const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout,
    uint32_t main_width, uint32_t main_height,
    uint32_t guest_width, uint32_t guest_height,
    const float jitter[2])
{
    if (!recompD3dSceneDraw(draw, layout)) return;
    if (!draw.has_transform || draw.program_count != 0u) return;
    scene.has_scene = true;
    const bool stage = !draw.directional.enabled;
    if (stage) {
        scene.has_stage = true;
        if (draw.fog_mode != 0u) {
            scene.fog.mode = draw.fog_mode;
            scene.fog.start = draw.fog_start;
            scene.fog.end = draw.fog_end;
            scene.fog.density = draw.fog_density;
            scene.fog.depth[0] = draw.fog_depth[0];
            scene.fog.depth[1] = draw.fog_depth[1];
        }
    }
    const int rank = (stage ? 2 : 0) + (recomp_scene_projection(draw.projection) ? 1 : 0);
    if (scene.camera.valid && (rank < scene.camera_rank ||
            (rank == scene.camera_rank && draw.index_count <= scene.camera.indices))) return;

    const float w = static_cast<float>(main_width);
    const float h = static_cast<float>(main_height);
    float viewport[6] = {0.0f, 0.0f, w, h, 0.0f, 1.0f};
    if (draw.viewport[2] > 0.0f && guest_width != 0u && guest_height != 0u) {
        const float sx = w / guest_width, sy = h / guest_height;
        viewport[0] = draw.viewport[0] * sx;
        viewport[1] = draw.viewport[1] * sy;
        viewport[2] = draw.viewport[2] * sx;
        viewport[3] = draw.viewport[3] * sy;
        viewport[4] = draw.viewport[4];
        viewport[5] = draw.viewport[5];
    }
    RecompMotionCamera offered{};
    recomp_motion_offer_camera(offered, draw.view_projection, viewport, jitter, draw.index_count);
    if (!offered.valid) return;
    scene.camera = offered;
    scene.camera_rank = rank;
    std::memcpy(scene.projection, draw.projection, sizeof scene.projection);
    scene.has_projection = true;
}

// Notes this frame's above-horizon directional lights for recomp_shadow_pick_sun.
inline void recomp_shadow_note_lights(RecompShadowScene &scene, const RecompD3dPresenterDrawCommand &draw)
{
    if (!draw.directional.enabled || draw.directional.count == 0u) return;
    const uint32_t count = std::min(draw.directional.count, 8u);
    for (uint32_t i = 0u; i < count; ++i) {
        if (draw.directional.positions[i][3] > 0.5f) continue; // skip point lights
        const float *d = draw.directional.directions[i];
        const float *c = draw.directional.colors[i];
        const float dlen = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!std::isfinite(dlen) || dlen < 1e-4f) continue;
        const float dir[3] = {d[0] / dlen, d[1] / dlen, d[2] / dlen};
        if (dir[1] < 0.08f) continue; // only above-horizon key lights cast ground shadows
        const float luma = c[0] * 0.2126f + c[1] * 0.7152f + c[2] * 0.0722f;
        if (luma > scene.sun_luma) {
            scene.sun_luma = luma;
            std::memcpy(scene.sun_dir, dir, sizeof dir);
            scene.has_sun = true;
        }
        const float *last = scene.last_sun_true;
        if (scene.has_last_sun && luma > scene.match_luma &&
            dir[0] * last[0] + dir[1] * last[1] + dir[2] * last[2] > 0.90f) {
            scene.match_luma = luma;
            scene.has_match = true;
        }
    }
}

/* Picks this map's light: the last one while a light within ~25 degrees of it
   is present and no above-horizon light is 1.25x brighter, otherwise the
   brightest, and the last one on a frame without any. An outshone light keeps
   the map until its shadows have faded out, then the new light's fade in. The
   brighter the light, the faster: Burai Zenin's lightning takes over in a few
   frames and its glow gives way slowly. Writes the light's own direction
   (forward matching) and the shadow camera's, whose elevation is clamped so
   grazing light cannot stretch the map. */
inline bool recomp_shadow_pick_sun(RecompShadowScene &scene, float sun_true[3], float sun_camera[3])
{
    if (!recomp_shadow_parse_sun_override(sun_true)) {
        // shortcut: at 60 fps a frame the guest kicks in parts steps once per part, rare in fights;
        // step once per present if a fade ever looks rushed.
        const float step = std::max(kRecompShadowFadeStep, 0.5f * std::pow(scene.sun_luma, 3.0f));
        const bool outshone = scene.has_match && scene.sun_luma > std::max(scene.match_luma, 0.0f) * 1.25f;
        // A light that is gone cannot fade out: switch at the strength it had.
        scene.strength = !scene.has_last_map ? 1.0f
            : std::clamp(scene.strength + (outshone ? -step : step), 0.0f, 1.0f);
        if (scene.has_last_sun && (!scene.has_sun || (scene.has_match && !outshone) ||
                (outshone && scene.has_last_map && scene.strength > 0.0f))) {
            std::memcpy(sun_true, scene.last_sun_true, 3u * sizeof(float));
        } else if (scene.has_sun) {
            std::memcpy(sun_true, scene.sun_dir, 3u * sizeof(float));
        } else {
            return false;
        }
    }
    const float len = std::sqrt(sun_true[0] * sun_true[0] + sun_true[1] * sun_true[1] + sun_true[2] * sun_true[2]);
    if (!std::isfinite(len) || len < 1e-5f) return false;
    for (int a = 0; a < 3; ++a) sun_camera[a] = sun_true[a] / len;
    if (sun_camera[1] < kRecompShadowMinElevation) {
        // Raise to the minimum elevation, keeping the light's heading.
        const float h = std::sqrt(sun_camera[0] * sun_camera[0] + sun_camera[2] * sun_camera[2]);
        const float k = h > 1e-5f ? std::sqrt(1.0f - kRecompShadowMinElevation * kRecompShadowMinElevation) / h : 0.0f;
        sun_camera[0] *= k;
        sun_camera[1] = h > 1e-5f ? kRecompShadowMinElevation : 1.0f;
        sun_camera[2] *= k;
    }
    std::memcpy(scene.last_sun_true, sun_true, 3u * sizeof(float));
    scene.has_last_sun = true;
    return true;
}

/* The fighter focus: skinned fighter bounds, compact lit bounds when no draw
   is skinned, else the last focus. span is the box's largest extent (0 when
   reusing the last focus). */
inline bool recomp_shadow_focus(const RecompShadowScene &scene, float focus[3], float &span)
{
    const float *lo = scene.has_skinned ? scene.skinned_min : scene.has_focus ? scene.focus_min : nullptr;
    const float *hi = scene.has_skinned ? scene.skinned_max : scene.focus_max;
    if (lo == nullptr) {
        std::memcpy(focus, scene.last_focus, 3u * sizeof(float));
        span = 0.0f;
        return scene.has_last_focus;
    }
    for (int a = 0; a < 3; ++a) focus[a] = 0.5f * (lo[a] + hi[a]);
    span = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
    return true;
}

/* The smallest half-extent tier holding target; growing applies at once,
   shrinking only after kRecompShadowShrinkFrames frames asking for it, so
   texel snapping stays locked while the fighters step apart and back. */
inline float recomp_shadow_quantize_half_ext(RecompShadowScene &scene, float target)
{
    float tier = kRecompShadowHalfExtTiers[0];
    for (float t : kRecompShadowHalfExtTiers) {
        tier = t;
        if (target <= t) break;
    }
    if (tier > scene.last_half_ext) {
        scene.last_half_ext = tier;
        scene.shrink_frames = 0u;
    } else if (tier < scene.last_half_ext) {
        if (++scene.shrink_frames >= kRecompShadowShrinkFrames) {
            scene.last_half_ext = tier;
            scene.shrink_frames = 0u;
        }
    } else {
        scene.shrink_frames = 0u;
    }
    return scene.last_half_ext;
}

inline void recomp_shadow_grow_box(float lo[3], float hi[3], bool &has, const float bmin[3], const float bmax[3])
{
    if (!has) {
        std::memcpy(lo, bmin, 3u * sizeof(float));
        std::memcpy(hi, bmax, 3u * sizeof(float));
        has = true;
        return;
    }
    for (int a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], bmin[a]);
        hi[a] = std::max(hi[a], bmax[a]);
    }
}

/* Whether a cached pose of a mesh this draw shows in a new place was the same
   prop, moved. The guest draws only what the camera sees, so the draw may just
   be another copy (Koku An's pillars) coming into view, and the first must keep
   casting. A prop takes short steps, or shows each pose for a frame or two.
   shortcut: a prop that rests, then moves further than that while off screen
   leaves its old shadow until its old place is in view (recomp_shadow_gone);
   tell copies apart by the guest's object if a stage shows one. */
inline bool recomp_shadow_prop_moved(const RecompShadowStageEntry &entry, const float pivot[3])
{
    const float dx = pivot[0] - entry.pivot[0], dy = pivot[1] - entry.pivot[1], dz = pivot[2] - entry.pivot[2];
    return entry.drawn_frames <= 2u || dx * dx + dy * dy + dz * dz < kRecompShadowPropStep * kRecompShadowPropStep;
}

/* Notes a frame that did not draw a cached entry; true once it must be gone (smashed,
   or debris that has landed), not just off screen. The guest also hides walls, and what
   hangs on them, between the camera and the fighters; those still cast, so only frames
   with the entry beyond the fighters count. */
inline bool recomp_shadow_gone(RecompShadowStageEntry &entry, const float view_projection[16], const float focus[3])
{
    const float fighters = focus[0] * view_projection[3] + focus[1] * view_projection[7] +
        focus[2] * view_projection[11] + view_projection[15];
    for (uint32_t c = 0u; c < 8u; ++c) {
        const float x = (c & 1u) ? entry.bmax[0] : entry.bmin[0];
        const float y = (c & 2u) ? entry.bmax[1] : entry.bmin[1];
        const float z = (c & 4u) ? entry.bmax[2] : entry.bmin[2];
        float clip[4];
        for (int a = 0; a < 4; ++a)
            clip[a] = x * view_projection[a] + y * view_projection[4 + a] + z * view_projection[8 + a] +
                view_projection[12 + a];
        // A little inside the edges, as the guest culls by its own bounds.
        if (!(std::max(std::fabs(clip[0]), std::fabs(clip[1])) < 0.95f * clip[3] &&
                clip[2] > 0.0f && clip[2] < clip[3] && clip[3] > fighters)) return false;
    }
    const bool debris = entry.drawn_frames <= kRecompShadowDebrisDrawnFrames &&
        std::max({entry.bmax[0] - entry.bmin[0], entry.bmax[1] - entry.bmin[1],
            entry.bmax[2] - entry.bmin[2]}) < kRecompShadowDebrisSize;
    return ++entry.missing_frames >= (debris ? kRecompShadowDebrisGoneFrames : kRecompShadowGoneFrames);
}

// Appends a cached stage entry's casters when the batch has room.
inline void recomp_shadow_emit_cached(RecompShadowScene &scene, RecompShadowStageEntry &entry)
{
    entry.emitted_frame = scene.caster_frame;
    const size_t vcount = entry.vertices.size() / 3u;
    if (scene.vertices.size() / 3u + vcount > kRecompShadowMaxVertices ||
        scene.indices.size() + entry.indices.size() > kRecompShadowMaxIndices) return;
    const uint32_t base = static_cast<uint32_t>(scene.vertices.size() / 3u);
    scene.vertices.insert(scene.vertices.end(), entry.vertices.begin(), entry.vertices.end());
    const size_t first = scene.indices.size(), icount = entry.indices.size();
    scene.indices.resize(first + icount);
    uint32_t *const out = scene.indices.data() + first;
    const uint32_t *const in = entry.indices.data();
    for (size_t i = 0u; i < icount; ++i) out[i] = base + in[i];
}

// Hash complete buffers, including in-place guest edits. Mix words instead of
// bytes since the stage is checked on every authentic frame.
inline uint64_t recomp_shadow_hash(const void *data, size_t size, uint64_t hash = 1469598103934665603ull)
{
    const auto *p = static_cast<const uint8_t *>(data);
    // Four independent lanes: one multiply chain alone cannot keep up with memory.
    if (size >= 32u) {
        uint64_t lanes[4] = {hash, hash + 1u, hash + 2u, hash + 3u};
        for (; size >= 32u; size -= 32u, p += 32u) {
            uint64_t words[4];
            std::memcpy(words, p, sizeof words);
            for (int i = 0; i < 4; ++i) lanes[i] = (lanes[i] ^ words[i]) * 1099511628211ull;
        }
        hash = lanes[0];
        for (int i = 1; i < 4; ++i) hash = (hash ^ lanes[i]) * 1099511628211ull;
    }
    while (size >= 8u) {
        uint64_t word;
        std::memcpy(&word, p, sizeof word);
        hash = (hash ^ word) * 1099511628211ull;
        size -= 8u;
        p += 8u;
    }
    while (size-- != 0u) hash = (hash ^ *p++) * 1099511628211ull;
    return hash;
}

/* Adds one depth-writing scene draw's world-space triangles to the caster
   batch and notes its lights and fighter bounds. Only the packet's fighter
   boundary can distinguish a lit stage prop from a rigid fighter piece. */
inline void recomp_shadow_collect_caster(
    RecompShadowScene &scene,
    const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout, bool lit_stage_prop = false)
{
    if (!recompD3dSceneDraw(draw, layout)) return;
    if (!draw.has_transform || draw.program_count != 0u) return;
    if (draw.primitive_type < 5u || draw.primitive_type > 7u) return;
    if (draw.vertex_bytes == nullptr || draw.index_bytes == nullptr ||
        draw.vertex_count == 0u || draw.index_count < 3u) return;

    /* Capture dominant directional light from lit draws (characters / lit props)
       before any caster filter, because DOA2U often leaves alpha-test/blend enabled
       on opaque fighter draws. */
    if (!scene.fighter_sun || draw.fighter == RECOMP_D3D_FIGHTER_DRAW) recomp_shadow_note_lights(scene, draw);
    if (draw.fighter == RECOMP_D3D_FIGHTER_DRAW && scene.has_sun) scene.fighter_sun = true;

    /* Depth-only caster pass has no alpha discard; skip separate alpha-mask cutouts
       and unlit translucent/cutout stage overlays while keeping opaque fighter draws. */
    if (draw.has_alpha_mask) return;
    const bool lit = draw.directional.enabled;
    if (!lit && (draw.blend.blend_enable || (draw.depth.alpha_test_enable && draw.depth.alpha_ref >= 16u))) return;

    /* Resolve world transform palette: lit draws carry world_transforms, unlit carry interp_world.
       Skip huge static stage geometry early before scanning indices/vertices. */
    const float (*worlds)[16] = nullptr;
    if (lit) worlds = draw.directional.world_transforms;
    else if (draw.has_interp_transforms && draw.vertex_count <= kRecompShadowStageMaxVertices) worlds = draw.interp_world;
    else return;
    const uint32_t weights = std::min(draw.blend_weight_count, std::min(layout.blend_weight_count, 3u));

    // Only compact lit objects contribute to the map's reach, even on cache hits.
    const auto note_compact = [&](const float *lo, const float *hi) {
        if (lit && std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}) < 6.0f)
            recomp_shadow_grow_box(scene.focus_min, scene.focus_max, scene.has_focus, lo, hi);
    };
    uint64_t world_hash = 0u, topology = 0u, mesh = 0u, pivot_hash = 0u;
    const bool stage = !lit || (lit_stage_prop && draw.blend_weight_count == 0u);
    const bool cacheable = stage && draw.fighter != RECOMP_D3D_FIGHTER_DRAW && draw.interp_source.vertex_address != 0u;
    if (cacheable) {
        const uint32_t format[] = {draw.primitive_type, draw.fvf, draw.vertex_stride, weights};
        topology = recomp_shadow_hash(draw.index_bytes, size_t(draw.index_count) * sizeof(uint16_t),
            recomp_shadow_hash(format, sizeof format));
        mesh = recomp_shadow_hash(draw.vertex_bytes, size_t(draw.vertex_count) * draw.vertex_stride);
        world_hash = recomp_shadow_hash(worlds, (weights + 1u) * sizeof worlds[0], mesh);
        pivot_hash = recomp_shadow_hash(worlds[0] + 12, 3u * sizeof(float), mesh);
        const auto same_source = [&](const RecompShadowStageEntry &entry) {
            return entry.vertex_address == draw.interp_source.vertex_address &&
                entry.index_address == draw.interp_source.index_address &&
                // A list rewritten in place can change its length and vertices.
                (entry.index_address != 0u || (entry.vertex_count == draw.vertex_count &&
                    entry.index_count == draw.index_count && entry.topology == topology));
        };
        bool known_source = false, known_pivot = false;
        for (RecompShadowStageEntry &entry : scene.stage_cache) {
            if (!same_source(entry)) continue;
            known_source = true;
            if (entry.topology == topology && entry.pivot_hash == pivot_hash) known_pivot = true;
            if (entry.topology == topology && entry.world_hash == world_hash) {
                note_compact(entry.bmin, entry.bmax);
                if (entry.emitted_frame != scene.caster_frame) {
                    ++entry.drawn_frames;
                    entry.missing_frames = 0u;
                    recomp_shadow_emit_cached(scene, entry);
                }
                return;
            }
        }
        // An in-place rotation replaces only the instance at that pivot.
        // A moved or rewritten mesh retires its old poses.
        if (known_source) {
            for (RecompShadowStageEntry &entry : scene.stage_cache) {
                if (!same_source(entry)) continue;
                if (known_pivot ? entry.pivot_hash == pivot_hash
                        : entry.topology != topology || entry.mesh_hash != mesh ||
                            recomp_shadow_prop_moved(entry, worlds[0] + 12))
                    entry.superseded_frame = scene.caster_frame;
            }
        }
    }

    // A material can reference a few dozen vertices scattered across a
    // shared mesh. Counting the gaps exhausts the stage cache in Demon's
    // Church and lets unrelated geometry inflate the caster bounds.
    const auto *src_indices = static_cast<const uint16_t *>(draw.index_bytes);
    auto &remap = scene.vertex_remap;
    remap.assign(std::min(draw.vertex_count, UINT16_MAX + 1u), UINT32_MAX);
    uint32_t vertex_count = 0u;
    for (uint32_t i = 0u; i < draw.index_count; ++i) {
        const uint32_t index = src_indices[i];
        if (index >= draw.vertex_count) return;
        if (remap[index] == UINT32_MAX) {
            remap[index] = 0u;
            ++vertex_count;
        }
    }
    const uint32_t tri_count = draw.primitive_type == 5u ? draw.index_count / 3u
        : draw.index_count - 2u;
    if (tri_count == 0u) return;
    const bool scenery = stage || lit_stage_prop;
    const uint32_t max_vertices = scenery ? kRecompShadowMaxVertices : kRecompShadowLitVertices;
    const uint32_t max_indices = scenery ? kRecompShadowMaxIndices : kRecompShadowLitIndices;
    if (scene.vertices.size() / 3u + vertex_count > max_vertices ||
        scene.indices.size() + tri_count * 3u > max_indices) return;

    /* Transform referenced vertices into world space and compute bounds to reject sky domes / ground sheets. */
    const auto *vb = static_cast<const uint8_t *>(draw.vertex_bytes);
    const uint32_t base_v = static_cast<uint32_t>(scene.vertices.size() / 3u);
    float bmin[3] = {1e30f, 1e30f, 1e30f}, bmax[3] = {-1e30f, -1e30f, -1e30f};
    const size_t prev_vsize = scene.vertices.size();
    scene.vertices.resize(prev_vsize + static_cast<size_t>(vertex_count) * 3u);
    float *dst = scene.vertices.data() + prev_vsize;

    uint32_t v = 0u;
    for (uint32_t source = 0u; source < remap.size(); ++source) {
        if (remap[source] == UINT32_MAX) continue;
        remap[source] = base_v + v;
        const uint8_t *ptr = vb + static_cast<size_t>(source) * draw.vertex_stride;
        float px, py, pz;
        std::memcpy(&px, ptr + layout.position_offset, 4u);
        std::memcpy(&py, ptr + layout.position_offset + 4u, 4u);
        std::memcpy(&pz, ptr + layout.position_offset + 8u, 4u);
        float wx = 0.0f, wy = 0.0f, wz = 0.0f;
        if (weights == 0u) {
            const float *m = worlds[0];
            wx = px * m[0] + py * m[4] + pz * m[8] + m[12];
            wy = px * m[1] + py * m[5] + pz * m[9] + m[13];
            wz = px * m[2] + py * m[6] + pz * m[10] + m[14];
        } else {
            float rem = 1.0f;
            for (uint32_t k = 0u; k < weights; ++k) {
                float wt = 0.0f;
                std::memcpy(&wt, ptr + 12u + k * 4u, 4u);
                const float *m = worlds[k];
                wx += wt * (px * m[0] + py * m[4] + pz * m[8] + m[12]);
                wy += wt * (px * m[1] + py * m[5] + pz * m[9] + m[13]);
                wz += wt * (px * m[2] + py * m[6] + pz * m[10] + m[14]);
                rem -= wt;
            }
            const float *m = worlds[weights];
            wx += rem * (px * m[0] + py * m[4] + pz * m[8] + m[12]);
            wy += rem * (px * m[1] + py * m[5] + pz * m[9] + m[13]);
            wz += rem * (px * m[2] + py * m[6] + pz * m[10] + m[14]);
        }
        if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz)) {
            scene.vertices.resize(prev_vsize);
            return;
        }
        dst[v * 3u + 0u] = wx;
        dst[v * 3u + 1u] = wy;
        dst[v * 3u + 2u] = wz;
        ++v;
        bmin[0] = std::min(bmin[0], wx); bmax[0] = std::max(bmax[0], wx);
        bmin[1] = std::min(bmin[1], wy); bmax[1] = std::max(bmax[1], wy);
        bmin[2] = std::min(bmin[2], wz); bmax[2] = std::max(bmax[2], wz);
    }

    const float ex = bmax[0] - bmin[0], ey = bmax[1] - bmin[1], ez = bmax[2] - bmin[2];
    const float max_ext = std::max({ex, ey, ez});
    // Exclude sky domes and huge shells (> 45 m unlit, > 60 m lit) and flat ground
    // sheets (< 0.08 high) at or below the fighters' feet so they neither darken whole
    // arenas nor bloat caster passes; flat ceilings, roofs and eaves above them still cast.
    if (max_ext > (lit ? 60.0f : kRecompShadowStageMaxExtent) ||
        (!lit && ey < 0.08f && std::max(ex, ez) > 3.0f &&
            (!scene.has_skinned || bmax[1] < scene.skinned_min[1] + 0.5f))) {
        scene.vertices.resize(prev_vsize);
        return;
    }

    // Queued parts may be skinned scenery, which must not pull the map's centre.
    if (lit && !lit_stage_prop && draw.blend_weight_count > 0u && draw.fighter != RECOMP_D3D_FIGHTER_QUEUE) {
        recomp_shadow_grow_box(scene.skinned_min, scene.skinned_max, scene.has_skinned, bmin, bmax);
    } else {
        note_compact(bmin, bmax);
    }

    const size_t prev_isize = scene.indices.size();
    const auto index = [&](uint32_t i) { return remap[src_indices[i]]; };
    if (draw.primitive_type == 5u) {
        for (uint32_t i = 0u; i < tri_count * 3u; ++i) scene.indices.push_back(index(i));
    } else if (draw.primitive_type == 6u) {
        for (uint32_t t = 0u; t < tri_count; ++t) {
            const uint32_t i0 = index(t), i1 = index(t + 1u), i2 = index(t + 2u);
            if (i0 == i1 || i1 == i2 || i0 == i2) continue;
            if ((t & 1u) != 0u) {
                scene.indices.push_back(i0); scene.indices.push_back(i2); scene.indices.push_back(i1);
            } else {
                scene.indices.push_back(i0); scene.indices.push_back(i1); scene.indices.push_back(i2);
            }
        }
    } else {
        const uint32_t root = index(0u);
        for (uint32_t t = 0u; t < tri_count; ++t) {
            scene.indices.push_back(root);
            scene.indices.push_back(index(t + 1u));
            scene.indices.push_back(index(t + 2u));
        }
    }

    const uint32_t added_indices = static_cast<uint32_t>(scene.indices.size() - prev_isize);
    if (!cacheable || vertex_count > kRecompShadowCacheVertices || added_indices > kRecompShadowCacheIndices) return;
    // A full cache drops its least recently emitted entries, never one this pass uses.
    while (scene.stage_cache_vertices + vertex_count > kRecompShadowCacheVertices ||
        scene.stage_cache_indices + added_indices > kRecompShadowCacheIndices) {
        auto oldest = scene.stage_cache.end();
        for (auto it = scene.stage_cache.begin(); it != scene.stage_cache.end(); ++it) {
            if (it->emitted_frame != scene.caster_frame &&
                (oldest == scene.stage_cache.end() || it->emitted_frame < oldest->emitted_frame)) oldest = it;
        }
        if (oldest == scene.stage_cache.end()) return;
        scene.stage_cache_vertices -= static_cast<uint32_t>(oldest->vertices.size() / 3u);
        scene.stage_cache_indices -= static_cast<uint32_t>(oldest->indices.size());
        scene.stage_cache.erase(oldest);
    }
    RecompShadowStageEntry entry;
    entry.vertex_address = draw.interp_source.vertex_address;
    entry.vertex_count = draw.vertex_count;
    entry.index_count = draw.index_count;
    entry.index_address = draw.interp_source.index_address;
    entry.topology = topology;
    entry.mesh_hash = mesh;
    entry.world_hash = world_hash;
    entry.pivot_hash = pivot_hash;
    std::memcpy(entry.pivot, worlds[0] + 12, sizeof entry.pivot);
    std::memcpy(entry.bmin, bmin, sizeof bmin);
    std::memcpy(entry.bmax, bmax, sizeof bmax);
    entry.vertices.assign(scene.vertices.begin() + static_cast<std::ptrdiff_t>(prev_vsize), scene.vertices.end());
    entry.indices.reserve(added_indices);
    for (size_t i = prev_isize; i < scene.indices.size(); ++i) entry.indices.push_back(scene.indices[i] - base_v);
    entry.emitted_frame = scene.caster_frame;
    scene.stage_cache_vertices += vertex_count;
    scene.stage_cache_indices += added_indices;
    scene.stage_cache.push_back(std::move(entry));
}

/* Drops cached stage casters whose vertices or indices lay in the released or
   rewritten range. recompSceneLightingReset drops them all between stages. */
inline void recomp_shadow_release(RecompShadowScene &scene, uint32_t base, uint32_t size)
{
    const auto physical = [](uint32_t address) {
        return address >= RECOMP_XBOX_CACHED_ALIAS && address - RECOMP_XBOX_CACHED_ALIAS < RECOMP_XBOX_RAM_SIZE
            ? address - RECOMP_XBOX_CACHED_ALIAS : address;
    };
    base = physical(base);
    const auto in_range = [&](uint32_t address) {
        return physical(address) >= base && physical(address) - base < size;
    };
    const auto released = [&](const RecompShadowStageEntry &entry) {
        return in_range(entry.vertex_address) || (entry.index_address != 0u && in_range(entry.index_address));
    };
    const auto first = std::remove_if(scene.stage_cache.begin(), scene.stage_cache.end(), released);
    if (first == scene.stage_cache.end()) return;
    scene.stage_cache.erase(first, scene.stage_cache.end());
    scene.stage_cache_vertices = scene.stage_cache_indices = 0u;
    for (const RecompShadowStageEntry &entry : scene.stage_cache) {
        scene.stage_cache_vertices += static_cast<uint32_t>(entry.vertices.size() / 3u);
        scene.stage_cache_indices += static_cast<uint32_t>(entry.indices.size());
    }
}

/* Records one scene draw: its camera always, and its casters unless
   collect_casters is false (an interpolated sub-frame reusing the 60 Hz map,
   or a packet whose casters recomp_shadow_collect_packet already took). */
inline void recomp_shadow_record_draw(
    RecompShadowScene &scene,
    const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout,
    uint32_t main_width, uint32_t main_height,
    uint32_t guest_width, uint32_t guest_height,
    bool collect_casters = true, const float *jitter = nullptr)
{
    const float still[2] = {0.0f, 0.0f};
    recomp_shadow_record_scene_camera(scene, draw, layout, main_width, main_height, guest_width, guest_height,
        jitter != nullptr ? jitter : still);
    if (collect_casters) recomp_shadow_collect_caster(scene, draw, layout);
}

/* Picks the light and focus for this frame's casters and builds the light's
   view-projection into last_light_vp. False when there is no light. */
inline bool recomp_shadow_select_map(RecompShadowScene &scene)
{
    float sun_true[3], sun_camera[3];
    if (!recomp_shadow_pick_sun(scene, sun_true, sun_camera)) return false;
    float focus[3];
    float span = 0.0f;
    const bool fresh_focus = scene.has_skinned || scene.has_focus;
    if (recomp_shadow_focus(scene, focus, span) && fresh_focus) {
        float target = std::clamp(span * 1.15f + 4.0f, 7.5f, 16.0f);
        // In a wide hall the receiver can be much farther away than either
        // fighter. Include the spread of lit stage props without letting them
        // move the map centre as the camera turns.
        if (scene.has_skinned && scene.has_focus && scene.stage_lit_draws != 0u) {
            for (int a : {0, 2}) {
                const float reach = std::max(focus[a] - scene.focus_min[a], scene.focus_max[a] - focus[a]);
                scene.stage_reach = std::max(scene.stage_reach, reach);
            }
        }
        // A prop rotating out of view must not rescale every shadow in the
        // room. Keep its reach until the stage cache resets. Fighter spread
        // still contracts normally when it alone widened the map.
        recomp_shadow_quantize_half_ext(scene, std::max(target, scene.stage_reach));
        std::memcpy(scene.last_focus, focus, sizeof focus);
        scene.has_last_focus = true;
    }
    if (!recomp_shadow_build_light_vp(sun_camera, focus, scene.last_half_ext, scene.last_light_vp)) return false;
    std::memcpy(scene.last_sun_dir, sun_camera, sizeof sun_camera);
    scene.map_selected = true;
    return true;
}

// Another area's walls would stand anywhere in this one, under another light.
inline void recomp_shadow_enter_area(RecompShadowScene &scene, const RecompShadowPacketDraw *draws, size_t count)
{
    for (size_t i = 0u; i < count; ++i) {
        const auto &draw = *draws[i].draw;
        if (draw.fighter != RECOMP_D3D_FIGHTER_DRAW) continue;
        if (draw.stage_area != scene.stage_area) {
            scene.clearStageCache();
            scene.has_last_map = scene.has_last_sun = false;
            scene.stage_area = draw.stage_area;
        }
        return;
    }
}

/* Builds a packet's caster batch before it replays: fighters
   first, then stage draws, then cached static stage casters off screen whose
   bounds reach the shadow frustum. An entry is kept when its box, projected by
   this frame's light (or the last map's, without one), overlaps the map on x and y and is
   not wholly past the far plane (depth clip is off, so casters behind the
   light still cast). With neither, the reach test is the frustum's
   half extent plus 4 m on x and z around the fighters. */
inline void recomp_shadow_collect_casters(RecompShadowScene &scene, const RecompShadowPacketDraw *draws, size_t count)
{
    scene.beginCasterPass();
    // Reserve the fighter budget first. Lit props before the group (the
    // church clock, for example) must keep casting when the camera turns.
    size_t stage_end = 0u;
    uint32_t lit = 0u;
    bool marked = false;
    for (size_t i = 0u; i < count; ++i) {
        if (!draws[i].draw->directional.enabled) continue;
        if (lit++ < scene.stage_lit_draws) stage_end = i + 1u;
        marked |= draws[i].draw->fighter != 0u;
    }
    // Lit props are drawn on both sides of the fighters. Without the guest's
    // mark (tests), every lit draw from the group on counts as a fighter's.
    // The queue holds the fighters' translucent parts, whose bones are within
    // their bounds, and the stage's, which cast nothing. Most of the stage's
    // sit at its origin, where no bone ever is.
    const auto inside = [](const float *at, bool has, const float *lo, const float *hi) {
        for (int a = 0; a < 3; ++a) has = has && at[a] >= lo[a] - 1.0f && at[a] <= hi[a] + 1.0f;
        return has;
    };
    const auto near_fighters = [&](const float *at) {
        return (at[0] != 0.0f || at[2] != 0.0f) &&
            (inside(at, scene.has_skinned, scene.skinned_min, scene.skinned_max) ||
                inside(at, scene.has_focus, scene.focus_min, scene.focus_max));
    };
    const auto fighter = [&](size_t i) {
        const auto &draw = *draws[i].draw;
        if (!draw.directional.enabled) return false;
        if (!marked) return i >= stage_end;
        return draw.fighter == RECOMP_D3D_FIGHTER_DRAW ||
            (draw.fighter == RECOMP_D3D_FIGHTER_QUEUE && near_fighters(draw.directional.world_transforms[0] + 12));
    };
    recomp_shadow_enter_area(scene, draws, count);
    const float *view_projection = nullptr;
    for (size_t i = 0u; i < count; ++i) {
        if (!fighter(i)) continue;
        if (draws[i].draw->has_transform) view_projection = draws[i].draw->view_projection;
        recomp_shadow_collect_caster(scene, *draws[i].draw, draws[i].layout);
    }
    float focus[3];
    float span = 0.0f;
    const bool has_focus = recomp_shadow_focus(scene, focus, span);
    if (scene.has_skinned || scene.has_focus) {
        if (scene.has_stage_anchor) {
            const float dx = focus[0] - scene.stage_anchor[0], dy = focus[1] - scene.stage_anchor[1],
                dz = focus[2] - scene.stage_anchor[2];
            if (dx * dx + dy * dy + dz * dz > kRecompShadowCacheJump * kRecompShadowCacheJump) scene.clearStageCache();
        }
        std::memcpy(scene.stage_anchor, focus, sizeof focus);
        scene.has_stage_anchor = true;
    }
    for (size_t i = 0u; i < count; ++i) {
        const auto &draw = *draws[i].draw;
        const bool translucent = draw.fighter == RECOMP_D3D_FIGHTER_QUEUE && draw.directional.enabled;
        if (!fighter(i) && !translucent)
            recomp_shadow_collect_caster(scene, draw, draws[i].layout, draw.directional.enabled);
    }
    if (view_projection != nullptr && has_focus) {
        for (RecompShadowStageEntry &entry : scene.stage_cache)
            if (entry.emitted_frame != scene.caster_frame && recomp_shadow_gone(entry, view_projection, focus))
                entry.superseded_frame = scene.caster_frame;
    }
    const auto stale = [&](const RecompShadowStageEntry &entry) {
        if (entry.superseded_frame != scene.caster_frame || entry.emitted_frame == scene.caster_frame) return false;
        scene.stage_cache_vertices -= static_cast<uint32_t>(entry.vertices.size() / 3u);
        scene.stage_cache_indices -= static_cast<uint32_t>(entry.indices.size());
        return true;
    };
    scene.stage_cache.erase(std::remove_if(scene.stage_cache.begin(), scene.stage_cache.end(), stale),
        scene.stage_cache.end());
    if (!has_focus) return;
    const bool has_light = recomp_shadow_select_map(scene) || scene.has_last_map;
    const float reach = scene.last_half_ext + 4.0f;
    const float *const vp = scene.last_light_vp;
    for (RecompShadowStageEntry &entry : scene.stage_cache) {
        if (entry.emitted_frame == scene.caster_frame) continue;
        if (has_light) {
            float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
            for (uint32_t c = 0u; c < 8u; ++c) {
                const float x = (c & 1u) ? entry.bmax[0] : entry.bmin[0];
                const float y = (c & 2u) ? entry.bmax[1] : entry.bmin[1];
                const float z = (c & 4u) ? entry.bmax[2] : entry.bmin[2];
                for (int a = 0; a < 3; ++a) {
                    const float p = x * vp[a] + y * vp[4 + a] + z * vp[8 + a] + vp[12 + a];
                    lo[a] = std::min(lo[a], p);
                    hi[a] = std::max(hi[a], p);
                }
            }
            if (hi[0] < -1.0f || lo[0] > 1.0f || hi[1] < -1.0f || lo[1] > 1.0f || lo[2] > 1.0f) continue;
        } else if (entry.bmax[0] < focus[0] - reach || entry.bmin[0] > focus[0] + reach ||
            entry.bmax[2] < focus[2] - reach || entry.bmin[2] > focus[2] + reach) {
            continue;
        }
        recomp_shadow_emit_cached(scene, entry);
    }
}

// Decode the packet once per replay pass. A separate HUD packet has no
// scene depth of its own and must not replace the map with cached walls.
template <typename Packet>
inline bool recomp_shadow_collect_packet(RecompShadowScene &scene, const Packet &packet, bool final_sub)
{
    scene.packet_draws.clear();
    bool has_scene_draw = false;
    for (size_t i = 0u; i < packet.count(); ++i) {
        const auto &record = packet.record(i);
        // The replay runs these before the scene draws, but after the map is built.
        if ((record.kind == Packet::RELEASE || record.kind == Packet::INVALIDATE) && !has_scene_draw)
            recomp_shadow_release(scene, record.base, record.size);
        if (record.kind != Packet::COMMAND) continue;
        const RecompD3dPresenterCommand &command = packet.command(i);
        if (command.type == RECOMP_D3D_PRESENTER_COMMAND_CLEAR &&
            command.data.clear.clear_color && !command.data.clear.target.offscreen) {
            // Every pass restarts the draw list, but only the authentic
            // pass replaces the resident map and its cached casters.
            if (final_sub && (has_scene_draw || scene.has_scene)) {
                scene.clearStageCache();
                scene.has_last_map = false;
            }
            scene.packet_draws.clear();
            has_scene_draw = false;
            continue;
        }
        if (command.type != RECOMP_D3D_PRESENTER_COMMAND_DRAW || command.data.draw.target.offscreen) continue;
        RecompShadowPacketDraw entry{&command.data.draw, {}};
        if (!recomp_d3d_fvf_layout(entry.draw->fvf, &entry.layout)) continue;
        if (recompD3dSceneDraw(*entry.draw, entry.layout)) has_scene_draw = true;
        scene.packet_draws.push_back(entry);
    }
    return has_scene_draw;
}

/* Finds where the fighters begin in a packet, before each pass replays it.
   Lit stage props interleave with the unlit stage, so the first lit draw is
   too early for the stage pass. The guest marks fighter draws; without a mark,
   the fighter group is the contiguous run of
   lit main scene draws that holds the first skinned draw (rigid fighter
   pieces lead it); stage_lit_draws counts the lit main draws before it. With
   no skinned main draw it stays 0: the first lit main draw ends the stage. */
inline void recomp_shadow_find_fighters(RecompShadowScene &scene)
{
    scene.stage_lit_draws = scene.lit_draws_seen = 0u;
    uint32_t lit = 0u, group = 0u;
    for (const auto &entry : scene.packet_draws) {
        if (!entry.draw->directional.enabled) continue;
        if (entry.draw->fighter && recompD3dSceneDraw(*entry.draw, entry.layout)) {
            scene.stage_lit_draws = lit;
            return;
        }
        ++lit;
    }
    lit = 0u;
    for (const auto &entry : scene.packet_draws) {
        const auto &draw = *entry.draw;
        if (draw.directional.enabled) ++lit;
        if (!draw.directional.enabled || !recompD3dSceneDraw(draw, entry.layout)) {
            group = lit;
        } else if (draw.blend_weight_count > 0u) {
            scene.stage_lit_draws = group;
            return;
        }
    }
}

// Counts a lit main draw in a prepared packet; true from the fighter group's first draw on.
inline bool recomp_shadow_note_lit_draw(RecompShadowScene &scene, const RecompD3dPresenterDrawCommand &draw)
{
    if (draw.target.offscreen || !draw.directional.enabled) return false;
    return scene.lit_draws_seen++ >= scene.stage_lit_draws;
}

// Lit draws before the fighters are stage props the stage pass shades: no forward shadow for them.
inline bool recomp_shadow_fighters_drawing(const RecompShadowScene &scene)
{
    return scene.lit_draws_seen > scene.stage_lit_draws;
}

/* Finishes this frame's light and focus, unless recomp_shadow_collect_casters
   already did. False leaves no usable map. */
inline bool recomp_shadow_prepare_map(RecompShadowScene &scene)
{
    if (scene.indices.empty() || (!scene.map_selected && !recomp_shadow_select_map(scene))) return false;
    scene.map_selected = false;
    scene.has_last_map = true;
    return true;
}

// The caster pass's constants for one of the map's tiles (kRecompShadowTiles).
inline RecompShadowConstants recomp_shadow_tile_constants(RecompShadowConstants constants, uint32_t tile)
{
    constants.screen[0] = tile == 0u ? -1e6f
        : (kRecompShadowDist - kRecompShadowFadeNear - kRecompShadowNear) / (kRecompShadowFar - kRecompShadowNear);
    return constants;
}

// RECOMP_SHADOW_PCF_HLSL has these as numbers.
static_assert(kRecompShadowFar - kRecompShadowNear == 48.0f && kRecompShadowFadeFar == 14.0f &&
    kRecompShadowFadeFar - kRecompShadowFadeNear == 6.0f && kRecompShadowTiles == 2u);

// The light a full shadow keeps, raised towards 1 (no shadow) while the shadows fade.
inline float recomp_shadow_faded_floor(const RecompShadowScene &scene, float floor)
{
    return floor + (1.0f - floor) * (1.0f - scene.strength);
}

/* Fills dst, draw constants lighting[336..359], for a lit draw's forward shadow:
   shadow_light_vp, shadow_params (enabled, 1/map size, world units per texel,
   1/depth span) and shadow_sun (the light's direction, sun floor). Zeroes them,
   which turns recomp_char_shadow off, when no map is ready. */
inline void recomp_shadow_forward_constants(const RecompShadowScene &scene, bool ready, float *dst)
{
    if (!ready || !scene.has_last_map) {
        std::fill(dst, dst + kRecompD3dDrawShadowFloats, 0.0f);
        return;
    }
    std::memcpy(dst, scene.last_light_vp, 16u * sizeof(float));
    dst[16] = 1.0f;
    dst[17] = 1.0f / static_cast<float>(kRecompShadowMapSize);
    dst[18] = 2.0f * scene.last_half_ext / static_cast<float>(kRecompShadowMapSize);
    dst[19] = 1.0f / (kRecompShadowFar - kRecompShadowNear);
    std::memcpy(dst + 20, scene.last_sun_true, 3u * sizeof(float));
    dst[23] = recomp_shadow_faded_floor(scene, kRecompShadowForwardFloor);
}

inline bool recomp_shadow_prepare(
    RecompShadowScene &scene,
    uint32_t main_width, uint32_t main_height,
    bool reuse_existing_map,
    RecompShadowConstants &out)
{
    if (!scene.has_scene || !scene.camera.valid) return false;
    out = {};
    float inverse[16];
    if (!recomp_motion_invert(scene.camera.view_projection, inverse)) return false;
    /* The pass reads the whole target: take its clip space and depth to the
       scene viewport's before the inverse. The jitter moved the picture, so it moves the viewport. */
    float view[6];
    std::memcpy(view, scene.camera.viewport, sizeof view);
    view[0] += scene.camera.jitter[0];
    view[1] += scene.camera.jitter[1];
    const float width = static_cast<float>(main_width), height = static_cast<float>(main_height);
    const float depth_range = view[5] - view[4];
    const float to_viewport[16] = {
        width / view[2], 0.0f, 0.0f, 0.0f,
        0.0f, height / view[3], 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f / depth_range, 0.0f,
        (width - 2.0f * view[0]) / view[2] - 1.0f, 1.0f - (height - 2.0f * view[1]) / view[3],
        -view[4] / depth_range, 1.0f};
    recomp_shadow_mul_mat4(to_viewport, inverse, out.inv_vp);
    if (!(reuse_existing_map && scene.has_last_map) && !recomp_shadow_prepare_map(scene)) return false;
    std::memcpy(out.light_vp, scene.last_light_vp, sizeof out.light_vp);
    const float half_ext = scene.last_half_ext;

    out.sun_dir[0] = scene.last_sun_dir[0];
    out.sun_dir[1] = scene.last_sun_dir[1];
    out.sun_dir[2] = scene.last_sun_dir[2];
    out.sun_dir[3] = recomp_shadow_faded_floor(scene, 0.56f); // shadow floor brightness (0.56 keeps ambient light visible)
    out.screen[2] = 1.0f / static_cast<float>(kRecompShadowMapSize);
    out.screen[3] = (2.0f * half_ext) / static_cast<float>(kRecompShadowMapSize); // world units per shadow texel
    out.depth_map[2] = static_cast<float>(main_width);
    out.depth_map[3] = static_cast<float>(main_height);
    out.fog_depth[1] = 1.0f / (kRecompShadowFar - kRecompShadowNear);

    if (scene.has_projection && recomp_scene_projection(scene.projection)) {
        out.fog_depth[2] = view[4] + depth_range * scene.projection[10];
        out.fog_depth[3] = 1.0f / (depth_range * scene.projection[14]);
        const RecompSceneFog &fog = scene.fog;
        if (fog.mode == 1u && std::isfinite(fog.start) && std::isfinite(fog.end) && fog.end != fog.start) {
            out.fog[0] = 1.0f;
            out.fog[1] = fog.end;
            out.fog[2] = 1.0f / (fog.end - fog.start);
            out.fog[3] = fog.depth[0];
            out.fog_depth[0] = fog.depth[1];
        } else if (fog.mode == 2u || fog.mode == 3u) {
            out.fog[0] = static_cast<float>(fog.mode);
            out.fog[1] = fog.density;
            out.fog[3] = fog.depth[0];
            out.fog_depth[0] = fog.depth[1];
        }
    }
    return true;
}

/* d3d_backend_prepare_shadow_packet: on the authentic pass, builds and renders
   the frame's map from the packet before any of it draws; an interpolated
   pass keeps the 60 Hz map while map_resident (the backend still holds it).
   ensure() makes the shadow resources; rasterize(constants) draws the casters. */
template <typename Presenter, typename Packet, typename Ensure, typename Rasterize>
void recomp_shadow_build_packet(Presenter &p, const Packet &packet, bool final_sub, bool map_resident,
    Ensure ensure, Rasterize rasterize)
{
    RecompShadowScene &scene = p.shadow_scene;
    p.shadow_map_ready = p.shadow_packet_prepared = false;
    if (recomp_d3d_draw_shadows_mode() != RECOMP_D3D_SHADOWS_MAP) {
        scene.has_last_map = false;
        scene.clearStageCache();
        p.shadow_failed = false;
        recomp_d3d_publish_shadow_map(false);
        return;
    }
    if (p.shadow_failed) return;
    p.shadow_packet_prepared = true;
    const bool has_scene_draw = recomp_shadow_collect_packet(scene, packet, final_sub);
    recomp_shadow_find_fighters(scene);
    if (!final_sub || !has_scene_draw) {
        recomp_shadow_enter_area(scene, scene.packet_draws.data(), scene.packet_draws.size());
        p.shadow_map_ready = scene.has_last_map && map_resident;
        return;
    }
    // Before the map is built: remaking the shadow resources forgets the last map.
    if (!ensure()) {
        recomp_d3d_publish_shadow_map(false);
        p.shadow_failed = true;
        p.shadow_packet_prepared = false;
        return;
    }
    recomp_shadow_collect_casters(scene, scene.packet_draws.data(), scene.packet_draws.size());
    if (!recomp_shadow_prepare_map(scene)) {
        recomp_d3d_publish_shadow_map(false);
        scene.has_last_map = false;  // a stale map must not flash back on a later pass
        return;
    }
    RecompShadowConstants constants{};
    std::memcpy(constants.light_vp, scene.last_light_vp, sizeof constants.light_vp);
    p.shadow_map_ready = rasterize(constants);
    // The guest keeps its shadow until the receiver pass also succeeds.
    if (!p.shadow_map_ready) {
        scene.has_last_map = false;
        recomp_d3d_publish_shadow_map(false);
    }
}

// Out of memory, the packet draws on with the game's own shadows.
template <typename Presenter, typename Packet, typename Ensure, typename Rasterize>
void recomp_shadow_prepare_packet(Presenter &p, const Packet &packet, bool final_sub, bool map_resident,
    Ensure ensure, Rasterize rasterize)
{
    try {
        recomp_shadow_build_packet(p, packet, final_sub, map_resident, ensure, rasterize);
    } catch (const std::bad_alloc &) {
        recomp_d3d_publish_shadow_map(false);
        p.shadow_scene.has_last_map = p.shadow_map_ready = p.shadow_packet_prepared = false;
        p.shadow_failed = true;
    }
}

/* A prepared packet without a map has nothing to run. It has published that already, or
   in a new area only waits for the final pass, and must not bring the guest's shadow back. */
template <typename P, typename RunShadow>
void recomp_shadow_run(P &p, RunShadow &&run_shadow)
{
    if (!p.shadow_packet_prepared || p.shadow_map_ready) recomp_d3d_publish_shadow_map(run_shadow());
}

/* Runs the stage shadow pass and GI where the scene ends, before a draw, and
   records each scene draw's camera and casters. want_gi: the backend's GI is
   on and usable. */
template <typename P, typename RunShadow, typename RunGi>
void recompSceneLightingBoundary(P &p, const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout, uint32_t main_width, uint32_t main_height,
    bool want_gi, RunShadow &&run_shadow, RunGi &&run_gi)
{
    const bool want_shadow = recomp_d3d_draw_shadows_mode() == RECOMP_D3D_SHADOWS_MAP && !p.shadow_failed;
    if (!want_shadow && !want_gi) return;
    const bool scene_draw = recompD3dSceneDraw(draw, layout);
    /* A replayed packet's map is ready before its draws: shade the stage at the first
       draw of the fighter group (recomp_shadow_find_fighters), after the lit stage props.
       Unlit overlays (shoji, spray, decals) do not end the stage; 2D layers, copies and
       present still do (below). */
    if (want_shadow && p.shadow_packet_prepared &&
        recomp_shadow_note_lit_draw(p.shadow_scene, draw) &&
        p.shadow_scene.has_stage && !p.shadow_scene.done)
        recomp_shadow_run(p, run_shadow);
    if (scene_draw) {
        if (want_shadow && p.shadow_packet_prepared && draw.directional.enabled &&
            !recomp_shadow_fighters_drawing(p.shadow_scene))
            p.shadow_scene.has_stage = true;
        const bool collect_casters = want_shadow && !p.shadow_packet_prepared &&
            !(p.shadow_reuse_map && p.shadow_scene.has_last_map);
        recomp_shadow_record_draw(p.shadow_scene, draw, layout, main_width, main_height,
            p.config.width, p.config.height, collect_casters, p.motion_jitter);
    } else if (p.shadow_scene.has_scene && !draw.target.offscreen && layout.pretransformed) {
        if (want_shadow && !p.shadow_scene.done) recomp_shadow_run(p, run_shadow);
        if (want_gi && !p.ssgi_done) run_gi();
    }
}

// Runs the scene's pending shadow and GI passes before a main-target copy or present.
template <typename P, typename RunShadow, typename RunGi>
void recompSceneLightingFinish(P &p, bool want_gi, RunShadow &&run_shadow, RunGi &&run_gi)
{
    if (p.shadow_scene.has_scene && !p.shadow_scene.done && !p.shadow_failed &&
        recomp_d3d_draw_shadows_mode() == RECOMP_D3D_SHADOWS_MAP)
        recomp_shadow_run(p, run_shadow);
    if (p.shadow_scene.has_scene && !p.ssgi_done && want_gi) run_gi();
}

// A main-target clear starts the scene again; present (frame_end) also drops the packet's map state.
template <typename P>
void recompSceneLightingReset(P &p, bool frame_end)
{
    if (frame_end && !p.shadow_scene.has_scene) {
        // Loading and menus: the next scene can be another stage.
        p.shadow_scene.clearStageCache();
        p.shadow_scene.has_last_map = p.shadow_scene.has_last_sun = false;
        recomp_d3d_publish_shadow_map(false);
    }
    p.ssgi_history.reset(frame_end, p.shadow_scene.has_scene);
    p.shadow_scene.reset();
    p.shadow_scene.lit_draws_seen = 0u;
    p.ssgi_done = false;
    if (frame_end) p.shadow_reuse_map = p.shadow_map_ready = p.shadow_packet_prepared = false;
}

/* Shared HLSL for the shadow-map depth-only caster pass and the screen-space
   3x3 PCF resolve pass. On the R16F MSAA depth copy,
   adjacent pixels of a sloping wall can quantize to the same depth at 4K.
   Space the same four normal samples farther apart as resolution grows.
   That normal is the triangle's own. The shadow only fades (ndl_fade) on
   surfaces turned far from the light, or low-poly snow and ice show facets.
   Only grazing light needs a depth bias on top of the normal offset; more
   detaches the shadows from the fighters' feet. */
#define RECOMP_SHADOW_FIELDS \
    "row_major float4x4 sh_inv_vp; row_major float4x4 sh_light_vp; " \
    "float4 sh_sun; float4 sh_screen; float4 sh_depth_map; float4 sh_fog; float4 sh_fog_depth;"

#define RECOMP_SHADOW_CASTER_HLSL \
    "struct CasterOut { float4 pos : SV_Position; float inside : TEXCOORD0; };\n" \
    "CasterOut recompShadowCaster(float3 pos) {\n" \
    " CasterOut o; o.pos = mul(float4(pos, 1.0), sh_light_vp);\n" \
    " o.inside = o.pos.z - sh_screen.x; return o; }\n"

#define RECOMP_SHADOW_APPLY_HLSL \
    RECOMP_SHADOW_PCF_HLSL \
    "int2 recompShadowDepthCoord(int2 p) {\n" \
    " return clamp(p, int2(0, 0), int2(sh_depth_map.zw) - 1); }\n" \
    "float3 recompShadowWorld(int2 dp, float d) {\n" \
    " float2 uv = (float2(dp) + 0.5) / sh_depth_map.zw;\n" \
    " float4 w = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0), sh_inv_vp);\n" \
    " return w.xyz / max(abs(w.w), 1e-6) * (w.w < 0.0 ? -1.0 : 1.0); }\n" \
    "float recompShadowFog(float d) {\n" \
    " if (sh_fog.x < 0.5 || sh_fog_depth.w == 0.0) return 1.0;\n" \
    " float z = min(1.0 / max((d - sh_fog_depth.z) * sh_fog_depth.w, 1e-6), 65000.0);\n" \
    " float fd = max(z * sh_fog.w + sh_fog_depth.x, 0.0);\n" \
    " float f = sh_fog.x < 1.5 ? (sh_fog.y - fd) * sh_fog.z\n" \
    "  : sh_fog.x < 2.5 ? exp(-fd * sh_fog.y) : exp(-fd * fd * sh_fog.y * sh_fog.y);\n" \
    " return saturate(f); }\n" \
    "float4 recompShadowApply(float4 pos) {\n" \
    " int2 p = int2(pos.xy);\n" \
    " int2 dp = recompShadowDepthCoord(p);\n" \
    " float d = recompShadowDepthAt(dp);\n" \
    " if (d >= 0.9999) discard;\n" \
    " float3 P = recompShadowWorld(dp, d);\n" \
    " int2 sz = int2(sh_depth_map.zw);\n" \
    "#ifdef RECOMP_SHADOW_REVERSED_DEPTH\n" \
    " int stride = max(1, int(sh_depth_map.w / 270.0 + 0.5));\n" \
    "#else\n" \
    " int stride = 1;\n" \
    "#endif\n" \
    " int2 dl = clamp(dp - int2(stride, 0), int2(0, 0), sz - 1);\n" \
    " int2 dr = clamp(dp + int2(stride, 0), int2(0, 0), sz - 1);\n" \
    " int2 du = clamp(dp - int2(0, stride), int2(0, 0), sz - 1);\n" \
    " int2 dd = clamp(dp + int2(0, stride), int2(0, 0), sz - 1);\n" \
    " float zL = recompShadowDepthAt(dl), zR = recompShadowDepthAt(dr);\n" \
    " float zU = recompShadowDepthAt(du), zD = recompShadowDepthAt(dd);\n" \
    " float3 dx = dl.x == dp.x || (dr.x != dp.x && abs(zR - d) < abs(zL - d)) ? recompShadowWorld(dr, zR) - P : P - recompShadowWorld(dl, zL);\n" \
    " float3 dy = du.y == dp.y || (dd.y != dp.y && abs(zD - d) < abs(zU - d)) ? recompShadowWorld(dd, zD) - P : P - recompShadowWorld(du, zU);\n" \
    " float3 N = cross(dx, dy);\n" \
    " float n2 = dot(N, N);\n" \
    " if (n2 < 1e-22) discard;\n" \
    " N *= rsqrt(n2);\n" \
    " float3 eye = recompShadowWorld(dp, 0.0);\n" \
    " if (dot(N, eye - P) < 0.0) N = -N;\n" \
    " float ndl = dot(N, sh_sun.xyz);\n" \
    " if (ndl <= -0.95) discard;\n" \
    " float texel_w = sh_screen.w;\n" \
    " float graze = 1.0 - saturate(ndl);\n" \
    " float3 Pb = P + N * (texel_w * (3.0 + 3.0 * graze));\n" \
    " float4 lp = mul(float4(Pb, 1.0), sh_light_vp);\n" \
    " float2 suv = lp.xy * float2(0.5, -0.5) + 0.5;\n" \
    " float sz_ref = lp.z;\n" \
    " if (suv.x <= 0.002 || suv.x >= 0.998 || suv.y <= 0.002 || suv.y >= 0.998 || sz_ref <= 0.0 || sz_ref >= 1.0) discard;\n" \
    " float edge = saturate(min(min(suv.x, 1.0 - suv.x), min(suv.y, 1.0 - suv.y)) * 8.0);\n" \
    " float bias = texel_w * 9.0 * graze * graze * sh_fog_depth.y;\n" \
    " float occ = recompShadowOcclusion(suv, sz_ref - bias, sh_screen.z);\n" \
    " float ndl_fade = smoothstep(-0.95, -0.6, ndl);\n" \
    " float factor = lerp(1.0, sh_sun.w, occ * edge * ndl_fade * recompShadowFog(d));\n" \
    " if (factor >= 0.999) discard;\n" \
    " return float4(factor, factor, factor, 1.0); }\n"

#endif
