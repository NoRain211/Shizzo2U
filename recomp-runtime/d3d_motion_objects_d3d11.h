// SPDX-License-Identifier: GPL-3.0-or-later
/* Object motion for the Direct3D 11 presenter's vectors (d3d_motion.h), included
   inside its anonymous namespace after d3d_motion_d3d11.h.

   noteMotionDraw follows every scene draw. A fighter's draw, or any skinned one,
   is drawn once more as points into a stream-output buffer, which keeps the clip
   position its own vertex shader gave each vertex: bones, cloth, hair and vertex
   programs alike, with no vertex copied on the CPU. A rigid stage draw is only
   compared with the last displayed frame, and captured when its world changed;
   one matrix then takes this frame's clip positions to the last frame's.

   drawObjectMotion follows the camera pass. It draws the captured triangles over
   the vectors where their depth is the scene's own. That also leaves out what
   an alpha test cut away, since those texels wrote no depth.

   A draw keeps the camera's motion when its key is not unique in both frames
   (another pass over the same object does not count), when the last frame lacks
   it, or when it jumped. */
#ifndef DOA2U_RECOMP_D3D_MOTION_OBJECTS_D3D11_H
#define DOA2U_RECOMP_D3D_MOTION_OBJECTS_D3D11_H

constexpr uint32_t kMotionPositionBytes = 16u;                // a clip position
constexpr uint32_t kMotionPositionsMin = 65536u;              // vertices a capture buffer starts with
constexpr uint32_t kMotionPositionsMax = 4u * 1024u * 1024u;  // and the most it grows to
// Objects remembered, most of them gone with their stage; past it one frame has only the camera's motion.
constexpr size_t kMotionObjectsMax = 8192u;
constexpr float kMotionJump = 1.0f;  // metres in one displayed frame: 60 m/s at 60 fps

struct MotionObjectConstants {
    float reproject[16];  // from the second stream's unjittered clip position to the last frame's
    float viewport[4];
    float jitter[4];      // this frame's jitter in host pixels, then the second stream's in clip space
    float slack[4];       // depth difference still the same surface: constant, and per depth slope
};

void resetMotionFrame(RecompD3dPresenter *presenter, unsigned index)
{
    MotionFrame &frame = presenter->motion_frames[index];
    frame.serial = ++presenter->motion_serial;
    frame.captured.clear();
    frame.indices.clear();
    frame.used = frame.wanted = 0u;
}

// The next displayed frame has nothing to continue from.
void releaseMotionObjects(RecompD3dPresenter *presenter)
{
    for (unsigned i = 0u; i < 2u; ++i) {
        resetMotionFrame(presenter, i);
        releaseCom(presenter->motion_frames[i].positions);
        presenter->motion_frames[i].capacity = 0u;
    }
    presenter->motion_objects.clear();
    releaseCom(presenter->motion_object_vs);
    releaseCom(presenter->motion_object_ps);
    releaseCom(presenter->motion_object_layout);
    releaseCom(presenter->motion_object_buffer);
    releaseCom(presenter->motion_index_buffer);
    presenter->motion_index_capacity = 0u;
    presenter->motion_object_samples = 0u;
}

uint64_t motionHash(uint64_t hash, const void *bytes, size_t size)
{
    const auto *at = static_cast<const unsigned char *>(bytes);
    for (; size >= 4u; size -= 4u, at += 4u) {
        uint32_t word;
        std::memcpy(&word, at, sizeof word);
        hash = (hash ^ word) * 0x100000001b3ull;
    }
    return hash;
}

/* What names one object across frames: its guest buffers, as RTGI and frame
   interpolation use, and its viewport. A mirror's copy is another object. */
uint64_t motionKey(const RecompD3dPresenterDrawCommand &draw, const D3D11_VIEWPORT &viewport)
{
    const float *m = draw.transform;
    const float handedness = m[0] * (m[5] * m[11] - m[7] * m[9]) - m[1] * (m[4] * m[11] - m[7] * m[8]) +
        m[3] * (m[4] * m[9] - m[5] * m[8]);
    const uint32_t parts[] = {draw.interp_source.vertex_address, draw.interp_source.vertex_set,
        draw.interp_source.index_address, draw.vertex_count, draw.vertex_stride, draw.index_count,
        draw.primitive_type, draw.program_count, handedness < 0.0f ? 1u : 0u};
    return motionHash(motionHash(0xcbf29ce484222325ull, parts, sizeof parts), &viewport, sizeof viewport);
}

/* The world matrix behind a fixed-function draw's transform. interp_world is
   not it: an interpolated lit draw keeps the packet's there. */
bool motionWorld(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw, Float4x4 &world)
{
    if (draw.program_count != 0u || !draw.has_transform) return false;
    if (std::memcmp(&presenter->motion_world_camera, draw.view_projection, sizeof draw.view_projection) != 0) {
        std::memcpy(&presenter->motion_world_camera, draw.view_projection, sizeof draw.view_projection);
        presenter->motion_world_valid = matrixInverse(presenter->motion_world_camera, presenter->motion_world_inverse);
    }
    if (!presenter->motion_world_valid) return false;
    Float4x4 transform;
    std::memcpy(&transform, draw.transform, sizeof transform);
    world = transform * presenter->motion_world_inverse;
    return true;
}

// Above the rounding of taking the world back out of a transform, and far below a pixel.
bool motionWorldMoved(const Float4x4 &a, const Float4x4 &b)
{
    float scale = 1.0f, change = 0.0f;
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 3; ++c) {
        scale = (std::max)(scale, std::fabs(a.m[r][c]));
        change = (std::max)(change, std::fabs(a.m[r][c] - b.m[r][c]));
    }
    return change > 1.0e-5f * scale;
}

bool motionJumped(const MotionDraw &now, const MotionDraw &before)
{
    if (!now.has_anchor || !before.has_anchor) return now.has_anchor != before.has_anchor;
    const float x = now.anchor.x - before.anchor.x, y = now.anchor.y - before.anchor.y, z = now.anchor.z - before.anchor.z;
    return !(x * x + y * y + z * z <= kMotionJump * kMotionJump);
}

/* Draws the bound draw's vertices again, as points into this frame's capture
   buffer. Past its end the draw goes without, and the next buffer grows. */
bool captureMotionPositions(RecompD3dPresenter *presenter, const DrawPipeline &pipeline, MotionFrame &frame,
    uint32_t vertex_count)
{
    frame.wanted += vertex_count;
    if (frame.positions == nullptr || vertex_count > frame.capacity - frame.used) return false;
    if (pipeline.capture_shader == nullptr) {
        if (pipeline.vertex_code == nullptr) return false;
        const D3D11_SO_DECLARATION_ENTRY entry = {0u, "SV_POSITION", 0u, 0u, 4u, 0u};
        const UINT stride = kMotionPositionBytes;
        const HRESULT result = presenter->device->CreateGeometryShaderWithStreamOutput(
            pipeline.vertex_code->GetBufferPointer(), pipeline.vertex_code->GetBufferSize(), &entry, 1u, &stride, 1u,
            D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &pipeline.capture_shader);
        releaseCom(pipeline.vertex_code);  // made or refused, once
        if (FAILED(result)) {
            std::fprintf(stderr, "recomp d3d presenter: object motion unavailable for fvf=0x%08X hr=0x%08lX\n",
                static_cast<unsigned>(pipeline.fvf), static_cast<unsigned long>(result));
            return false;
        }
    }
    auto *context = presenter->context;
    const UINT offset = frame.used * kMotionPositionBytes;
    context->GSSetShader(pipeline.capture_shader, nullptr, 0u);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    context->SOSetTargets(1u, &frame.positions, &offset);
    context->Draw(vertex_count, 0u);
    context->GSSetShader(nullptr, nullptr, 0u);
    presenter->bound.gs = nullptr;
    presenter->bound.has_gs = true;
    presenter->bound.topology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST;
    return true;
}

/* Follows submitDraw's own draw call, with everything it bound still bound. */
void noteMotionDraw(RecompD3dPresenter *presenter, const RecompD3dPresenterDrawCommand &draw,
    const ResolvedDraw &resolved, UINT index_count)
{
    if (!presenter->motion.vectors || presenter->motion_done || draw.interp_source.vertex_address == 0u ||
        draw.primitive_type == RECOMP_D3D_PT_LINELIST || !recompD3dSceneDraw(draw, resolved.layout)) return;
    MotionFrame &frame = presenter->motion_frames[presenter->motion_write];
    const D3D11_VIEWPORT &viewport = presenter->bound.viewport;
    MotionObject &object = presenter->motion_objects[motionKey(draw, viewport)];
    MotionDraw &entry = object.frames[presenter->motion_write];

    float ends[2][3];
    const auto *vertices = static_cast<const unsigned char *>(draw.vertex_bytes);
    std::memcpy(ends[0], vertices + resolved.layout.position_offset, sizeof ends[0]);
    std::memcpy(ends[1], vertices + size_t(draw.vertex_count - 1u) * draw.vertex_stride + resolved.layout.position_offset,
        sizeof ends[1]);
    const uint64_t pose = motionHash(motionHash(0u, ends, sizeof ends),
        draw.blend_transforms, draw.blend_weight_count * sizeof draw.blend_transforms[0]);
    if (entry.serial == frame.serial) {
        // A program's pose is in its constants, so its repeats cannot be told from other objects.
        entry.ambiguous = entry.ambiguous || entry.pose != pose || draw.program_count != 0u ||
            std::memcmp(&entry.transform, draw.transform, sizeof entry.transform) != 0;
        return;
    }
    entry = {};
    entry.serial = frame.serial;
    entry.pose = pose;
    const bool fixed = motionWorld(presenter, draw, entry.world);
    if (!fixed && draw.program_count != 0u && draw.has_interp_transforms)
        std::memcpy(&entry.world, draw.interp_world[0], sizeof entry.world);
    entry.has_anchor = fixed || (draw.program_count != 0u && draw.has_interp_transforms);
    entry.anchor = Float4{ends[0][0], ends[0][1], ends[0][2], 1.0f} * entry.world;
    std::memcpy(&entry.transform, draw.transform, sizeof entry.transform);

    entry.posed = draw.fighter != 0u || draw.blend_weight_count != 0u;
    if (!entry.posed) {
        const MotionDraw &before = object.frames[presenter->motion_write ^ 1u];
        if (!fixed || before.serial != presenter->motion_frames[presenter->motion_write ^ 1u].serial ||
            !motionWorldMoved(entry.world, before.world)) return;
    }
    const uint32_t first_index = static_cast<uint32_t>(frame.indices.size());
    const auto *const indices = static_cast<const uint16_t *>(draw.index_bytes);
    if (draw.primitive_type == RECOMP_D3D_PT_TRIANGLEFAN) {
        frame.indices.resize(first_index + index_count);
        recompD3dExpandFanIndices(indices, draw.index_count, draw.triangle_count, frame.indices.data() + first_index);
    } else {
        frame.indices.insert(frame.indices.end(), indices, indices + index_count);
    }
    if (!captureMotionPositions(presenter, *resolved.pipeline, frame, draw.vertex_count)) {
        frame.indices.resize(first_index);
        return;
    }
    frame.captured.push_back(&object);
    entry.captured = true;
    entry.first_vertex = frame.used;
    frame.used += draw.vertex_count;
    entry.first_index = first_index;
    entry.index_count = index_count;
    entry.topology = resolved.topology;
    entry.viewport = viewport;
    if (recompD3dMotionJitters(presenter->motion.jitter, presenter->visibility_active != nullptr, draw, resolved.layout)) {
        entry.jitter[0] = presenter->motion_jitter[0];
        entry.jitter[1] = presenter->motion_jitter[1];
    }
    entry.cull = draw.cull_mode;
    entry.depth_bias = draw.depth_bias;
    entry.slope_bias = resolved.scaled_slope
        ? recomp_d3d_native_slope_bias(draw.slope_scaled_depth_bias, resolved.scale_x, resolved.scale_y)
        : draw.slope_scaled_depth_bias;
}

bool ensureMotionObjects(RecompD3dPresenter *presenter)
{
    if (presenter->motion_object_ps != nullptr && presenter->motion_object_samples == presenter->msaa) return true;
    releaseCom(presenter->motion_object_vs);
    releaseCom(presenter->motion_object_ps);
    releaseCom(presenter->motion_object_layout);
    releaseCom(presenter->motion_object_buffer);
    static const char source[] =
        "#ifdef RECOMP_MOTION_MSAA\nTexture2DMS<float4> scene_depth : register(t0);\n"
        "float sceneDepth(int2 p) { return scene_depth.Load(p, 0).x; }\n"
        "#else\nTexture2D<float4> scene_depth : register(t0);\n"
        "float sceneDepth(int2 p) { return scene_depth.Load(int3(p, 0)).x; }\n#endif\n"
        "cbuffer Object : register(b0) { row_major float4x4 reproject; float4 viewport; float4 jitter; float4 slack; };\n"
        "struct Vertex { float4 position : SV_Position; float4 previous : TEXCOORD0; };\n"
        "Vertex vs(float4 position : POSITION0, float4 previous : POSITION1) {\n"
        " Vertex output;\n"
        " output.position = position;\n"
        " previous.xy -= jitter.zw * previous.w;\n"
        " output.previous = mul(previous, reproject);\n"
        " return output;\n"
        "}\n"
        "float4 ps(Vertex input) : SV_Target {\n"
        " float z = input.position.z;\n"
        " float slope = abs(ddx(z)) + abs(ddy(z));\n"
        " if (abs(sceneDepth(int2(input.position.xy)) - z) > slack.x + slack.y * slope) discard;\n"
        " if (input.previous.w <= 1.0e-6) discard;\n"
        " float2 previous = viewport.xy + (input.previous.xy / input.previous.w * float2(0.5, -0.5) + 0.5) * viewport.zw;\n"
        " return float4(previous - (input.position.xy - jitter.xy), 0, 0);\n"
        "}\n";
    const D3D_SHADER_MACRO msaa_macro[] = {{"RECOMP_MOTION_MSAA", "1"}, {nullptr, nullptr}};
    ID3DBlob *code = nullptr;
    HRESULT result = createCachedVertexShader(presenter->device, source, sizeof source - 1u, "vs", "vs_4_0",
        nullptr, D3DCOMPILE_OPTIMIZATION_LEVEL3, "object motion", &presenter->motion_object_vs, &code);
    if (SUCCEEDED(result)) {
        const D3D11_INPUT_ELEMENT_DESC elements[] = {
            {"POSITION", 0u, DXGI_FORMAT_R32G32B32A32_FLOAT, 0u, 0u, D3D11_INPUT_PER_VERTEX_DATA, 0u},
            {"POSITION", 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, 1u, 0u, D3D11_INPUT_PER_VERTEX_DATA, 0u}};
        result = presenter->device->CreateInputLayout(elements, 2u, code->GetBufferPointer(), code->GetBufferSize(),
            &presenter->motion_object_layout);
    }
    releaseCom(code);
    if (SUCCEEDED(result)) {
        result = createCachedPixelShader(presenter->device, source, sizeof source - 1u,
            "ps", presenter->msaa > 1u ? "ps_4_1" : "ps_4_0", presenter->msaa > 1u ? msaa_macro : nullptr,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, "object motion", &presenter->motion_object_ps);
    }
    if (SUCCEEDED(result)) {
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(MotionObjectConstants);
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        result = presenter->device->CreateBuffer(&buffer, nullptr, &presenter->motion_object_buffer);
    }
    if (FAILED(result)) {
        std::fprintf(stderr, "recomp d3d presenter: object motion unavailable hr=0x%08lX\n",
            static_cast<unsigned long>(result));
        releaseCom(presenter->motion_object_ps);
        return false;
    }
    presenter->motion_object_samples = presenter->msaa;
    return true;
}

/* Runs inside runMotion, with the vectors bound as the target and the scene's
   depth at t0. Without the shaders every object keeps the camera's motion. */
void drawObjectMotion(RecompD3dPresenter *presenter)
{
    // The capture buffers leave the stream output before they are read as vertices or replaced.
    presenter->context->SOSetTargets(0u, nullptr, nullptr);
    const MotionFrame &frame = presenter->motion_frames[presenter->motion_write];
    const MotionFrame &last = presenter->motion_frames[presenter->motion_write ^ 1u];
    if (frame.indices.empty() || !recomp_motion_continues(presenter->motion_camera, presenter->motion_previous) ||
        !ensureMotionObjects(presenter)) return;
    auto *context = presenter->context;
    const UINT index_bytes = static_cast<UINT>(frame.indices.size() * sizeof(uint16_t));
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!ensureDynamicBuffer(presenter, &presenter->motion_index_buffer, presenter->motion_index_capacity,
            index_bytes, D3D11_BIND_INDEX_BUFFER) ||
        FAILED(context->Map(presenter->motion_index_buffer, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return;
    std::memcpy(mapped.pData, frame.indices.data(), index_bytes);
    context->Unmap(presenter->motion_index_buffer, 0u);

    context->IASetInputLayout(presenter->motion_object_layout);
    context->IASetIndexBuffer(presenter->motion_index_buffer, DXGI_FORMAT_R16_UINT, 0u);
    context->VSSetShader(presenter->motion_object_vs, nullptr, 0u);
    context->PSSetShader(presenter->motion_object_ps, nullptr, 0u);
    context->VSSetConstantBuffers(0u, 1u, &presenter->motion_object_buffer);
    context->PSSetConstantBuffers(0u, 1u, &presenter->motion_object_buffer);
    const D3D11_RECT whole = {0, 0, static_cast<LONG>(mainWidth(presenter)), static_cast<LONG>(mainHeight(presenter))};
    context->RSSetScissorRects(1u, &whole);
    MotionObjectConstants uploaded{};
    for (const MotionObject *const object : frame.captured) {
        const MotionDraw &now = object->frames[presenter->motion_write], &before = object->frames[presenter->motion_write ^ 1u];
        if (before.serial != last.serial || (now.posed && !before.captured)) {
            ++presenter->motion_counts.unmatched;
            continue;
        }
        if (now.ambiguous || before.ambiguous) {
            ++presenter->motion_counts.ambiguous;
            continue;
        }
        Float4x4 reproject{}, inverse;
        for (int i = 0; i < 4; ++i) reproject.m[i][i] = 1.0f;
        if (motionJumped(now, before) || (!now.posed && !matrixInverse(now.transform, inverse))) {
            ++presenter->motion_counts.jumped;
            continue;
        }
        if (!now.posed) reproject = inverse * before.transform;
        ID3D11RasterizerState *const raster = lookupRasterState(presenter, now.cull, now.depth_bias, now.slope_bias);
        if (raster == nullptr) continue;
        // A rigid draw starts from its own positions, so the jitter to remove is this frame's.
        const MotionDraw &source = now.posed ? before : now;
        MotionObjectConstants constants{};
        std::memcpy(constants.reproject, &reproject, sizeof constants.reproject);
        constants.viewport[0] = now.viewport.TopLeftX;
        constants.viewport[1] = now.viewport.TopLeftY;
        constants.viewport[2] = now.viewport.Width;
        constants.viewport[3] = now.viewport.Height;
        constants.jitter[0] = now.jitter[0];
        constants.jitter[1] = now.jitter[1];
        constants.jitter[2] = 2.0f * source.jitter[0] / now.viewport.Width;
        constants.jitter[3] = -2.0f * source.jitter[1] / now.viewport.Height;
        constants.slack[0] = 1.0e-6f;
        // Under MSAA the depth read is a sample's, up to half a pixel from the centre each way.
        constants.slack[1] = presenter->msaa > 1u ? 0.5f : 0.02f;
        if (std::memcmp(&uploaded, &constants, sizeof constants) != 0) {
            context->UpdateSubresource(presenter->motion_object_buffer, 0u, nullptr, &constants, 0u, 0u);
            uploaded = constants;
        }
        ID3D11Buffer *const buffers[] = {frame.positions, now.posed ? last.positions : frame.positions};
        const UINT strides[] = {kMotionPositionBytes, kMotionPositionBytes};
        const UINT offsets[] = {now.first_vertex * kMotionPositionBytes, source.first_vertex * kMotionPositionBytes};
        context->IASetVertexBuffers(0u, 2u, buffers, strides, offsets);
        context->IASetPrimitiveTopology(now.topology);
        context->RSSetState(raster);
        context->RSSetViewports(1u, &now.viewport);
        context->DrawIndexed(now.index_count, now.first_index, 0);
        ++presenter->motion_counts.objects;
    }
    ID3D11Buffer *const none[2] = {};
    const UINT zero[2] = {};
    context->IASetVertexBuffers(0u, 2u, none, zero, zero);
}

/* Ends a frame's captures. keep makes them the next frame's previous ones;
   else the frame is no step of the history and leaves nothing. */
void endMotionObjects(RecompD3dPresenter *presenter, bool keep)
{
    const uint32_t wanted = presenter->motion_frames[presenter->motion_write].wanted;
    if (presenter->motion_objects.size() > kMotionObjectsMax) presenter->motion_objects.clear();
    if (keep) presenter->motion_write ^= 1u;
    MotionFrame &next = presenter->motion_frames[presenter->motion_write];
    resetMotionFrame(presenter, presenter->motion_write);
    const uint32_t need = (std::max)(kMotionPositionsMin, (std::min)(wanted, kMotionPositionsMax));
    if (next.capacity >= need) return;
    releaseCom(next.positions);
    next.capacity = 0u;
    uint32_t capacity = kMotionPositionsMin;
    while (capacity < need) capacity *= 2u;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = capacity * kMotionPositionBytes;
    desc.BindFlags = D3D11_BIND_STREAM_OUTPUT | D3D11_BIND_VERTEX_BUFFER;
    if (SUCCEEDED(presenter->device->CreateBuffer(&desc, nullptr, &next.positions))) next.capacity = capacity;
}

/* RECOMP_PERF_COUNTER: objects drawn with their own motion in the second, and why
   others kept the camera's. Mostly unmatched fighters mean their keys are not stable. */
void reportMotionObjects(RecompD3dPresenter *presenter)
{
    MotionCounts &counts = presenter->motion_counts;
    if (presenter->motion.vectors) {
        std::fprintf(stderr, "recomp motion: objects=%u ambiguous=%u unmatched=%u jumped=%u\n",
            counts.objects, counts.ambiguous, counts.unmatched, counts.jumped);
    }
    counts = {};
}

#endif
