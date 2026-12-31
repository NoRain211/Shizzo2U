// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's draws and their replay cache. Interpolation
   replays one packet over several passes, and d3d_backend_replay_draw names
   each draw's packet record (ReplayDraw). What an earlier pass resolved for
   the record (ResolvedDraw: pipeline, textures, samplers and states) serves
   the later passes while it still holds, and so do its vertices, indices and
   constants while their rings have not wrapped. Only main-target draws outside
   visibility tests take part, and one that samples a render target, the frame
   buffer or linear BGRA (rewritten in place) resolves again every time.
   RECOMP_D3D_REPLAY_CACHE=0 names no record, which turns all of it off.
   Included inside the presenter's anonymous namespace after the helpers it reuses. */
#ifndef DOA2U_RECOMP_D3D_DRAW_CACHE_D3D11_H
#define DOA2U_RECOMP_D3D_DRAW_CACHE_D3D11_H

/* References to the textures a draw looked up before its last one, whose lookup
   may evict them from the cache: the first texture, its pack's normal, material
   and emissive maps, and the mask. */
struct DrawReferences {
    IUnknown *held[5]{};
    unsigned count = 0u;

    DrawReferences() = default;
    DrawReferences(const DrawReferences &) = delete;
    DrawReferences &operator=(const DrawReferences &) = delete;
    ~DrawReferences()
    {
        for (unsigned i = 0u; i < count; ++i) held[i]->Release();
    }
    void hold(IUnknown *object)
    {
        object->AddRef();
        held[count++] = object;
    }
};

/* Takes the record d3d_backend_replay_draw named for this draw, or null when
   the draw must not use one. */
ReplayDraw *takeReplayRecord(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw)
{
    const uint32_t index = std::exchange(presenter->replay_index, UINT32_MAX);
    // A dumped frame looks every texture up, which is what dumps it.
    if (index == UINT32_MAX || draw.target.offscreen || presenter->visibility_active != nullptr ||
        recomp_texture_pack_frame_dumping()) return nullptr;
    if (index >= presenter->replay_draws.size()) presenter->replay_draws.resize(index + 1u);
    ReplayDraw &record = presenter->replay_draws[index];
    if (record.serial != presenter->replay_serial) {
        record.serial = presenter->replay_serial;
        record.resolved.valid = false;
        record.vertex_epoch = record.index_epoch = record.constant_epoch = 0u;
    }
    return &record;
}

RecompD3dPresenterError validateDraw(
    const RecompD3dPresenterDrawCommand &draw,
    RecompD3dVertexLayout &layout,
    D3D11_PRIMITIVE_TOPOLOGY &topology)
{
    const RecompD3dPresenterError common = recompD3dValidateDrawCommon(
        draw, D3D11_MIP_LOD_BIAS_MIN, D3D11_MIP_LOD_BIAS_MAX, layout);
    if (common != RECOMP_D3D_PRESENTER_OK) return common;

    switch (draw.primitive_type) {
    case 2u:
        if (draw.index_count < 2u || draw.index_count % 2u != 0u)
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST;
        break;
    case 5u:
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        break;
    case 6u:
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        break;
    case 7u:
        if (draw.triangle_count > kRecompD3dMaxFanTriangles || draw.triangle_count + 2u > draw.index_count)
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        /* D3D11 has no triangle fan; expanded to a list in submitDraw. */
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        break;
    default:
        topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        break;
    }
    return RECOMP_D3D_PRESENTER_OK;
}

void bindSampler(RecompD3dPresenter *presenter, UINT slot, ID3D11SamplerState *sampler)
{
    if (presenter->bound.samplers[slot] == sampler) return;
    presenter->context->PSSetSamplers(slot, 1u, &sampler);
    presenter->bound.samplers[slot] = sampler;
}

/* Binds draw's target and samplers and resolves draw against them: scissor,
   pipeline, textures and states. layout and topology are validateDraw's.
   track_host notes a sampled render target, frame buffer or linear BGRA. */
RecompD3dPresenterError resolveDraw(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    bool track_host, ResolvedDraw &out, DrawReferences &references)
{
    // Whatever this draw evicts itself leaves the result stale for later passes.
    out.generation = resource_generation;
    // Read before their use: a change during the draw also leaves it stale.
    out.lighting_state = recomp_d3d_draw_lighting_state();
    out.anisotropy = recomp_d3d_draw_anisotropy();
    out.host_texture = false;
    const bool geometry_line = recomp_d3d_draw_geometry_line(draw);
    out.pipeline = lookupDrawPipeline(presenter, draw.fvf, &draw, false,
        recomp_d3d_draw_uses_discard(draw), recomp_d3d_draw_uses_per_pixel_lighting(draw));
    if (out.pipeline == nullptr) return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;

    const RecompD3dPresenterError target_result = bindTarget(presenter, draw.target, out.color, out.depth);
    if (target_result != RECOMP_D3D_PRESENTER_OK) return target_result;
    out.scale_x = presenter->target_scale_x;
    out.scale_y = presenter->target_scale_y;
    out.scissor = {0, 0, 32767, 32767};
    if (draw.has_scissor) {
        if (draw.scissor[0] < 0 || draw.scissor[1] < 0 ||
            draw.scissor[2] < draw.scissor[0] || draw.scissor[3] < draw.scissor[1])
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        LONG *edges[] = {&out.scissor.left, &out.scissor.top, &out.scissor.right, &out.scissor.bottom};
        for (unsigned i = 0u; i < 4u; ++i) {
            const double edge = draw.scissor[i] * (i % 2u == 0u ? out.scale_x : out.scale_y);
            if (!std::isfinite(edge) || edge > D3D11_VIEWPORT_BOUNDS_MAX)
                return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
            *edges[i] = static_cast<LONG>(edge + 0.5);
        }
    }
    if (draw.has_texture) {
        const RenderTargetEntry *sampled = findRenderTarget(presenter, draw.texture);
        if (sampled != nullptr && sampled->render_view == out.color) {
            std::fprintf(stderr,
                "recomp d3d presenter: cannot sample active render target "
                "data=0x%08X\n", draw.texture.data);
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        }
    }

    ID3D11ShaderResourceView *texture = nullptr, *mask = nullptr, *bump = nullptr;
    PackSidecars sidecars{};
    bool first_sample = draw.has_texture;
    const auto hold = [&](ID3D11ShaderResourceView *view) { references.hold(view); };
    const RecompD3dPresenterError texture_result = recompD3dResolveDrawTextures(
        draw, out.layout,
        [&](const RecompD3dTextureSample &sample) {
            // Sampling a target resolves it, and 0x12 linear BGRA updates in place mid-frame.
            if (track_host && (sample.desc.format_byte == 0x12u || sample.is_backbuffer ||
                    findRenderTarget(presenter, sample.desc) != nullptr)) out.host_texture = true;
            ID3D11ShaderResourceView *const view =
                lookupTexture(presenter, sample, first_sample ? &sidecars : nullptr);
            if (std::exchange(first_sample, false)) {
                for (ID3D11ShaderResourceView *map : {sidecars.normal, sidecars.material, sidecars.emissive}) {
                    if (map != nullptr) references.hold(map);
                }
            }
            return view;
        },
        hold, hold, texture, mask, bump);
    if (texture_result != RECOMP_D3D_PRESENTER_OK) return texture_result;
    out.has_texture = texture != nullptr;
    const bool volume = draw.texture.volume_depth != 0u;
    out.views[0] = volume ? nullptr : texture;
    out.views[1] = mask;
    out.views[2] = bump;
    out.views[3] = volume ? texture : nullptr;
    out.views[4] = sidecars.normal;
    out.views[5] = sidecars.material;
    out.views[6] = sidecars.emissive;
    out.views[7] = nullptr;  // submitDraw binds the live shadow map
    std::memcpy(out.material_flags, sidecars.flags, sizeof out.material_flags);

    const uint32_t aniso = recompD3dDrawAnisotropy(draw, out.layout.pretransformed, out.anisotropy);
    // DLSS resolves texture detail from the jittered frames: its guide asks for one level more.
    const float detail = recompD3dMotionJitters(presenter->dlaa_on && !presenter->motion_done, false, draw, out.layout)
        ? -1.0f : 0.0f;
    const auto bias = [detail](float guest) { return (std::max)(guest + detail, D3D11_MIP_LOD_BIAS_MIN); };
    // Bind each before the next lookup, which may evict it from the cache.
    out.samplers[0] = draw.four_tap_filter || draw.has_alpha_mask ||
            (draw.program_count && (!draw.address_u || !draw.address_v))
        ? presenter->filter_sampler
        : lookupDrawSampler(presenter, draw.address_u, draw.address_v,
            draw.point_min_filter, draw.point_mag_filter, draw.point_mip_filter,
            bias(draw.mip_lod_bias), volume ? draw.address_w : 1u, aniso);
    if (out.samplers[0] == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    bindSampler(presenter, 0u, out.samplers[0]);
    out.samplers[1] = draw.program_alpha_mask ? presenter->program_mask_sampler
        : draw.has_reflection || draw.distortion || draw.stage1_alpha_mask || draw.bump_env
            || draw.projected_stage_count != 0u
        ? lookupDrawSampler(presenter, draw.reflection_address_u,
            draw.reflection_address_v, false, false, draw.reflection_point_mip_filter,
            bias(draw.reflection_mip_lod_bias), 1u, aniso)
        : presenter->filter_sampler;
    if (out.samplers[1] == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    bindSampler(presenter, 1u, out.samplers[1]);
    out.samplers[2] = nullptr;
    if (draw.bump_env || draw.reflection_stage2 || draw.projected_stage_count != 0u) {
        out.samplers[2] = draw.reflection_stage2 || draw.projected_stage_count != 0u
            ? lookupDrawSampler(presenter, draw.reflection_stage2_address_u, draw.reflection_stage2_address_v,
                false, false, draw.reflection_stage2_point_mip_filter, bias(draw.reflection_stage2_mip_lod_bias), 1u, aniso)
            : lookupDrawSampler(presenter, draw.bump_address_u, draw.bump_address_v, false, false, false, bias(0.0f), 1u, aniso);
        if (out.samplers[2] == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        bindSampler(presenter, 2u, out.samplers[2]);
    }
    // One evicted since is bound but no longer ours to name; null leaves it bound.
    for (unsigned i = 0u; i < 3u; ++i) {
        if (out.samplers[i] != presenter->bound.samplers[i]) out.samplers[i] = nullptr;
    }

    out.scaled_slope = scaledSlopeBias(presenter, draw);
    out.raster = lookupRasterState(presenter,
        geometry_line ? RECOMP_D3D_CULL_NONE : draw.cull_mode, draw.depth_bias,
        out.pipeline->scaled_depth_bias ? 0.0f
        : out.scaled_slope ? recomp_d3d_native_slope_bias(draw.slope_scaled_depth_bias, out.scale_x, out.scale_y)
        : draw.slope_scaled_depth_bias);
    if (out.raster == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    out.depth_state = lookupDepthState(presenter, draw.depth);
    if (out.depth_state == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    out.blend_state = lookupBlendState(presenter, draw.blend);
    if (out.blend_state == nullptr) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    recompD3dBlendConstant(draw.blend, out.blend_factor);
    return RECOMP_D3D_PRESENTER_OK;
}

// Binds what differs from the previous draw.
void bindDrawState(
    RecompD3dPresenter *presenter,
    const RecompD3dPresenterDrawCommand &draw,
    const ResolvedDraw &resolved,
    UINT vertex_offset,
    bool geometry_line)
{
    auto *const context = presenter->context;
    BoundState &bound = presenter->bound;
    const DrawPipeline *const pipeline = resolved.pipeline;
    const UINT stride = draw.vertex_stride;

    if (!bound.has_input_layout || bound.input_layout != pipeline->input_layout) {
        context->IASetInputLayout(pipeline->input_layout);
        bound.input_layout = pipeline->input_layout;
        bound.has_input_layout = true;
    }
    if (bound.vb != presenter->draw_vertex_buffer || bound.vb_stride != stride ||
        bound.vb_offset != vertex_offset) {
        context->IASetVertexBuffers(
            0u, 1u, &presenter->draw_vertex_buffer, &stride, &vertex_offset);
        bound.vb = presenter->draw_vertex_buffer;
        bound.vb_stride = stride;
        bound.vb_offset = vertex_offset;
    }
    if (bound.ib != presenter->draw_index_buffer || bound.ib_offset != 0u) {
        context->IASetIndexBuffer(
            presenter->draw_index_buffer, DXGI_FORMAT_R16_UINT, 0u);
        bound.ib = presenter->draw_index_buffer;
        bound.ib_offset = 0u;
    }
    if (bound.topology != resolved.topology) {
        context->IASetPrimitiveTopology(resolved.topology);
        bound.topology = resolved.topology;
    }
    if (bound.vs != pipeline->vertex_shader) {
        context->VSSetShader(pipeline->vertex_shader, nullptr, 0u);
        bound.vs = pipeline->vertex_shader;
    }
    ID3D11GeometryShader *const gs = geometry_line ? pipeline->geometry_shader : nullptr;
    if (!bound.has_gs || bound.gs != gs) {
        context->GSSetShader(gs, nullptr, 0u);
        bound.gs = gs;
        bound.has_gs = true;
    }
    if (bound.ps != pipeline->pixel_shader) {
        context->PSSetShader(pipeline->pixel_shader, nullptr, 0u);
        bound.ps = pipeline->pixel_shader;
    }
    if (!bound.has_srvs || std::memcmp(bound.srvs, resolved.views, sizeof bound.srvs) != 0) {
        context->PSSetShaderResources(0u, kDrawSrvSlots, resolved.views);
        std::memcpy(bound.srvs, resolved.views, sizeof bound.srvs);
        bound.has_srvs = true;
    }
    for (UINT i = 0u; i < 3u; ++i) {
        if (resolved.samplers[i] != nullptr) bindSampler(presenter, i, resolved.samplers[i]);
    }
    if (presenter->shadow_map_ready) bindSampler(presenter, 3u, presenter->shadow_sampler);
    if (bound.raster != resolved.raster) {
        context->RSSetState(resolved.raster);
        bound.raster = resolved.raster;
    }
    const D3D11_RECT &scissor = resolved.scissor;
    if (!bound.has_scissor ||
        bound.scissor.left != scissor.left || bound.scissor.top != scissor.top ||
        bound.scissor.right != scissor.right || bound.scissor.bottom != scissor.bottom) {
        context->RSSetScissorRects(1u, &scissor);
        bound.scissor = scissor;
        bound.has_scissor = true;
    }
    if (bound.depth_state != resolved.depth_state || bound.stencil_ref != draw.depth.stencil_ref) {
        context->OMSetDepthStencilState(resolved.depth_state, draw.depth.stencil_ref);
        bound.depth_state = resolved.depth_state;
        bound.stencil_ref = draw.depth.stencil_ref;
    }
    if (bound.blend_state != resolved.blend_state ||
        std::memcmp(bound.blend_factor, resolved.blend_factor, sizeof bound.blend_factor) != 0) {
        context->OMSetBlendState(resolved.blend_state, resolved.blend_factor, 0xffffffffu);
        bound.blend_state = resolved.blend_state;
        std::memcpy(bound.blend_factor, resolved.blend_factor, sizeof bound.blend_factor);
    }
}

/* Computes and binds draw's constants, or binds the ring slots an earlier pass
   wrote for its record: the draw is the packet's own, so only its target, the
   jitter and the shadow map, which the packet's last pass rebuilds, could have changed them. */
RecompD3dPresenterError bindReplayConstants(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const ResolvedDraw &resolved, ReplayDraw *record, bool hit, bool geometry_line)
{
    if (record != nullptr && !presenter->replay_packet_draw) record = nullptr;
    float shadow[kRecompD3dDrawShadowFloats]{};  // all zero without a forward shadow
    if (presenter->shadow_map_ready && recomp_d3d_draw_uses_per_pixel_lighting(draw)) {
        recomp_shadow_forward_constants(presenter->shadow_scene,
            recomp_shadow_fighters_drawing(presenter->shadow_scene), shadow);
    }
    RecompD3dDrawTargetState target{};
    if (recompD3dMotionJitters(presenter->motion.jitter,
            presenter->visibility_active != nullptr, draw, resolved.layout)) {
        target.jitter[0] = presenter->motion_jitter[0];
        target.jitter[1] = presenter->motion_jitter[1];
    }
    if (record != nullptr && hit && record->constant_epoch != 0u &&
        record->constant_epoch == presenter->constant_epoch &&
        std::memcmp(record->jitter, target.jitter, sizeof target.jitter) == 0 &&
        std::memcmp(record->shadow, shadow, sizeof shadow) == 0) {
        ++presenter->draw_counts.constant_hits;
        bindConstantSlots(presenter, record->constants, geometry_line);
        return RECOMP_D3D_PRESENTER_OK;
    }
    if (presenter->bound.has_viewport) {
        const D3D11_VIEWPORT &whole = presenter->bound.viewport;
        target.viewport[0] = whole.TopLeftX;
        target.viewport[1] = whole.TopLeftY;
        target.viewport[2] = whole.Width;
        target.viewport[3] = whole.Height;
        target.viewport[4] = whole.MinDepth;
        target.viewport[5] = whole.MaxDepth;
    }
    target.scale_x = presenter->target_scale_x;
    target.scale_y = presenter->target_scale_y;
    RecompD3dDrawConstants constants;
    if (!recomp_d3d_draw_constants(draw, resolved.layout, target, resolved.has_texture,
            resolved.pipeline->scaled_depth_bias, constants)) {
        return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
    }
    std::memcpy(constants.core + kRecompD3dDrawMaterialOffset, resolved.material_flags,
        sizeof resolved.material_flags);
    if (constants.has_pixel_lighting) {
        std::memcpy(constants.lighting + kRecompD3dDrawShadowOffset, shadow, sizeof shadow);
    }
    ConstantSlots slots;
    if (!bindDrawConstants(presenter, constants, geometry_line, slots)) return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    // Without the ring every draw overwrites the same buffers.
    if (record != nullptr && presenter->constant_ring != nullptr) {
        record->constants = slots;
        record->constant_epoch = presenter->constant_epoch;
        std::memcpy(record->shadow, shadow, sizeof shadow);
        std::memcpy(record->jitter, target.jitter, sizeof target.jitter);
    }
    return RECOMP_D3D_PRESENTER_OK;
}

/* Puts draw's vertices, with smooth normals under Realistic lighting, and
   indices in their rings, or finds where an earlier pass left the packet's own. */
RecompD3dPresenterError uploadDrawGeometry(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const RecompD3dVertexLayout &layout, ReplayDraw *record, UINT index_count, UINT &vertex_offset, UINT &index_offset)
{
    const bool packet_vertices = record != nullptr && presenter->replay_geometry;
    const bool smooth_normals = recomp_d3d_draw_smooth_normals();
    if (packet_vertices && record->vertex_epoch != 0u && record->vertex_epoch == presenter->vertex_epoch &&
        record->smooth_normals == smooth_normals) {
        ++presenter->draw_counts.geometry_hits;
        vertex_offset = record->vertex_offset;
    } else {
        const RecompSmoothNormalsResult vertices = presenter->smooth_normals.lookup(draw, layout, smooth_normals);
        if (!uploadRing(presenter, &presenter->draw_vertex_buffer, presenter->draw_vertex_capacity,
                presenter->draw_vertex_used, presenter->vertex_epoch, vertices.bytes,
                draw.vertex_stride * draw.vertex_count, kVertexRingMinBytes, D3D11_BIND_VERTEX_BUFFER,
                vertex_offset, vertices.skip, vertices.size)) {
            return RECOMP_D3D_PRESENTER_HOST_FAILURE;
        }
        if (packet_vertices) {
            record->vertex_offset = vertex_offset;
            record->vertex_epoch = presenter->vertex_epoch;
            record->smooth_normals = smooth_normals;
        }
    }
    // Interpolated copies draw with the packet's own indices.
    if (record != nullptr && record->index_epoch != 0u && record->index_epoch == presenter->index_epoch) {
        index_offset = record->index_offset;
        return RECOMP_D3D_PRESENTER_OK;
    }
    static uint16_t fan_indices[3u * kRecompD3dMaxFanTriangles];
    const void *upload_indices = draw.index_bytes;
    if (draw.primitive_type == 7u) {
        if (!recompD3dExpandFanIndices(static_cast<const uint16_t *>(draw.index_bytes),
                draw.index_count, draw.triangle_count, fan_indices))
            return RECOMP_D3D_PRESENTER_UNSUPPORTED_COMMAND;
        upload_indices = fan_indices;
    }
    if (!uploadRing(presenter, &presenter->draw_index_buffer, presenter->draw_index_capacity,
            presenter->draw_index_used, presenter->index_epoch, upload_indices, index_count * 2u,
            kIndexRingMinBytes, D3D11_BIND_INDEX_BUFFER, index_offset)) {
        return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }
    if (record != nullptr) {
        record->index_offset = index_offset;
        record->index_epoch = presenter->index_epoch;
    }
    return RECOMP_D3D_PRESENTER_OK;
}

RecompD3dPresenterError submitDraw(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw)
{
    ensurePackFrame(presenter);
    const bool geometry_line = recomp_d3d_draw_geometry_line(draw);
    ReplayDraw *const record = takeReplayRecord(presenter, draw);
    ResolvedDraw &resolved = record != nullptr ? record->resolved : presenter->unrecorded_draw;
    const auto holds = [&] {
        return resolved.valid && resolved.generation == resource_generation &&
            resolved.lighting_state == recomp_d3d_draw_lighting_state() &&
            resolved.anisotropy == recomp_d3d_draw_anisotropy();
    };
    bool hit = holds();
    // What an earlier pass resolved passed validation then; an interpolated copy has new vertices.
    const RecompD3dPresenterError valid = hit ? recompD3dValidateDrawGeometry(draw)
        : validateDraw(draw, resolved.layout, resolved.topology);
    if (valid != RECOMP_D3D_PRESENTER_OK) return valid;

    // An open occlusion query would count the shadow passes; the next draw or copy after it runs them.
    if (presenter->visibility_active == nullptr || recompD3dSceneDraw(draw, resolved.layout))
        sceneLightingBoundary(presenter, draw, resolved.layout);
    recompD3dMotionDrawBoundary(presenter->motion.vectors, presenter->motion_scene,
        presenter->motion_done, presenter->motion_camera, presenter->motion_jitter,
        mainWidth(presenter), mainHeight(presenter), presenter->config.width,
        presenter->config.height, draw, resolved.layout, [presenter] {
            // An open occlusion query would count its passes; a later draw, copy or present runs them.
            if (presenter->visibility_active == nullptr) runMotion(presenter);
        });

    if (!ensureSharedDrawState(presenter)) {
        return RECOMP_D3D_PRESENTER_HOST_FAILURE;
    }

    DrawReferences references;
    if (hit) {
        ID3D11RenderTargetView *color = nullptr;
        ID3D11DepthStencilView *depth = nullptr;
        const RecompD3dPresenterError target_result = bindTarget(presenter, draw.target, color, depth);
        if (target_result != RECOMP_D3D_PRESENTER_OK) return target_result;
        hit = holds() && color == resolved.color && depth == resolved.depth &&
            presenter->target_scale_x == resolved.scale_x && presenter->target_scale_y == resolved.scale_y;
    }
    if (!hit) {
        resolved.valid = false;
        const RecompD3dPresenterError resolve_result = resolveDraw(presenter, draw, record != nullptr, resolved, references);
        if (resolve_result != RECOMP_D3D_PRESENTER_OK) return resolve_result;
        resolved.valid = record != nullptr && !resolved.host_texture;
    }
    /* Observation only: bind counts say what the guest selected, not what a
       draw actually consumed, and only the latter can explain the frame. */
    recompD3dCountDrawTexture(draw_texture_tally, draw, resolved.has_texture);
    // views[3] is stage 0's volume, views[1] its mask.
    collectRtgiDraw(presenter, draw, resolved.views[draw.texture.volume_depth != 0u ? 3u : 0u], resolved.views[1],
        presenter->replay_packet_draw || presenter->replay_geometry);

    const D3D11_VIEWPORT whole = presenter->bound.viewport;
    const UINT index_count = draw.primitive_type == 7u ? draw.triangle_count * 3u : draw.index_count;
    UINT vertex_offset = 0u, index_offset = 0u;
    const RecompD3dPresenterError geometry_result =
        uploadDrawGeometry(presenter, draw, resolved.layout, record, index_count, vertex_offset, index_offset);
    if (geometry_result != RECOMP_D3D_PRESENTER_OK) return geometry_result;
    const RecompD3dPresenterError constant_result =
        bindReplayConstants(presenter, draw, resolved, record, hit, geometry_line);
    if (constant_result != RECOMP_D3D_PRESENTER_OK) return constant_result;
    resolved.views[7] = presenter->shadow_map_ready ? presenter->shadow_srv : nullptr;
    bindDrawState(presenter, draw, resolved, vertex_offset, geometry_line);

    /* D3D8 maps clip space onto the viewport and clips there, so a sub-rect
       viewport (the select-screen portrait) must not reach the full target. */
    const bool sub_viewport = draw.has_transform && !draw.program_count && draw.viewport[2] > 0.0f;
    if (sub_viewport) {
        /* 3925 SetViewport clamps to the bound target, and SetRenderTarget
           resets it to the full target, so the guest rect always fits. */
        setViewport(presenter, {
            draw.viewport[0] * presenter->target_scale_x, draw.viewport[1] * presenter->target_scale_y,
            draw.viewport[2] * presenter->target_scale_x, draw.viewport[3] * presenter->target_scale_y,
            draw.viewport[4], draw.viewport[5]});
    }
    presenter->context->DrawIndexed(index_count, index_offset / 2u, 0);
    noteMotionDraw(presenter, draw, resolved, index_count);
    if (geometry_line) {
        presenter->context->GSSetShader(nullptr, nullptr, 0u);
        presenter->bound.gs = nullptr;
        presenter->bound.has_gs = true;
    }
    if (sub_viewport) setViewport(presenter, whole);
    if (presenter->visibility_active != nullptr) presenter->visibility_drew = true;
    if (!draw.target.offscreen) presenter->main_dirty = true;
    ++presenter->draw_count;
    DrawCounts &counts = presenter->draw_counts;
    ++counts.draws;
    counts.state_hits += hit;
    if (resolved.scaled_slope) {
        ++counts.scaled_bias_draws;
        counts.scaled_bias_indices += index_count;
    }
    // Present reports device removal; checking per draw costs a kernel call each.
    return RECOMP_D3D_PRESENTER_OK;
}

#endif
