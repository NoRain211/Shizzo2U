// SPDX-License-Identifier: GPL-3.0-or-later
/* The SDL_GPU presenter's HDR tone-mapping pass and on-demand SDR readback
   conversion, included inside its anonymous namespace after the helpers they
   reuse (d3d_tonemap.h has the shared HLSL math). */
#ifndef DOA2U_RECOMP_D3D_TONEMAP_SDL_H
#define DOA2U_RECOMP_D3D_TONEMAP_SDL_H

const char kTonemapShader[] =
    "[[vk::binding(0, 2)]] Texture2D<float4> pixels : register(t0);\n"
    "[[vk::binding(0, 2)]] SamplerState pixel_sampler : register(s0);\n"
    "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Tonemap : register(b0) { float4 params; };\n"
    RECOMP_FULLSCREEN_TRIANGLE_VS
    RECOMP_TONEMAP_COLOR_HLSL
    RECOMP_TONEMAP_CURVES_HLSL
    "float4 ps_main(float4 p : SV_Position) : SV_Target {\n"
    " float4 raw = pixels.Load(int3(int2(p.xy), 0));\n"
    " if (params.w > 0.5) {\n"
    "  float3 lin = recompHdrWorkDecode(raw.rgb, params.y);\n"
    "  float3 sdr = recompTonemapNeutral(lin, 1.0);\n"
    "  return float4(recompLinearToSrgb(sdr), 1.0);\n"
    " }\n"
    " float3 lin = recompSrgbToLinearExtended(raw.rgb);\n"
    " float3 mapped = recompTonemapApply(lin, params.x, params.y);\n"
    " float3 encoded = params.z > 0.5 ? recompHdrWorkEncode(mapped, params.y) : recompLinearToSrgb(mapped);\n"
    " return float4(encoded, 1.0); }\n";

/* Fullscreen constant-color pass blended with MAX(0, dst) or MIN(1, dst) to
   keep FP16 render targets bounded around subtractive and inverse blends. */
const char kFp16ClampShader[] =
    "[[vk::binding(0, RECOMP_UNIFORM_SET)]] cbuffer Clamp : register(b0) { float4 clamp_value; };\n"
    RECOMP_FULLSCREEN_TRIANGLE_VS
    "float4 ps_main() : SV_Target { return clamp_value; }\n";

unsigned precompileTonemap(const std::vector<RecompShaderTarget> &targets)
{
    unsigned compiled = 0u;
    for (const RecompShaderTarget target : targets) {
        for (const char *source : {kTonemapShader, kFp16ClampShader}) {
            for (const bool vertex : {true, false}) {
                RecompCompiledShader shader;
                std::string error;
                if (recomp_shader_compile(source, vertex ? "vs_main" : "ps_main", vertex, target, {}, shader, error))
                    ++compiled;
                else std::fprintf(stderr, "recomp d3d presenter: tonemap shader %s failed: %s\n",
                    vertex ? "vs_main" : "ps_main", error.c_str());
            }
        }
    }
    return compiled;
}

void releaseTonemap(RecompD3dPresenter *presenter)
{
    if (presenter->tonemap.pipeline != nullptr)
        SDL_ReleaseGPUGraphicsPipeline(presenter->device, presenter->tonemap.pipeline);
    if (presenter->tonemap.target != nullptr)
        SDL_ReleaseGPUTexture(presenter->device, presenter->tonemap.target);
    if (presenter->tonemap.sdr_pipeline != nullptr)
        SDL_ReleaseGPUGraphicsPipeline(presenter->device, presenter->tonemap.sdr_pipeline);
    if (presenter->tonemap.sdr_target != nullptr)
        SDL_ReleaseGPUTexture(presenter->device, presenter->tonemap.sdr_target);
    for (Fp16ClampPipeline &entry : presenter->tonemap.clamp_pipelines) {
        if (entry.pipeline != nullptr) SDL_ReleaseGPUGraphicsPipeline(presenter->device, entry.pipeline);
    }
    presenter->tonemap.clamp_pipelines.clear();
    presenter->tonemap.pipeline = nullptr;
    presenter->tonemap.pipeline_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    presenter->tonemap.target = nullptr;
    presenter->tonemap.sdr_pipeline = nullptr;
    presenter->tonemap.sdr_target = nullptr;
    presenter->tonemap.sdr_width = presenter->tonemap.sdr_height = 0u;
    presenter->tonemap.failed = false;
}

/* Returns a fullscreen MAX/MIN blend pipeline matching the active FP16 segment's
   attachments so hardware blending never leaves negative RGB or >1 factors. */
SDL_GPUGraphicsPipeline *fp16ClampPipeline(RecompD3dPresenter *presenter, uint8_t kind, const Segment &segment)
{
    const SDL_GPUSampleCount samples = segment.samples;
    const SDL_GPUTextureFormat depth_format = segment.depth != nullptr
        ? presenter->depth_format : SDL_GPU_TEXTUREFORMAT_INVALID;
    const SDL_GPUTextureFormat depth_copy_format = segment.depth_copy != nullptr
        ? presenter->ao_copy_format : SDL_GPU_TEXTUREFORMAT_INVALID;
    for (const Fp16ClampPipeline &entry : presenter->tonemap.clamp_pipelines) {
        if (entry.kind == kind && entry.samples == samples &&
            entry.depth_format == depth_format && entry.depth_copy_format == depth_copy_format) {
            return entry.pipeline;
        }
    }
    SDL_GPUShader *vertex = createShader(presenter, kFp16ClampShader, true, {}, 0u, 0u);
    SDL_GPUShader *fragment = vertex != nullptr
        ? createShader(presenter, kFp16ClampShader, false, {}, 0u, 1u) : nullptr;
    SDL_GPUGraphicsPipeline *pipeline = nullptr;
    if (fragment != nullptr) {
        SDL_GPUColorTargetDescription colors[2]{};
        colors[0].format = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        colors[0].blend_state.enable_blend = true;
        colors[0].blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        colors[0].blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        colors[0].blend_state.color_blend_op = kind == 0u ? SDL_GPU_BLENDOP_MAX : SDL_GPU_BLENDOP_MIN;
        colors[0].blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        colors[0].blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
        colors[0].blend_state.alpha_blend_op = kind == 0u ? SDL_GPU_BLENDOP_MAX : SDL_GPU_BLENDOP_MIN;
        colors[0].blend_state.enable_color_write_mask = true;
        colors[0].blend_state.color_write_mask = kind == 1u
            ? SDL_GPU_COLORCOMPONENT_A
            : (SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G |
               SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A);
        if (depth_copy_format != SDL_GPU_TEXTUREFORMAT_INVALID) {
            colors[1].format = depth_copy_format;
            colors[1].blend_state.enable_color_write_mask = true;
            colors[1].blend_state.color_write_mask = 0u;
        }
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vertex;
        info.fragment_shader = fragment;
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.multisample_state.sample_count = samples;
        info.target_info.color_target_descriptions = colors;
        info.target_info.num_color_targets = depth_copy_format != SDL_GPU_TEXTUREFORMAT_INVALID ? 2u : 1u;
        info.target_info.has_depth_stencil_target = depth_format != SDL_GPU_TEXTUREFORMAT_INVALID;
        info.target_info.depth_stencil_format = depth_format;
        pipeline = SDL_CreateGPUGraphicsPipeline(presenter->device, &info);
    }
    if (vertex != nullptr) SDL_ReleaseGPUShader(presenter->device, vertex);
    if (fragment != nullptr) SDL_ReleaseGPUShader(presenter->device, fragment);
    presenter->tonemap.clamp_pipelines.push_back({kind, samples, depth_format, depth_copy_format, pipeline});
    return pipeline;
}

bool ensureTonemapPass(RecompD3dPresenter *presenter)
{
    const SDL_GPUTextureFormat format = postFormat(presenter);
    if (presenter->tonemap.pipeline != nullptr && presenter->tonemap.target != nullptr &&
        presenter->tonemap.pipeline_format == format) {
        return true;
    }
    if (presenter->tonemap.failed) return false;
    if (presenter->tonemap.pipeline != nullptr) {
        SDL_ReleaseGPUGraphicsPipeline(presenter->device, presenter->tonemap.pipeline);
        presenter->tonemap.pipeline = nullptr;
    }
    if (presenter->tonemap.target != nullptr) {
        SDL_ReleaseGPUTexture(presenter->device, presenter->tonemap.target);
        presenter->tonemap.target = nullptr;
    }
    presenter->tonemap.pipeline_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    presenter->tonemap.target = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D, format,
        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
        mainWidth(presenter), mainHeight(presenter));
    if (presenter->tonemap.target != nullptr) {
        presenter->tonemap.pipeline = createFullscreenPipeline(presenter, kTonemapShader, 1u, 1u, format);
    }
    if (presenter->tonemap.pipeline == nullptr) {
        std::fprintf(stderr, "recomp d3d presenter: tonemap pass unavailable: %s\n", SDL_GetError());
        if (presenter->tonemap.target != nullptr) {
            SDL_ReleaseGPUTexture(presenter->device, presenter->tonemap.target);
            presenter->tonemap.target = nullptr;
        }
        presenter->tonemap.failed = true;
        return false;
    }
    presenter->tonemap.pipeline_format = format;
    return true;
}

/* Tone-maps the resolved FP16 main scene into postFormat(presenter): either
   standard sRGB B8G8R8A8_UNORM (SDR) or perceptual [0, 1] HDR working space
   R16G16B16A16_FLOAT (true HDR display output). Returns nullptr on failure. */
SDL_GPUTexture *runTonemap(RecompD3dPresenter *presenter, SDL_GPUCommandBuffer *commands,
    SDL_GPUTexture *source, bool encode_hdr)
{
    if (!ensureTonemapPass(presenter)) return nullptr;
    SDL_GPUColorTargetInfo target{};
    target.texture = presenter->tonemap.target;
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, nullptr);
    if (pass == nullptr) return nullptr;
    SDL_BindGPUGraphicsPipeline(pass, presenter->tonemap.pipeline);
    const SDL_GPUTextureSamplerBinding pixels{source, presenter->point_sampler};
    SDL_BindGPUFragmentSamplers(pass, 0u, &pixels, 1u);
    const float headroom = encode_hdr ? presenter->hdr.headroom : 1.0f;
    const RecompTonemapConstants constants{{
        static_cast<float>(presenter->tonemap.mode),
        headroom,
        encode_hdr ? 1.0f : 0.0f,
        0.0f}};
    SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
    SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
    SDL_EndGPURenderPass(pass);
    return presenter->tonemap.target;
}

/* On-demand conversion to B8G8R8A8_UNORM sRGB for screenshots, frame dumps,
   draw logs, and Wide Hero Stage Select previews when the source is FP16. */
SDL_GPUTexture *convertToSdrTexture(RecompD3dPresenter *presenter, SDL_GPUCommandBuffer *commands,
    SDL_GPUTexture *source, uint32_t width, uint32_t height, bool from_hdr_work)
{
    if (presenter->tonemap.sdr_pipeline == nullptr) {
        presenter->tonemap.sdr_pipeline = createFullscreenPipeline(presenter, kTonemapShader, 1u, 1u,
            SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM);
        if (presenter->tonemap.sdr_pipeline == nullptr) return nullptr;
    }
    if (presenter->tonemap.sdr_target == nullptr ||
        presenter->tonemap.sdr_width != width || presenter->tonemap.sdr_height != height) {
        if (presenter->tonemap.sdr_target != nullptr) {
            SDL_ReleaseGPUTexture(presenter->device, presenter->tonemap.sdr_target);
            presenter->tonemap.sdr_target = nullptr;
        }
        presenter->tonemap.sdr_target = createTexture(presenter, SDL_GPU_TEXTURETYPE_2D,
            SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM,
            SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
        if (presenter->tonemap.sdr_target == nullptr) {
            presenter->tonemap.sdr_width = presenter->tonemap.sdr_height = 0u;
            return nullptr;
        }
        presenter->tonemap.sdr_width = width;
        presenter->tonemap.sdr_height = height;
    }
    SDL_GPUColorTargetInfo target{};
    target.texture = presenter->tonemap.sdr_target;
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &target, 1, nullptr);
    if (pass == nullptr) return nullptr;
    SDL_BindGPUGraphicsPipeline(pass, presenter->tonemap.sdr_pipeline);
    const SDL_GPUTextureSamplerBinding pixels{source, presenter->point_sampler};
    SDL_BindGPUFragmentSamplers(pass, 0u, &pixels, 1u);
    const RecompTonemapConstants constants{{
        from_hdr_work ? 0.0f : static_cast<float>(presenter->tonemap.mode),
        from_hdr_work ? presenter->hdr.headroom : 1.0f,
        0.0f,
        from_hdr_work ? 1.0f : 0.0f}};
    SDL_PushGPUFragmentUniformData(commands, 0u, &constants, sizeof constants);
    SDL_DrawGPUPrimitives(pass, 3u, 1u, 0u, 0u);
    SDL_EndGPURenderPass(pass);
    return presenter->tonemap.sdr_target;
}

#endif
