// SPDX-License-Identifier: GPL-3.0-or-later
// RTGI scene capture on a DXR device: camera cuts, scattered vertices and texture pack cutouts.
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

void apply(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    d3d_rtgi_apply(r, context, t.target.Get(), d3d_rtgi_is_reusing(r) ? nullptr : t.color.Get(), t.depth.Get(), 1);
}

// Interpolated passes reproject the last trace, but a cut traces the new view, once.
bool cameraCuts(D3dRtgi *r, ID3D11DeviceContext *context, const Targets &t)
{
    const auto open = [&](float eyeX) {
        return d3d_rtgi_add_draw(r, meshDraw(kWall, 4, kQuad, 6, eyeX), nullptr, nullptr, false, true);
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
        CHECK(d3d_rtgi_add_draw(r, meshDraw(buffer.data(), 1000, indices, 6), nullptr, nullptr));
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
    CHECK(d3d_rtgi_add_draw(r, meshDraw(buffer.data(), 1000, indices, 6), nullptr, nullptr));
    CHECK(r->positions.size() == 4 && r->motions[0].x == 0 && r->motions[3].x == 0);
    apply(r, context, t);
    // So is a draw the adapter packed from other vertices, or one from another index buffer.
    std::vector<Vertex> packed(kWall, kWall + 4);
    const struct { uint32_t set, indices; float motion; } frames[] = {
        {1u, 0x10u, 0.0f}, {1u, 0x10u, 0.25f}, {2u, 0x10u, 0.0f}, {2u, 0x20u, 0.0f}};
    for (const auto &frame : frames) {
        for (Vertex &vertex : packed) vertex.x += 0.25f;
        auto draw = meshDraw(packed.data(), 4, kQuad, 6);
        draw.interp_source.vertex_set = frame.set;
        draw.interp_source.index_address = frame.indices;
        CHECK(d3d_rtgi_add_draw(r, draw, nullptr, nullptr));
        CHECK(std::fabs(r->motions[0].x - frame.motion) < 1e-6f);
        apply(r, context, t);
    }
    d3d_rtgi_discard(r);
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
            CHECK(d3d_rtgi_add_draw(r, draw, view, nullptr, true));
            CHECK(r->materials.size() == 1);
            const RtgiMaterial material = r->materials[0];
            CHECK(material.slice != opaqueMaterial && material.colorSlice != opaqueMaterial);
            CHECK(r->alphaCache[material.slice].dirty == (frame == 0));
            CHECK(r->colorCache[material.colorSlice].dirty == (frame == 0));
            apply(r, context, t);
            CHECK(!r->failed);
        }
    }
    // The texture factor's alpha alone can cut a draw out too.
    auto faded = meshDraw(kWall, 4, kQuad, 6);
    faded.has_texture = faded.depth.alpha_test_enable = faded.modulate_texture_factor_alpha = true;
    faded.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
    faded.depth.alpha_ref = 128;
    faded.texture_factor = 0x00ffffffu;
    CHECK(d3d_rtgi_add_draw(r, faded, bc7View.Get(), nullptr));
    CHECK(r->materials.size() == 1 && r->materials[0].factor == 0);
    d3d_rtgi_discard(r);
    // Nothing recorded: the caller must light the scene itself.
    CHECK(!d3d_rtgi_apply(r, context, t.target.Get(), t.color.Get(), t.depth.Get(), 1));
    return true;
}

} // namespace

int main()
{
    _putenv_s("RECOMP_D3D_RTGI_HZ", "0");  // these frames arrive faster than 60 Hz
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &device, nullptr, &context))) {
        std::puts("SKIP RTGI capture: no Direct3D 11 GPU");
        return 77;
    }
    using Rtgi = std::unique_ptr<D3dRtgi, decltype(&d3d_rtgi_destroy)>;
    const auto create = [&] { return Rtgi(d3d_rtgi_create(device.Get(), kSize, kSize, true), &d3d_rtgi_destroy); };
    auto rtgi = create();
    if (!rtgi) {
        std::puts("SKIP RTGI capture: no DXR 1.1 GPU");
        return 77;
    }
    Targets targets;
    if (!makeTargets(device.Get(), context.Get(), targets)) return 1;
    bool passed = cameraCuts(rtgi.get(), context.Get(), targets);
    // Each case gets its own history and caches.
    rtgi = create();
    passed &= rtgi && scatteredVertices(rtgi.get(), context.Get(), targets);
    rtgi = create();
    passed &= rtgi && packCutouts(rtgi.get(), device.Get(), context.Get(), targets);
    if (passed) std::puts("PASS RTGI capture: camera cuts, scattered vertices and texture pack cutouts");
    return passed ? 0 : 1;
}
