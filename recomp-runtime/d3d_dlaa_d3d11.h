// SPDX-License-Identifier: GPL-3.0-or-later
/* DLAA in the Direct3D 11 presenter, included inside its anonymous namespace
   after d3d_motion_d3d11.h. While it is on, MSAA and SMAA are off, 3D scene
   draws are jittered and sharpened by one mip level, and runMotion writes the
   motion vectors. runDlaa follows it where the scene ends, after the shadows
   and global illumination and before the HUD, and draws its result back into
   the main target; what the game draws later in the frame is neither jittered
   nor touched.
   Every displayed frame, interpolated ones too, is one step of the history: it
   has its own jitter, camera and evaluation (endMotionFrame). */
#ifndef DOA2U_RECOMP_D3D_DLAA_D3D11_H
#define DOA2U_RECOMP_D3D_DLAA_D3D11_H

void releaseDlaa(RecompD3dPresenter *presenter)
{
    releaseCom(presenter->dlaa_output);
    releaseCom(presenter->dlaa_view);
    releaseCom(presenter->dlaa_blend);
}

bool ensureDlaa(RecompD3dPresenter *presenter)
{
    if (presenter->dlaa_blend != nullptr) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = mainWidth(presenter);
    desc.Height = mainHeight(presenter);
    desc.MipLevels = desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;  // the main target's BGRA cannot always be written unordered
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    HRESULT result = presenter->device->CreateTexture2D(&desc, nullptr, &presenter->dlaa_output);
    if (SUCCEEDED(result)) result = presenter->device->CreateShaderResourceView(
        presenter->dlaa_output, nullptr, &presenter->dlaa_view);
    if (SUCCEEDED(result)) {
        // The game's alpha stays in the main target; DLSS writes only the colour.
        D3D11_BLEND_DESC blend{};
        blend.RenderTarget[0].RenderTargetWriteMask =
            D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
        result = presenter->device->CreateBlendState(&blend, &presenter->dlaa_blend);
    }
    if (SUCCEEDED(result)) return true;
    std::fprintf(stderr, "recomp d3d presenter: DLAA output unavailable hr=0x%08lX\n",
        static_cast<unsigned long>(result));
    releaseDlaa(presenter);
    return false;
}

/* Streamline frees what an evaluation may still read on the GPU, so that ends first.
   A hung GPU is given up on after a second. */
void finishDlaa(RecompD3dPresenter *presenter)
{
    const D3D11_QUERY_DESC desc{D3D11_QUERY_EVENT, 0u};
    ID3D11Query *query = nullptr;
    if (presenter->context == nullptr) return;
    if (SUCCEEDED(presenter->device->CreateQuery(&desc, &query))) presenter->context->End(query);
    presenter->context->Flush();
    if (query == nullptr) return;
    const ULONGLONG end = GetTickCount64() + 1000u;
    while (presenter->context->GetData(query, nullptr, 0u, 0u) == S_FALSE && GetTickCount64() < end) Sleep(1);
    releaseCom(query);
}

/* Turns the jitter, the vectors and the mip bias on or off with DLAA. The
   caller makes the main target single-sampled for it. */
void setDlaa(RecompD3dPresenter *presenter, bool on)
{
    if (on == presenter->dlaa_on) return;
    presenter->dlaa_on = on;
    presenter->motion = recomp_motion_env();
    if (on) presenter->motion.vectors = presenter->motion.jitter = true;
    presenter->motion_jitter[0] = presenter->motion_jitter[1] = 0.0f;
    if (presenter->motion.jitter) recomp_motion_jitter(presenter->motion_frame, presenter->motion_jitter);
    presenter->motion_previous = {};
    releaseMotionObjects(presenter);
    presenter->dlaa_history = false;
    if (!on) {
        releaseDlaa(presenter);
        releaseMotion(presenter);
        finishDlaa(presenter);
        recomp_dlaa_release();
    }
    ++resource_generation;  // resolved draws hold samplers with or without the bias
    std::fprintf(stderr, "recomp d3d presenter: DLAA %s\n", on ? "on" : "off");
}

/* Starts Streamline for DLAA; false leaves the other anti-aliasing on. A
   failure is not tried again until DLAA is switched off and on. */
bool startDlaa(RecompD3dPresenter *presenter)
{
    if (!presenter->dlaa_failed)
        presenter->dlaa_failed = !recomp_dlaa_start(presenter->device, &presenter->swap_chain);
    return !presenter->dlaa_failed;
}

// DLAA stopped working mid-game: applyQuality brings the other anti-aliasing back after this frame.
void failDlaa(RecompD3dPresenter *presenter)
{
    // A lost device's recovery starts it again.
    if (FAILED(presenter->device->GetDeviceRemovedReason())) return;
    presenter->dlaa_failed = presenter->dlaa_restore = true;
    setDlaa(presenter, false);
}

void runDlaa(RecompD3dPresenter *presenter)
{
    if (!ensureDlaa(presenter)) {
        failDlaa(presenter);
        return;
    }
    RecompDlaaFrame frame;
    frame.context = presenter->context;
    frame.output = presenter->dlaa_output;
    frame.depth = presenter->depth_texture;
    frame.motion = presenter->motion_texture;
    frame.width = mainWidth(presenter);
    frame.height = mainHeight(presenter);
    frame.camera = presenter->motion_camera;
    frame.previous = presenter->motion_previous;
    std::memcpy(frame.jitter, presenter->motion_jitter, sizeof frame.jitter);
    // A second scene in one frame has nothing in common with the first.
    frame.reset = !presenter->dlaa_history || presenter->dlaa_evaluations != 0u ||
        !recomp_motion_continues(frame.camera, frame.previous);
    ++presenter->dlaa_evaluations;
    ++presenter->dlaa_counts[0];
    presenter->dlaa_counts[1] += frame.reset;
    presenter->context->OMSetRenderTargets(0u, nullptr, nullptr);
    presenter->render_target_view->GetResource(&frame.color);
    const bool evaluated = recomp_dlaa_evaluate(frame);
    releaseCom(frame.color);
    presenter->context->ClearState();  // Streamline does not put back what it bound
    invalidateBoundState(presenter);
    if (!evaluated) {
        failDlaa(presenter);
        return;
    }
    blitPicture(presenter, presenter->dlaa_view, presenter->render_target_view,
        fullViewport(frame.width, frame.height), presenter->dlaa_blend);
    presenter->main_dirty = true;
    presenter->motion_jitter[0] = presenter->motion_jitter[1] = 0.0f;
}

// RECOMP_PERF_COUNTER: a reset outside cuts and menus means the history is not used.
void reportDlaa(RecompD3dPresenter *presenter)
{
    if (presenter->dlaa_on)
        std::fprintf(stderr, "recomp dlaa: evaluated=%u reset=%u\n", presenter->dlaa_counts[0], presenter->dlaa_counts[1]);
    presenter->dlaa_counts[0] = presenter->dlaa_counts[1] = 0u;
}

#endif
