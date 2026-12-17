// SPDX-License-Identifier: GPL-3.0-or-later
/* Direct3D 11 device recovery test. d3d_presenter_thread_test.cpp includes this
   before testMipSampler to stay under public-export.json's size limit. */

/* A lost device is made again in the same window: the counts the guest waits
   for still resolve, an open count resolves as 0 pixels, and a cached texture
   uploads again. */
static bool testDeviceRecovery()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "dev", 0, path)) return false;
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create device recovery", d3d_backend_create(&config, &presenter));
    if (passed && d3d_backend_uses_warp(presenter)) {
        ++skipped_tests;
        std::puts("SKIP device recovery: startup uses WARP");
        passed &= expect("destroy device recovery", d3d_backend_destroy(&presenter));
        _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
        std::remove(path);
        return passed;
    }
    bool recovered = false;
    if (passed) {
        struct Vertex { float x, y, z, rhw; uint32_t diffuse; float u, v; };
        const Vertex vertices[] = {
            {100, 60, 0.25f, 1, ~0u, 0, 0}, {200, 60, 0.25f, 1, ~0u, 1, 0},
            {100, 160, 0.25f, 1, ~0u, 0, 1}, {200, 160, 0.25f, 1, ~0u, 1, 1},
        };
        const uint16_t indices[] = {0, 1, 2, 3};
        const uint32_t texel = 0xff00ff00u;
        RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
        auto &draw = command.data.draw;
        draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
        draw.index_count = draw.vertex_count = 4;
        draw.triangle_count = 2;
        draw.vertex_stride = sizeof(Vertex);
        draw.fvf = 0x144u;
        draw.vertex_bytes = vertices;
        draw.index_bytes = indices;
        draw.blend.color_write_mask = 15;
        draw.has_texture = true;
        draw.texture.format_byte = 0x12u;
        draw.texture.linear = true;
        draw.texture.bits_per_pixel = 32;
        draw.texture.width = draw.texture.height = draw.texture.mip_levels = 1;
        draw.texture.pitch = 4;
        draw.texture.data = 0x2000u;
        draw.texture_bytes = &texel;
        draw.texture_byte_count = sizeof texel;
        auto clear = clearCommand();
        RecompD3dPresenterCommand begin{RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_BEGIN};
        RecompD3dPresenterCommand end{RECOMP_D3D_PRESENTER_COMMAND_VISIBILITY_END};
        end.data.visibility_index = 3u;
        passed &= expect("clear before loss", d3d_backend_submit(presenter, &clear));
        passed &= expect("begin before loss", d3d_backend_submit(presenter, &begin));
        passed &= expect("draw before loss", d3d_backend_submit(presenter, &command));
        passed &= expect("end before loss", d3d_backend_submit(presenter, &end));
        passed &= expect("open before loss", d3d_backend_submit(presenter, &begin));
        if (passed) {
            recovered = d3d_backend_recover_device(presenter);
            if (!recovered) {
                std::fprintf(stderr, "FAIL device recovery made no device\n");
                passed = false;
            }
        }
        if (recovered) {
            uint32_t index = 0u, pixels = 1u;
            if (d3d_backend_poll_visibility(presenter, &index, &pixels) != D3D_BACKEND_VISIBILITY_READY ||
                index != 3u || pixels != 0u) {
                std::fprintf(stderr, "FAIL lost count index=%u pixels=%u\n", index, pixels);
                passed = false;
            }
            end.data.visibility_index = 4u;
            passed &= expect("end after loss", d3d_backend_submit(presenter, &end));
            passed &= expect("clear after loss", d3d_backend_submit(presenter, &clear));
            passed &= expect("draw after loss", d3d_backend_submit(presenter, &command));
            RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
            present.data.present = {5, 1};
            passed &= expect("present after loss", d3d_backend_submit(presenter, &present));
            D3dBackendVisibilityPoll state = D3D_BACKEND_VISIBILITY_PENDING;
            pixels = 1u;
            const ULONGLONG deadline = GetTickCount64() + 5000u;
            while (state == D3D_BACKEND_VISIBILITY_PENDING && GetTickCount64() < deadline)
                state = d3d_backend_poll_visibility(presenter, &index, &pixels);
            if (state != D3D_BACKEND_VISIBILITY_READY || index != 4u || pixels != 0u) {
                std::fprintf(stderr, "FAIL interrupted count state=%d index=%u pixels=%u\n",
                    static_cast<int>(state), index, pixels);
                passed = false;
            }
        }
        passed &= expect("destroy device recovery", d3d_backend_destroy(&presenter));
        if (recovered) {
            unsigned char inside[3]{}, outside[3]{};
            if (FILE *file = std::fopen(path, "rb")) {
                std::fseek(file, 54 + (240 - 1 - 110) * 320 * 3 + 150 * 3, SEEK_SET);
                passed &= std::fread(inside, 1, 3, file) == 3;
                std::fseek(file, 54 + (240 - 1 - 20) * 320 * 3 + 20 * 3, SEEK_SET);
                passed &= std::fread(outside, 1, 3, file) == 3;
                std::fclose(file);
            } else {
                passed = false;
            }
            const bool green = inside[1] > 245 && inside[0] < 10 && inside[2] < 10;
            const bool cleared = std::abs(outside[0] - 0x60) < 4 && std::abs(outside[1] - 0x40) < 4 &&
                std::abs(outside[2] - 0x20) < 4;
            if (!green || !cleared) {
                std::fprintf(stderr, "FAIL recovered frame inside=%02x%02x%02x outside=%02x%02x%02x\n",
                    inside[2], inside[1], inside[0], outside[2], outside[1], outside[0]);
                passed = false;
            }
        }
    }
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    std::remove(path);
    if (passed) std::puts("PASS a lost device is made again and draws the next frame");
    return passed;
}
