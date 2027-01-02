// SPDX-License-Identifier: GPL-3.0-or-later
/* The SDL_GPU presenter's HDR and scRGB present, included inside its anonymous
   namespace after the helpers it reuses.

   Two roles share this present seam:
   1. Legacy Vulkan SDR-on-scRGB workaround (when tone mapping is Off): on a
      window with Windows HDR on, NVIDIA's Vulkan driver composites an 8-bit
      SDR swapchain unreliably, so Vulkan presents 8-bit sRGB content onto an
      scRGB swapchain scaled by SDR white.
   2. True HDR display output (when tone mapping is Neutral or Filmic on
      Vulkan, Direct3D 12, or Metal): negotiates HDR_EXTENDED_LINEAR (scRGB)
      or HDR10_ST2084 (BT.2020 PQ) when the display reports HDR headroom above
      SDR white, presents the perceptual HDR working-space game picture directly
      to the HDR swapchain, and composites 8-bit ImGui overlays on top with
      alpha blending at SDR paper white. */

const char kHdrShader[] =
    "[[vk::binding(0, 2)]] Texture2D pixels : register(t0);\n"
    "[[vk::binding(0, 2)]] SamplerState pixel_sampler : register(s0);\n"
    "[[vk::binding(1, 2)]] Texture2D overlay_pixels : register(t1);\n"
    "[[vk::binding(1, 2)]] SamplerState overlay_sampler : register(s1);\n"
    "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Hdr : register(b0) { float4 white; float4 viewport; float4 overlay_info; };\n"
    RECOMP_FULLSCREEN_TRIANGLE_VS
    RECOMP_TONEMAP_COLOR_HLSL
    "float4 ps_main(float4 p : SV_Position) : SV_Target {\n"
    " float2 uv = (p.xy - viewport.xy) * viewport.zw;\n"
    " bool in_scene = uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0;\n"
    " float3 lin = float3(0.0, 0.0, 0.0);\n"
    " if (in_scene) {\n"
    "  float4 sampled = pixels.SampleLevel(pixel_sampler, saturate(uv), white.y);\n"
    "  lin = (white.z > 0.5 && white.z < 2.5)\n"
    "   ? recompHdrWorkDecode(sampled.rgb, white.w)\n"
    "   : recompSrgbToLinearExtended(saturate(sampled.rgb));\n"
    " }\n"
    " if (overlay_info.x > 0.5) {\n"
    "  float4 ov = overlay_pixels.SampleLevel(overlay_sampler, p.xy * overlay_info.yz, 0.0);\n"
    "  float a = saturate(ov.a);\n"
    "  float3 straight = a > 1.0e-4 ? saturate(ov.rgb / a) : float3(0.0, 0.0, 0.0);\n"
    "  lin = lerp(lin, recompSrgbToLinearExtended(straight), a);\n"
    " }\n"
    " if (white.z > 1.5) return float4(recompLinearToPq2020(lin, white.x), 1.0);\n"
    " return float4(lin * white.x, 1.0); }\n";

// The offline precompile (d3d_backend_precompile_boot_shaders) owns every shader a start compiles.
unsigned precompileHdr(const std::vector<RecompShaderTarget> &targets)
{
    unsigned compiled = 0u;
    for (const RecompShaderTarget target : targets) {
        for (const bool vertex : {true, false}) {
            RecompCompiledShader shader;
            std::string error;
            if (recomp_shader_compile(kHdrShader, vertex ? "vs_main" : "ps_main", vertex, target, {}, shader, error)) ++compiled;
            else std::fprintf(stderr, "recomp d3d presenter: HDR present shader %s failed: %s\n",
                vertex ? "vs_main" : "ps_main", error.c_str());
        }
    }
    return compiled;
}

void releaseHdrPipelines(RecompD3dPresenter *presenter)
{
    if (presenter->hdr.pipeline != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(presenter->device, presenter->hdr.pipeline);
        presenter->hdr.pipeline = nullptr;
    }
    presenter->hdr.pipeline_format = SDL_GPU_TEXTUREFORMAT_INVALID;
}

bool ensureHdrPipelines(RecompD3dPresenter *presenter, SDL_GPUTextureFormat format)
{
    if (presenter->hdr.pipeline != nullptr && presenter->hdr.pipeline_format == format) {
        return true;
    }
    releaseHdrPipelines(presenter);
    presenter->hdr.pipeline = createFullscreenPipeline(presenter, kHdrShader, 2u, 1u, format);
    if (presenter->hdr.pipeline == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: HDR present unavailable: %s\n", SDL_GetError());
        return false;
    }
    presenter->hdr.pipeline_format = format;
    return true;
}

// Switches the swapchain between SDR, scRGB, and HDR10 to match the window's HDR state.
void switchHdr(RecompD3dPresenter *presenter)
{
    const bool true_hdr_allowed = hdrSceneActive(presenter) && presenter->hdr.output_allowed;
    if (!presenter->hdr.allowed && !true_hdr_allowed &&
        presenter->hdr.composition == SDL_GPU_SWAPCHAINCOMPOSITION_SDR) {
        return;
    }
    const SDL_PropertiesID properties = SDL_GetWindowProperties(presenter->window);
    const float raw_white = SDL_GetFloatProperty(properties, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    presenter->hdr.white = std::isfinite(raw_white) && raw_white > 0.0f ? raw_white : 1.0f;
    const float headroom_override = recomp_hdr_headroom_env_override();
    const float raw_headroom = headroom_override > 0.0f
        ? headroom_override
        : SDL_GetFloatProperty(properties, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    presenter->hdr.headroom = std::isfinite(raw_headroom) && raw_headroom > 1.0f
        ? std::clamp(raw_headroom, 1.0f, 16.0f) : 1.0f;
    const bool window_hdr = SDL_GetBooleanProperty(properties, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    const bool want_true_hdr = true_hdr_allowed &&
        (window_hdr || headroom_override > 1.01f) && presenter->hdr.headroom > 1.01f;
    const bool want_legacy_scrgb = presenter->hdr.allowed && window_hdr;

    SDL_GPUSwapchainComposition candidates[2] = {
        SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_SWAPCHAINCOMPOSITION_SDR};
    unsigned candidate_count = 0u;
    if (want_true_hdr) {
        if (SDL_WindowSupportsGPUSwapchainComposition(presenter->device, presenter->window,
                SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR)) {
            candidates[candidate_count++] = SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR;
        }
        if (SDL_WindowSupportsGPUSwapchainComposition(presenter->device, presenter->window,
                SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084)) {
            candidates[candidate_count++] = SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084;
        }
    } else if (want_legacy_scrgb &&
        SDL_WindowSupportsGPUSwapchainComposition(presenter->device, presenter->window,
            SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR)) {
        candidates[candidate_count++] = SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR;
    }
    if (candidate_count == 0u) candidates[candidate_count++] = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;

    const bool immediate = immediate_present.load(std::memory_order_relaxed);
    SDL_GPUSwapchainComposition active_composition = presenter->hdr.composition;
    bool attempt_failed = false;
    for (unsigned i = 0u; i < candidate_count; ++i) {
        const SDL_GPUSwapchainComposition composition = candidates[i];
        if (composition == active_composition && !attempt_failed) {
            if (composition == SDL_GPU_SWAPCHAINCOMPOSITION_SDR) {
                presenter->hdr.composition = active_composition;
                return;
            }
            const SDL_GPUTextureFormat fmt = SDL_GetGPUSwapchainTextureFormat(presenter->device, presenter->window);
            if (ensureHdrPipelines(presenter, fmt)) {
                presenter->hdr.composition = active_composition;
                return;
            }
            continue;
        }
        if (SDL_SetGPUSwapchainParameters(presenter->device, presenter->window, composition,
                presentMode(presenter, immediate))) {
            active_composition = composition;
            attempt_failed = false;
            presenter->immediate_present_applied = immediate;
            const SDL_GPUTextureFormat fmt = SDL_GetGPUSwapchainTextureFormat(presenter->device, presenter->window);
            if (composition == SDL_GPU_SWAPCHAINCOMPOSITION_SDR || ensureHdrPipelines(presenter, fmt)) {
                presenter->hdr.composition = active_composition;
                const char *label = composition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR ? "scRGB"
                    : composition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084 ? "HDR10" : "SDR";
                std::fprintf(stderr, "recomp d3d presenter: %s present, SDR white %.2f, headroom %.2f\n",
                    label, presenter->hdr.white, presenter->hdr.headroom);
                return;
            }
        } else {
            attempt_failed = true;
            std::fprintf(stderr, "recomp d3d presenter: swapchain composition failed: %s\n", SDL_GetError());
        }
    }
    if (active_composition != SDL_GPU_SWAPCHAINCOMPOSITION_SDR || attempt_failed) {
        if (SDL_SetGPUSwapchainParameters(presenter->device, presenter->window,
                SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode(presenter, immediate))) {
            active_composition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
            presenter->immediate_present_applied = immediate;
        } else {
            std::fprintf(stderr, "recomp d3d presenter: SDR swapchain restore failed: %s\n", SDL_GetError());
        }
    }
    presenter->hdr.composition = active_composition;
}

void releaseHdrImage(RecompD3dPresenter *presenter)
{
    if (presenter->hdr.image != nullptr) {
        SDL_ReleaseGPUTexture(presenter->device, presenter->hdr.image);
        presenter->hdr.image = nullptr;
        presenter->hdr.image_width = presenter->hdr.image_height = 0u;
    }
}

bool hdrActive(const RecompD3dPresenter *presenter)
{
    return presenter->hdr.composition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR_EXTENDED_LINEAR ||
        presenter->hdr.composition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084;
}

bool hdrOutputActive(const RecompD3dPresenter *presenter)
{
    return hdrSceneActive(presenter) && presenter->hdr.output_allowed &&
        presenter->hdr.headroom > 1.01f && hdrActive(presenter);
}

/* Follows the window's HDR state: at startup, when SDL reports it changed
   (HDR switched, the SDR brightness slider moved, or another display), and
   when tone mapping toggles live. */
void updateHdr(RecompD3dPresenter *presenter)
{
    const bool was_hdr_output = presenter->hdr_output_active;
    presenter->hdr.changed = false;
    switchHdr(presenter);
    presenter->hdr_output_active = hdrOutputActive(presenter);
    if (presenter->hdr_output_active != was_hdr_output) {
        // Post-process targets follow postFormat (BGRA8 for SDR, RGBA16F for HDR).
        releaseTonemap(presenter);
        releaseSmaa(presenter);
        releaseGamma(presenter);
        if (presenter->present_texture != nullptr) {
            SDL_ReleaseGPUTexture(presenter->device, presenter->present_texture);
            presenter->present_texture = nullptr;
        }
        if (presenter->gamma_enabled && !ensureGammaPass(presenter)) presenter->gamma_enabled = false;
    }
    if (presenter->hdr.composition != SDL_GPU_SWAPCHAINCOMPOSITION_SDR) return;
    // Release the 8-bit window/overlay image now that the swapchain is SDR again.
    releaseHdrImage(presenter);
    // Another display's SDR swapchain may use another format; the window image and overlay follow it.
    const SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(presenter->device, presenter->window);
    if (format == presenter->hdr.window_format) return;
    presenter->hdr.window_format = format;
}

// After the presenter's resources exist: Vulkan keeps the legacy SDR-on-scRGB
// workaround when tone mapping is Off; all SDL_GPU drivers allow true HDR when on.
void startHdr(RecompD3dPresenter *presenter)
{
    presenter->hdr.window_format = SDL_GetGPUSwapchainTextureFormat(presenter->device, presenter->window);
    presenter->hdr.allowed = std::strcmp(SDL_GetGPUDeviceDriver(presenter->device), "vulkan") == 0 &&
        recompD3dEnvFlag("RECOMP_D3D_HDR", true);
    presenter->hdr.output_allowed = recomp_hdr_output_env_enabled();
    updateHdr(presenter);
}

// The 8-bit image the window's picture (legacy SDR-on-scRGB) or transparent
// ImGui overlay (true HDR) is drawn on, at the swapchain's size.
SDL_GPUTexture *hdrImage(RecompD3dPresenter *presenter, SDL_GPUCommandBuffer *commands,
    SDL_GPUTexture *swapchain, uint32_t width, uint32_t height, bool clear_swapchain_on_fail = true)
{
    if (presenter->hdr.image != nullptr && presenter->hdr.image_width == width && presenter->hdr.image_height == height)
        return presenter->hdr.image;
    if (presenter->hdr.image != nullptr) SDL_ReleaseGPUTexture(presenter->device, presenter->hdr.image);
    presenter->hdr.image = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D, presenter->hdr.window_format,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
    presenter->hdr.image_width = width;
    presenter->hdr.image_height = height;
    if (presenter->hdr.image == nullptr) {
        static bool logged = false;
        if (!logged) std::fprintf(stderr, "recomp d3d presenter: HDR window image failed: %s\n", SDL_GetError());
        logged = true;
        if (clear_swapchain_on_fail) {
            SDL_GPUColorTargetInfo target{};
            target.texture = swapchain;
            target.load_op = SDL_GPU_LOADOP_CLEAR;
            target.store_op = SDL_GPU_STOREOP_STORE;
            target.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
            if (SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, nullptr)) SDL_EndGPURenderPass(pass);
        }
    }
    return presenter->hdr.image;
}

// Draws either an 8-bit sRGB image (decode_mode 0 scRGB / 3 PQ) or a perceptual
// HDR working-space image (decode_mode 1 scRGB / 2 PQ) onto the HDR swapchain
// inside (x, y, width, height), optionally compositing a premultiplied 8-bit
// sRGB ImGui overlay texture in linear light at SDR paper white in the same pass.
void hdrPresent(RecompD3dPresenter *presenter, SDL_GPUCommandBuffer *commands, SDL_GPUTexture *image,
    SDL_GPUSampler *sampler, uint32_t mip_level, SDL_GPUTexture *swapchain,
    int x, int y, int width, int height, Uint32 swap_width, Uint32 swap_height,
    uint32_t decode_mode = 0u, SDL_GPUTexture *overlay_image = nullptr)
{
    if (width <= 0 || height <= 0 || swap_width == 0u || swap_height == 0u || presenter->hdr.pipeline == nullptr) return;
    SDL_GPUColorTargetInfo target{};
    target.texture = swapchain;
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, nullptr);
    if (pass == nullptr) return;
    const SDL_GPUViewport vp{0.0f, 0.0f, static_cast<float>(swap_width), static_cast<float>(swap_height), 0.0f, 1.0f};
    SDL_SetGPUViewport(pass, &vp);
    SDL_BindGPUGraphicsPipeline(pass, presenter->hdr.pipeline);
    const SDL_GPUTextureSamplerBinding bindings[2] = {
        {image, sampler},
        {overlay_image != nullptr ? overlay_image : image, presenter->point_sampler},
    };
    SDL_BindGPUFragmentSamplers(pass, 0u, bindings, 2u);
    const uint32_t mode = decode_mode == 0u &&
        presenter->hdr.composition == SDL_GPU_SWAPCHAINCOMPOSITION_HDR10_ST2084 ? 3u : decode_mode;
    const float constants[12] = {
        presenter->hdr.white, static_cast<float>(mip_level),
        static_cast<float>(mode), presenter->hdr.headroom,
        static_cast<float>(x), static_cast<float>(y), 1.0f / width, 1.0f / height,
        overlay_image != nullptr ? 1.0f : 0.0f,
        1.0f / static_cast<float>(swap_width), 1.0f / static_cast<float>(swap_height), 0.0f};
    SDL_PushGPUFragmentUniformData(commands, 0u, constants, sizeof constants);
    SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
    SDL_EndGPURenderPass(pass);
}
