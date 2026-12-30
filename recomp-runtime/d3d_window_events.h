/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_D3D_WINDOW_EVENTS_H
#define DOA2U_RECOMP_D3D_WINDOW_EVENTS_H

#include <climits>
#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

/* When the mouse pointer over the game's picture is hidden: always in
   fullscreen, and in a window once it has rested. No overlay takes the mouse
   (they are all NoInputs), so none needs the pointer. Times are host
   milliseconds from any one clock. */
struct RecompCursorIdle {
    static constexpr uint64_t kRestMs = 2500u;

    uint64_t moved_ms = 0u; // 0 = the rest starts at the first check
    int x = INT_MIN, y = INT_MIN;
    bool hiding = false;    // the last answer applied (Direct3D 11's window)

    // The same point again is not movement: Windows repeats mouse messages when windows change.
    void moved(int new_x, int new_y, uint64_t now_ms)
    {
        if (new_x == x && new_y == y) return;
        x = new_x;
        y = new_y;
        moved_ms = now_ms;
    }

    bool hidden(bool fullscreen, bool focused, uint64_t now_ms)
    {
        if (moved_ms == 0u) moved_ms = now_ms;
        return focused && (fullscreen || now_ms - moved_ms >= kRestMs);
    }
};

#ifdef _WIN32
/* Windows runs its own message loop while the window is dragged or resized and
   while its title-bar menu is open; the presenter draws from a timer meanwhile. */
enum class RecompModalLoop { None, Enter, Exit };

inline RecompModalLoop recompModalLoop(UINT message)
{
    switch (message) {
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP: return RecompModalLoop::Enter;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP: return RecompModalLoop::Exit;
    default: return RecompModalLoop::None;
    }
}

/* A tapped Alt, F10 or Alt+Space, which would open the title-bar menu. Alt+F4
   (SC_CLOSE) and the title bar's own clicks (SC_MOUSEMENU) are other commands. */
inline bool recompOpensKeyMenu(UINT message, WPARAM wparam)
{
    return message == WM_SYSCOMMAND && (wparam & 0xfff0u) == SC_KEYMENU;
}

/* WM_SETCURSOR: true when it hid the pointer, false to let DefWindowProc show
   the window class's arrow or a border's resize arrows. */
inline bool recompHideCursor(HWND window, LPARAM lparam, RecompCursorIdle &cursor, bool fullscreen)
{
    if (LOWORD(lparam) != HTCLIENT) return false;
    const uint64_t now = GetTickCount64();
    POINT at{};
    if (GetCursorPos(&at)) cursor.moved(at.x, at.y, now);
    cursor.hiding = cursor.hidden(fullscreen, GetForegroundWindow() == window, now);
    if (cursor.hiding) SetCursor(nullptr);
    return cursor.hiding;
}

/* Windows asks for a cursor only when the mouse moves, so the pump hides one
   that has come to rest, and shows it again when the window loses the focus. */
inline void recompRestCursor(HWND window, RecompCursorIdle &cursor, bool fullscreen)
{
    const bool hide = cursor.hidden(fullscreen, GetForegroundWindow() == window, GetTickCount64());
    if (hide == cursor.hiding) return;
    cursor.hiding = hide;
    POINT at{};
    RECT client{};
    if (GetCursorPos(&at) && WindowFromPoint(at) == window && ScreenToClient(window, &at) &&
        GetClientRect(window, &client) && PtInRect(&client, at))
        SetCursor(hide ? nullptr : LoadCursor(nullptr, IDC_ARROW));
}
#endif

#endif
