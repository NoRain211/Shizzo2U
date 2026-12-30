// SPDX-License-Identifier: GPL-3.0-or-later
/* The presenters' real window on Windows: frames keep going while its
   title-bar menu is open (#728), Alt and F10 never open that menu, and a
   screenshot's toast is in no screenshot. */
#include "d3d_presenter.h"
#include "overlay_hud.h"
#include "screenshot.h"

#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

// d3d_vblank.cpp's guest pacing reaches the kernel; these tests use only its host sleep.
extern "C" void recomp_kernel_wait_for_vblank(uint64_t) {}
extern "C" void recomp_kernel_signal_host_wait(void) {}
extern "C" uint32_t recomp_kernel_current_thread_id(void) { return 1u; }

namespace {

int failures;

void expect(const char *what, bool ok)
{
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++failures;
}

bool frame(RecompD3dPresenter *presenter, uint32_t swap)
{
    RecompD3dPresenterCommand clear{};
    clear.type = RECOMP_D3D_PRESENTER_COMMAND_CLEAR;
    clear.data.clear = {true, true, false, 0xff204060u, 1.0f, 0u};
    RecompD3dPresenterCommand present{};
    present.type = RECOMP_D3D_PRESENTER_COMMAND_PRESENT;
    present.data.present = {5u, swap};
    return recomp_d3d_presenter_submit(presenter, &clear) == RECOMP_D3D_PRESENTER_OK &&
        recomp_d3d_presenter_submit(presenter, &present) == RECOMP_D3D_PRESENTER_OK;
}

HWND gameWindow()
{
    HWND found = nullptr;
    EnumWindows([](HWND window, LPARAM out) -> BOOL {
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process != GetCurrentProcessId() || !IsWindowVisible(window) ||
            (GetWindowLongPtrW(window, GWL_STYLE) & WS_SYSMENU) == 0) return TRUE;
        *reinterpret_cast<HWND *>(out) = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

bool menuOpen(HWND window)
{
    GUITHREADINFO info{sizeof info};
    return GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info) &&
        (info.flags & GUI_INMENUMODE) != 0;
}

bool waitForMenu(HWND window, bool open, unsigned ms)
{
    const ULONGLONG deadline = GetTickCount64() + ms;
    while (menuOpen(window) != open && GetTickCount64() < deadline) Sleep(5);
    return menuOpen(window) == open;
}

/* Opens the title-bar menu's own loop on the window's thread. A click needs the
   foreground, and the game's window procedure swallows the keyboard's command. */
constexpr UINT kOpenMenu = WM_APP + 0x100u;
WNDPROC game_proc;

LRESULT CALLBACK menuProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == kOpenMenu) return DefWindowProcW(window, WM_SYSCOMMAND, SC_KEYMENU, 0);
    return CallWindowProcW(game_proc, window, message, wparam, lparam);
}

void testMenus(RecompD3dPresenter *presenter, HWND window, uint32_t &swap)
{
    // A tapped Alt or F10 ends in this command.
    PostMessageW(window, WM_SYSCOMMAND, SC_KEYMENU, 0);
    expect("Alt and F10 open no menu", !waitForMenu(window, true, 500u));
    if (menuOpen(window)) PostMessageW(window, WM_CANCELMODE, 0, 0);
    waitForMenu(window, false, 2000u);

    game_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(menuProc)));
    PostMessageW(window, kOpenMenu, 0, 0);
    expect("the title-bar menu opens", waitForMenu(window, true, 3000u));
    /* Without the timer the first frames below wait for the menu, so it is
       closed from another thread, and only frames shown before that count. */
    std::atomic<bool> closing{false}, done{false};
    std::thread closer([&] {
        for (int i = 0; i < 300 && !done; ++i) Sleep(10);
        closing = true;
        PostMessageW(window, WM_CANCELMODE, 0, 0);
    });
    unsigned shown = 0u;
    for (; shown < 20u && frame(presenter, ++swap) && !closing; ++shown) {}
    const bool open = menuOpen(window);
    done = true;
    closer.join();
    expect("frames keep going while the title-bar menu is open", shown == 20u && open);
    expect("the menu closes", waitForMenu(window, false, 2000u));
    SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(game_proc));
}

std::vector<std::string> shots(const std::filesystem::path &folder)
{
    std::vector<std::string> found;
    for (const auto &entry : std::filesystem::directory_iterator(folder)) {
        std::ifstream file(entry.path(), std::ios::binary);
        found.emplace_back(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    return found;
}

void testScreenshots(RecompD3dPresenter *presenter, uint32_t &swap)
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() /
        ("recomp-shots-" + std::to_string(GetCurrentProcessId()));
    std::filesystem::create_directory(folder);
    _putenv_s("RECOMP_SCREENSHOT_DIR", folder.string().c_str());
    RecompOverlayMessages messages;
    bool ok = !recomp_overlay_hud_take_messages(&messages);
    // The second shot is taken while the first one's toast is on the window.
    for (int shot = 0; shot < 2; ++shot) {
        recomp_screenshot_request();
        for (int i = 0; i < 3; ++i) ok &= frame(presenter, ++swap);
        ok &= recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK;
        ok &= recomp_overlay_hud_take_messages(&messages) &&
            std::strcmp(messages.toast.text, "Screenshot saved") == 0;
    }
    expect("a screenshot is followed by its toast", ok);
    const auto files = shots(folder);
    expect("no screenshot holds the toast", files.size() == 2u && !files[0].empty() && files[0] == files[1]);
    std::filesystem::remove_all(folder);
}

} // namespace

int main()
{
    const RecompD3dPresenterConfig config = {320u, 240u, RECOMP_D3D_PRESENTER_COLOR_FORMAT_BGRA8_UNORM,
        RECOMP_D3D_PRESENTER_DEPTH_FORMAT_D24S8};
    RecompD3dPresenter *presenter = nullptr;
    if (recomp_d3d_presenter_create(&config, &presenter) != RECOMP_D3D_PRESENTER_OK) {
        std::puts("SKIP no presenter on this machine");
        return 77;
    }
    uint32_t swap = 0u;
    expect("the first frame", frame(presenter, ++swap) &&
        recomp_d3d_presenter_flush(presenter, true) == RECOMP_D3D_PRESENTER_OK);
    const HWND window = gameWindow();
    expect("the window", window != nullptr);
    if (window != nullptr) testMenus(presenter, window, swap);
    testScreenshots(presenter, swap);
    expect("destroy", recomp_d3d_presenter_destroy(&presenter) == RECOMP_D3D_PRESENTER_OK);
    return failures == 0 ? 0 : 1;
}
