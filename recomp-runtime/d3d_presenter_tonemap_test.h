// SPDX-License-Identifier: GPL-3.0-or-later
/* The SDL_GPU presenter's HDR tone mapping GPU tests.
   d3d_presenter_thread_test.cpp includes this before main, after its helpers
   (config, expect, clearCommand); it sits in its own file to keep that one
   under public-export.json's file size limit. */

#include "d3d_tonemap.h"

namespace {

bool readBmpPixel(const char *path, uint32_t x, uint32_t y, unsigned char bgr[3])
{
    FILE *file = std::fopen(path, "rb");
    if (file == nullptr) return false;
    std::fseek(file, 54 + static_cast<long>(239u - y) * 960L + static_cast<long>(x) * 3L, SEEK_SET);
    const bool ok = std::fread(bgr, 1, 3, file) == 3u;
    std::fclose(file);
    return ok;
}

RecompD3dPresenterCommand makeTonemapQuad(float x0, float x1, uint32_t color,
    bool additive, RecompD3dBlendOp op = RECOMP_D3D_BLEND_OP_ADD)
{
    struct Vertex { float x, y, z, rhw; uint32_t diffuse; };
    static thread_local Vertex quads[8][4];
    static thread_local unsigned slot = 0u;
    static const uint16_t indices[] = {0u, 1u, 2u, 3u};
    Vertex *v = quads[slot++ & 7u];
    v[0] = {x0, 0.0f, 0.5f, 1.0f, color};
    v[1] = {x1, 0.0f, 0.5f, 1.0f, color};
    v[2] = {x0, 240.0f, 0.5f, 1.0f, color};
    v[3] = {x1, 240.0f, 0.5f, 1.0f, color};
    RecompD3dPresenterCommand cmd{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
    auto &draw = cmd.data.draw;
    draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
    draw.index_count = draw.vertex_count = 4u;
    draw.triangle_count = 2u;
    draw.vertex_stride = sizeof(Vertex);
    draw.fvf = 0x44u;
    draw.vertex_bytes = v;
    draw.index_bytes = indices;
    draw.blend.color_write_mask = 15u;
    if (additive || op != RECOMP_D3D_BLEND_OP_ADD) {
        draw.blend.blend_enable = true;
        draw.blend.src_factor = RECOMP_D3D_BLEND_ONE;
        draw.blend.dst_factor = RECOMP_D3D_BLEND_ONE;
        draw.blend.op = op;
    }
    return cmd;
}

} // namespace

/* Four vertical bands: mid-grey (0.5), diffuse white (1.0), additive white (2.0),
   and additive saturated red (2.0, 0, 0). Off clips band 1 and 2 identically;
   Neutral keeps midtones authentic and separates >1.0 highlights smoothly;
   Filmic (AgX) applies a softer shoulder and stronger chroma roll-off. */
static bool testTonemapHighlights()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "hdt", 0, path)) return false;
    struct Cleanup {
        const char *file;
        ~Cleanup()
        {
            _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
            _putenv_s("RECOMP_D3D_TONEMAP", "");
            _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
            DeleteFileA(file);
        }
    } cleanup{path};
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_HDR_OUTPUT", "0");

    bool passed = true;
    unsigned char pixels[3][4][3]{};
    static const char *const modes[3] = {"off", "neutral", "filmic"};
    for (unsigned m = 0u; m < 3u && passed; ++m) {
        _putenv_s("RECOMP_D3D_TONEMAP", modes[m]);
        RecompD3dPresenter *presenter = nullptr;
        passed &= expect("create tonemap", d3d_backend_create(&config, &presenter));
        if (presenter == nullptr) continue;
        if (d3d_backend_fp16_active(presenter) != (m != 0u)) {
            std::fprintf(stderr, "FAIL tonemap %s fp16_active mismatch\n", modes[m]);
            passed = false;
        }
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("tonemap clear", d3d_backend_submit(presenter, &clear));
        auto band0 = makeTonemapQuad(0.0f, 80.0f, 0xff808080u, false);
        auto band1 = makeTonemapQuad(80.0f, 160.0f, 0xffffffffu, false);
        auto band2a = makeTonemapQuad(160.0f, 240.0f, 0xffffffffu, false);
        auto band2b = makeTonemapQuad(160.0f, 240.0f, 0xffffffffu, true);
        auto band3a = makeTonemapQuad(240.0f, 320.0f, 0xffff0000u, false);
        auto band3b = makeTonemapQuad(240.0f, 320.0f, 0xffff0000u, true);
        passed &= expect("tonemap band0", d3d_backend_submit(presenter, &band0));
        passed &= expect("tonemap band1", d3d_backend_submit(presenter, &band1));
        passed &= expect("tonemap band2a", d3d_backend_submit(presenter, &band2a));
        passed &= expect("tonemap band2b", d3d_backend_submit(presenter, &band2b));
        passed &= expect("tonemap band3a", d3d_backend_submit(presenter, &band3a));
        passed &= expect("tonemap band3b", d3d_backend_submit(presenter, &band3b));
        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5u, 1u};
        passed &= expect("tonemap present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy tonemap", d3d_backend_destroy(&presenter));
        static const uint32_t xs[4] = {40u, 120u, 200u, 280u};
        for (unsigned b = 0u; b < 4u; ++b) {
            passed &= readBmpPixel(path, xs[b], 120u, pixels[m][b]);
        }
    }
    if (passed) {
        // Off: hard-clipped white and saturated red.
        const bool off_ok = std::abs(int(pixels[0][0][2]) - 128) <= 2 &&
            pixels[0][1][2] == 255 && pixels[0][2][2] == 255 &&
            pixels[0][3][2] == 255 && pixels[0][3][1] == 0 && pixels[0][3][0] == 0;
        // Neutral: midtone identity (~128), diffuse (~241) < additive (~253), gentle red desaturation.
        const bool neutral_ok = std::abs(int(pixels[1][0][2]) - 128) <= 2 &&
            pixels[1][1][2] >= 235 && pixels[1][1][2] <= 246 &&
            pixels[1][2][2] > pixels[1][1][2] + 5 &&
            pixels[1][3][2] >= 245 && pixels[1][3][1] >= 40 && pixels[1][3][0] >= 40;
        // Filmic (AgX): anchored midtone (~128), softer diffuse (~224) < additive (~249), smooth AgX red roll-off.
        const bool filmic_ok = std::abs(int(pixels[2][0][2]) - 128) <= 4 &&
            pixels[2][1][2] >= 216 && pixels[2][1][2] <= 232 &&
            pixels[2][1][2] < pixels[1][1][2] - 8 &&
            pixels[2][2][2] > pixels[2][1][2] + 15 &&
            pixels[2][3][2] >= 245 && pixels[2][3][1] >= 80 && pixels[2][3][0] >= 80 &&
            pixels[2][3][1] != pixels[1][3][1];
        if (!off_ok || !neutral_ok || !filmic_ok) {
            for (unsigned m = 0u; m < 3u; ++m) {
                std::fprintf(stderr, "FAIL tonemap %s: b0=%u b1=%u b2=%u b3=(%u,%u,%u)\n", modes[m],
                    pixels[m][0][2], pixels[m][1][2], pixels[m][2][2],
                    pixels[m][3][2], pixels[m][3][1], pixels[m][3][0]);
            }
            passed = false;
        }
    }
    if (passed) std::puts("PASS HDR tone mapping preserves >1.0 highlights with Neutral and Filmic curves");
    return passed;
}

/* REVERSE_SUBTRACT must clamp the intermediate FP16 target to >= 0 (verified by
   a subsequent additive draw), and SMAA + CAS + guest SetGammaRamp compose cleanly. */
static bool testTonemapReverseSubtractAndGamma()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "hdg", 0, path)) return false;
    struct Cleanup {
        const char *file;
        ~Cleanup()
        {
            _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
            _putenv_s("RECOMP_D3D_TONEMAP", "");
            _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
            _putenv_s("RECOMP_D3D_SMAA", "");
            _putenv_s("RECOMP_D3D_SHARPEN", "");
            DeleteFileA(file);
        }
    } cleanup{path};
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_TONEMAP", "neutral");
    _putenv_s("RECOMP_D3D_HDR_OUTPUT", "0");
    _putenv_s("RECOMP_D3D_SMAA", "1");
    _putenv_s("RECOMP_D3D_SHARPEN", "0.6");

    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create tonemap gamma", d3d_backend_create(&config, &presenter));
    if (passed) {
        auto clear = clearCommand();
        clear.data.clear.color = 0xff000000u;
        passed &= expect("tonemap gamma clear", d3d_backend_submit(presenter, &clear));
        // Left: 0x33 (0.2) - 0x80 (0.5) via REVERSE_SUBTRACT -> hardware MAX(0) clamp
        // keeps target at 0.0 (not -0.3), so a follow-up additive +0x80 (0.5) yields
        // ~0.5 (~128 -> ~64 after 50% gamma) instead of ~0.2 (~51 -> ~25).
        auto left_base = makeTonemapQuad(0.0f, 160.0f, 0xff333333u, false);
        auto left_sub = makeTonemapQuad(0.0f, 160.0f, 0xff808080u, false, RECOMP_D3D_BLEND_OP_REVERSE_SUBTRACT);
        auto left_add = makeTonemapQuad(0.0f, 160.0f, 0xff808080u, true);
        // Right: additive 2.0 highlight faded 50% by guest SetGammaRamp.
        auto right_a = makeTonemapQuad(160.0f, 320.0f, 0xffffffffu, false);
        auto right_b = makeTonemapQuad(160.0f, 320.0f, 0xffffffffu, true);
        passed &= expect("tonemap sub base", d3d_backend_submit(presenter, &left_base));
        passed &= expect("tonemap sub draw", d3d_backend_submit(presenter, &left_sub));
        passed &= expect("tonemap sub add", d3d_backend_submit(presenter, &left_add));
        passed &= expect("tonemap right a", d3d_backend_submit(presenter, &right_a));
        passed &= expect("tonemap right b", d3d_backend_submit(presenter, &right_b));

        RecompD3dPresenterCommand gamma{RECOMP_D3D_PRESENTER_COMMAND_GAMMA};
        for (unsigned c = 0u; c < 3u; ++c)
            for (unsigned i = 0u; i < 256u; ++i) gamma.data.gamma[c][i] = static_cast<uint8_t>(i / 2u);
        passed &= expect("tonemap gamma ramp", d3d_backend_submit(presenter, &gamma));

        RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
        present.data.present = {5u, 1u};
        passed &= expect("tonemap gamma present", d3d_backend_submit(presenter, &present));
        passed &= expect("destroy tonemap gamma", d3d_backend_destroy(&presenter));

        unsigned char left_bgr[3]{}, right_bgr[3]{};
        passed &= readBmpPixel(path, 80u, 120u, left_bgr);
        passed &= readBmpPixel(path, 240u, 120u, right_bgr);
        const bool left_ok = left_bgr[2] >= 58 && left_bgr[2] <= 70 &&
            std::abs(int(left_bgr[0]) - int(left_bgr[2])) <= 2 &&
            std::abs(int(left_bgr[1]) - int(left_bgr[2])) <= 2;
        const bool right_ok = right_bgr[2] >= 120 && right_bgr[2] <= 132 &&
            std::abs(int(right_bgr[0]) - int(right_bgr[2])) <= 2 &&
            std::abs(int(right_bgr[1]) - int(right_bgr[2])) <= 2;
        if (!left_ok || !right_ok) {
            std::fprintf(stderr, "FAIL tonemap sub/gamma left=(%u,%u,%u) right=(%u,%u,%u)\n",
                left_bgr[2], left_bgr[1], left_bgr[0], right_bgr[2], right_bgr[1], right_bgr[0]);
            passed = false;
        }
    }
    if (passed) std::puts("PASS HDR tone mapping clamps REVERSE_SUBTRACT intermediates and composes SMAA/CAS/gamma");
    return passed;
}

/* Live toggling Off -> Neutral -> Filmic -> Off rebuilds color targets cleanly
   between frames and updates highlight compression immediately. */
static bool testTonemapLiveToggle()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "hdl", 0, path)) return false;
    std::string burst_files[3];
    for (unsigned i = 0u; i < 3u; ++i) {
        char buf[MAX_PATH + 16];
        std::snprintf(buf, sizeof buf, "%s.%03u.bmp", path, i);
        burst_files[i] = buf;
    }
    struct Cleanup {
        const char *file;
        std::string (&burst)[3];
        ~Cleanup()
        {
            _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
            _putenv_s("RECOMP_D3D_FRAME_DUMP_AT", "");
            _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "");
            _putenv_s("RECOMP_D3D_TONEMAP", "");
            _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
            DeleteFileA(file);
            for (const std::string &f : burst) DeleteFileA(f.c_str());
        }
    } cleanup{path, burst_files};
    _putenv_s("RECOMP_D3D_TONEMAP", "");
    _putenv_s("RECOMP_D3D_HDR_OUTPUT", "0");
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_FRAME_DUMP_AT", "2");
    _putenv_s("RECOMP_D3D_FRAME_DUMP_COUNT", "3");

    RecompD3dPresenter *presenter = nullptr;
    bool passed = expect("create tonemap live", d3d_backend_create(&config, &presenter));
    if (passed) {
        const auto runFrame = [&](uint32_t swap) {
            auto clear = clearCommand();
            clear.data.clear.color = 0xff000000u;
            bool ok = expect("live clear", d3d_backend_submit(presenter, &clear));
            auto left = makeTonemapQuad(0.0f, 160.0f, 0xffffffffu, false);
            auto right_a = makeTonemapQuad(160.0f, 320.0f, 0xffffffffu, false);
            auto right_b = makeTonemapQuad(160.0f, 320.0f, 0xffffffffu, true);
            ok &= expect("live left", d3d_backend_submit(presenter, &left));
            ok &= expect("live right a", d3d_backend_submit(presenter, &right_a));
            ok &= expect("live right b", d3d_backend_submit(presenter, &right_b));
            RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
            present.data.present = {5u, swap};
            ok &= expect("live present", d3d_backend_submit(presenter, &present));
            return ok;
        };
        if (d3d_backend_fp16_active(presenter)) {
            std::fprintf(stderr, "FAIL tonemap live started with FP16 active\n");
            passed = false;
        }
        // Frame 1: Off -> request Neutral (applies after frame 1).
        d3d_backend_set_tonemap(RECOMP_D3D_TONEMAP_NEUTRAL);
        passed &= runFrame(1u);
        if (!d3d_backend_fp16_active(presenter)) {
            std::fprintf(stderr, "FAIL tonemap live did not switch to FP16 for Neutral\n");
            passed = false;
        }
        // Frame 2 (burst 0): renders Neutral -> request Filmic (applies after frame 2 without leaving FP16).
        d3d_backend_set_tonemap(RECOMP_D3D_TONEMAP_FILMIC);
        passed &= runFrame(2u);
        // Frame 3 (burst 1): renders Filmic -> request Off (applies after frame 3).
        d3d_backend_set_tonemap(RECOMP_D3D_TONEMAP_OFF);
        passed &= runFrame(3u);
        if (d3d_backend_fp16_active(presenter)) {
            std::fprintf(stderr, "FAIL tonemap live did not return to BGRA8 for Off\n");
            passed = false;
        }
        // Frame 4 (burst 2): renders Off again.
        passed &= runFrame(4u);
        passed &= expect("destroy tonemap live", d3d_backend_destroy(&presenter));
        unsigned char neutral_left[3]{}, neutral_right[3]{};
        unsigned char filmic_left[3]{}, filmic_right[3]{};
        unsigned char off_left[3]{}, off_right[3]{};
        passed &= readBmpPixel(burst_files[0].c_str(), 80u, 120u, neutral_left) &&
            readBmpPixel(burst_files[0].c_str(), 240u, 120u, neutral_right) &&
            readBmpPixel(burst_files[1].c_str(), 80u, 120u, filmic_left) &&
            readBmpPixel(burst_files[1].c_str(), 240u, 120u, filmic_right) &&
            readBmpPixel(burst_files[2].c_str(), 80u, 120u, off_left) &&
            readBmpPixel(burst_files[2].c_str(), 240u, 120u, off_right);
        if (passed) {
            const bool ok = neutral_right[2] > neutral_left[2] + 5 &&
                filmic_left[2] < neutral_left[2] - 8 &&
                filmic_right[2] > filmic_left[2] + 15 &&
                off_left[2] == 255 && off_right[2] == 255;
            if (!ok) {
                std::fprintf(stderr, "FAIL tonemap live pixels: neutral=(%u,%u) filmic=(%u,%u) off=(%u,%u)\n",
                    neutral_left[2], neutral_right[2], filmic_left[2], filmic_right[2],
                    off_left[2], off_right[2]);
                passed = false;
            }
        }
    }
    if (passed) std::puts("PASS HDR tone mapping toggles live between Off, Neutral, and Filmic");
    return passed;
}

/* Unclamped fixed-function lighting + specular on FP16 separates a 2.5x lit
   surface from a 1.0x lit surface under Neutral tone mapping (both vertex and
   per-pixel lighting), whereas Off clips both identically to 255. */
static bool testTonemapLitSpecular()
{
    char folder[MAX_PATH], path[MAX_PATH];
    if (!GetTempPathA(MAX_PATH, folder) || !GetTempFileNameA(folder, "hds", 0, path)) return false;
    struct Cleanup {
        const char *file;
        ~Cleanup()
        {
            _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
            _putenv_s("RECOMP_D3D_TONEMAP", "");
            _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
            recomp_d3d_presenter_set_per_pixel_lighting(false);
            DeleteFileA(file);
        }
    } cleanup{path};
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path);
    _putenv_s("RECOMP_D3D_HDR_OUTPUT", "0");

    struct Vertex { float x, y, z, nx, ny, nz, u, v; };
    const Vertex vertices[] = {
        {-0.45f, 0.9f, 0.5f, 0, 0, 1, 0, 0}, {0.45f, 0.9f, 0.5f, 0, 0, 1, 1, 0},
        {-0.45f, -0.9f, 0.5f, 0, 0, 1, 0, 1}, {0.45f, -0.9f, 0.5f, 0, 0, 1, 1, 1}};
    const uint16_t indices[] = {0u, 1u, 2u, 3u};

    bool passed = true;
    for (const bool per_pixel : {false, true}) {
        recomp_d3d_presenter_set_per_pixel_lighting(per_pixel);
        unsigned char vals[2][2][3]{};
        for (unsigned m = 0u; m < 2u && passed; ++m) {
            _putenv_s("RECOMP_D3D_TONEMAP", m == 0u ? "off" : "neutral");
            RecompD3dPresenter *presenter = nullptr;
            passed &= expect("create tonemap lit", d3d_backend_create(&config, &presenter));
            if (presenter == nullptr) continue;
            auto clear = clearCommand();
            clear.data.clear.color = 0xff000000u;
            passed &= expect("tonemap lit clear", d3d_backend_submit(presenter, &clear));
            for (unsigned side = 0u; side < 2u; ++side) {
                RecompD3dPresenterCommand cmd{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
                auto &draw = cmd.data.draw;
                draw.primitive_type = RECOMP_D3D_PT_TRIANGLESTRIP;
                draw.index_count = draw.vertex_count = 4u;
                draw.triangle_count = 2u;
                draw.vertex_stride = sizeof(Vertex);
                draw.fvf = 0x112u;
                draw.vertex_bytes = vertices;
                draw.index_bytes = indices;
                draw.blend.color_write_mask = 15u;
                draw.has_transform = true;
                draw.transform[0] = draw.transform[5] = draw.transform[10] = draw.transform[15] = 1.0f;
                draw.transform[12] = side == 0u ? -0.5f : 0.5f;
                auto &light = draw.directional;
                light.enabled = light.normalize = light.stage_mode = true;
                light.stage[1] = light.stage[3] = 1.0f;
                light.count = 1u;
                for (unsigned j = 0u; j < 16u; j += 5u)
                    light.normal_transforms[0][j] = light.world_transforms[0][j] = 1.0f;
                const float material[] = {1.0f, 1.0f, 1.0f, 1.0f};
                const float diffuse[] = {1.0f, 1.0f, 1.0f, 0.0f};
                const float specular[] = {side == 0u ? 0.0f : 1.5f, side == 0u ? 0.0f : 1.5f,
                    side == 0u ? 0.0f : 1.5f, 0.0f};
                const float dir[] = {0.0f, 0.0f, 1.0f, 0.0f};
                const float view[] = {0.0f, 0.0f, 1.0f, side == 0u ? 0.0f : 8.0f};
                std::memcpy(light.material_diffuse, material, sizeof material);
                std::memcpy(light.colors[0], diffuse, sizeof diffuse);
                std::memcpy(light.specular[0], specular, sizeof specular);
                std::memcpy(light.directions[0], dir, sizeof dir);
                std::memcpy(light.view, view, sizeof view);
                passed &= expect("tonemap lit draw", d3d_backend_submit(presenter, &cmd));
            }
            RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
            present.data.present = {5u, 1u};
            passed &= expect("tonemap lit present", d3d_backend_submit(presenter, &present));
            passed &= expect("destroy tonemap lit", d3d_backend_destroy(&presenter));
            passed &= readBmpPixel(path, 80u, 120u, vals[m][0]) && readBmpPixel(path, 240u, 120u, vals[m][1]);
        }
        const bool ok = vals[0][0][2] == 255 && vals[0][1][2] == 255 &&
            vals[1][0][2] >= 235 && vals[1][0][2] <= 246 &&
            vals[1][1][2] > vals[1][0][2] + 6;
        if (!ok) {
            std::fprintf(stderr, "FAIL tonemap lit ppl=%d off=(%u,%u) neutral=(%u,%u)\n",
                per_pixel ? 1 : 0, vals[0][0][2], vals[0][1][2], vals[1][0][2], vals[1][1][2]);
            passed = false;
        }
    }
    if (passed) std::puts("PASS HDR unclamped fixed-function lighting separates >1.0 specular highlights");
    return passed;
}
