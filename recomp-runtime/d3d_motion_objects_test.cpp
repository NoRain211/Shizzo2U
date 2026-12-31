// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's vectors for objects that move on their own
   (d3d_motion_objects_d3d11.h), read back with d3d_backend_motion_probe. */
#include "d3d_draw_model.h"
#include "d3d_motion.h"
#include "d3d_presenter.h"
#include "d3d_presenter_backend.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

// d3d_vblank.cpp's guest pacing reaches the kernel; these tests use only its host sleep.
extern "C" void recomp_kernel_wait_for_vblank(uint64_t) {}
extern "C" void recomp_kernel_signal_host_wait(void) {}
extern "C" uint32_t recomp_kernel_current_thread_id(void) { return 1u; }

static int failures;
static const char *mode = "";

static void expect(const char *what, bool ok)
{
    if (!ok) ++failures;
    std::printf("%s %s: %s\n", ok ? "PASS" : "FAIL", mode, what);
    std::fflush(stdout);
}

static const RecompD3dPresenterConfig config = {
    320u, 240u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM, RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8};

struct Vertex { float x, y, z; uint32_t color; float u, v; };
struct SkinnedVertex { float x, y, z, weight, nx, ny, nz, u, v; };

static const uint16_t kQuad[] = {0, 1, 2, 0, 2, 3, 0, 1, 2, 0, 2, 3};

/* One drawn quad, 1 x 1 at the origin of its world. At depth z, 0.1 to the
   right is 16 / z pixels. */
struct Object {
    uint32_t address = 0u;
    float x = 0.0f, z = 4.0f;
    float half = 0.5f;
    uint8_t fighter = 0u;
    float vertex_x = 0.0f;       // moves the vertices themselves, as cloth does
    bool skinned = false;        // its right edge follows a second bone
    float bone_x = 0.0f;
    bool program = false;        // drawn by a vertex program, whose constants place it
    uint32_t unused_vertices = 0u;  // after the quad's own
    bool cutout = false;         // texture alpha 0 on its left half
    int32_t depth_bias = 0;
    float slope_bias = 0.0f;
    uint32_t primitive = RECOMP_D3D_PT_TRIANGLELIST;
};

static void projection(float m[16])
{
    std::memset(m, 0, 16u * sizeof *m);
    m[0] = m[5] = m[11] = 1.0f;
    m[10] = 100.0f / 99.5f;  // near 0.5, far 100
    m[14] = -0.5f * 100.0f / 99.5f;
}

// Translation by (x, 0, z) times the view projection of a camera at camera_x.
static void place(float out[16], float x, float z, float camera_x)
{
    projection(out);
    out[12] = x - camera_x;
    out[14] += z * out[10];
    out[15] = z;
}

static bool submit(RecompD3dPresenter *presenter, const Object &object, float camera_x)
{
    static const uint32_t texels[2] = {0x00ffffffu, 0xffffffffu};
    RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
    auto &draw = command.data.draw;
    // Linear textures are addressed in texels, and texels is two wide.
    const float h = object.half, x = object.vertex_x;
    const Vertex plain[] = {{x - h, -h, 0, ~0u, 0, 0}, {x + h, -h, 0, ~0u, 2, 0},
        {x + h, h, 0, ~0u, 2, 1}, {x - h, h, 0, ~0u, 0, 1}};
    const SkinnedVertex skinned[] = {{-h, -h, 0, 1, 0, 0, -1, 0, 0}, {h, -h, 0, 0, 0, 0, -1, 1, 0},
        {h, h, 0, 0, 0, 0, -1, 1, 1}, {-h, h, 0, 1, 0, 0, -1, 0, 1}};
    std::vector<Vertex> longer;
    static const uint16_t strip[] = {0, 1, 3, 2}, fan[] = {0, 1, 2, 3};
    draw.fvf = object.skinned ? 0x116u : 0x142u;
    draw.vertex_bytes = object.skinned ? static_cast<const void *>(skinned) : plain;
    draw.vertex_stride = object.skinned ? sizeof(SkinnedVertex) : sizeof(Vertex);
    draw.vertex_count = 4u;
    if (object.unused_vertices != 0u) {
        longer.assign(plain, plain + 4);
        longer.resize(4u + object.unused_vertices);
        draw.vertex_bytes = longer.data();
        draw.vertex_count = static_cast<uint32_t>(longer.size());
    }
    draw.primitive_type = object.primitive;
    draw.index_bytes = object.primitive == RECOMP_D3D_PT_TRIANGLESTRIP ? strip
        : object.primitive == RECOMP_D3D_PT_TRIANGLEFAN ? fan : kQuad;
    // The backdrop, address 1, has the most indices and so names the camera.
    draw.index_count = object.primitive != RECOMP_D3D_PT_TRIANGLELIST ? 4u : object.address == 1u ? 12u : 6u;
    draw.triangle_count = object.address == 1u ? 4u : 2u;
    draw.cull_mode = RECOMP_D3D_CULL_NONE;
    draw.blend.color_write_mask = 15u;
    draw.depth.depth_test_enable = draw.depth.depth_write_enable = true;
    draw.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
    draw.depth_bias = object.depth_bias;
    draw.slope_scaled_depth_bias = object.slope_bias;
    draw.has_transform = true;
    draw.fighter = object.fighter;
    draw.interp_source.vertex_address = object.address;
    draw.interp_source.index_address = 0x100u;
    projection(draw.projection);
    place(draw.view_projection, 0.0f, 0.0f, camera_x);
    place(draw.transform, object.x, object.z, camera_x);
    if (object.skinned) {
        draw.blend_weight_count = 1u;
        place(draw.blend_transforms[0], object.x + object.bone_x, object.z, camera_x);
    }
    RecompD3dVertexProgram program{};
    if (object.program) {
        /* oPos = v0 times c96..99, oD0 = v3, oT0 = v9. A guest program divides by w
           itself; this one's constants do, since the quad has one depth. */
        for (unsigned k = 0u; k < 4u; ++k) {
            program.tokens[k][1] = (7u << 21u) | ((96u + k) << 13u) | 0x1bu;
            program.tokens[k][2] = (2u << 26u) | (0x1bu << 17u) | (3u << 11u);
            program.tokens[k][3] = ((8u >> k) << 12u) | 2048u;
            for (unsigned r = 0u; r < 4u; ++r) program.constants[96u + k][r] =
                draw.transform[r * 4u + k] / (k < 3u ? object.z : 1.0f);
        }
        const uint32_t moves[2] = {3u, 9u};
        for (unsigned k = 0u; k < 2u; ++k) {
            program.tokens[4u + k][1] = (1u << 21u) | (moves[k] << 9u) | 0x1bu;
            program.tokens[4u + k][2] = 2u << 26u;
            program.tokens[4u + k][3] = (15u << 12u) | (moves[k] << 3u) | 2048u | k;
        }
        program.constants[58][0] = program.constants[58][1] = program.constants[58][2] = 1.0f;
        draw.program = &program;
        draw.program_count = 6u;
        draw.has_transform = false;
        std::memset(draw.transform, 0, sizeof draw.transform);
        std::memset(draw.view_projection, 0, sizeof draw.view_projection);
        draw.has_interp_transforms = true;
        for (unsigned i = 0u; i < 16u; i += 5u) draw.interp_world[0][i] = 1.0f;
        draw.interp_world[0][12] = object.x;
        draw.interp_world[0][14] = object.z;
    }
    if (object.cutout) {
        draw.has_texture = true;
        draw.texture.data = 0x2000u;
        draw.texture.format_byte = 0x12u;
        draw.texture.linear = true;
        draw.texture.width = 2u;
        draw.texture.height = 1u;
        draw.texture.pitch = sizeof texels;
        draw.texture.mip_levels = 1u;
        draw.texture_bytes = texels;
        draw.texture_byte_count = sizeof texels;
        draw.texture.bits_per_pixel = 32u;
        draw.material_alpha_mode = RECOMP_D3D_MATERIAL_ALPHA_SELECT_TEXTURE;
        draw.point_min_filter = draw.point_mag_filter = true;
        draw.address_u = draw.address_v = 3u;
        draw.depth.alpha_test_enable = true;
        draw.depth.alpha_func = RECOMP_D3D_COMPARE_GREATER;
        draw.depth.alpha_ref = 128u;
    }
    return d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK;
}

static bool clear(RecompD3dPresenter *presenter)
{
    RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_CLEAR};
    command.data.clear = {true, true, false, 0xff204060u, 1.0f, 0u};
    return d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK;
}

static bool present(RecompD3dPresenter *presenter, bool intermediate = false)
{
    static uint32_t swap;
    RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
    command.data.present = {5u, ++swap};
    command.data.present.pacing.intermediate = intermediate;
    return d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK;
}

// A 40 x 40 backdrop at depth 10, then the objects.
static bool frame(RecompD3dPresenter *presenter, const std::vector<Object> &objects, float camera_x = 0.0f,
    bool intermediate = false)
{
    Object backdrop;
    backdrop.address = 1u;
    backdrop.z = 10.0f;
    backdrop.half = 20.0f;
    bool ok = clear(presenter) && submit(presenter, backdrop, camera_x);
    for (const Object &object : objects) ok = submit(presenter, object, camera_x) && ok;
    return present(presenter, intermediate) && ok;
}

static bool vectorIs(RecompD3dPresenter *presenter, uint32_t x, uint32_t y, float want_x, float want_y = 0.0f)
{
    float got[2]{};
    if (d3d_backend_motion_probe(presenter, x, y, got) && std::fabs(got[0] - want_x) < 0.05f &&
        std::fabs(got[1] - want_y) < 0.05f) return true;
    std::printf("  at %u,%u: %.3f,%.3f, not %.3f,%.3f\n", x, y, got[0], got[1], want_x, want_y);
    return false;
}

static RecompD3dPresenter *create(const char *vectors, const char *jitter, const char *msaa, const char *scale)
{
    _putenv_s("RECOMP_D3D_MOTION_VECTORS", vectors);
    _putenv_s("RECOMP_D3D_JITTER", jitter);
    _putenv_s("RECOMP_D3D_MSAA", msaa);
    _putenv_s("RECOMP_D3D_SCALE", scale);
    RecompD3dPresenter *presenter = nullptr;
    return d3d_backend_create(&config, &presenter) == RECOMP_D3D_PRESENTER_OK ? presenter : nullptr;
}

// Object, moved by step, is seen to move by its vector and the backdrop beside it is not.
static void expectMoves(RecompD3dPresenter *presenter, const char *what, const Object &from, const Object &to,
    uint32_t scale = 1u, uint32_t at_x = 162u, float want = -4.0f)
{
    const bool still = frame(presenter, {from}) && frame(presenter, {from}) &&
        vectorIs(presenter, at_x * scale, 120u * scale, 0.0f);
    const bool moved = frame(presenter, {to}) && vectorIs(presenter, at_x * scale, 120u * scale, want * scale) &&
        vectorIs(presenter, 40u * scale, 120u * scale, 0.0f);
    expect(what, still && moved);
}

static void testObjects(const char *name, const char *jitter, const char *msaa, const char *scale_text)
{
    mode = name;
    const uint32_t scale = static_cast<uint32_t>(std::atoi(scale_text));
    RecompD3dPresenter *presenter = create("1", jitter, msaa, scale_text);
    if (presenter == nullptr) return expect("create", false);

    Object from, to;
    from.address = 0x10u;
    to = from;
    to.x = 0.1f;  // 4 px right at depth 4
    expectMoves(presenter, "rigid stage object", from, to, scale);
    expect("moves on", frame(presenter, {from}) && vectorIs(presenter, 162u * scale, 120u * scale, 4.0f * scale) &&
        frame(presenter, {from}) && vectorIs(presenter, 162u * scale, 120u * scale, 0.0f));

    from.address = to.address = 0x11u;
    from.fighter = to.fighter = RECOMP_D3D_FIGHTER_DRAW;
    expectMoves(presenter, "rigid fighter part", from, to, scale);
    for (const uint32_t primitive : {RECOMP_D3D_PT_TRIANGLESTRIP, RECOMP_D3D_PT_TRIANGLEFAN}) {
        from.address = to.address = 0x12u + primitive;
        from.primitive = to.primitive = primitive;
        expectMoves(presenter, "strip or fan", from, to, scale);
    }
    from.primitive = to.primitive = RECOMP_D3D_PT_TRIANGLELIST;

    // The bone under the right edge moves 0.2: nothing at the left edge, 8 px at the right, 4 between.
    Object rest, bent;
    rest.address = 0x20u;
    rest.fighter = RECOMP_D3D_FIGHTER_DRAW;
    rest.skinned = true;
    bent = rest;
    bent.bone_x = 0.2f;
    bool ok = frame(presenter, {rest}) && frame(presenter, {rest}) && vectorIs(presenter, 164u * scale, 120u * scale, 0.0f);
    float left[2]{}, middle[2]{}, right[2]{};
    ok = ok && frame(presenter, {bent}) && d3d_backend_motion_probe(presenter, 141u * scale, 120u * scale, left) &&
        d3d_backend_motion_probe(presenter, 164u * scale, 120u * scale, middle) &&
        d3d_backend_motion_probe(presenter, 187u * scale, 120u * scale, right);
    ok = ok && std::fabs(left[0]) < 0.3f * scale && std::fabs(middle[0] + 4.0f * scale) < 0.2f * scale &&
        std::fabs(right[0] + 8.0f * scale) < 0.3f * scale;
    if (!ok) std::printf("  skin %.3f %.3f %.3f\n", left[0], middle[0], right[0]);
    expect("skinned object whose bone moved", ok);

    from = {};
    from.address = 0x30u;
    from.fighter = RECOMP_D3D_FIGHTER_QUEUE;
    to = from;
    to.vertex_x = 0.1f;
    expectMoves(presenter, "object whose vertices changed", from, to, scale);

    from.address = to.address = 0x38u;
    from.program = to.program = true;
    to.vertex_x = 0.0f;
    to.x = 0.1f;
    expectMoves(presenter, "vertex program", from, to, scale);
    from.program = to.program = false;

    // The camera moves 0.1 right: what is still was 4 px further right at depth 4, 1.6 at depth 10.
    from.address = 0x40u;
    Object prop = from;
    prop.address = 0x41u;
    prop.fighter = 0u;
    prop.x = 1.5f;
    expect("still objects under a moving camera", frame(presenter, {from, prop}) && frame(presenter, {from, prop}) &&
        frame(presenter, {from, prop}, 0.1f) && vectorIs(presenter, 160u * scale, 120u * scale, 4.0f * scale) &&
        vectorIs(presenter, 216u * scale, 120u * scale, 4.0f * scale) &&
        vectorIs(presenter, 40u * scale, 120u * scale, 1.6f * scale));
    to = from;
    to.x = 0.2f;
    expect("object and camera together", frame(presenter, {from}) && frame(presenter, {from}) &&
        frame(presenter, {to}, 0.1f) && vectorIs(presenter, 164u * scale, 120u * scale, -4.0f * scale));

    // Two objects under one key: which is which cannot be known, so both keep the camera's motion.
    Object one = from, two = from;
    one.address = two.address = 0x50u;
    two.x = 1.5f;
    Object one_moved = one, two_moved = two;
    one_moved.x += 0.1f;
    two_moved.x += 0.1f;
    expect("ambiguous pair", frame(presenter, {one, two}) && frame(presenter, {one_moved, two_moved}) &&
        vectorIs(presenter, 162u * scale, 120u * scale, 0.0f) && vectorIs(presenter, 220u * scale, 120u * scale, 0.0f));
    expect("one of the pair left", frame(presenter, {one}) && vectorIs(presenter, 160u * scale, 120u * scale, 0.0f) &&
        frame(presenter, {one_moved}) && vectorIs(presenter, 162u * scale, 120u * scale, -4.0f * scale));
    one.address = one_moved.address = 0x51u;
    expect("a second pass over one object is no pair", frame(presenter, {one, one}) &&
        frame(presenter, {one_moved, one_moved}) && vectorIs(presenter, 162u * scale, 120u * scale, -4.0f * scale));

    from.address = 0x60u;
    expect("first-seen draw", frame(presenter, {}) && frame(presenter, {from}, 0.1f) &&
        vectorIs(presenter, 156u * scale, 120u * scale, 4.0f * scale));
    from.x = 0.0f;
    to = from;
    to.x = 1.5f;
    Object next = to;
    next.x = 1.6f;
    expect("jump", frame(presenter, {from}) && frame(presenter, {from}) && frame(presenter, {to}) &&
        vectorIs(presenter, 220u * scale, 120u * scale, 0.0f));
    expect("and on from there", frame(presenter, {next}) && vectorIs(presenter, 222u * scale, 120u * scale, -4.0f * scale));

    from = {};
    from.address = 0x70u;
    from.fighter = RECOMP_D3D_FIGHTER_DRAW;
    from.cutout = true;
    to = from;
    to.x = 0.1f;
    expect("cut-out texels keep what is behind", frame(presenter, {from}) && frame(presenter, {from}) &&
        frame(presenter, {to}) && vectorIs(presenter, 154u * scale, 120u * scale, 0.0f) &&
        vectorIs(presenter, 174u * scale, 120u * scale, -4.0f * scale));

    // A still stage quad in front, drawn after it, hides the object's right half.
    from.address = 0x80u;
    from.cutout = false;
    to = from;
    to.x = 0.1f;
    Object front;
    front.address = 0x81u;
    front.x = 0.5f;
    front.z = 3.0f;
    expect("hidden part", frame(presenter, {from, front}) && frame(presenter, {from, front}) &&
        frame(presenter, {to, front}) && vectorIs(presenter, 150u * scale, 120u * scale, -4.0f * scale) &&
        vectorIs(presenter, 170u * scale, 120u * scale, 0.0f));

    from.address = to.address = 0x90u;
    from.depth_bias = to.depth_bias = -64;
    from.slope_bias = to.slope_bias = -2.0f;
    expectMoves(presenter, "depth-biased draw", from, to, scale);

    // 120,000 vertices are more than a capture buffer starts with: it grows after the first frames.
    std::vector<Object> crowd(3u, from), crowd_moved;
    for (uint32_t i = 0u; i < 3u; ++i) {
        crowd[i].address = 0xa0u + i;
        crowd[i].x = 1.5f * i - 1.5f;
        crowd[i].unused_vertices = 40000u;
    }
    crowd_moved = crowd;
    for (Object &object : crowd_moved) object.x += 0.1f;
    bool grown = true;
    for (unsigned i = 0u; i < 4u; ++i) grown = frame(presenter, crowd) && grown;
    expect("more vertices than a buffer holds", grown && frame(presenter, crowd_moved) &&
        vectorIs(presenter, 104u * scale, 120u * scale, -4.0f * scale) &&
        vectorIs(presenter, 162u * scale, 120u * scale, -4.0f * scale) &&
        vectorIs(presenter, 222u * scale, 120u * scale, -4.0f * scale));

    // Without DLAA an interpolated frame is no step: the next vector starts from the last whole frame.
    from.depth_bias = to.depth_bias = 0;
    from.slope_bias = to.slope_bias = 0.0f;
    next = from;
    next.x = 0.2f;
    expect("interpolated frame is skipped", frame(presenter, {from}) && frame(presenter, {from}) &&
        frame(presenter, {to}, 0.0f, true) && vectorIs(presenter, 164u * scale, 120u * scale, -4.0f * scale) &&
        frame(presenter, {next}) && vectorIs(presenter, 166u * scale, 120u * scale, -8.0f * scale));
    d3d_backend_destroy(&presenter);
}

/* A fight's worth of draws: 160 fighter parts of 400 vertices and 400 still
   stage draws. Prints the CPU time per frame that submitting them takes without
   vectors, with the camera's alone (draws without a guest address are not
   followed) and with the objects'. A measurement, not a check: the best median
   of interleaved runs, since other programs share the CPU and GPU. */
static void measure()
{
    mode = "measure";
    constexpr unsigned kParts = 160u, kStage = 400u, kVertices = 400u, kFrames = 150u, kRuns = 12u;
    std::vector<Vertex> vertices(kVertices);
    std::vector<uint16_t> indices((kVertices - 2u) * 3u);
    for (unsigned i = 0u; i < kVertices; ++i)
        vertices[i] = {0.02f * (i % 20u), 0.02f * (i / 20u), 0.0f, ~0u, 0.0f, 0.0f};
    for (unsigned i = 0u; i < kVertices - 2u; ++i) for (unsigned c = 0u; c < 3u; ++c)
        indices[i * 3u + c] = static_cast<uint16_t>(i + c);
    double times[3] = {1.0e9, 1.0e9, 1.0e9};
    for (unsigned run = 0u; run < kRuns; ++run) {
        const unsigned kind = run % 3u;
        RecompD3dPresenter *presenter = create(kind != 0u ? "1" : "0", "0", "1", "1");
        if (presenter == nullptr) return expect("create", false);
        bool ok = true;
        std::vector<double> samples;
        for (unsigned f = 0u; f < kFrames; ++f) {
            const auto start = std::chrono::steady_clock::now();
            ok = clear(presenter) && ok;
            for (unsigned i = 0u; i < kParts + kStage; ++i) {
                RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
                auto &draw = command.data.draw;
                draw.fvf = 0x142u;
                draw.vertex_bytes = vertices.data();
                draw.vertex_stride = sizeof(Vertex);
                draw.vertex_count = kVertices;
                draw.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
                draw.index_bytes = indices.data();
                draw.index_count = static_cast<uint32_t>(indices.size());
                draw.triangle_count = kVertices - 2u;
                draw.cull_mode = RECOMP_D3D_CULL_NONE;
                draw.blend.color_write_mask = 15u;
                draw.depth.depth_test_enable = draw.depth.depth_write_enable = true;
                draw.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
                draw.has_transform = true;
                draw.fighter = i < kParts ? RECOMP_D3D_FIGHTER_DRAW : 0u;
                draw.interp_source.vertex_address = kind == 2u ? 0x1000u + i : 0u;
                projection(draw.projection);
                std::memcpy(draw.view_projection, draw.projection, sizeof draw.projection);
                place(draw.transform, 0.05f * (i % 40u) - 1.0f + (i < kParts ? 0.001f * f : 0.0f), 4.0f, 0.0f);
                ok = d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK && ok;
            }
            /* The passes run at the first 2D draw or at PRESENT, which also waits for
               the display; an empty copy boundary runs them within the timed part. */
            RecompD3dPresenterCommand copy{RECOMP_D3D_PRESENTER_COMMAND_COPY_MAIN_COLOR};
            copy.data.copy_destination.data = 0x3000u;
            copy.data.copy_destination.format_byte = 0x12u;
            copy.data.copy_destination.linear = true;
            copy.data.copy_destination.width = 320u;
            copy.data.copy_destination.height = 240u;
            ok = d3d_backend_submit(presenter, &copy) == RECOMP_D3D_PRESENTER_OK && ok;
            const std::chrono::duration<double, std::milli> spent = std::chrono::steady_clock::now() - start;
            if (f >= 30u) samples.push_back(spent.count());
            ok = present(presenter) && ok;
        }
        std::sort(samples.begin(), samples.end());
        times[kind] = (std::min)(times[kind], samples[samples.size() / 2u]);
        expect("draws", ok);
        d3d_backend_destroy(&presenter);
    }
    std::printf("CPU per frame, %u fighter and %u stage draws: %.3f ms without vectors, %.3f with the camera's, "
        "%.3f with the objects' (+%.3f)\n", kParts, kStage, times[0], times[1], times[2], times[2] - times[1]);
}

int main(int argc, char **argv)
{
    _putenv_s("RECOMP_HEADLESS", "1");
    if (argc > 1 && std::strcmp(argv[1], "--measure") == 0) {
        measure();
        return failures == 0 ? 0 : 1;
    }
    testObjects("plain", "0", "1", "1");
    testObjects("jitter", "1", "1", "1");
    testObjects("msaa", "1", "4", "1");
    testObjects("scale 2", "1", "1", "2");
    std::printf("%s object motion\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
