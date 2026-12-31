// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_D3D_RTGI_COMPOSITE_H
#define DOA2U_RECOMP_D3D_RTGI_COMPOSITE_H

/* D3D11 HLSL for RTGI's fullscreen passes: texture-cache copies, reduction to
   trace resolution and the composite. Included only by d3d_rtgi.cpp. */

static const char fullscreenSource[] = R"(
Texture2D<float4> colorImage : register(t0);
#if MULTISAMPLED
Texture2DMS<float> depthImage : register(t1);
float readDepth(int2 p) { return depthImage.Load(p, 0); }
#else
Texture2D<float> depthImage : register(t1);
float readDepth(int2 p) { return depthImage.Load(int3(p, 0)); }
#endif
Texture2D<float4> giImage : register(t2);
Texture2D<float> halfDepth : register(t3);
SamplerState linearClamp : register(s0);
cbuffer Frame : register(b0) {
    float2 fullSize; float strength; float split;
    float2 traceSize; float texelPixels; uint reproject;
    row_major float4x4 reprojection; // this frame's clip space to the traced frame's
};
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return v;
}
float4 colorPS(Vertex v) : SV_Target { return colorImage.SampleLevel(linearClamp, v.uv, 0); }
float alphaPS(Vertex v) : SV_Target { return colorImage.SampleLevel(linearClamp, v.uv, 0).a; }
struct Reduced { float depth : SV_Target0; float4 color : SV_Target1; };
Reduced reducePS(Vertex v) {
    int2 p = min(int2(v.uv * fullSize), int2(fullSize) - 1);
    Reduced output;
    output.depth = readDepth(p);
    output.color = colorImage.Load(int3(p, 0));
    return output;
}
// Dual-source blend: target *= scale + add. Unchanged is exactly scale 1, add 0.
struct Gain { float4 add : SV_Target0; float4 scale : SV_Target1; };
// Depth change per pixel along this surface. Quad derivatives straddle a
// silhouette and admit the surface behind it, so take the flatter side per axis.
float surfaceSlope(int2 p, float depth) {
    int2 last = int2(fullSize) - 1;
    float2 before = float2(readDepth(max(p - int2(1, 0), 0)), readDepth(max(p - int2(0, 1), 0)));
    float2 after = float2(readDepth(min(p + int2(1, 0), last)), readDepth(min(p + int2(0, 1), last)));
    float2 toBefore = abs(before - depth), toAfter = abs(after - depth);
    // At the frame edge the clamped neighbour is this pixel; use the other side.
    toBefore = p > 0 ? toBefore : toAfter;
    toAfter = p < last ? toAfter : toBefore;
    float2 change = min(toBefore, toAfter);
    return change.x + change.y;
}
// The traced image at a pixel; false where it has none for that surface. uv: where to read this frame's trace inputs.
// moved: also take a reprojected pixel whose surface the trace did not see there.
bool upsample(Vertex v, float depth, float slope, bool moved, out float2 uv, out float3 result) {
    uv = v.uv;
    result = 0;
    if (depth >= 1 || v.uv.x < split) return false;
    // A frame between traces reads the last traced GI where this surface was then.
    float traced = depth;
    if (reproject) {
        float4 clip = mul(float4(v.uv * float2(2, -2) + float2(-1, 1), depth, 1), reprojection);
        if (clip.w <= 0) return false;
        uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
        traced = clip.z / clip.w;
    }
    // Bilinear upsampling that skips traced texels from another surface,
    // so light behind a silhouette does not bleed across it.
    float2 at = uv * traceSize - 0.5;
    int2 corner = int2(floor(at));
    float2 f = at - corner;
    float3 sum = 0, plain = 0;
    float total = 0;
    bool agrees = false;
    // A traced texel sits up to two of its widths away, so allow the local
    // depth slope over that distance on steep or grazing surfaces.
    float tolerance = max(max(2e-5, 0.025 * (1 - traced)), 2 * texelPixels * slope);
    [unroll] for (int i = 0; i < 4; ++i) {
        int2 offset = int2(i & 1, i >> 1);
        int2 q = clamp(corner + offset, int2(0, 0), int2(traceSize) - 1);
        float other = halfDepth.Load(int3(q, 0));
        bool same = abs(other - traced) <= tolerance;
        agrees = agrees || same;
        float bilinear = (offset.x ? f.x : 1 - f.x) * (offset.y ? f.y : 1 - f.y);
        float3 gi = giImage.Load(int3(q, 0)).rgb;
        float w = bilinear * (same ? 1 : moved ? 1e-3 : 0);
        sum += w * gi;
        plain += bilinear * gi;
        total += w;
    }
    // A sliver narrower than a half-resolution texel has no light of its own;
    // leaving it unchanged avoids a stepped halo of the surface behind it.
    // A reprojected frame keeps a moving silhouette lit with plain bilinear GI instead,
    // so it does not lose its GI between traces and regain it on the traced frame.
    if (moved ? !agrees && !reproject : total <= 0) return false;
    result = agrees ? sum / max(total, 1e-6) : plain;
    return true;
}
float4 mirrored(Vertex v, int2 p, float depth, float slope) {
    float2 uv;
    float3 light;
    // A fighter crossing the floor must not take its reflection.
    return upsample(v, depth, slope, false, uv, light) ? float4(saturate(light), 0) : 0;
}
Gain shade(Vertex v, int2 p, float depth, float slope) {
    Gain gain = {float4(0, 0, 0, 0), float4(1, 1, 1, 1)};
    float2 uv;
    float3 change;
    if (!upsample(v, depth, slope, true, uv, change)) return gain;
    change *= strength;
    // The 8-bit target cannot exceed white: fade brightening as the brightest
    // channel nears 1 so bright walls keep their texture and hue.
    float3 base = colorImage.SampleLevel(linearClamp, uv, 0).rgb;
    float headroom = saturate(1 - max(base.r, max(base.g, base.b)));
    gain.add.rgb = saturate(change * headroom);
    gain.scale.rgb = saturate(1 + min(change, 0));
    // Relighting quantizes the main target again, after its original dither.
    // Keep the noise fixed in screen space and preserve exactly unchanged pixels.
    float3 multiplier = gain.add.rgb + gain.scale.rgb;
    if (any(multiplier != 1)) {
        uint2 pixel = uint2(p);
        uint b = ((pixel.x ^ pixel.y) & 1) * 8 + (pixel.y & 1) * 4
            + (((pixel.x ^ pixel.y) >> 1) & 1) * 2 + ((pixel.y >> 1) & 1);
        float noise = ((b + 0.5) / 16 - 0.5) / 255;
        multiplier = max(0, multiplier + noise / max(max(base.r, max(base.g, base.b)), 1.0 / 255));
        gain.add.rgb = max(multiplier - 1, 0);
        gain.scale.rgb = min(multiplier, 1);
    }
    return gain;
}
#if MULTISAMPLED
// Shading per sample costs the sample count in invocations. Shade per pixel
// instead: pass 0 lights the samples on sample 0's surface, and pass 1 lights
// the rest, such as the far side of a silhouette, with the first such depth.
// Sky needs no light.
bool surface(Vertex v, out int2 p, out float depth, out float slope, out uint coverage) {
    p = int2(v.position.xy);
    uint width, height, samples;
    depthImage.GetDimensions(width, height, samples);
    float first = depthImage.Load(p, 0);
    depth = first;
    uint near = 0, sky = 0;
    bool found = PASS == 0;
    for (uint s = 0; s < samples; ++s) {
        float other = depthImage.Load(p, s);
        bool same = (other >= 1) == (first >= 1) && abs(other - first) <= max(2e-5, 0.025 * (1 - first));
        near |= same ? 1u << s : 0;
        sky |= other >= 1 ? 1u << s : 0;
        if (!found && !same && other < 1) { depth = other; found = true; }
    }
    // Neighbouring sample 0s lie on other surfaces in pass 1, so its slope is meaningless there.
    slope = PASS == 0 ? surfaceSlope(p, depth) : 0;
    // Sky samples beside a lit surface stay unchanged.
    coverage = !found ? 0 : PASS == 0 ? near : ~(near | sky);
    return coverage != 0;
}
Gain compositePS(Vertex v, out uint coverage : SV_Coverage) {
    int2 p;
    float depth, slope;
    if (!surface(v, p, depth, slope, coverage)) return (Gain)0;
    return shade(v, p, depth, slope);
}
float4 reflectPS(Vertex v, out uint coverage : SV_Coverage) : SV_Target {
    int2 p;
    float depth, slope;
    return surface(v, p, depth, slope, coverage) ? mirrored(v, p, depth, slope) : 0;
}
#else
Gain compositePS(Vertex v) {
    int2 p = int2(v.position.xy);
    float depth = readDepth(p);
    return shade(v, p, depth, surfaceSlope(p, depth));
}
float4 reflectPS(Vertex v) : SV_Target {
    int2 p = int2(v.position.xy);
    float depth = readDepth(p);
    return mirrored(v, p, depth, surfaceSlope(p, depth));
}
#endif
)";

#endif
