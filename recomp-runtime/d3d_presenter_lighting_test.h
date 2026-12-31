// SPDX-License-Identifier: GPL-3.0-or-later
/* d3d_presenter_thread_test.cpp includes this after its helpers (config,
   expect, clearCommand); it sits in its own file to keep that one under
   public-export.json's file size limit. */

#include "d3d_interp_math.h"

/* Reads one pixel of a 320x240 24-bit BMP frame dump (bottom-up rows). */
static bool readBmpPixel(const char *file_path, int x, int y, unsigned char bgr[3])
{
    FILE *file = std::fopen(file_path, "rb");
    if (!file) return false;
    std::fseek(file, 54 + (239 - y) * 960 + x * 3, SEEK_SET);
    const bool ok = std::fread(bgr, 1, 3, file) == 3u;
    std::fclose(file);
    return ok;
}

/* The numbered dumps RECOMP_D3D_FRAME_DUMP_COUNT writes beside the base path. */
static bool readDumpPixel(const char *base, unsigned frame, int x, int y, unsigned char bgr[3])
{
    char dump_path[MAX_PATH + 32];
    std::snprintf(dump_path, sizeof dump_path, "%s.%03u.bmp", base, frame);
    return readBmpPixel(dump_path, x, y, bgr);
}

static void deleteDumpFrames(const char *base, unsigned count)
{
    for (unsigned i = 0u; i < count; ++i) {
        char dump_path[MAX_PATH + 32];
        std::snprintf(dump_path, sizeof dump_path, "%s.%03u.bmp", base, i);
        DeleteFileA(dump_path);
    }
}

/* A point light over the middle of a quad, out of range of its corners: per vertex the
   middle keeps only the emissive base; per pixel it lights up. Left is Original, right Per-pixel (via Shadows: Map). */
static bool testPerPixelLighting()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "ppl", 0, path)) return false;
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create per-pixel lighting", d3d_backend_create(&config, &presenter));
    if (passed) {
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("per-pixel lighting clear", d3d_backend_submit(presenter, &clear));
        struct Vertex { float x, y, z, nx, ny, nz, u, v; };
        const Vertex vertices[] = {
            {-0.4f, 0.4f, 0.5f, 0, 0, 1, 0, 0}, {0.4f, 0.4f, 0.5f, 0, 0, 1, 1, 0},
            {-0.4f, -0.4f, 0.5f, 0, 0, 1, 0, 1}, {0.4f, -0.4f, 0.5f, 0, 0, 1, 1, 1}};
        const uint16_t indices[] = {0, 1, 2, 3};
        for (unsigned i = 0; i < 2 && passed; ++i) {
            recomp_d3d_presenter_set_shadows_mode(i == 1 ? RECOMP_D3D_SHADOWS_MAP : RECOMP_D3D_SHADOWS_ORIGINAL);
            RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
            auto &draw = command.data.draw;
            draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
            draw.index_count = draw.vertex_count = 4;
            draw.triangle_count = 2;
            draw.vertex_stride = sizeof(Vertex);
            draw.fvf = 0x112u;
            draw.vertex_bytes = vertices;
            draw.index_bytes = indices;
            draw.blend.color_write_mask = 15;
            draw.has_transform = true;
            draw.transform[0] = draw.transform[5] = draw.transform[10] = draw.transform[15] = 1;
            draw.transform[12] = i == 0 ? -0.5f : 0.5f;
            auto &light = draw.directional;
            light.enabled = light.normalize = true;
            light.count = 1;
            for (unsigned j = 0; j < 16; j += 5)
                light.normal_transforms[0][j] = light.world_transforms[0][j] = 1;
            const float base[] = {0.1f, 0.1f, 0.1f, 0};
            const float material[] = {1, 1, 1, 1};
            const float color[] = {0.8f, 0.8f, 0.8f, 0};
            std::memcpy(light.ambient_emissive, base, sizeof base);
            std::memcpy(light.material_diffuse, material, sizeof material);
            std::memcpy(light.colors[0], color, sizeof color);
            light.positions[0][2] = 0.7f;
            light.positions[0][3] = 1;
            light.attenuation[0][0] = 1;
            light.attenuation[0][3] = 0.3f;
            passed &= expect("per-pixel lighting draw", d3d_backend_submit(presenter, &command));
        }
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("per-pixel lighting present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy per-pixel lighting", d3d_backend_destroy(&presenter));
        const int expected[] = {26, 230};
        for (unsigned i = 0; i < 2; ++i) {
            unsigned char bgr[3]{};
            passed &= readBmpPixel(path, i == 0 ? 80 : 240, 120, bgr);
            for (unsigned c = 0; c < 3; ++c) {
                const bool pixel_ok = std::abs(int(bgr[c]) - expected[i]) <= 2;
                if (!pixel_ok) std::fprintf(stderr, "FAIL per-pixel lighting %u channel=%u actual=%u expected=%d\n",
                    i, c, bgr[c], expected[i]);
                passed &= pixel_ok;
            }
        }
    }
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    DeleteFileA(path);
    if (passed) std::puts("PASS per-pixel lighting lights a point light between out-of-range vertices");
    return passed;
}

/* One lit draw of a packet replayed under changing lighting and filtering must
   match the same frames drawn without the replay cache, and reuse what an
   unchanged setting leaves valid. Realistic lighting smooths the pyramid's tip,
   so its vertices change with the setting too. */
static bool testReplaySettings()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "rps", 0, path)) return false;
    struct Vertex { float x, y, z, nx, ny, nz, u, v; };
    const float corner[4][2] = {{-0.8f, -0.8f}, {-0.8f, 0.8f}, {0.8f, 0.8f}, {0.8f, -0.8f}};
    const float normal[4][2] = {{-0.5f, 0.0f}, {0.0f, 0.5f}, {0.5f, 0.0f}, {0.0f, -0.5f}};
    Vertex vertices[12];
    uint16_t indices[12];
    for (unsigned i = 0u; i < 4u; ++i) {
        const float *const a = corner[i], *const b = corner[(i + 1u) % 4u], *const n = normal[i];
        vertices[i * 3u] = {a[0], a[1], 0.6f, n[0], n[1], -0.866f, 0.0f, 1.0f};
        vertices[i * 3u + 1u] = {b[0], b[1], 0.6f, n[0], n[1], -0.866f, 1.0f, 1.0f};
        vertices[i * 3u + 2u] = {0.0f, 0.0f, 0.3f, n[0], n[1], -0.866f, 0.5f, 0.0f};
    }
    for (uint16_t i = 0u; i < 12u; ++i) indices[i] = i;
    const struct { uint32_t lighting, anisotropy; } frames[] = {
        {RECOMP_D3D_LIGHTING_ORIGINAL, 0u}, {RECOMP_D3D_LIGHTING_ORIGINAL, 0u},
        {RECOMP_D3D_LIGHTING_REALISTIC, 0u}, {RECOMP_D3D_LIGHTING_REALISTIC, 0u},
        {RECOMP_D3D_LIGHTING_REALISTIC, 16u}, {RECOMP_D3D_LIGHTING_ORIGINAL, 0u}};
    constexpr unsigned kFrames = sizeof frames / sizeof *frames;
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", std::to_string(kFrames).c_str());
    std::string pictures[2][kFrames];
    uint64_t counts[3][5]{};
    d3d_backend_replay_counts(counts[0]);
    bool passed = true;
    for (unsigned replay = 0u; replay < 2u && passed; ++replay) {
        RecompD3dPresenter *presenter = nullptr;
        passed = expect("create replay settings", d3d_backend_create(&config, &presenter));
        for (unsigned frame = 0u; frame < kFrames && passed; ++frame) {
            recomp_d3d_presenter_set_lighting_mode(frames[frame].lighting);
            recomp_d3d_presenter_set_anisotropy(frames[frame].anisotropy);
            auto clear = clearCommand();
            passed &= expect("replay settings clear", d3d_backend_submit(presenter, &clear));
            RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
            auto &draw = command.data.draw;
            draw.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
            draw.index_count = draw.vertex_count = 12u;
            draw.triangle_count = 4u;
            draw.vertex_stride = sizeof(Vertex);
            draw.fvf = 0x112u;
            draw.vertex_bytes = vertices;
            draw.index_bytes = indices;
            draw.blend.color_write_mask = 15u;
            draw.has_transform = true;
            auto &light = draw.directional;
            light.enabled = light.normalize = true;
            light.count = 1u;
            for (unsigned i = 0u; i < 4u; ++i)
                draw.transform[i * 5u] = light.normal_transforms[0][i * 5u] = light.world_transforms[0][i * 5u] = 1.0f;
            for (float &channel : light.material_diffuse) channel = 1.0f;
            light.ambient_emissive[3] = 1.0f;
            light.directions[0][0] = 0.6f;
            light.directions[0][2] = -0.8f;
            for (float &channel : light.colors[0]) channel = 0.8f;
            light.view[2] = -1.0f;
            if (replay != 0u) d3d_backend_replay_draw(presenter, 1u, 0u, true, true);
            passed &= expect("replay settings draw", d3d_backend_submit(presenter, &command));
            RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
            present.data.present = {5u, frame + 1u};
            passed &= expect("replay settings present", d3d_backend_submit(presenter, &present));
        }
        passed &= expect("destroy replay settings", d3d_backend_destroy(&presenter));
        d3d_backend_replay_counts(counts[replay + 1u]);
        for (unsigned frame = 0u; frame < kFrames; ++frame) {
            char dump_path[MAX_PATH + 32];
            std::snprintf(dump_path, sizeof dump_path, "%s.%03u.bmp", path, frame);
            std::ifstream stream(dump_path, std::ios::binary);
            pictures[replay][frame].assign(std::istreambuf_iterator<char>(stream), {});
        }
    }
    for (unsigned frame = 0u; frame < kFrames && passed; ++frame) {
        if (pictures[0][frame].empty() || pictures[0][frame] != pictures[1][frame]) {
            std::fprintf(stderr, "FAIL replay settings: frame %u differs with the replay cache\n", frame);
            passed = false;
        }
    }
    if (passed && pictures[0][1] == pictures[0][2]) {
        std::fputs("FAIL replay settings: Realistic lighting changed nothing\n", stderr);
        passed = false;
    }
    // Frames 1 and 3 repeat their settings; frame 4 changes only the samplers.
    const uint64_t states = counts[2][0] - counts[1][0], geometry = counts[2][1] - counts[1][1];
    if (passed && (states != 2u || geometry != 3u || counts[1][0] != counts[0][0])) {
        std::fprintf(stderr, "FAIL replay settings: %llu state and %llu geometry hits, expected 2 and 3\n",
            static_cast<unsigned long long>(states), static_cast<unsigned long long>(geometry));
        passed = false;
    }
    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_ORIGINAL);
    recomp_d3d_presenter_set_anisotropy(0u);
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "");
    deleteDumpFrames(path, kFrames);
    DeleteFileA(path);
    if (passed) std::puts("PASS a replayed draw follows lighting and filtering changes");
    return passed;
}

#ifndef RECOMP_TEST_D3D11
/* Whether the presenter holds the MSAA depth copy shadows and GI read (d3d_test_hooks_sdl.h). */
bool d3d_backend_has_depth_copy(const RecompD3dPresenter *presenter);

/* With MSAA, shadows read a depth copy: its draw shaders compile ahead of the
   first frame that needs them, and it is freed once shadows are off again. */
static bool testDepthCopyFollowsSettings()
{
    _putenv_s("RECOMP_D3D_MSAA", "4");
    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create without depth copy", d3d_backend_create(&config, &presenter));
    if (passed) {
        const auto frame = [&] {
            auto clear = clearCommand();
            clear.data.clear.clear_depth = true;
            clear.data.clear.z = 1.0f;
            struct Vertex { float x, y, z, rhw; uint32_t color; };
            const Vertex quad[] = {{0, 0, 0.5f, 1, 0xffffffffu}, {99, 0, 0.5f, 1, 0xffffffffu},
                {0, 99, 0.5f, 1, 0xffffffffu}, {99, 99, 0.5f, 1, 0xffffffffu}};
            const uint16_t indices[] = {0, 1, 2, 3};
            RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
            auto &draw = command.data.draw;
            draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
            draw.index_count = draw.vertex_count = 4u;
            draw.triangle_count = 2u;
            draw.vertex_stride = sizeof(Vertex);
            draw.fvf = 0x44u;
            draw.vertex_bytes = quad;
            draw.index_bytes = indices;
            draw.blend.color_write_mask = 15u;
            draw.depth.depth_test_enable = draw.depth.depth_write_enable = true;
            draw.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
            RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
            present.data.present = {5u, 1u};
            return d3d_backend_submit(presenter, &clear) == RECOMP_D3D_PRESENTER_OK &&
                d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK &&
                d3d_backend_submit(presenter, &present) == RECOMP_D3D_PRESENTER_OK;
        };
        const unsigned plain = d3d_backend_draw_shader_count(presenter);
        passed &= frame() && !d3d_backend_has_depth_copy(presenter);
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
        passed &= frame() && d3d_backend_has_depth_copy(presenter);
        const unsigned switched = d3d_backend_draw_shader_count(presenter);
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
        passed &= frame() && !d3d_backend_has_depth_copy(presenter);
        if (!passed) std::fprintf(stderr, "FAIL the depth copy did not follow the shadow setting\n");
        passed &= expect("destroy without depth copy", d3d_backend_destroy(&presenter));
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
        passed &= expect("create with depth copy", d3d_backend_create(&config, &presenter));
        const unsigned started = presenter != nullptr ? d3d_backend_draw_shader_count(presenter) : 0u;
        if (started <= plain || switched < started) {
            std::fprintf(stderr, "FAIL depth copy shaders: %u without, %u switched on, %u started with\n",
                plain, switched, started);
            passed = false;
        }
        passed &= expect("destroy with depth copy", d3d_backend_destroy(&presenter));
    }
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
    _putenv_s("RECOMP_D3D_MSAA", "");
    if (passed) std::puts("PASS the MSAA depth copy compiles ahead and follows the shadow setting");
    return passed;
}
#endif

/* Exercises Realistic lighting, 16x anisotropy, dynamic directional shadow map,
   cross-platform SSGI, and DXR RTGI (or automatic fallback to SSGI) on the
   active presenter backend. Verifies the shadow map actually darkens the floor
   under an elevated caster relative to an unshadowed floor pixel. */
static bool testRealisticLightingShadowsAndGi(unsigned msaa = 1u)
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "rgi", 0, path)) return false;

    const auto identity4 = [](float m[16]) {
        std::memset(m, 0, 64u);
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    };
    // Camera at (0, 4, -8) looking at (0, 0, 0), LH row-vector convention.
    float view[16]{};
    {
        const float ex = 0.0f, ey = 4.0f, ez = -8.0f;
        const float flen = std::sqrt(0.0f + 16.0f + 64.0f);
        const float fx = 0.0f, fy = -4.0f / flen, fz = 8.0f / flen;
        const float rx = 1.0f, ry = 0.0f, rz = 0.0f;
        const float ux = fy * rz - fz * ry, uy = fz * rx - fx * rz, uz = fx * ry - fy * rx;
        view[0] = rx; view[1] = ux; view[2] = fx; view[3] = 0.0f;
        view[4] = ry; view[5] = uy; view[6] = fy; view[7] = 0.0f;
        view[8] = rz; view[9] = uz; view[10] = fz; view[11] = 0.0f;
        view[12] = -(rx * ex + ry * ey + rz * ez);
        view[13] = -(ux * ex + uy * ey + uz * ez);
        view[14] = -(fx * ex + fy * ey + fz * ez);
        view[15] = 1.0f;
    }
    float proj[16]{};
    {
        const float zn = 0.5f, zf = 50.0f, sy = 1.7320508f, sx = sy / (4.0f / 3.0f);
        proj[0] = sx; proj[5] = sy;
        proj[10] = zf / (zf - zn); proj[11] = 1.0f;
        proj[14] = -zn * zf / (zf - zn);
    }
    float vp[16]{};
    recomp_interp_mul4(view, proj, vp);
    const auto projectPixel = [&](float wx, float wy, float wz, int &px, int &py) {
        const float cx = wx * vp[0] + wy * vp[4] + wz * vp[8] + vp[12];
        const float cy = wx * vp[1] + wy * vp[5] + wz * vp[9] + vp[13];
        const float cw = wx * vp[3] + wy * vp[7] + wz * vp[11] + vp[15];
        px = static_cast<int>((cx / cw * 0.5f + 0.5f) * 320.0f);
        py = static_cast<int>((0.5f - cy / cw * 0.5f) * 240.0f);
    };

    struct LitVertex { float x, y, z, nx, ny, nz, u, v; };
    const LitVertex floor_verts[] = {
        {-5.0f, 0.0f,  4.0f, 0, 1, 0, 0, 0}, { 5.0f, 0.0f,  4.0f, 0, 1, 0, 1, 0},
        {-5.0f, 0.0f, -4.0f, 0, 1, 0, 0, 1}, { 5.0f, 0.0f, -4.0f, 0, 1, 0, 1, 1},
    };
    const uint16_t quad_idx[] = {0, 1, 2, 2, 1, 3};
    // Elevated box (front + top faces) above center; sun from (+0.6, +0.8, 0) casts shadow onto x ~ -1.2, y=0.
    const LitVertex caster_verts[] = {
        {-0.5f, 2.2f,  0.6f, 0, 1, 0, 0, 0}, { 0.5f, 2.2f,  0.6f, 0, 1, 0, 1, 0},
        {-0.5f, 2.2f, -0.6f, 0, 1, 0, 0, 1}, { 0.5f, 2.2f, -0.6f, 0, 1, 0, 1, 1},
        {-0.5f, 1.2f, -0.6f, 0, 0, -1, 0, 0}, { 0.5f, 1.2f, -0.6f, 0, 0, -1, 1, 0},
    };
    const uint16_t caster_idx[] = {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
    // In the box's shadow, turned about 17 degrees away from the sun.
    const LitVertex facet_verts[] = {
        {-1.369f, 0.80f,  0.296f, 0, 1, 0, 0, 0}, {-1.051f, 0.80f, -0.214f, 0, 1, 0, 1, 0},
        {-1.499f, 0.20f,  0.214f, 0, 1, 0, 0, 1}, {-1.181f, 0.20f, -0.296f, 0, 1, 0, 1, 1},
    };
    struct HudVertex { float x, y, z, rhw; uint32_t diffuse; };
    const HudVertex hud_verts[] = {
        {0.0f, 0.0f, 0.5f, 1.0f, 0xffffffffu}, {2.0f, 0.0f, 0.5f, 1.0f, 0xffffffffu},
        {0.0f, 2.0f, 0.5f, 1.0f, 0xffffffffu}, {2.0f, 2.0f, 0.5f, 1.0f, 0xffffffffu},
    };

    // A wall across the light, this far from the floor. Zero leaves it out.
    float wall = 0.0f;
    /* use_packet replays the frame as D3dInterpRunner does: the shadow map is built from
       the packet first, and the lit floor takes it in its forward pixel shader. A serial
       names each draw's replay record. */
    const auto submitScene = [&](RecompD3dPresenter *presenter, uint32_t frame_id,
                                 bool use_packet = false, bool mixed_stage = false,
                                 bool contact = false, bool final_sub = true, bool flip = true, uint64_t serial = 0u) -> bool {
        D3dCapturePacket packet;
        const auto submit = [&](const RecompD3dPresenterCommand *command) {
            return use_packet ? packet.add(*command) : d3d_backend_submit(presenter, command);
        };
        auto clear = clearCommand();
        clear.data.clear.color = 0xff203040u;
        clear.data.clear.clear_depth = true;
        clear.data.clear.z = 1.0f;
        if (submit(&clear) != RECOMP_D3D_PRESENTER_OK) return false;

        const auto makeDraw = [&](const void *verts, uint32_t vc, const uint16_t *idx, uint32_t ic) {
            RecompD3dPresenterCommand cmd{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
            auto &d = cmd.data.draw;
            d.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
            d.vertex_count = vc; d.index_count = ic; d.triangle_count = ic / 3u;
            d.vertex_stride = sizeof(LitVertex);
            d.fvf = 0x112u;
            d.vertex_bytes = verts;
            d.index_bytes = idx;
            d.blend.color_write_mask = 15u;
            d.depth.depth_test_enable = true;
            d.depth.depth_write_enable = true;
            d.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
            d.has_transform = true;
            std::memcpy(d.transform, vp, sizeof vp);
            std::memcpy(d.view_projection, vp, sizeof vp);
            std::memcpy(d.projection, proj, sizeof proj);
            d.has_interp_transforms = true;
            std::memcpy(d.interp_view, view, sizeof view);
            identity4(d.interp_world[0]);
            auto &light = d.directional;
            light.enabled = light.normalize = true;
            light.count = 1u;
            identity4(light.normal_transforms[0]);
            identity4(light.world_transforms[0]);
            const float amb[4] = {0.25f, 0.25f, 0.25f, 0.0f};
            const float mat[4] = {0.85f, 0.85f, 0.85f, 1.0f};
            const float col[4] = {0.9f, 0.9f, 0.9f, 0.0f};
            const float dir[4] = {0.6f, 0.8f, 0.0f, 0.0f};
            std::memcpy(light.ambient_emissive, amb, sizeof amb);
            std::memcpy(light.material_diffuse, mat, sizeof mat);
            std::memcpy(light.colors[0], col, sizeof col);
            std::memcpy(light.directions[0], dir, sizeof dir);
            return cmd;
        };

        auto floor_cmd = makeDraw(floor_verts, 4u, quad_idx, 6u);
        LitVertex box[6];
        std::memcpy(box, caster_verts, sizeof box);
        if (contact) for (auto &v : box) v.y -= 1.2f; // Put the front face against the floor.
        auto caster_cmd = makeDraw(box, 6u, caster_idx, 12u);
        if (mixed_stage) {
            // A lit prop between two unlit stage meshes must not end the stage pass.
            // The elevated mesh should still cast onto the floor drawn after the prop.
            caster_cmd.data.draw.directional.enabled = false;
            floor_cmd.data.draw.directional.enabled = false;
            const LitVertex prop[] = {
                {3, 0, 0, 0, 1, 0, 0, 0}, {4, 0, 0, 0, 1, 0, 1, 0}, {3, 1, 0, 0, 1, 0, 0, 1}};
            auto prop_cmd = makeDraw(prop, 3u, quad_idx, 3u);
            auto facet_cmd = makeDraw(facet_verts, 4u, quad_idx, 6u);
            facet_cmd.data.draw.directional.enabled = false;
            struct SkinVertex { float x, y, z, weight, nx, ny, nz, u, v; };
            const SkinVertex skin[] = {
                {0, 0, 1, 1, 0, 1, 0, 0, 0}, {1, 0, 1, 1, 0, 1, 0, 1, 0}, {0, 1, 1, 1, 0, 1, 0, 0, 1}};
            auto fighter = makeDraw(skin, 3u, quad_idx, 3u);
            auto &d = fighter.data.draw;
            d.fvf = 0x116u;
            d.vertex_stride = sizeof(SkinVertex);
            d.blend_weight_count = 1u;
            std::memcpy(d.blend_transforms[0], vp, sizeof vp);
            identity4(d.interp_world[1]);
            identity4(d.directional.world_transforms[1]);
            identity4(d.directional.normal_transforms[1]);
            if (submit(&facet_cmd) != RECOMP_D3D_PRESENTER_OK ||
                submit(&caster_cmd) != RECOMP_D3D_PRESENTER_OK || submit(&prop_cmd) != RECOMP_D3D_PRESENTER_OK ||
                submit(&floor_cmd) != RECOMP_D3D_PRESENTER_OK || submit(&fighter) != RECOMP_D3D_PRESENTER_OK)
                return false;
        } else {
            const float wx = 0.6f * wall, wy = 0.8f * wall;
            const LitVertex wall_verts[] = {
                {wx - 3.2f, wy + 2.4f,  4.0f, 0, 1, 0, 0, 0}, {wx + 3.2f, wy - 2.4f,  4.0f, 0, 1, 0, 1, 0},
                {wx - 3.2f, wy + 2.4f, -4.0f, 0, 1, 0, 0, 1}, {wx + 3.2f, wy - 2.4f, -4.0f, 0, 1, 0, 1, 1},
            };
            auto wall_cmd = makeDraw(wall_verts, 4u, quad_idx, 6u);
            if (submit(&floor_cmd) != RECOMP_D3D_PRESENTER_OK) return false;
            if (submit(&caster_cmd) != RECOMP_D3D_PRESENTER_OK) return false;
            if (wall > 0.0f && submit(&wall_cmd) != RECOMP_D3D_PRESENTER_OK) return false;
        }

        RecompD3dPresenterCommand hud{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        auto &hd = hud.data.draw;
        hd.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
        hd.vertex_count = hd.index_count = 4u; hd.triangle_count = 2u;
        hd.vertex_stride = sizeof(HudVertex);
        hd.fvf = 0x044u;
        hd.vertex_bytes = hud_verts;
        hd.index_bytes = quad_idx;
        hd.blend.color_write_mask = 15u;
        if (submit(&hud) != RECOMP_D3D_PRESENTER_OK) return false;

        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5u, frame_id};
        if (submit(&present) != RECOMP_D3D_PRESENTER_OK) return false;
        if (!use_packet) return true;
        packet.seal();
        d3d_backend_prepare_shadow_packet(presenter, &packet, final_sub);
        for (size_t i = 0u; i < packet.count(); ++i) {
            if (packet.record(i).kind != D3dCapturePacket::COMMAND) continue;
            if (serial != 0u && packet.command(i).type == RECOMP_D3D_PRESENTER_COMMAND_DRAW)
                d3d_backend_replay_draw(presenter, serial, static_cast<uint32_t>(i), true, true);
            if (!flip && packet.command(i).type == RECOMP_D3D_PRESENTER_COMMAND_PRESENT)
                d3d_backend_discard_present(presenter);
            else if (d3d_backend_submit(presenter, &packet.command(i)) != RECOMP_D3D_PRESENTER_OK) return false;
        }
        return true;
    };

    const auto readPixel = [&](unsigned frame_idx, int px, int py, unsigned char bgr[3]) -> bool {
        return readDumpPixel(path, frame_idx, px, py, bgr);
    };
    const auto shadowDarker = [](const unsigned char shadowed[3], const unsigned char lit[3]) {
        return shadowed[1] + 15 < lit[1] && lit[1] > 100;
    };

    int shadow_x = 0, shadow_y = 0, lit_x = 0, lit_y = 0;
    projectPixel(-1.2f, 0.0f, 0.0f, shadow_x, shadow_y);
    projectPixel( 2.2f, 0.0f, 0.0f, lit_x, lit_y);

    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "9");
    _putenv_s("RECOMP_D3D_RTGI_STRENGTH", "4");
    _putenv_s("RECOMP_D3D_MSAA", std::to_string(msaa).c_str());
    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_REALISTIC);
    recomp_d3d_presenter_set_anisotropy(16u);
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_OFF);

    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create realistic+shadow+gi presenter", d3d_backend_create(&config, &presenter));
    if (passed) {
        if (!submitScene(presenter, 1u)) {
            std::fprintf(stderr, "FAIL submit realistic+shadow frame\n");
            passed = false;
        }
        unsigned char shadowed[3]{}, lit_px[3]{};
        if (passed && readPixel(0u, shadow_x, shadow_y, shadowed) && readPixel(0u, lit_x, lit_y, lit_px)) {
            const bool darker = shadowDarker(shadowed, lit_px);
            if (!darker) {
                std::fprintf(stderr, "FAIL dynamic shadow map: shadowed(%d,%d)=%u lit(%d,%d)=%u\n",
                    shadow_x, shadow_y, shadowed[1], lit_x, lit_y, lit_px[1]);
            }
            passed &= darker;
        } else {
            passed = false;
        }

        // SSGI over the same scene must keep the bright floor visible and non-black. RTGI
        // succeeds via DXR 1.1 on capable D3D11 GPUs or cleanly falls back to SSGI.
        const struct {
            uint32_t mode;
            uint32_t frame_id;
            const char *label;
        } gi_frames[] = {
            {RECOMP_D3D_GI_SSGI, 2u, "ssgi"},
            {RECOMP_D3D_GI_RTGI, 3u, "rtgi/fallback"},
        };
        for (const auto &gi : gi_frames) {
            recomp_d3d_presenter_set_gi_mode(gi.mode);
            if (!submitScene(presenter, gi.frame_id)) {
                std::fprintf(stderr, "FAIL submit %s frame\n", gi.label);
                passed = false;
            }
            unsigned char gi_px[3]{};
            if (passed && readPixel(gi.frame_id - 1u, lit_x, lit_y, gi_px)) {
                if (gi_px[1] <= 80) {
                    std::fprintf(stderr, "FAIL %s lit floor too dark: %u\n", gi.label, gi_px[1]);
                    passed = false;
                }
            } else {
                passed = false;
            }
        }

        // A replayed packet: the lit floor samples the shadow map forward, with no screen-space pass.
        recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_OFF);
        if (!submitScene(presenter, 4u, true)) {
            std::fprintf(stderr, "FAIL submit packet shadow frame\n");
            passed = false;
        }
        unsigned char fwd_shadowed[3]{}, fwd_lit[3]{};
        if (passed && readPixel(3u, shadow_x, shadow_y, fwd_shadowed) && readPixel(3u, lit_x, lit_y, fwd_lit)) {
            const bool darker = shadowDarker(fwd_shadowed, fwd_lit);
            if (!darker) {
                std::fprintf(stderr, "FAIL forward shadow map: shadowed(%d,%d)=%u lit(%d,%d)=%u\n",
                    shadow_x, shadow_y, fwd_shadowed[1], lit_x, lit_y, fwd_lit[1]);
            }
            passed &= darker;
        } else {
            passed = false;
        }

        if (!submitScene(presenter, 5u, true, true) ||
            !readPixel(4u, shadow_x, shadow_y, shadowed) || !readPixel(4u, lit_x, lit_y, lit_px) ||
            !shadowDarker(shadowed, lit_px)) {
            std::fprintf(stderr, "FAIL mixed stage shadow: shadowed=%u lit=%u\n", shadowed[1], lit_px[1]);
            passed = false;
        }
        // A shadow must not change with the slope of the triangle under it: low-poly snow and ice showed as facets.
        unsigned char facet[3]{};
        int facet_x = 0, facet_y = 0;
        projectPixel(-1.275f, 0.5f, 0.0f, facet_x, facet_y);
        if (!readPixel(4u, facet_x, facet_y, facet) || std::abs(int(facet[1]) - int(shadowed[1])) > 2) {
            std::fprintf(stderr, "FAIL facet in shadow: facet=%u floor=%u lit=%u\n", facet[1], shadowed[1], lit_px[1]);
            passed = false;
        }
        if (!recomp_d3d_presenter_shadow_active()) {
            std::fprintf(stderr, "FAIL mixed stage did not publish its shadow map\n");
            passed = false;
        }
        // Compare the floor at the foot of the box with the same scene with
        // GI off. A pass that never runs also passes a brightness-only check.
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
        if (recomp_d3d_presenter_shadow_active()) {
            std::fprintf(stderr, "FAIL original shadow still suppressed after mode switch\n");
            passed = false;
        }
        passed &= submitScene(presenter, 6u, true, false, true);
        recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_SSGI);
        passed &= submitScene(presenter, 7u, true, false, true);
        passed &= submitScene(presenter, 8u, true, false, true, false);
        recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_RTGI);
        passed &= submitScene(presenter, 9u, true, false, true);
        int x = 0, y = 0;
        projectPixel(0.0f, 0.0f, -0.7f, x, y);
        for (unsigned frame = 6; frame <= 8; ++frame) {
            int changed = 0, peak = 0;
            for (int i = -10; i <= 10; ++i) {
                unsigned char base[3]{}, shaded[3]{};
                passed &= readPixel(5u, x + i, y, base) && readPixel(frame, x + i, y, shaded);
                const int delta = std::abs(int(shaded[1]) - int(base[1]));
                if (delta >= 2) ++changed;
                peak = (std::max)(peak, delta);
            }
            if (changed < 3) {
                std::fprintf(stderr, "FAIL GI contact frame=%u changed=%d peak=%d\n", frame + 1u, changed, peak);
                passed = false;
            }
        }
        // A frame dropped without a flip ends its scene too: the next one without a stage gives the game its shadow back.
        recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_MAP);
        passed &= submitScene(presenter, 10u, true, true, false, true, false);
        const bool kept = recomp_d3d_presenter_shadow_active();
        auto menu = clearCommand();
        passed &= expect("clear without a stage", d3d_backend_submit(presenter, &menu));
        d3d_backend_discard_present(presenter);
        if (!kept || recomp_d3d_presenter_shadow_active()) {
            std::fprintf(stderr, "FAIL dropped frames: shadow with a stage %d, without %d\n",
                kept, recomp_d3d_presenter_shadow_active());
            passed = false;
        }
#ifdef RECOMP_TEST_D3D11
        if (!d3d_backend_uses_rtgi(presenter)) {
            std::puts("SKIP RTGI: this build or GPU has no DXR 1.1, so SSGI drew its frames");
            ++skipped_tests;
        }
#endif
        passed &= expect("destroy realistic+shadow+gi presenter", d3d_backend_destroy(&presenter));
    }
    // A packet's first pass has no map yet: what it cached must not hide the map its last pass builds.
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_OFF);
    if (passed && (passed = expect("create replayed shadow presenter", d3d_backend_create(&config, &presenter)))) {
        unsigned char shadowed[3]{}, lit_px[3]{};
        if (!submitScene(presenter, 1u, true, false, false, false, false, 1u) ||
            !submitScene(presenter, 2u, true, false, false, true, true, 1u) ||
            !readPixel(0u, shadow_x, shadow_y, shadowed) || !readPixel(0u, lit_x, lit_y, lit_px) ||
            !shadowDarker(shadowed, lit_px)) {
            std::fprintf(stderr, "FAIL replayed shadow: shadowed=%u lit=%u\n", shadowed[1], lit_px[1]);
            passed = false;
        }
        passed &= expect("destroy replayed shadow presenter", d3d_backend_destroy(&presenter));
    }
    // A far wall must neither darken the floor nor hide the box's shadow behind its own. A near wall darkens it.
    for (const float distance : {18.0f, 6.0f}) {
        if (!passed || !(passed = expect("create far shadow presenter", d3d_backend_create(&config, &presenter)))) break;
        wall = distance;
        unsigned char shadowed[3]{}, lit_px[3]{};
        const bool read = submitScene(presenter, 1u, true) &&
            readPixel(0u, shadow_x, shadow_y, shadowed) && readPixel(0u, lit_x, lit_y, lit_px);
        if (!read || shadowDarker(shadowed, lit_px) != (distance > 14.0f)) {
            std::fprintf(stderr, "FAIL wall %.0f m away: under the box=%u beside it=%u\n", distance, shadowed[1], lit_px[1]);
            passed = false;
        }
        passed &= expect("destroy far shadow presenter", d3d_backend_destroy(&presenter));
    }

    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_ORIGINAL);
    recomp_d3d_presenter_set_anisotropy(0u);
    recomp_d3d_presenter_set_shadows_mode(RECOMP_D3D_SHADOWS_ORIGINAL);
    recomp_d3d_presenter_set_gi_mode(RECOMP_D3D_GI_OFF);
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "");
    DeleteFileA(path);
    _putenv_s("RECOMP_D3D_RTGI_STRENGTH", "");
    _putenv_s("RECOMP_D3D_MSAA", "");
    deleteDumpFrames(path, 9u);
    if (passed) std::puts("PASS realistic lighting, 16x AF, dynamic shadow map, SSGI and RTGI/fallback");
    return passed;
}

static bool testTexturePackMaterialAndReload()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "tp2", 0, path)) return false;
    const std::filesystem::path pack_root = std::filesystem::path(folder) /
        ("recomp_tp2_" + std::to_string(GetTickCount64()));
    std::error_code ec;
    std::filesystem::remove_all(pack_root, ec);
    std::filesystem::create_directories(pack_root / "replacement", ec);

    // 4x4 swizzled A8R8G8B8 guest texture (solid dark gray).
    std::vector<uint8_t> guest_tex(4u * 4u * 4u);
    for (size_t i = 0u; i < guest_tex.size(); i += 4u) {
        guest_tex[i + 0u] = 0x28u;
        guest_tex[i + 1u] = 0x28u;
        guest_tex[i + 2u] = 0x28u;
        guest_tex[i + 3u] = 0xffu;
    }
    const uint64_t key = recomp_texture_pack_key(0x06u, 4u, 4u, guest_tex.data(), guest_tex.size(), nullptr);
    const std::string base_name = recomp_texture_pack_file_name(0x06u, 4u, 4u, key, "dds");
    const std::string dump_png = recomp_texture_pack_file_name(0x06u, 4u, 4u, key, "png");
    const std::string stem = base_name.substr(0u, base_name.size() - 4u);

    const auto writeSolidDds = [](const std::filesystem::path &dst, uint8_t b, uint8_t g, uint8_t r, uint8_t a) {
        auto put32 = [](uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); };
        std::vector<uint8_t> dds(128u + 4u * 4u * 4u, 0u);
        std::memcpy(dds.data(), "DDS ", 4u);
        put32(dds.data() + 4u, 124u);
        put32(dds.data() + 8u, 0x100fu);
        put32(dds.data() + 12u, 4u);
        put32(dds.data() + 16u, 4u);
        put32(dds.data() + 20u, 16u);
        put32(dds.data() + 76u, 32u);
        put32(dds.data() + 80u, 0x41u);
        put32(dds.data() + 88u, 32u);
        put32(dds.data() + 92u, 0x00ff0000u);
        put32(dds.data() + 96u, 0x0000ff00u);
        put32(dds.data() + 100u, 0x000000ffu);
        put32(dds.data() + 104u, 0xff000000u);
        put32(dds.data() + 108u, 0x1000u);
        for (size_t i = 0u; i < 16u; ++i) {
            dds[128u + i * 4u + 0u] = b;
            dds[128u + i * 4u + 1u] = g;
            dds[128u + i * 4u + 2u] = r;
            dds[128u + i * 4u + 3u] = a;
        }
        std::ofstream out(dst, std::ios::binary);
        out.write(reinterpret_cast<const char *>(dds.data()), static_cast<std::streamsize>(dds.size()));
        return static_cast<bool>(out);
    };

    struct LitTexVertex { float x, y, z, nx, ny, nz, u, v; };
    const LitTexVertex quad[4] = {
        {-1.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 1.0f},
        { 1.0f, -1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 1.0f},
        { 1.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 1.0f, 0.0f},
        {-1.0f,  1.0f, 0.5f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f},
    };
    const uint16_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};

    // world_scale shrinks the quad's world size, as a camera close to a surface does. flat_uv gives
    // it one texture coordinate throughout, under perspective. Each kind is one draw of a packet
    // replayed over every frame, so what an earlier frame resolved must not outlive a reload.
    const auto submitQuad = [&](RecompD3dPresenter *presenter, uint32_t swap_id, float world_scale = 1.0f,
        bool flat_uv = false) -> bool {
        LitTexVertex vertices[4];
        std::copy(std::begin(quad), std::end(quad), vertices);
        if (flat_uv) for (LitTexVertex &vertex : vertices) { vertex.u = 1.0f / 3.0f; vertex.v = 0.7f; }
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        clear.data.clear.clear_depth = true;
        clear.data.clear.z = 1.0f;
        if (!expect("tp2 clear", d3d_backend_submit(presenter, &clear))) return false;

        RecompD3dPresenterCommand cmd{};
        cmd.type = RECOMP_D3D_PRESENTER_COMMAND_DRAW;
        auto &d = cmd.data.draw;
        d.fvf = 0x112u;
        d.primitive_type = 5u;
        d.vertex_bytes = vertices;
        d.vertex_count = 4u;
        d.vertex_stride = sizeof(LitTexVertex);
        d.index_bytes = indices;
        d.index_count = 6u;
        d.triangle_count = 2u;
        d.has_transform = true;
        d.transform[0] = d.transform[5] = d.transform[10] = d.transform[15] = 1.0f;
        if (flat_uv) { d.transform[3] = 0.37f; d.transform[7] = 0.23f; d.transform[10] = 0.5f; }
        d.cull_mode = RECOMP_D3D_CULL_NONE;
        d.blend.color_write_mask = 15u;
        d.depth.depth_test_enable = true;
        d.depth.depth_write_enable = true;
        d.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
        d.has_texture = true;
        d.texture.data = 0x00401000u;
        d.texture.format_byte = 0x06u;
        d.texture.width = 4u;
        d.texture.height = 4u;
        d.texture.mip_levels = 1u;
        d.texture.bits_per_pixel = 32u;
        d.texture.pitch = 16u;
        d.texture_bytes = guest_tex.data();
        d.texture_byte_count = static_cast<uint32_t>(guest_tex.size());
        d.directional.enabled = true;
        d.directional.count = 1u;
        d.directional.normalize = true;
        d.directional.normal_transforms[0][0] = d.directional.normal_transforms[0][5] =
            d.directional.normal_transforms[0][10] = d.directional.normal_transforms[0][15] = 1.0f;
        d.directional.world_transforms[0][0] = d.directional.world_transforms[0][5] =
            d.directional.world_transforms[0][10] = world_scale;
        d.directional.world_transforms[0][15] = 1.0f;
        d.directional.ambient_emissive[0] = d.directional.ambient_emissive[1] =
            d.directional.ambient_emissive[2] = 0.05f;
        d.directional.ambient_emissive[3] = 1.0f;
        d.directional.material_diffuse[0] = d.directional.material_diffuse[1] =
            d.directional.material_diffuse[2] = d.directional.material_diffuse[3] = 1.0f;
        // Directional light grazing from +X so a normal tilted +X brightens dramatically vs flat (0,0,-1).
        d.directional.directions[0][0] = 0.96f;
        d.directional.directions[0][1] = 0.0f;
        d.directional.directions[0][2] = -0.28f;
        d.directional.colors[0][0] = d.directional.colors[0][1] = d.directional.colors[0][2] = 0.8f;
        d.directional.colors[0][3] = 1.0f;
        d.directional.view[2] = -1.0f;
        d.directional.view[3] = 0.0f;
        d3d_backend_replay_draw(presenter, 1u, flat_uv ? 2u : world_scale != 1.0f ? 1u : 0u, false, true);
        if (!expect("tp2 draw", d3d_backend_submit(presenter, &cmd))) return false;

        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5u, swap_id};
        return expect("tp2 present", d3d_backend_submit(presenter, &present));
    };

    const auto readCenter = [&](unsigned frame, unsigned char bgr[3]) -> bool {
        return readDumpPixel(path, frame, 160, 120, bgr);
    };

    _putenv_s("RECOMP_TEXTURE_DUMP", "");
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "6");
    recomp_texture_pack_configure(pack_root.u8string());
    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_REALISTIC);

    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create tp2 presenter", d3d_backend_create(&config, &presenter));
    if (passed) {
        // Frame 1: original dark gray texture + single-frame async dump.
        recomp_texture_pack_request_frame_dump();
        passed &= submitQuad(presenter, 1u);
        recomp_texture_pack_flush_dumps();
        passed &= std::filesystem::is_regular_file(pack_root / "dumps" / "frame-1" / dump_png);
        unsigned char px0[3]{};
        passed &= readCenter(0u, px0);

        // Frame 2: hot-reload bright red albedo + emissive green sidecar + tilted normal + smooth roughness!
        const std::filesystem::path rep_albedo = pack_root / "replacement" / base_name;
        const std::filesystem::path rep_nrm = pack_root / "replacement" / (stem + "_nrm.dds");
        const std::filesystem::path rep_rough = pack_root / "replacement" / (stem + "_rough.dds");
        const std::filesystem::path rep_emit = pack_root / "replacement" / (stem + "_emissive.dds");
        passed &= writeSolidDds(rep_albedo, 16u, 16u, 220u, 255u) &&
            writeSolidDds(rep_nrm, 255u, 128u, 240u, 255u) &&
            writeSolidDds(rep_rough, 32u, 32u, 32u, 255u) &&
            writeSolidDds(rep_emit, 12u, 200u, 12u, 255u);
        recomp_texture_pack_request_reload();
        passed &= submitQuad(presenter, 2u);
        unsigned char px1[3]{};
        passed &= readCenter(1u, px1);
        if (passed) {
            // Albedo red + tilted normal boosted red channel; emissive sidecar added strong green (> 170).
            const bool reloaded_ok = px1[2] > px0[2] + 40 && px1[1] > px0[1] + 150;
            if (!reloaded_ok) {
                std::fprintf(stderr, "FAIL tp2 reload+sidecars: frame0 BGR=(%u,%u,%u) frame1 BGR=(%u,%u,%u)\n",
                    px0[0], px0[1], px0[2], px1[0], px1[1], px1[2]);
            }
            passed &= reloaded_ok;
        }

        // Frame 3: the normal map holds on a surface close to the camera, 0.01 world units wide.
        passed &= submitQuad(presenter, 3u, 0.005f);
        unsigned char close[3]{};
        passed &= readCenter(2u, close);
        if (passed && std::abs(int(close[2]) - int(px1[2])) > 6) {
            std::fprintf(stderr, "FAIL tp2 close-up normal map: red %u, expected about %u\n", close[2], px1[2]);
            passed = false;
        }

        // Frame 4: rounding in a constant texture coordinate must not turn into random normals.
        passed &= submitQuad(presenter, 4u, 1.0f, true);
        int low = 255, high = 0;
        for (int y = 100; passed && y < 140; y += 3) {
            for (int x = 140; passed && x < 180; x += 3) {
                unsigned char flat[3]{};
                passed &= readDumpPixel(path, 3u, x, y, flat);
                low = (std::min)(low, int(flat[2]));
                high = (std::max)(high, int(flat[2]));
            }
        }
        if (passed && high - low > 6) {
            std::fprintf(stderr, "FAIL tp2 constant UV speckle: red %d to %d\n", low, high);
            passed = false;
        }

        // Frame 5: the replayed draw keeps the material maps.
        passed &= submitQuad(presenter, 5u);
        unsigned char replayed[3]{};
        passed &= readCenter(4u, replayed);
        if (passed && std::memcmp(replayed, px1, sizeof px1) != 0) {
            std::fprintf(stderr, "FAIL tp2 replay: BGR=(%u,%u,%u), expected (%u,%u,%u)\n",
                replayed[0], replayed[1], replayed[2], px1[0], px1[1], px1[2]);
            passed = false;
        }

        // Frame 6: remove files and hot-reload -> restores original guest pixels.
        std::filesystem::remove(rep_albedo, ec);
        std::filesystem::remove(rep_nrm, ec);
        std::filesystem::remove(rep_rough, ec);
        std::filesystem::remove(rep_emit, ec);
        recomp_texture_pack_request_reload();
        passed &= submitQuad(presenter, 6u);
        unsigned char px2[3]{};
        passed &= readCenter(5u, px2);
        if (passed) {
            const bool restored_ok = std::abs(int(px2[0]) - int(px0[0])) <= 4 &&
                std::abs(int(px2[1]) - int(px0[1])) <= 4 &&
                std::abs(int(px2[2]) - int(px0[2])) <= 4;
            if (!restored_ok) {
                std::fprintf(stderr, "FAIL tp2 restore: frame0 BGR=(%u,%u,%u) frame5 BGR=(%u,%u,%u)\n",
                    px0[0], px0[1], px0[2], px2[0], px2[1], px2[2]);
            }
            passed &= restored_ok;
        }

        passed &= expect("destroy tp2 presenter", d3d_backend_destroy(&presenter));
    }

    recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_ORIGINAL);
    recomp_texture_pack_configure("");
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "");
    DeleteFileA(path);
    deleteDumpFrames(path, 6u);
    std::filesystem::remove_all(pack_root, ec);
    if (passed) std::puts("PASS texture pack hot reload, material sidecars and async frame dump");
    return passed;
}
