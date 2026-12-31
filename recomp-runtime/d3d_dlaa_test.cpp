// SPDX-License-Identifier: GPL-3.0-or-later
/* DLAA without NVIDIA's DLLs: every way they can be missing or refuse falls back
   to the other anti-aliasing, and a stand-in DLL (d3d_dlaa_fake.cpp) checks what
   the presenter hands Streamline and where in the frame. It proves nothing
   about how the real network's picture looks. */
#include "d3d_dlaa.h"
#include "d3d_dlaa_fake.h"
#include "d3d_presenter.h"
#include "d3d_presenter_backend.h"

#define NOMINMAX
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// d3d_vblank.cpp's guest pacing reaches the kernel; these tests use only its host sleep.
extern "C" void recomp_kernel_wait_for_vblank(uint64_t) {}
extern "C" void recomp_kernel_signal_host_wait(void) {}
extern "C" uint32_t recomp_kernel_current_thread_id(void) { return 1u; }

namespace fs = std::filesystem;

static int failures;

static void expect(const char *what, bool ok)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++failures;
}

static bool close(float a, float b, float slack = 1.0e-4f) { return std::fabs(a - b) < slack; }
static bool accept(const wchar_t *) { return true; }

static const RecompD3dPresenterConfig config = {
    320u, 240u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM, RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8};
static fs::path root;
static const char *const kFiles[] = {"sl.interposer.dll", "sl.common.dll", "sl.dlss.dll", "nvngx_dlss.dll"};

// A folder of text files under NVIDIA's names, with interposer copied over the first.
static std::string dllFolder(const char *name, const fs::path &interposer = {})
{
    const fs::path folder = root / name;
    fs::create_directories(folder);
    for (const char *file : kFiles) std::ofstream(folder / file) << "not a DLL";
    if (!interposer.empty()) fs::copy_file(interposer, folder / kFiles[0], fs::copy_options::overwrite_existing);
    return folder.u8string();
}

struct Scene {
    float camera_x = 0.0f;
    bool scene = true, hud = true, fighter = false;
    float fighter_x = 0.0f;
    uint32_t intermediate = 0u;
};

/* A white plane at depth 3 over the right half, then a red 2D box from
   x 10.9 to 20.9, y 10 to 20 with Direct3D 8's pixel centres on whole numbers:
   a jitter over 0.1 px right would uncover pixel 11. */
static bool frame(RecompD3dPresenter *presenter, const Scene &scene)
{
    static uint32_t swap;
    RecompD3dPresenterCommand clear{RECOMP_D3D_PRESENTER_COMMAND_CLEAR};
    clear.data.clear = {true, true, false, 0xff204060u, 1.0f, 0u};
    bool ok = d3d_backend_submit(presenter, &clear) == RECOMP_D3D_PRESENTER_OK;
    static const uint16_t indices[] = {0, 1, 2, 0, 2, 3};
    RecompD3dPresenterCommand command{RECOMP_D3D_PRESENTER_COMMAND_DRAW};
    auto &draw = command.data.draw;
    draw.index_bytes = indices;
    draw.index_count = 6u;
    draw.triangle_count = 2u;
    draw.vertex_count = 4u;
    draw.primitive_type = RECOMP_D3D_PT_TRIANGLELIST;
    draw.cull_mode = RECOMP_D3D_CULL_NONE;
    draw.blend.color_write_mask = 15u;
    if (scene.scene) {
        struct Vertex { float x, y, z; uint32_t color; };
        static const Vertex plane[] = {{0, -4, 3, ~0u}, {4, -4, 3, ~0u}, {4, 4, 3, ~0u}, {0, 4, 3, ~0u}};
        draw.fvf = 0x42u;
        draw.vertex_stride = sizeof(Vertex);
        draw.vertex_bytes = plane;
        draw.depth.depth_test_enable = draw.depth.depth_write_enable = true;
        draw.depth.depth_func = RECOMP_D3D_COMPARE_LESS_EQUAL;
        draw.has_transform = true;
        // Near 0.5 and far 100, after a view that moves the camera camera_x right.
        float *m = draw.projection;
        m[0] = m[5] = 1.0f;
        m[10] = 100.0f / 99.5f;
        m[11] = 1.0f;
        m[14] = -0.5f * 100.0f / 99.5f;
        m[15] = 0.0f;
        std::memcpy(draw.transform, draw.projection, sizeof draw.transform);
        draw.transform[12] = -scene.camera_x;
        std::memcpy(draw.view_projection, draw.transform, sizeof draw.view_projection);
        ok = d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK && ok;
        if (scene.fighter) {
            // Left of the plane, at its depth: 0.3 is 16 px here too.
            const float x = scene.fighter_x - 2.0f;
            const Vertex body[] = {{x - 0.5f, -1, 3, ~0u}, {x + 0.5f, -1, 3, ~0u}, {x + 0.5f, 1, 3, ~0u}, {x - 0.5f, 1, 3, ~0u}};
            draw.vertex_bytes = body;
            draw.fighter = RECOMP_D3D_FIGHTER_DRAW;
            draw.interp_source.vertex_address = 0x10u;
            ok = d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK && ok;
        }
    }
    if (scene.hud) {
        struct Vertex { float x, y, z, rhw; uint32_t color; };
        static const Vertex box[] = {{10.9f, 10, 0, 1, 0xffff0000u}, {20.9f, 10, 0, 1, 0xffff0000u},
            {20.9f, 20, 0, 1, 0xffff0000u}, {10.9f, 20, 0, 1, 0xffff0000u}};
        draw.fvf = 0x44u;
        draw.vertex_stride = sizeof(Vertex);
        draw.vertex_bytes = box;
        draw.depth = {};
        draw.has_transform = false;
        ok = d3d_backend_submit(presenter, &command) == RECOMP_D3D_PRESENTER_OK && ok;
    }
    RecompD3dPresenterCommand present{RECOMP_D3D_PRESENTER_COMMAND_PRESENT};
    present.data.present = {5u, ++swap};
    present.data.present.pacing.intermediate = scene.intermediate != 0u;
    return d3d_backend_submit(presenter, &present) == RECOMP_D3D_PRESENTER_OK && ok;
}

// The next frame's picture: 24-bit rows, bottom-up, after the 54-byte headers.
static std::vector<unsigned char> picture(RecompD3dPresenter *presenter, uint32_t present, const Scene &scene)
{
    const std::string path = (root / "frame.bmp").string();
    std::remove(path.c_str());
    _putenv_s("RECOMP_D3D_FRAME_DUMP", path.c_str());
    _putenv_s("RECOMP_D3D_FRAME_DUMP_AT", std::to_string(present).c_str());
    const bool drawn = frame(presenter, scene);
    _putenv_s("RECOMP_D3D_FRAME_DUMP", "");
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (!drawn || bytes.size() != 54u + 320u * 240u * 3u) return {};
    return bytes;
}

static bool pixelIs(const std::vector<unsigned char> &bytes, unsigned x, unsigned y, int r, int g, int b)
{
    if (bytes.empty()) return false;
    const unsigned char *p = &bytes[54u + ((239u - y) * 320u + x) * 3u];
    return p[0] == b && p[1] == g && p[2] == r;
}

static RecompD3dPresenter *create(const char *dlaa, const char *msaa)
{
    _putenv_s("RECOMP_D3D_DLAA", dlaa);
    _putenv_s("RECOMP_D3D_MSAA", msaa);
    RecompD3dPresenter *presenter = nullptr;
    if (d3d_backend_create(&config, &presenter) != RECOMP_D3D_PRESENTER_OK) return nullptr;
    return presenter;
}

// The game as it is without DLAA: the scene stays white and the HUD red.
static void expectFallback(const char *what)
{
    RecompD3dPresenter *presenter = create("1", "4");
    const auto plain = presenter != nullptr ? picture(presenter, 1u, {}) : std::vector<unsigned char>{};
    expect(what, pixelIs(plain, 240u, 120u, 255, 255, 255) && pixelIs(plain, 15u, 15u, 255, 0, 0) &&
        !d3d_backend_dlaa_active(presenter));
    if (presenter != nullptr) d3d_backend_destroy(&presenter);
}

static void testMissingDlls()
{
    recomp_dlaa_configure("");
    expectFallback("no folder set");
    recomp_dlaa_configure((root / "nowhere").u8string());
    expectFallback("no folder");
    const std::string folder = dllFolder("dlaa-text");
    recomp_dlaa_configure(folder);
    expectFallback("unsigned file");
    recomp_dlaa_configure(folder, accept);
    expectFallback("file that is no DLL");
    wchar_t system[MAX_PATH];
    GetSystemDirectoryW(system, MAX_PATH);
    // Signed by Microsoft, so Windows trusts it, but not NVIDIA's.
    const std::string other = dllFolder("dlaa-other", fs::path(system) / "version.dll");
    recomp_dlaa_configure(other);
    expectFallback("someone else's DLL");
    recomp_dlaa_configure(other, accept);
    expectFallback("DLL without Streamline's functions");
    fs::remove(fs::u8path(folder) / "nvngx_dlss.dll");
    recomp_dlaa_configure(folder, accept);
    expectFallback("one DLL missing");
}

static void testEvaluation(FakeStreamline &fake)
{
    fake.unsupported = true;
    expectFallback("GPU without DLSS");
    expect("a refused start shuts down", fake.inits == 1u && fake.shutdowns == 1u && fake.evaluations == 0u);
    fake.unsupported = false;

    RecompD3dPresenter *presenter = create("0", "4");
    expect("off never starts Streamline", presenter != nullptr && frame(presenter, {}) && fake.inits == 1u);
    if (presenter != nullptr) d3d_backend_destroy(&presenter);

    fake.probe_x = 15u;
    fake.probe_y = 15u;
    presenter = create("1", "4");
    if (presenter == nullptr) return expect("create with DLAA", false);
    expect("on", d3d_backend_dlaa_active(presenter) && fake.inits == 2u && fake.upgrades == 1u);
    expect("preferences", fake.named_project && fake.plugin_folder && fake.api == sl::RenderAPI::eD3D11 &&
        (fake.flags & sl::PreferenceFlags::eUseManualHooking) != 0 && (fake.flags & sl::PreferenceFlags::eAllowOTA) == 0 &&
        (fake.flags & sl::PreferenceFlags::eLoadDownloadedPlugins) == 0);

    // Eight still frames walk the jitter; the picture is DLSS's, the HUD the game's own.
    for (uint32_t i = 0u; i < 9u; ++i) {
        float jitter[2];
        recomp_motion_jitter(i, jitter);
        // A presenter dumps one frame: the one whose jitter would show most on the HUD.
        const bool dumped = i == 6u;
        const auto drawn = dumped ? picture(presenter, i + 1u, {}) : std::vector<unsigned char>{};
        if (!dumped) frame(presenter, {});
        const bool seen = fake.evaluations == i + 1u && fake.tokens == i + 1u && fake.inputs_valid;
        const bool jittered = close(fake.constants.jitterOffset.x, jitter[0]) && close(fake.constants.jitterOffset.y, jitter[1]);
        const bool shown = !dumped || (pixelIs(drawn, 240u, 120u, 0, 255, 0) && pixelIs(drawn, 100u, 200u, 0, 255, 0) &&
            jitter[0] > 0.3f && pixelIs(drawn, 11u, 15u, 255, 0, 0) &&
            pixelIs(drawn, 10u, 15u, 0, 255, 0) && pixelIs(drawn, 20u, 15u, 255, 0, 0));
        const bool before_hud = fake.probe[2] == 0x20 && fake.probe[1] == 0x40 && fake.probe[0] == 0x60;
        const bool reset = (fake.constants.reset == sl::Boolean::eTrue) == (i == 0u);
        if (!seen || !jittered || !shown || !before_hud || !reset)
            std::printf("frame %u: seen=%d jittered=%d shown=%d before_hud=%d reset=%d\n",
                i, seen, jittered, shown, before_hud, reset);
        expect("still frame", seen && jittered && shown && before_hud && reset);
    }
    const sl::Constants &constants = fake.constants;
    expect("options", fake.options.mode == sl::DLSSMode::eDLAA && fake.options.outputWidth == 320u &&
        fake.options.outputHeight == 240u && fake.options.colorBuffersHDR == sl::Boolean::eFalse);
    expect("vector scale", close(constants.mvecScale.x, 1.0f / 320.0f) && close(constants.mvecScale.y, 1.0f / 240.0f) &&
        constants.motionVectorsJittered == sl::Boolean::eFalse && constants.cameraMotionIncluded == sl::Boolean::eTrue &&
        constants.depthInverted == sl::Boolean::eFalse);
    expect("camera", close(constants.cameraNear, 0.5f, 1.0e-3f) && close(constants.cameraFar, 100.0f, 0.1f) &&
        close(constants.cameraFOV, 1.5707963f) && close(constants.cameraAspectRatio, 1.0f) &&
        close(constants.cameraFwd.z, 1.0f) && close(constants.cameraPos.x, 0.0f));

    // The camera moves 0.3 right: the vectors point 16 px right, to where the plane was.
    float vector[2]{};
    Scene moved;
    moved.camera_x = 0.3f;
    expect("moved camera", frame(presenter, moved) && d3d_backend_motion_probe(presenter, 240u, 120u, vector) &&
        close(vector[0], 16.0f, 0.05f) && close(vector[1], 0.0f, 0.05f) && constants.reset == sl::Boolean::eFalse &&
        close(constants.cameraPos.x, 0.3f, 1.0e-3f));
    // An interpolated frame is a step of its own: the next one's vectors start from it.
    moved.camera_x = 0.6f;
    moved.intermediate = 1u;
    const float before = constants.jitterOffset.x;
    expect("interpolated frame", frame(presenter, moved) && !close(constants.jitterOffset.x, before) &&
        constants.reset == sl::Boolean::eFalse);
    moved.intermediate = 0u;
    expect("frame after it", frame(presenter, moved) && d3d_backend_motion_probe(presenter, 240u, 120u, vector) &&
        close(vector[0], 0.0f, 0.05f) && constants.reset == sl::Boolean::eFalse);
    // At 120 to 240 fps too: every displayed frame moves the fighter on by its own step.
    Scene fight = moved;
    fight.fighter = true;
    frame(presenter, fight);
    bool stepped = true;
    for (uint32_t i = 1u; i <= 8u; ++i) {
        fight.fighter_x = 0.03f * i;
        fight.intermediate = i % 4u != 0u;
        stepped = frame(presenter, fight) && d3d_backend_motion_probe(presenter, 24u, 120u, vector) &&
            close(vector[0], -1.6f, 0.05f) && close(vector[1], 0.0f, 0.05f) &&
            d3d_backend_motion_probe(presenter, 240u, 120u, vector) && close(vector[0], 0.0f, 0.05f) &&
            constants.reset == sl::Boolean::eFalse && stepped;
    }
    expect("fighter's vectors in interpolated frames", stepped);
    moved.camera_x = 40.0f;
    expect("camera cut resets", frame(presenter, moved) && constants.reset == sl::Boolean::eTrue);
    expect("and only once", frame(presenter, moved) && constants.reset == sl::Boolean::eFalse);
    Scene menu;
    menu.scene = false;
    const unsigned evaluated = fake.evaluations;
    expect("menu is left alone", frame(presenter, menu) && fake.evaluations == evaluated);
    expect("scene after a menu resets", frame(presenter, moved) && constants.reset == sl::Boolean::eTrue);
    Scene bare;
    bare.hud = false;
    expect("no HUD: evaluated at present", frame(presenter, bare) && fake.evaluations == evaluated + 2u);

    // Switched live, as PC SETTINGS does: a new size, then off, then on.
    const unsigned frees = fake.frees;
    d3d_backend_set_quality(2.0f, 4u, false, 0.0f, true);
    expect("new scale", frame(presenter, {}) && frame(presenter, {}) && fake.options.outputWidth == 640u &&
        fake.inputs_valid && constants.reset == sl::Boolean::eTrue && fake.inits == 2u && fake.frees == frees + 1u);
    d3d_backend_set_quality(1.0f, 4u, false, 0.0f, false);
    frame(presenter, {});
    const unsigned off = fake.evaluations;
    expect("off", frame(presenter, {}) && fake.evaluations == off && !d3d_backend_dlaa_active(presenter));
    d3d_backend_set_quality(1.0f, 4u, false, 0.0f, true);
    frame(presenter, {});
    expect("on again", frame(presenter, {}) && fake.evaluations == off + 1u && fake.inits == 2u &&
        constants.reset == sl::Boolean::eTrue);

    // Both ways NVIDIA's code reports that the network did not run.
    fake.network_error = true;
    expect("network failure", frame(presenter, {}) && !d3d_backend_dlaa_active(presenter));
    fake.network_error = false;
    const unsigned failed = fake.evaluations;
    expect("stays off", frame(presenter, {}) && frame(presenter, {}) && fake.evaluations == failed);
    d3d_backend_set_quality(1.0f, 4u, false, 0.0f, false);
    frame(presenter, {});
    d3d_backend_set_quality(1.0f, 4u, false, 0.0f, true);
    frame(presenter, {});
    expect("off and on tries again", frame(presenter, {}) && d3d_backend_dlaa_active(presenter));
    d3d_backend_destroy(&presenter);
    expect("destroy shuts down", fake.shutdowns == fake.inits);

    d3d_backend_set_quality(1.0f, 4u, false, 0.0f, true);
    fake.evaluate_error = true;
    presenter = create("1", "4");
    frame(presenter, {});
    const auto plain = picture(presenter, 2u, {});
    expect("evaluation error falls back", pixelIs(plain, 240u, 120u, 255, 255, 255) &&
        pixelIs(plain, 15u, 15u, 255, 0, 0) && !d3d_backend_dlaa_active(presenter));
    fake.evaluate_error = false;
    d3d_backend_destroy(&presenter);
}

int main(int, char **argv)
{
    // Beside the test: the loaded stand-in cannot be deleted while this runs, so the next run does.
    const fs::path program = fs::absolute(fs::path(argv[0])).parent_path();
    root = program / "dlaa-test";
    fs::remove_all(root);
    fs::create_directories(root);
    _putenv_s("RECOMP_HEADLESS", "1");
    testMissingDlls();
    recomp_dlaa_configure(dllFolder("dlaa-fake", program / "recomp_dlaa_fake.dll"), accept);
    HMODULE module = LoadLibraryW((root / "dlaa-fake" / kFiles[0]).c_str());
    const auto state = module != nullptr
        ? reinterpret_cast<FakeStreamline *(*)()>(reinterpret_cast<void *>(GetProcAddress(module, "fakeStreamline"))) : nullptr;
    expect("stand-in DLL", state != nullptr);
    if (state != nullptr) testEvaluation(*state());
    std::printf("%s DLAA\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
