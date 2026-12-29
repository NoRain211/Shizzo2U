// SPDX-License-Identifier: GPL-3.0-or-later
/* d3d_presenter_thread_test.cpp includes this after its helpers (config,
   expect, clearCommand); it sits in its own file to keep that one under
   public-export.json's file size limit. */

#include "texture_pack.h"

static bool testLighting()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "lit", 0, path)) return false;
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create lighting", d3d_backend_create(&config, &presenter));
    if (passed) {
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("lighting clear", d3d_backend_submit(presenter, &clear));
        for (unsigned i = 0; i < 24 && passed; ++i) {
            struct Vertex { float x, y, z, nx, ny, nz, u, v; };
            Vertex vertices[] = {
                {-0.1f, 0.1f, 0.5f, 0, 0, 1, 0, 0}, {0.1f, 0.1f, 0.5f, 0, 0, 1, 1, 0},
                {-0.1f, -0.1f, 0.5f, 0, 0, 1, 0, 1}, {0.1f, -0.1f, 0.5f, 0, 0, 1, 1, 1}};
            const uint16_t indices[] = {0, 1, 2, 3};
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
            draw.transform[0] = draw.transform[5] = 1.5f;
            draw.transform[10] = draw.transform[15] = 1;
            draw.transform[12] = -0.75f + 0.5f * (i % 4);
            draw.transform[13] = i < 4 ? 0.5f : -0.5f;
            draw.depth.alpha_test_enable = true;
            draw.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
            draw.depth.alpha_ref = 128;
            auto &light = draw.directional;
            light.enabled = i != 5;
            light.stage_mode = light.normalize = true;
            light.count = 1;
            for (unsigned j = 0; j < 16; j += 5)
                light.normal_transforms[0][j] = light.world_transforms[0][j] = 1;
            const float base[] = {0.1f, 0.05f, 0.025f, 0};
            const float material[] = {0.5f, 0.25f, 0.75f, 0.75f};
            const float color[] = {0.6f, 0.8f, 0.4f, 0};
            const float ambient[] = {0.025f, 0.05f, 0.075f, 0};
            std::memcpy(light.ambient_emissive, base, sizeof base);
            std::memcpy(light.material_diffuse, material, sizeof material);
            std::memcpy(light.colors[0], color, sizeof color);
            std::memcpy(light.ambient[0], ambient, sizeof ambient);
            light.directions[0][2] = 1;
            if (i == 1) for (auto &vertex : vertices) vertex.nz = -1;
            if (i == 2 || i == 3) {
                light.world_transforms[0][14] = 1;
                light.positions[0][2] = 3.5f;
                light.positions[0][3] = 1;
                light.attenuation[0][0] = 1;
                light.attenuation[0][1] = 0.5f;
                light.attenuation[0][3] = i == 2 ? 3.0f : 1.0f;
            }
            if (i == 4 || i == 8 || i == 11) {
                if (i == 4) {
                    std::memset(light.colors, 0, sizeof light.colors);
                    std::memset(light.ambient, 0, sizeof light.ambient);
                }
                for (unsigned j = 0; j < 3; ++j)
                    light.specular[0][j] = i == 4 ? 0.2f + j * 0.1f : 0.05f + j * 0.05f;
                light.view[2] = 1;
                light.view[3] = 8;
            }
            if (i == 6) light.material_diffuse[3] = 0.25f;
            if (i == 7) {
                for (auto &vertex : vertices) { vertex.nx = 2; vertex.nz = 0; }
                light.normal_transforms[0][0] = light.normal_transforms[0][10] = 0;
                light.normal_transforms[0][2] = 1;
            }
            const bool vertex_diffuse = (i >= 9 && i < 14 && i != 11) || (i >= 16 && i < 18);
            const uint32_t base_pixel = i >= 20 ? ((i & 1u) ? 0xffc08040u : 0x00c08040u)
                : i >= 18 ? 0x000000ffu : i >= 14 ? 0x80c08040u : vertex_diffuse ? 0xc080e0ffu : 0x800000ffu;
            const uint32_t environment_pixel = i == 12 ? 0u : i == 13 ? 0xff804020u
                : vertex_diffuse ? 0x80ff8000u : 0x40ff0000u;
            if (i >= 8 && i < 14) {
                draw.transform[0] = 0.75f;
                draw.transform[12] = -5.0f / 6.0f + (i - 8) / 3.0f;
                draw.transform[13] = 0;
                draw.depth.alpha_test_enable = false;
                draw.blend.blend_enable = true;
                draw.blend.src_factor = RECOMP_D3D_BLEND_SRC_ALPHA;
                draw.blend.dst_factor = RECOMP_D3D_BLEND_INV_SRC_ALPHA;
                draw.has_texture = draw.has_reflection = draw.reflection_mesh_uv = true;
                draw.reflection_premultiplied = i >= 10;
                draw.texture.data = 0x1000u;
                draw.texture.format_byte = RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8;
                draw.texture.bits_per_pixel = 32;
                draw.texture.width = draw.texture.height = 1;
                draw.texture_bytes = &base_pixel;
                draw.texture_byte_count = sizeof base_pixel;
                draw.reflection_texture = draw.texture;
                draw.reflection_texture.data = 0x2000u;
                draw.reflection_bytes = &environment_pixel;
                draw.reflection_byte_count = sizeof environment_pixel;
                std::memcpy(draw.reflection_diffuse, material, sizeof material);
            }
            if (i >= 14 && i < 18) {
                draw.transform[12] = (i & 1) ? 0.5f : -0.5f;
                draw.transform[13] = i >= 16 ? -0.85f : 0.85f;
                draw.depth.alpha_test_enable = false;
                draw.blend.blend_enable = true;
                draw.blend.src_factor = RECOMP_D3D_BLEND_SRC_ALPHA;
                draw.blend.dst_factor = RECOMP_D3D_BLEND_INV_SRC_ALPHA;
                draw.has_texture = true;
                draw.texture.data = 0x3000u;
                draw.texture.format_byte = RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8;
                draw.texture.bits_per_pixel = 32;
                draw.texture.width = draw.texture.height = 1;
                draw.texture_bytes = &base_pixel;
                draw.texture_byte_count = sizeof base_pixel;
                draw.texture_factor = 0x804080c0u;
                light.stage[0] = light.stage[2] = 1;
                light.stage[1] = 2;
                light.stage[3] = i == 17 ? 1 : 2;
                if (i == 15) {
                    light.specular[0][0] = 0.2f;
                    light.specular[0][1] = 0.1f;
                    light.specular[0][2] = 0.05f;
                    light.view[2] = 1;
                    light.view[3] = 8;
                }
            }
            if (i >= 18) {
                draw.transform[12] = (i & 1) ? 0.5f : -0.5f;
                draw.transform[13] = 0.25f;
                draw.transform[5] = 0.4f;
                draw.has_texture = true;
                draw.texture.data = 0x4000u;
                draw.texture.format_byte = RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8;
                draw.texture.bits_per_pixel = 32;
                draw.texture.width = draw.texture.height = 1;
                draw.texture_bytes = &base_pixel;
                draw.texture_byte_count = sizeof base_pixel;
                draw.alpha_kill = i == 19;
                light.stage[1] = light.stage[3] = 1;
            }
            if (i >= 20) {
                // SELECTARG1/2(TFACTOR) alpha ignores both texture and lit alpha.
                draw.transform[12] = -0.75f + 0.5f * (i - 20u);
                draw.transform[13] = 1.0f - 2.0f * 148.0f / 240.0f;
                draw.texture.data = 0x5000u + i * 4u;
                draw.texture_factor = i < 22 ? 0x804080c0u : 0x404080c0u;
                light.material_diffuse[3] = (i == 20 || i == 23) ? 0.125f : 0.875f;
                light.stage[0] = 1;
                light.stage[1] = light.stage[3] = 2;
                light.stage[2] = 0;
                draw.depth.alpha_func = RECOMP_D3D_COMPARE_EQUAL;
                draw.depth.alpha_ref = i < 22 ? 128 : 64;
                draw.blend.blend_enable = true;
                draw.blend.src_factor = RECOMP_D3D_BLEND_SRC_ALPHA;
                draw.blend.dst_factor = RECOMP_D3D_BLEND_INV_SRC_ALPHA;
            }
            struct DiffuseVertex { float x, y, z; uint32_t diffuse; float u, v; };
            DiffuseVertex diffuse_vertices[4]{};
            if (vertex_diffuse) {
                for (unsigned j = 0; j < 4; ++j)
                    diffuse_vertices[j] = {vertices[j].x, vertices[j].y, vertices[j].z,
                        i >= 16 ? 0x4080ffc0u : 0x8080ffc0u, vertices[j].u, vertices[j].v};
                draw.fvf = 0x142u;
                draw.vertex_stride = sizeof(DiffuseVertex);
                draw.vertex_bytes = diffuse_vertices;
                light.enabled = false;
            }
            if (i == 8) {
                draw.program_alpha_mask = true;
                passed &= expect("reflection mask overlap", d3d_backend_submit(presenter, &command),
                    RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND);
                draw.program_alpha_mask = false;
            }
            passed &= expect("lighting draw", d3d_backend_submit(presenter, &command));
        }
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("lighting present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy lighting", d3d_backend_destroy(&presenter));
        if (FILE *file = std::fopen(path, "rb")) {
            const int expected[][3] = {{102, 77, 108}, {26, 26, 32}, {54, 45, 67}, {6, 13, 26},
                {108, 89, 77}, {255, 0, 0}, {0, 0, 0}, {102, 77, 108}, {30, 7, 10}, {21, 39, 21},
                {33, 83, 44}, {46, 10, 48}, {36, 42, 12}, {12, 32, 32}, {12, 16, 12}, {15, 23, 25}, {12, 16, 12}, {6, 8, 6}, {102, 77, 108}, {0, 0, 0},
                {24, 32, 24}, {24, 32, 24}, {12, 16, 12}, {12, 16, 12}};
            // SRC_ALPHA over black checks reflection alpha as well as RGB. PM clamps before diffuse.
            for (unsigned i = 0; i < 24; ++i) {
                unsigned char bgr[3]{};
                const unsigned x = i >= 20 ? 40 + 80 * (i - 20) : i >= 14 ? 80 + 160 * (i & 1)
                    : i >= 8 ? (160 * (i - 8) + 80) / 3 : 40 + 80 * (i % 4);
                const unsigned y = i >= 20 ? 148 : i >= 18 ? 90 : i >= 16 ? 222 : i >= 14 ? 18 : i >= 8 ? 120 : 60 + 120 * (i / 4);
                std::fseek(file, 54 + (239 - y) * 960 + x * 3, SEEK_SET);
                passed &= std::fread(bgr, 1, 3, file) == 3;
                for (unsigned c = 0; c < 3; ++c) {
                    const bool pixel_ok = std::abs(int(bgr[c]) - expected[i][c]) <= 1;
                    if (!pixel_ok) std::fprintf(stderr, "FAIL lighting pixel %u channel=%u actual=%u expected=%d\n",
                        i, c, bgr[c], expected[i][c]);
                    passed &= pixel_ok;
                }
            }
            std::fclose(file);
        } else passed = false;
    }
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    DeleteFileA(path);
    if (passed) std::puts("PASS native lighting, normal and premultiplied reflections, stage saturation and alpha endpoints");
    return passed;
}

/* A point light over the middle of a quad, out of range of its corners: per vertex the
   middle keeps only the emissive base; per pixel it lights up. Left is Original, right Per-pixel. */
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
            recomp_d3d_presenter_set_per_pixel_lighting(i == 1);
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
        recomp_d3d_presenter_set_per_pixel_lighting(false);
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("per-pixel lighting present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy per-pixel lighting", d3d_backend_destroy(&presenter));
        if (FILE *file = std::fopen(path, "rb")) {
            const int expected[] = {26, 230};
            for (unsigned i = 0; i < 2; ++i) {
                unsigned char bgr[3]{};
                std::fseek(file, 54 + (239 - 120) * 960 + (i == 0 ? 80 : 240) * 3, SEEK_SET);
                passed &= std::fread(bgr, 1, 3, file) == 3;
                for (unsigned c = 0; c < 3; ++c) {
                    const bool pixel_ok = std::abs(int(bgr[c]) - expected[i]) <= 2;
                    if (!pixel_ok) std::fprintf(stderr, "FAIL per-pixel lighting %u channel=%u actual=%u expected=%d\n",
                        i, c, bgr[c], expected[i]);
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

/* A side light grazing a quad facing the viewer: flat, the left quad keeps
   only the emissive base; the right quad's texture has a normal map tilted
   toward +u and up the image (toward the light), which lights it per pixel.
   A wrong sign on either axis turns it away and leaves it dark. */
static bool testMaterialMaps()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "mat", 0, path)) return false;
    const std::filesystem::path maps = std::filesystem::path(path).concat(".maps");
    std::filesystem::create_directories(maps);
    // One white BC1 block per texture; the second differs only in an unused endpoint.
    const uint32_t flat_texels[2] = {0xfffeffffu, 0u}, mapped_texels[2] = {0xffffffffu, 0u};
    const uint64_t key = recomp_texture_pack_key(0x0cu, 4u, 4u, mapped_texels, 8u, nullptr);
    std::string name = recomp_texture_pack_file_name(0x0cu, 4u, 4u, key, "dds");
    name.insert(name.size() - 4u, "_n");
    {
        uint32_t dds[32 + 16] = {};
        const uint32_t header[] = {0x20534444u, 124u, 0x100fu, 4u, 4u, 16u};
        std::memcpy(dds, header, sizeof header);
        const uint32_t format[] = {32u, 0x41u, 0u, 32u, 0x00ff0000u, 0x0000ff00u, 0x000000ffu, 0xff000000u, 0x1000u};
        std::memcpy(dds + 19, format, sizeof format);
        for (unsigned i = 0; i < 16; ++i) dds[32 + i] = 0xffdada80u;  // BGRA: red x and green y = 218/255*2-1
        std::ofstream(maps / name, std::ios::binary).write(reinterpret_cast<const char *>(dds), sizeof dds);
    }
    recomp_texture_pack_configure((maps / "textures").u8string());
    recomp_texture_pack_add_materials(maps.u8string());
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    RecompD3dPresenter *presenter = nullptr;
    bool passed = recomp_texture_pack_materials() &&
        expect("create material maps", d3d_backend_create(&config, &presenter));
    if (!recomp_texture_pack_materials()) std::fputs("FAIL material maps not indexed\n", stderr);
    if (passed) {
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("material maps clear", d3d_backend_submit(presenter, &clear));
        struct Vertex { float x, y, z, nx, ny, nz, u, v; };
        const Vertex vertices[] = {
            {-0.4f, 0.4f, 0.5f, 0, 0, 1, 0, 0}, {0.4f, 0.4f, 0.5f, 0, 0, 1, 1, 0},
            {-0.4f, -0.4f, 0.5f, 0, 0, 1, 0, 1}, {0.4f, -0.4f, 0.5f, 0, 0, 1, 1, 1}};
        const uint16_t indices[] = {0, 1, 2, 3};
        for (unsigned i = 0; i < 2 && passed; ++i) {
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
            draw.has_texture = true;
            draw.texture.format_byte = RECOMP_D3D_TEXTURE_FORMAT_DXT1;
            draw.texture.bits_per_pixel = 4;
            draw.texture.width = draw.texture.height = 4;
            draw.texture.mip_levels = 1;
            draw.texture.data = i == 0 ? 0x1000u : 0x2000u;
            draw.texture_bytes = i == 0 ? flat_texels : mapped_texels;
            draw.texture_byte_count = 8u;
            draw.has_transform = true;
            draw.transform[0] = draw.transform[5] = draw.transform[10] = draw.transform[15] = 1;
            draw.transform[12] = i == 0 ? -0.5f : 0.5f;
            auto &light = draw.directional;
            light.enabled = light.normalize = true;
            light.count = 1;
            for (unsigned j = 0; j < 16; j += 5)
                light.normal_transforms[0][j] = light.world_transforms[0][j] = 1;
            const float base[] = {0.1f, 0.1f, 0.1f, 0}, material[] = {1, 1, 1, 1}, color[] = {0.8f, 0.8f, 0.8f, 0};
            std::memcpy(light.ambient_emissive, base, sizeof base);
            std::memcpy(light.material_diffuse, material, sizeof material);
            std::memcpy(light.colors[0], color, sizeof color);
            light.directions[0][0] = 0.6f;  // toward the light, grazing the flat quad
            light.directions[0][1] = 0.8f;
            passed &= expect("material maps draw", d3d_backend_submit(presenter, &command));
        }
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("material maps present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy material maps", d3d_backend_destroy(&presenter));
        if (FILE *file = std::fopen(path, "rb")) {
            const int expected[] = {26, 227};  // 0.1 base; 0.1 + 0.8 * dot((0.71, 0.71, 0), (0.6, 0.8, 0))
            for (unsigned i = 0; i < 2; ++i) {
                unsigned char bgr[3]{};
                std::fseek(file, 54 + (239 - 120) * 960 + (i == 0 ? 80 : 240) * 3, SEEK_SET);
                passed &= std::fread(bgr, 1, 3, file) == 3;
                for (unsigned c = 0; c < 3; ++c) {
                    const bool pixel_ok = std::abs(int(bgr[c]) - expected[i]) <= 3;
                    if (!pixel_ok) std::fprintf(stderr, "FAIL material maps %u channel=%u actual=%u expected=%d\n",
                        i, c, bgr[c], expected[i]);
                    passed &= pixel_ok;
                }
            }
            std::fclose(file);
        } else passed = false;
    }
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    recomp_texture_pack_configure((maps / "textures").u8string());
    std::error_code error;
    std::filesystem::remove_all(maps, error);
    DeleteFileA(path);
    if (passed) std::puts("PASS material maps turn a flat quad's normal toward a grazing light");
    return passed;
}
