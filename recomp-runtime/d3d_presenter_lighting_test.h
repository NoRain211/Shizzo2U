// SPDX-License-Identifier: GPL-3.0-or-later
/* d3d_presenter_thread_test.cpp includes this after its helpers (config,
   expect, clearCommand); it sits in its own file to keep that one under
   public-export.json's file size limit. */

static void deleteDumpFrames(const char *base, unsigned count)
{
    for (unsigned i = 0u; i < count; ++i) {
        char dump_path[MAX_PATH + 32];
        std::snprintf(dump_path, sizeof dump_path, "%s.%03u.bmp", base, i);
        DeleteFileA(dump_path);
    }
}

/* A point light over the middle of a quad, out of range of its corners: per vertex the
   middle keeps only the emissive base; per pixel it lights up. Left is Original, right Realistic. */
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
            recomp_d3d_presenter_set_lighting_mode(i == 1 ? RECOMP_D3D_LIGHTING_REALISTIC : RECOMP_D3D_LIGHTING_ORIGINAL);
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
        recomp_d3d_presenter_set_lighting_mode(RECOMP_D3D_LIGHTING_ORIGINAL);
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("per-pixel lighting present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy per-pixel lighting", d3d_backend_destroy(&presenter));
        if (FILE *file = std::fopen(path, "rb")) {
            for (unsigned i = 0; i < 2; ++i) {
                unsigned char bgr[3]{};
                std::fseek(file, 54 + (239 - 120) * 960 + (i == 0 ? 80 : 240) * 3, SEEK_SET);
                passed &= std::fread(bgr, 1, 3, file) == 3;
                for (unsigned c = 0; c < 3; ++c) {
                    const bool pixel_ok = i == 0 ? std::abs(int(bgr[c]) - 26) <= 2 : bgr[c] > 180;
                    if (!pixel_ok) std::fprintf(stderr, "FAIL per-pixel lighting %u channel=%u actual=%u\n", i, c, bgr[c]);
                    passed &= pixel_ok;
                }
            }
            std::fclose(file);
        } else passed = false;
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
