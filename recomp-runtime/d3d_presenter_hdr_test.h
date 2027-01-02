// SPDX-License-Identifier: GPL-3.0-or-later
/* The SDL_GPU presenter's scRGB test. d3d_presenter_thread_test.cpp includes it
   before main, after the helpers it uses; it sits in its own file to keep that
   one under public-export.json's file size limit. */

/* Only Vulkan needs the legacy scRGB present when tone mapping is Off, and
   RECOMP_D3D_HDR=0 keeps every window SDR. When tone mapping is active, true
   HDR output is allowed on all SDL_GPU drivers unless RECOMP_D3D_HDR=0 or
   RECOMP_D3D_HDR_OUTPUT=0. */
static bool testHdrAllowed()
{
    bool passed = true;
    for (const bool off : {false, true}) {
        _putenv_s("RECOMP_D3D_TONEMAP", "");
        _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
        _putenv_s("RECOMP_D3D_HDR", off ? "0" : "");
        RecompD3dPresenter *presenter = nullptr;
        passed &= expect("create hdr", d3d_backend_create(&config, &presenter));
        if (presenter == nullptr) continue;
#ifdef __APPLE__
        const bool expected = false;  // Metal
#else
        const bool expected = !off && !recomp_shader_dxil_requested();
#endif
        if (d3d_backend_hdr_allowed(presenter) != expected || d3d_backend_hdr_output_allowed(presenter)) {
            std::fprintf(stderr, "FAIL scRGB allowed with RECOMP_D3D_HDR=%s\n", off ? "0" : "unset");
            passed = false;
        }
        passed &= expect("destroy hdr", d3d_backend_destroy(&presenter));
    }
    // Tone mapping enabled: true HDR output allowed across all SDL_GPU drivers unless disabled.
    static const struct { bool hdr_off, out_off; } cases[] = {{false, false}, {false, true}, {true, false}};
    for (const auto &c : cases) {
        _putenv_s("RECOMP_D3D_TONEMAP", "neutral");
        _putenv_s("RECOMP_D3D_HDR", c.hdr_off ? "0" : "");
        _putenv_s("RECOMP_D3D_HDR_OUTPUT", c.out_off ? "0" : "");
        RecompD3dPresenter *presenter = nullptr;
        passed &= expect("create hdr tonemap", d3d_backend_create(&config, &presenter));
        if (presenter == nullptr) continue;
        const bool true_hdr = !c.hdr_off && !c.out_off;
#ifdef __APPLE__
        const bool legacy = false;
#else
        const bool legacy = !c.hdr_off && !recomp_shader_dxil_requested();
#endif
        if (!d3d_backend_fp16_active(presenter) ||
            d3d_backend_hdr_allowed(presenter) != legacy ||
            d3d_backend_hdr_output_allowed(presenter) != true_hdr) {
            std::fprintf(stderr, "FAIL tonemap hdr policy hdr_off=%d out_off=%d fp16=%d legacy=%d true_hdr=%d\n",
                c.hdr_off ? 1 : 0, c.out_off ? 1 : 0, d3d_backend_fp16_active(presenter) ? 1 : 0,
                d3d_backend_hdr_allowed(presenter) ? 1 : 0, d3d_backend_hdr_output_allowed(presenter) ? 1 : 0);
            passed = false;
        }
        passed &= expect("destroy hdr tonemap", d3d_backend_destroy(&presenter));
    }
    _putenv_s("RECOMP_D3D_TONEMAP", "");
    _putenv_s("RECOMP_D3D_HDR", "");
    _putenv_s("RECOMP_D3D_HDR_OUTPUT", "");
    if (passed) std::puts("PASS HDR swapchain policy matches legacy scRGB and cross-driver tone mapping");
    return passed;
}
