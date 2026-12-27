// SPDX-License-Identifier: GPL-3.0-or-later
/* The heat haze snapshot test. d3d_presenter_thread_test.cpp includes this after
   testDistortion to stay under public-export.json's size limit. */

// A haze draw reads the back buffer with every earlier draw but other haze in it; a later plain reader sees the haze too.
static bool testHazeSnapshot()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "hzs", 0, path)) return false;
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create haze snapshot", d3d_backend_create(&config, &presenter));
    if (passed) {
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("haze clear", d3d_backend_submit(presenter, &clear));
        const uint16_t indices[] = {0, 1, 2, 3};
        const uint32_t normal = 0xffff8080u;  // n = (1, 0, 0), as testDistortion
        // A 40x40 quad at x, y: a sprite in color, or one reading the back buffer at from_x, from_y.
        const auto quad = [&](float x, float y, uint32_t color, float from_x, float from_y, bool haze, bool offscreen = false) {
            float vertices[4][12]{};
            uint32_t stride = 5u;
            for (unsigned i = 0; i < 4; ++i) {
                const float corner[4] = {x + (i & 1) * 40.0f, y + (i >> 1) * 40.0f, 0.5f, 1.0f};
                float *v = vertices[0] + i * (haze ? 12u : from_x != 0.0f ? 7u : 5u);
                std::memcpy(v, corner, sizeof corner);
                if (haze) {
                    const float uv[8] = {0.5f, 0.5f, from_x, 4, 0, from_y, 4, 4};
                    std::memcpy(v + 4, uv, sizeof uv);
                    stride = 12u;
                } else {
                    std::memcpy(v + 4, &color, 4u);
                    if (from_x != 0.0f) {
                        v[5] = from_x;
                        v[6] = from_y;
                        stride = 7u;
                    }
                }
            }
            RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
            auto &draw = command.data.draw;
            draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
            draw.index_count = draw.vertex_count = 4;
            draw.triangle_count = 2;
            draw.vertex_stride = stride * 4u;
            draw.fvf = haze ? 0x404u : from_x != 0.0f ? 0x144u : 0x44u;
            draw.vertex_bytes = vertices;
            draw.index_bytes = indices;
            draw.blend.color_write_mask = 15;
            draw.address_u = draw.address_v = 3;
            if (from_x != 0.0f) {
                draw.has_texture = draw.texture_is_backbuffer = true;
                draw.texture.format_byte = 0x12u;
                draw.texture.bits_per_pixel = 32;
                draw.texture.width = 320; draw.texture.height = 240; draw.texture.pitch = 1280;
                draw.texture.linear = true;
                draw.directional.stage_mode = true;
                draw.directional.stage[0] = draw.directional.stage[3] = 1;
            }
            if (offscreen) {
                draw.target.offscreen = draw.target.no_depth = true;
                draw.target.color.data = 0x10000u;
                draw.target.color.format_byte = RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8;
                draw.target.color.width = draw.target.color.height = 64u;
            }
            if (haze) {
                draw.reflection_texture.format_byte = RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8;
                draw.reflection_texture.bits_per_pixel = 32;
                draw.reflection_texture.width = draw.reflection_texture.height = 1;
                draw.reflection_texture.mip_levels = 1;
                draw.reflection_texture.data = 0x3000u;
                draw.reflection_bytes = &normal;
                draw.reflection_byte_count = sizeof normal;
                draw.reflection_address_u = draw.reflection_address_v = 3;
                draw.distortion = true;
            }
            return expect("haze snapshot draw", d3d_backend_submit(presenter, &command));
        };
        passed &= quad(20, 20, 0xffff0000u, 0, 0, false);    // a red sprite, without depth writes
        passed &= quad(20, 100, 0, 40, 40, true);            // haze over it
        passed &= quad(20, 20, 0xff00ff00u, 0, 0, false);    // a green sprite on top
        passed &= quad(80, 100, 0, 40, 40, true);            // haze over that
        passed &= quad(140, 100, 0, 100, 120, false);        // a plain read of the last haze
        passed &= quad(200, 100, 0, 40, 40, true);           // haze
        passed &= quad(0, 0, 0xffff0000u, 0, 0, false, true); // a sprite in another target
        passed &= quad(260, 100, 0, 220, 120, true);         // haze over the haze before it
        passed &= quad(260, 180, 0, 280, 120, true);         // haze right after: shares that copy, so it misses the last haze
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5, 1};
        passed &= expect("haze snapshot present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy haze snapshot", d3d_backend_destroy(&presenter));
        if (FILE *file = std::fopen(path, "rb")) {
            const char *names[] = {"haze over red", "haze over green", "plain read of haze", "haze", "haze after an offscreen draw", "shared copy"};
            for (unsigned i = 0; i < 6; ++i) {
                unsigned char bgr[3]{};
                std::fseek(file, 54 + (239 - (i == 5 ? 200 : 120)) * 960 + (i == 5 ? 280 : 40 + i * 60) * 3, SEEK_SET);
                passed &= std::fread(bgr, 1, 3, file) == 3;
                const bool pixel_ok = bgr[0] < 10 && (i == 5 ? bgr[1] < 10 && bgr[2] < 10
                    : i == 0 ? bgr[2] > 245 && bgr[1] < 10 : bgr[1] > 245 && bgr[2] < 10);
                if (!pixel_ok) std::fprintf(stderr, "FAIL %s BGR=%u,%u,%u\n", names[i], bgr[0], bgr[1], bgr[2]);
                passed &= pixel_ok;
            }
            std::fclose(file);
        } else passed = false;
    }
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    DeleteFileA(path);
    if (passed) std::puts("PASS haze reads the sprites drawn before it, and later readers see the haze");
    return passed;
}
