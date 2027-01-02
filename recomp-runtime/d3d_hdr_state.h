// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_D3D_HDR_STATE_H
#define DOA2U_RECOMP_D3D_HDR_STATE_H

#include "d3d_tonemap.h"

#include <SDL3/SDL_gpu.h>

#include <cstdint>
#include <vector>

/* What the SDL_GPU presenter keeps for d3d_hdr_sdl.h's HDR / scRGB present. */
struct HdrPresent {
    SDL_GPUSwapchainComposition composition = SDL_GPU_SWAPCHAINCOMPOSITION_SDR;
    SDL_GPUTextureFormat window_format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;  // the SDR swapchain's
    bool allowed = false;         // Legacy SDR-on-scRGB workaround (Vulkan, unless RECOMP_D3D_HDR=0)
    bool output_allowed = false;  // True HDR display output across drivers when tone mapping is on
    bool changed = false;         // SDL reported the window's HDR state or display changing
    float white = 1.0f;           // the window's SDR white level, in scRGB (1.0 = 80 nits)
    float headroom = 1.0f;        // the display's HDR headroom above SDR white (>= 1.0)
    SDL_GPUGraphicsPipeline *pipeline = nullptr;  // scene + linear-light overlay present onto HDR swapchain
    SDL_GPUTextureFormat pipeline_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    SDL_GPUTexture *image = nullptr;  // 8-bit window picture or transparent ImGui overlay at swapchain size
    uint32_t image_width = 0u, image_height = 0u;
};

/* Cached fullscreen blend-clamp pipeline for FP16 targets (MAX 0 / MIN 1). */
struct Fp16ClampPipeline {
    uint8_t kind = 0u;  // 0 = post MAX(0, rgba), 1 = pre MIN(1, alpha)
    SDL_GPUSampleCount samples = SDL_GPU_SAMPLECOUNT_1;
    SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    SDL_GPUTextureFormat depth_copy_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    SDL_GPUGraphicsPipeline *pipeline = nullptr;
};

/* What the SDL_GPU presenter keeps for d3d_tonemap_sdl.h's FP16 tone mapping. */
struct TonemapPass {
    uint32_t mode = RECOMP_D3D_TONEMAP_OFF;
    bool fp16_supported = false;
    bool failed = false;
    SDL_GPUGraphicsPipeline *pipeline = nullptr;
    SDL_GPUTextureFormat pipeline_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    SDL_GPUTexture *target = nullptr;
    SDL_GPUGraphicsPipeline *sdr_pipeline = nullptr;
    SDL_GPUTexture *sdr_target = nullptr;
    uint32_t sdr_width = 0u, sdr_height = 0u;
    std::vector<Fp16ClampPipeline> clamp_pipelines;
};

#endif
