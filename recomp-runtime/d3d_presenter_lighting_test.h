// SPDX-License-Identifier: GPL-3.0-or-later
/* d3d_presenter_thread_test.cpp includes this after its helpers (config,
   expect, clearCommand); it sits in its own file to keep that one under
   public-export.json's file size limit. */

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
        for (unsigned i = 0; i < 2; ++i) {
            unsigned char bgr[3]{};
            passed &= readBmpPixel(path, i == 0 ? 80 : 240, 120, bgr);
            for (unsigned c = 0; c < 3; ++c) {
                const bool pixel_ok = i == 0 ? std::abs(int(bgr[c]) - 26) <= 2 : bgr[c] > 180;
                if (!pixel_ok) std::fprintf(stderr, "FAIL per-pixel lighting %u channel=%u actual=%u\n", i, c, bgr[c]);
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
