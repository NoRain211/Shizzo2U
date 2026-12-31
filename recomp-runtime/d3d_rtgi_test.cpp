// SPDX-License-Identifier: GPL-3.0-or-later
// RTGI scene capture on a DXR device: camera cuts, scattered vertices, repeated meshes, texture pack cutouts and mirrors.
#include "d3d_rtgi_internal.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #condition); \
        return false; \
    } \
} while (0)

namespace {

constexpr UINT kSize = 64;
struct Vertex { float x, y, z, nx, ny, nz, u, v; };
const uint16_t kQuad[] = {0, 1, 2, 2, 1, 3};
const Vertex kWall[] = {{-4, 4, 5, 0, 0, -1, 0, 0}, {4, 4, 5, 0, 0, -1, 1, 0},
    {-4, -4, 5, 0, 0, -1, 0, 1}, {4, -4, 5, 0, 0, -1, 1, 1}};

struct Targets {
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> color, depth;
};

bool makeTargets(ID3D11Device *device, ID3D11DeviceContext *context, Targets &out)
{
    const float gray[4] = {0.5f, 0.5f, 0.5f, 1};
    ComPtr<ID3D11Texture2D> color, target, depth;
    CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_B8G8R8A8_UNORM, kSize, kSize, 1, 1,
        D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)));
    CHECK(SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &out.target)));
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &color)));
    CHECK(SUCCEEDED(device->CreateShaderResourceView(color.Get(), nullptr, &out.color)));
    context->ClearRenderTargetView(out.target.Get(), gray);
    context->CopyResource(color.Get(), target.Get());
    desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &depth)));
    ComPtr<ID3D11DepthStencilView> dsv;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};  // MinGW has no CD3D11 helper for this one
    dsvDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    CHECK(SUCCEEDED(device->CreateDepthStencilView(depth.Get(), &dsvDesc, &dsv)));
    context->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0.9f, 0);
    const CD3D11_SHADER_RESOURCE_VIEW_DESC srvDesc(D3D11_SRV_DIMENSION_TEXTURE2D, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
    CHECK(SUCCEEDED(device->CreateShaderResourceView(depth.Get(), &srvDesc, &out.depth)));
    return true;
}

// An unlit textured mesh in world space, seen looking along +z from eyeX.
RecompD3dPresenterDrawCommand meshDraw(const Vertex *vertices, uint32_t vertexCount,
    const uint16_t *indices, uint32_t indexCount, float eyeX = 0)
{
    RecompD3dPresenterDrawCommand d{};
    d.primitive_type = 5;
    d.fvf = 0x112;
    d.vertex_stride = sizeof(Vertex);
    d.vertex_bytes = vertices;
    d.vertex_count = vertexCount;
    d.index_bytes = indices;
    d.index_count = indexCount;
    d.triangle_count = indexCount / 3;
    d.depth.depth_test_enable = d.depth.depth_write_enable = true;
    d.has_transform = d.has_interp_transforms = true;
    d.interp_source.vertex_address = 0x1000;
    for (int i = 0; i < 16; i += 5) d.interp_view[i] = d.interp_world[0][i] = 1;
    d.interp_view[12] = -eyeX;
    const float zn = 0.5f, zf = 50;
    d.projection[0] = d.projection[5] = 1.5f;
    d.projection[10] = zf / (zf - zn);
    d.projection[11] = 1;
    d.projection[14] = -zn * zf / (zf - zn);
    Float4x4 view, projection;
    std::memcpy(&view, d.interp_view, sizeof view);
    std::memcpy(&projection, d.projection, sizeof projection);
    const Float4x4 viewProjection = view * projection;
    std::memcpy(d.view_projection, &viewProjection, sizeof viewProjection);
    std::memcpy(d.transform, &viewProjection, sizeof viewProjection);
    return d;
}

// Adds a draw and waits for the helper thread, so that the scene can be looked at.
bool addDraw(D3dRtgi *r, const RecompD3dPresenterDrawCommand &draw, ID3D11ShaderResourceView *texture,
    ID3D11ShaderResourceView *mask, bool colorMaterial = false, bool reuse = false, bool stable = false)
{
    const bool added = d3d_rtgi_add_draw(r, draw, texture, mask, colorMaterial, reuse, stable);
    r->helper.finish();
    return added;
}

void apply(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    d3d_rtgi_apply(r, context, t.target.Get(), d3d_rtgi_is_reusing(r) ? nullptr : t.color.Get(), t.depth.Get(), 1);
}

// Interpolated passes reproject the last trace, but a cut traces the new view, once.
bool cameraCuts(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    const auto open = [&](float eyeX) {
        return addDraw(r, meshDraw(kWall, 4, kQuad, 6, eyeX), nullptr, nullptr, false, true);
    };
    CHECK(open(0) && !d3d_rtgi_is_reusing(r));  // no history yet
    apply(r, context, t);
    CHECK(!r->failed && r->historyValid);
    CHECK(open(0) && d3d_rtgi_is_reusing(r));
    apply(r, context, t);
    CHECK(open(0.2f) && d3d_rtgi_is_reusing(r));  // an ordinary camera move
    apply(r, context, t);
    CHECK(open(20) && !d3d_rtgi_is_reusing(r));
    apply(r, context, t);
    CHECK(open(20) && d3d_rtgi_is_reusing(r));
    apply(r, context, t);
    CHECK(!r->failed && r->stats.traced == 2 && r->stats.reused == 3);
    // A later larger draw chooses the camera: if it cuts while the first draw stays put,
    // reuse must be rejected instead of reprojecting across the cut.
    const uint16_t twoQuads[] = {0, 1, 2, 2, 1, 3, 0, 1, 2, 2, 1, 3};
    CHECK(addDraw(r, meshDraw(kWall, 4, kQuad, 6, 0), nullptr, nullptr, false, false));
    CHECK(addDraw(r, meshDraw(kWall, 4, twoQuads, 12, 0), nullptr, nullptr, false, false));
    CHECK(d3d_rtgi_apply(r, context, t.target.Get(), t.color.Get(), t.depth.Get(), 1));
    CHECK(addDraw(r, meshDraw(kWall, 4, kQuad, 6, 0), nullptr, nullptr, false, true));
    CHECK(addDraw(r, meshDraw(kWall, 4, twoQuads, 12, 20), nullptr, nullptr, false, true));
    CHECK(!d3d_rtgi_apply(r, context, t.target.Get(), nullptr, t.depth.Get(), 1));
    CHECK(!r->failed && !r->historyValid && r->stats.traced == 3 && r->stats.reused == 3);
    return true;
}

// The camera covers the target as the draw's viewport does, and only main-depth draws choose it.
bool viewports(D3dRtgi *r)
{
    auto draw = meshDraw(kWall, 4, kQuad, 6);
    draw.target.no_depth = true;
    CHECK(!addDraw(r, draw, nullptr, nullptr));
    draw.target.no_depth = false;
    draw.target.custom_depth = true;
    CHECK(!addDraw(r, draw, nullptr, nullptr));
    draw.target.custom_depth = false;
    const float whole[6] = {0, 0, 640, 480, 0, 1};
    std::memcpy(draw.viewport, whole, sizeof whole);
    CHECK(addDraw(r, draw, nullptr, nullptr));
    CHECK(std::memcmp(&r->camera, draw.view_projection, sizeof r->camera) == 0);
    d3d_rtgi_discard(r);
    // The view's centre axis lands on pixel (160, 360), and depth 0..1 on 0.5..1.
    const float quarter[6] = {0, 240, 320, 240, 0.5f, 1};
    std::memcpy(draw.viewport, quarter, sizeof quarter);
    CHECK(addDraw(r, draw, nullptr, nullptr));
    float camera[16];
    std::memcpy(camera, &r->camera, sizeof camera);
    const float z = 5, w = z * camera[11] + camera[15];
    const float depth = (z * draw.projection[10] + draw.projection[14]) / z;
    CHECK(std::fabs((z * camera[8] + camera[12]) / w + 0.5f) < 1e-5f);
    CHECK(std::fabs((z * camera[9] + camera[13]) / w + 0.5f) < 1e-5f);
    CHECK(std::fabs((z * camera[10] + camera[14]) / w - (0.5f + 0.5f * depth)) < 1e-5f);
    d3d_rtgi_discard(r);
    return true;
}

// A draw that indexes a few vertices of a large buffer adds only those, paired with the last frame's.
bool scatteredVertices(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    std::vector<Vertex> buffer(1000);
    const uint16_t used[] = {3, 400, 990, 999};
    uint16_t indices[6];
    for (int i = 0; i < 6; ++i) indices[i] = used[kQuad[i]];
    for (int frame = 0; frame < 2; ++frame) {
        for (int i = 0; i < 4; ++i) {
            buffer[used[i]] = kWall[i];
            buffer[used[i]].x += 0.25f * frame;
        }
        CHECK(addDraw(r, meshDraw(buffer.data(), 1000, indices, 6), nullptr, nullptr));
        CHECK(r->positions.size() == 4 && r->normals.size() == 4 && r->motions.size() == 4);
        for (int i = 0; i < 4; ++i) {
            CHECK(r->positions[i].x == buffer[used[i]].x && r->positions[i].y == kWall[i].y);
            CHECK(std::fabs(r->motions[i].x - 0.25f * frame) < 1e-6f);
        }
        // Double-sided: each triangle and its reverse.
        CHECK(r->indices.size() == 12 && r->triangles.size() == 4);
        for (const uint32_t index : r->indices) CHECK(index < 4);
        apply(r, context, t);
        CHECK(!r->failed);
    }
    // The same number of other vertices is another mesh, not one that moved.
    indices[0] = 5;
    buffer[5] = kWall[0];
    CHECK(addDraw(r, meshDraw(buffer.data(), 1000, indices, 6), nullptr, nullptr));
    CHECK(r->positions.size() == 4 && r->motions[0].x == 0 && r->motions[3].x == 0);
    apply(r, context, t);
    // So is a draw from another index buffer.
    std::vector<Vertex> moved(kWall, kWall + 4);
    const struct { uint32_t indices; float motion; } frames[] = {{0x10u, 0.0f}, {0x10u, 0.25f}, {0x20u, 0.0f}};
    for (const auto &frame : frames) {
        for (Vertex &vertex : moved) vertex.x += 0.25f;
        auto draw = meshDraw(moved.data(), 4, kQuad, 6);
        draw.interp_source.index_address = frame.indices;
        CHECK(addDraw(r, draw, nullptr, nullptr));
        CHECK(std::fabs(r->motions[0].x - frame.motion) < 1e-6f);
        apply(r, context, t);
    }
    // Repeated draws sharing one mesh key: when one disappears, the remaining stationary copy
    // must not inherit the disappeared copy's prior position as motion.
    auto copyA = meshDraw(kWall, 4, kQuad, 6);
    auto copyB = meshDraw(kWall, 4, kQuad, 6);
    copyA.interp_source.vertex_address = copyB.interp_source.vertex_address = 0x2000;
    copyB.interp_world[0][12] = 10.0f;
    CHECK(addDraw(r, copyA, nullptr, nullptr));
    CHECK(addDraw(r, copyB, nullptr, nullptr));
    apply(r, context, t);
    CHECK(addDraw(r, copyB, nullptr, nullptr));
    CHECK(std::fabs(r->motions[0].x) < 1e-6f);
    apply(r, context, t);
    // Compacted draws from one buffer with distinct vertex_set IDs are distinct meshes
    // and keep their motion across frames.
    std::vector<Vertex> setA(kWall, kWall + 4), setB(kWall, kWall + 4);
    for (int frame = 0; frame < 2; ++frame) {
        for (int i = 0; i < 4; ++i) {
            setA[i].x = kWall[i].x + 0.25f * frame;
            setB[i].x = kWall[i].x + 10.0f + 0.5f * frame;
        }
        auto dA = meshDraw(setA.data(), 4, kQuad, 6);
        auto dB = meshDraw(setB.data(), 4, kQuad, 6);
        dA.interp_source.vertex_address = dB.interp_source.vertex_address = 0x3000;
        dA.interp_source.vertex_set = 1u;
        dB.interp_source.vertex_set = 2u;
        CHECK(addDraw(r, dA, nullptr, nullptr));
        CHECK(addDraw(r, dB, nullptr, nullptr));
        CHECK(std::fabs(r->motions[0].x - 0.25f * frame) < 1e-6f);
        CHECK(std::fabs(r->motions[4].x - 0.5f * frame) < 1e-6f);
        apply(r, context, t);
    }
    d3d_rtgi_discard(r);
    return true;
}

// A repeated draw copies its kept geometry, which must match a rebuilt one after any input changes.
bool repeatedMeshes(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    std::vector<Vertex> wall(kWall, kWall + 4);
    uint16_t indices[6];
    std::memcpy(indices, kQuad, sizeof indices);
    float worldX = 0, light = 0.25f;
    const auto add = [&] {
        for (const uint32_t address : {0x1000u, 0x2000u}) {  // the second mesh starts at vertex 4
            auto draw = meshDraw(wall.data(), 4, indices, 6);
            draw.interp_source.vertex_address = address;
            draw.has_texture = draw.directional.enabled = true;
            for (int i = 0; i < 16; i += 5) draw.directional.world_transforms[0][i] = 1;
            draw.directional.world_transforms[0][12] = worldX;
            for (float &ambient : draw.directional.ambient_emissive) ambient = light;
            if (!addDraw(r, draw, t.color.Get(), nullptr, true)) return false;
        }
        return true;
    };
    const auto same = [](const auto &a, const auto &b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0;
    };
    for (int step = 0; step < 5; ++step) {
        if (step == 1) wall[2].y -= 1;
        if (step == 2) worldX = 0.5f;
        if (step == 3) light = 0.75f;
        if (step == 4) std::swap(indices[0], indices[1]);
        for (int frame = 0; frame < 3; ++frame) {
            CHECK(add());
            if (step == 2) CHECK(std::fabs(r->motions[5].x - (frame == 0 ? 0.5f : 0.0f)) < 1e-6f);
            apply(r, context, t);
            CHECK(!r->failed);
        }
        size_t kept = 0;
        for (const auto &mesh : r->meshCache) kept += !mesh.second.positions.empty();
        CHECK(kept == size_t(step + 1) * 2);
        CHECK(add());
        const auto positions = r->positions, normals = r->normals, tints = r->tints;
        const auto uvs = r->uvs;
        const auto sceneIndices = r->indices;
        d3d_rtgi_discard(r);
        const auto cache = std::move(r->meshCache);
        r->meshCache.clear();
        CHECK(add());
        CHECK(positions.size() == 8 && same(positions, r->positions) && same(normals, r->normals) &&
            same(uvs, r->uvs) && same(tints, r->tints) && same(sceneIndices, r->indices));
        CHECK(std::fabs(tints[4].x - light) < 1e-6f && positions[4].x == wall[0].x + worldX);
        d3d_rtgi_discard(r);
        r->meshCache = cache;
    }
    // Out of sight for long enough, they are forgotten.
    for (int frame = 0; frame < 256; ++frame) {
        CHECK(addDraw(r, meshDraw(kWall, 4, kQuad, 6), nullptr, nullptr));
        apply(r, context, t);
    }
    CHECK(!r->failed && r->meshCache.size() == 1);
    // A fighter's parts are never kept.
    auto fighter = meshDraw(kWall, 4, kQuad, 6, 0);
    fighter.fighter = RECOMP_D3D_FIGHTER_DRAW;
    fighter.interp_source.vertex_address = 0x4000;
    CHECK(addDraw(r, fighter, nullptr, nullptr));
    CHECK(r->positions.size() == 4 && r->meshCache.size() == 1);
    d3d_rtgi_discard(r);
    return true;
}

/* Many draws at once, as the game sends them, keep their order and pair with the last frame's. The caller's
   buffer is reused at once unless it said that it lasts. */
bool helperThread(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    constexpr int meshes = 500;
    std::vector<Vertex> lasting(meshes * 4);
    for (const bool stable : {false, true}) for (int frame = 0; frame < 3; ++frame) {
        for (int m = 0; m < meshes; ++m) {
            Vertex scratch[4], *vertices = stable ? &lasting[m * 4] : scratch;
            for (int i = 0; i < 4; ++i) {
                vertices[i] = kWall[i];
                vertices[i].x += 10.0f * m + 0.25f * frame;
            }
            auto draw = meshDraw(vertices, 4, kQuad, 6);
            draw.interp_source.vertex_address = 0x1000 * (m + 1) + stable;
            CHECK(d3d_rtgi_add_draw(r, draw, nullptr, nullptr, false, false, stable));
            if (!stable) std::memset(scratch, 0, sizeof scratch);
        }
        d3d_rtgi_finish(r);
        std::memset(lasting.data(), 0, lasting.size() * sizeof(Vertex));  // a finished draw's memory may go
        CHECK(r->positions.size() == meshes * 4 && r->indices.size() == meshes * 12);
        for (int m = 0; m < meshes; ++m) {
            CHECK(r->positions[m * 4].x == kWall[0].x + 10.0f * m + 0.25f * frame);
            CHECK(std::fabs(r->motions[m * 4].x - (frame ? 0.25f : 0.0f)) < 1e-3f);
        }
        apply(r, context, t);
        CHECK(!r->failed && r->positions.empty());
    }
    // Leaving a frame out must not leave work behind either.
    CHECK(d3d_rtgi_add_draw(r, meshDraw(kWall, 4, kQuad, 6), nullptr, nullptr));
    d3d_rtgi_discard(r);
    CHECK(r->positions.empty() && r->helper.jobs.empty());
    return true;
}

// A texture pack image is a cutout like the guest's own: with generated mips, which makes it a render
// target, and in BC7. Neither changes, so each is copied once.
bool packCutouts(D3dRtgi *r, ID3D11Device *device, ID3D11DeviceContext *context, const Targets &t)
{
    ComPtr<ID3D11Texture2D> mipped, bc7;
    ComPtr<ID3D11ShaderResourceView> mippedView, bc7View;
    CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_B8G8R8A8_UNORM, 8, 8, 1, 0,
        D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &mipped)));
    CHECK(SUCCEEDED(device->CreateShaderResourceView(mipped.Get(), nullptr, &mippedView)));
    const uint8_t block[16] = {0x40};
    const D3D11_SUBRESOURCE_DATA data{block, 16, 0};
    const CD3D11_TEXTURE2D_DESC bc7Desc(DXGI_FORMAT_BC7_UNORM, 4, 4, 1, 1,
        D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE);
    CHECK(SUCCEEDED(device->CreateTexture2D(&bc7Desc, &data, &bc7)));
    CHECK(SUCCEEDED(device->CreateShaderResourceView(bc7.Get(), nullptr, &bc7View)));
    for (ID3D11ShaderResourceView *view : {mippedView.Get(), bc7View.Get()}) {
        auto draw = meshDraw(kWall, 4, kQuad, 6);
        draw.has_texture = true;
        draw.depth.alpha_test_enable = true;
        draw.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
        draw.depth.alpha_ref = 128;
        for (int frame = 0; frame < 2; ++frame) {
            CHECK(addDraw(r, draw, view, nullptr, true));
            CHECK(r->materials.size() == 1);
            const RtgiMaterial material = r->materials[0];
            CHECK(material.slice != opaqueMaterial && material.colorSlice != opaqueMaterial);
            CHECK(r->alphaCache[material.slice].dirty == (frame == 0));
            CHECK(r->colorCache[material.colorSlice].dirty == (frame == 0));
            apply(r, context, t);
            CHECK(!r->failed);
        }
    }
    // Bounce colour is texture times diffuse: a draw that selects only one has none.
    auto selected = meshDraw(kWall, 4, kQuad, 6);
    selected.has_texture = selected.directional.stage_mode = true;
    for (const float diffuse : {1.0f, 0.0f}) {
        const float stage[4] = {1, diffuse, 1, 1};
        std::memcpy(selected.directional.stage, stage, sizeof stage);
        CHECK(addDraw(r, selected, bc7View.Get(), nullptr, true));
        CHECK(r->materials.size() == (diffuse != 0 ? 1u : 0u));  // an opaque draw without colour records none
        d3d_rtgi_discard(r);
    }
    // The texture factor's alpha alone can cut a draw out too.
    auto faded = meshDraw(kWall, 4, kQuad, 6);
    faded.has_texture = faded.depth.alpha_test_enable = faded.modulate_texture_factor_alpha = true;
    faded.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
    faded.depth.alpha_ref = 128;
    faded.texture_factor = 0x00ffffffu;
    CHECK(addDraw(r, faded, bc7View.Get(), nullptr));
    CHECK(r->materials.size() == 1 && r->materials[0].factor == 0);
    d3d_rtgi_discard(r);
    // Bounce colour excludes RGB texture-factor modes that capture does not evaluate.
    for (int mode = 0; mode < 2; ++mode) {
        auto tf = meshDraw(kWall, 4, kQuad, 6);
        tf.has_texture = true;
        tf.texture_factor = 0xffff0000u;
        if (mode == 0) tf.texture_factor_modulate = true;
        else tf.texture_factor_color_scale = 2u;
        CHECK(addDraw(r, tf, bc7View.Get(), nullptr, true));
        CHECK(r->materials.empty());
        d3d_rtgi_discard(r);
    }
    // ALPHAKILL discards zero-alpha texels even when depth alpha testing is off or ALWAYS.
    for (bool alwaysTest : {false, true}) {
        auto kill = meshDraw(kWall, 4, kQuad, 6);
        kill.has_texture = kill.alpha_kill = true;
        kill.depth.alpha_test_enable = alwaysTest;
        kill.depth.alpha_func = RECOMP_D3D_COMPARE_ALWAYS;
        CHECK(addDraw(r, kill, bc7View.Get(), nullptr));
        CHECK(r->materials.size() == 1 && r->materials[0].slice != opaqueMaterial &&
            (r->materials[0].test & (1u << 17)) != 0 &&
            (r->materials[0].test & 7u) == RECOMP_D3D_COMPARE_ALWAYS);
        d3d_rtgi_discard(r);
    }
    // Lit draws take the texture's alpha by stage[2] and the texture factor's or material's by stage[3].
    for (const float textureAlpha : {1.0f, 0.0f}) for (const float alphaSrc : {2.0f, 1.0f}) {
        auto lit = meshDraw(kWall, 4, kQuad, 6);
        lit.has_texture = lit.depth.alpha_test_enable = true;
        lit.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
        lit.depth.alpha_ref = 128;
        lit.texture_factor = 0x00ffffffu;
        lit.directional.enabled = lit.directional.stage_mode = true;
        const float stage[4] = {1, 1, textureAlpha, alphaSrc};
        std::memcpy(lit.directional.stage, stage, sizeof stage);
        lit.directional.material_diffuse[3] = 0.25f;
        for (int i = 0; i < 16; i += 5) lit.directional.world_transforms[0][i] = 1;
        CHECK(addDraw(r, lit, bc7View.Get(), nullptr));
        CHECK(r->materials.size() == 1 && r->materials[0].factor == (alphaSrc > 1.5f ? 0.0f : 1.0f) &&
            r->materials[0].alpha == (alphaSrc > 1.5f ? 1.0f : 0.25f) &&
            ((r->materials[0].test >> 15) & 1u) == (textureAlpha == 0));
        d3d_rtgi_discard(r);
    }
    // Alpha taken from the texture or the vertices ignores material_alpha, which the adapter leaves at 0.
    for (const auto mode : {RECOMP_D3D_MATERIAL_ALPHA_SELECT_TEXTURE, RECOMP_D3D_MATERIAL_ALPHA_SELECT_VERTEX_DIFFUSE}) {
        auto selected = meshDraw(kWall, 4, kQuad, 6);
        selected.has_texture = selected.depth.alpha_test_enable = true;
        selected.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
        selected.material_alpha_mode = mode;
        selected.material_alpha = 0;
        CHECK(addDraw(r, selected, bc7View.Get(), nullptr));
        CHECK(r->materials.size() == 1 && r->materials[0].alpha == 1 &&
            ((r->materials[0].test >> 15) & 1u) == (mode == RECOMP_D3D_MATERIAL_ALPHA_SELECT_VERTEX_DIFFUSE));
        d3d_rtgi_discard(r);
    }
    // Nothing recorded: the caller must light the scene itself.
    CHECK(!d3d_rtgi_apply(r, context, t.target.Get(), t.color.Get(), t.depth.Get(), 1));
    return true;
}

} // namespace

// A marked level surface mirrors what is off the screen: here a white ceiling behind a camera looking down.
bool mirroredFloor(D3dRtgi *r, ID3D11Device *device, ID3D11DeviceContext *context)
{
    const uint32_t white = 0xffffffff;
    const D3D11_SUBRESOURCE_DATA data{&white, 4, 0};
    CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_B8G8R8A8_UNORM, 1, 1, 1, 1);
    ComPtr<ID3D11Texture2D> texture, staging;
    ComPtr<ID3D11ShaderResourceView> view;
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)));
    CHECK(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &view)));
    desc = CD3D11_TEXTURE2D_DESC(DXGI_FORMAT_B8G8R8A8_UNORM, kSize, kSize, 1, 1, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
    CHECK(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    const float y = 5 - 0.5f / (1 - 0.9f * 49.5f / 50);  // where makeTargets' depth puts it, 5 below the eye
    const Vertex floor[] = {{-9, y, 9, 0, 1, 0, 0, 0}, {9, y, 9, 0, 1, 0, 1, 0},
        {-9, y, -9, 0, 1, 0, 0, 1}, {9, y, -9, 0, 1, 0, 1, 1}};
    const Vertex ceiling[] = {{-40, 20, -40, 0, -1, 0, 0, 0}, {40, 20, -40, 0, -1, 0, 1, 0},
        {-40, 20, 40, 0, -1, 0, 0, 1}, {40, 20, 40, 0, -1, 0, 1, 1}};
    int shade[2];
    for (const int marked : {0, 1}) {
        Targets t;
        CHECK(makeTargets(device, context, t));
        for (const Vertex *mesh : {floor, ceiling}) {
            auto draw = meshDraw(mesh, 4, kQuad, 6);
            const float down[16] = {1, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 5, 1};
            std::memcpy(draw.interp_view, down, sizeof down);
            Float4x4 camera, projection;
            std::memcpy(&camera, down, sizeof camera);
            std::memcpy(&projection, draw.projection, sizeof projection);
            camera = camera * projection;
            std::memcpy(draw.view_projection, &camera, sizeof camera);
            std::memcpy(draw.transform, &camera, sizeof camera);
            draw.has_texture = true;
            draw.interp_source.vertex_address = mesh == floor ? 0x1000 : 0x2000;
            if (mesh == floor) draw.reflectance = float(2 * marked);
            CHECK(addDraw(r, draw, view.Get(), nullptr, true));
        }
        apply(r, context, t);
        CHECK(!r->failed && r->reflected == (marked != 0));
        ComPtr<ID3D11Resource> target;
        t.target->GetResource(&target);
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped;
        CHECK(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
        shade[marked] = static_cast<const uint8_t *>(mapped.pData)[kSize / 2 * mapped.RowPitch + kSize / 2 * 4];
        context->Unmap(staging.Get(), 0);
    }
    std::printf("mirrored floor: %d, unmarked %d\n", shade[1], shade[0]);
    CHECK(shade[1] > shade[0] + 15);
    return true;
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, &context))) {
        std::puts("SKIP RTGI capture: no Direct3D 11 GPU");
        return 77;
    }
    // Software renderers (WARP) must stay rejected as unsupported so CI keeps skipping them.
    ComPtr<ID3D11Device> warp;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &warp, nullptr, nullptr)) && d3d_rtgi_supported(warp.Get())) {
        std::puts("FAIL RTGI capture: WARP software renderer reported as supported");
        return 1;
    }
    if (!d3d_rtgi_supported(device.Get())) {
        std::puts("SKIP RTGI capture: no hardware DXR 1.1 GPU");
        return 77;
    }
    using Rtgi = std::unique_ptr<D3dRtgi, decltype(&d3d_rtgi_destroy)>;
    const auto create = [&] { return Rtgi(d3d_rtgi_create(device.Get(), kSize, kSize, 640, 480, true), &d3d_rtgi_destroy); };
    auto rtgi = create();
    if (!rtgi) {
        std::puts("FAIL RTGI capture: d3d_rtgi_create failed on a DXR 1.1 GPU");
        return 1;
    }
    Targets targets;
    if (!makeTargets(device.Get(), context.Get(), targets)) return 1;
    bool passed = cameraCuts(rtgi.get(), context.Get(), targets);
    // Each case gets its own history and caches.
    rtgi = create();
    passed &= rtgi && viewports(rtgi.get());
    rtgi = create();
    passed &= rtgi && scatteredVertices(rtgi.get(), context.Get(), targets);
    rtgi = create();
    passed &= rtgi && repeatedMeshes(rtgi.get(), context.Get(), targets);
    rtgi = create();
    passed &= rtgi && helperThread(rtgi.get(), context.Get(), targets);
    rtgi = create();
    passed &= rtgi && packCutouts(rtgi.get(), device.Get(), context.Get(), targets);
    rtgi = create();
    passed &= rtgi && mirroredFloor(rtgi.get(), device.Get(), context.Get());
    if (passed) std::puts("PASS RTGI capture: camera cuts, viewports, scattered vertices, repeated meshes, the helper thread, texture pack cutouts and mirrors");
    return passed ? 0 : 1;
}
