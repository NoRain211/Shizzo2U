// SPDX-License-Identifier: GPL-3.0-or-later
/* When the pointer hides, and which window messages open and close Windows'
   own message loops (d3d_window_events.h). */
#include "d3d_window_events.h"

#include <cstdio>

static int failures;

static void expect(const char *what, bool ok)
{
    if (ok) return;
    std::fprintf(stderr, "FAIL window events: %s\n", what);
    ++failures;
}

static void testCursor()
{
    constexpr uint64_t start = 10000u, rest = RecompCursorIdle::kRestMs;
    RecompCursorIdle cursor;
    expect("a new window shows the pointer", !cursor.hidden(false, true, start));
    expect("it shows until the rest is over", !cursor.hidden(false, true, start + rest - 1u));
    expect("a rested pointer hides", cursor.hidden(false, true, start + rest));
    cursor.moved(5, 5, start + 5000u);
    expect("movement shows it again", !cursor.hidden(false, true, start + 5000u));
    cursor.moved(5, 5, start + 5000u + rest);
    expect("the same point again is not movement", cursor.hidden(false, true, start + 5000u + rest));
    expect("an unfocused window shows it", !cursor.hidden(false, false, start + 5000u + rest));
    cursor.moved(6, 5, start + 9000u);
    expect("fullscreen hides a moving pointer", cursor.hidden(true, true, start + 9000u));
    expect("unfocused fullscreen shows it", !cursor.hidden(true, false, start + 9000u));
    expect("leaving fullscreen shows a pointer that just moved", !cursor.hidden(false, true, start + 9000u));
}

#ifdef _WIN32
static void testMessages()
{
    expect("dragging enters a loop", recompModalLoop(WM_ENTERSIZEMOVE) == RecompModalLoop::Enter);
    expect("dragging leaves it", recompModalLoop(WM_EXITSIZEMOVE) == RecompModalLoop::Exit);
    expect("a menu enters a loop", recompModalLoop(WM_ENTERMENULOOP) == RecompModalLoop::Enter);
    expect("a menu leaves it", recompModalLoop(WM_EXITMENULOOP) == RecompModalLoop::Exit);
    expect("other messages do neither", recompModalLoop(WM_SYSCOMMAND) == RecompModalLoop::None);

    // Windows keeps the low four bits of the command to itself.
    expect("Alt and F10 open the key menu", recompOpensKeyMenu(WM_SYSCOMMAND, SC_KEYMENU) &&
        recompOpensKeyMenu(WM_SYSCOMMAND, SC_KEYMENU | 3u));
    expect("Alt+F4 stays", !recompOpensKeyMenu(WM_SYSCOMMAND, SC_CLOSE));
    expect("title-bar clicks stay", !recompOpensKeyMenu(WM_SYSCOMMAND, SC_MOUSEMENU | 3u) &&
        !recompOpensKeyMenu(WM_SYSCOMMAND, SC_MOVE | HTCAPTION));
    expect("Alt+Enter stays", !recompOpensKeyMenu(WM_SYSKEYDOWN, VK_RETURN));

    RecompCursorIdle cursor;
    expect("a border keeps its own cursor", !recompHideCursor(nullptr, MAKELPARAM(HTCAPTION, WM_MOUSEMOVE), cursor, true));
}
#endif

int main()
{
    testCursor();
#ifdef _WIN32
    testMessages();
#endif
    if (failures == 0) std::puts("PASS window events");
    return failures == 0 ? 0 : 1;
}
