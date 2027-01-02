/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_notice.h"
#include "host_time.h"
#include "live_chat.h"
#include "overlay_hud.h"
#include "overlay_hud_draw.h"
#include "overlay_imgui_panel.h"
#include "overlay_stage_select.h"
#include "overlay_text.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

namespace {

int failures = 0;

void expect(const char *what, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL overlay imgui panel: %s\n", what);
        ++failures;
    }
}

bool insideRect(const RecompOverlayHudRect &inner, const RecompOverlayHudRect &outer)
{
    return inner.valid && outer.valid &&
        inner.x0 >= outer.x0 - 1.0f && inner.y0 >= outer.y0 - 1.0f &&
        inner.x1 <= outer.x1 + 1.0f && inner.y1 <= outer.y1 + 1.0f &&
        inner.width() > 0.0f && inner.height() > 0.0f;
}

bool disjoint(const RecompOverlayHudRect &a, const RecompOverlayHudRect &b)
{
    if (!a.valid || !b.valid) return true;
    return a.x1 <= b.x0 + 0.5f || b.x1 <= a.x0 + 0.5f ||
        a.y1 <= b.y0 + 0.5f || b.y1 <= a.y0 + 0.5f;
}

bool stubInit(void *)
{
    unsigned char *pixels = nullptr;
    int w = 0, h = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
    return pixels != nullptr && w > 0 && h > 0;
}

void stubInvalidateFonts(void *)
{
    unsigned char *pixels = nullptr;
    int w = 0, h = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &w, &h);
}

void stubNewFrame(void *) {}
void stubShutdown(void *) {}

void testLayoutGeometry()
{
    struct Case {
        const char *name;
        float w, h, aspect;
        bool online;
    };
    const Case cases[] = {
        {"640x480 4:3 offline", 640.0f, 480.0f, 4.0f / 3.0f, false},
        {"960x720 4:3 offline", 960.0f, 720.0f, 4.0f / 3.0f, false},
        {"1280x720 pillarboxed 4:3 online", 1280.0f, 720.0f, 4.0f / 3.0f, true},
        {"1920x1080 16:9 offline", 1920.0f, 1080.0f, 16.0f / 9.0f, false},
        {"1920x1080 16:9 online", 1920.0f, 1080.0f, 16.0f / 9.0f, true},
        {"3440x1440 21:9 online", 3440.0f, 1440.0f, 3440.0f / 1440.0f, true},
        {"5120x1440 32:9 online", 5120.0f, 1440.0f, 5120.0f / 1440.0f, true},
        {"3840x2160 4K offline", 3840.0f, 2160.0f, 16.0f / 9.0f, false},
        {"400x600 narrow portrait online", 400.0f, 600.0f, 0.0f, true},
    };
    for (const auto &c : cases) {
        const RecompOverlayHudLayout l = recomp_overlay_hud_compute_layout(
            c.w, c.h, c.aspect, true, c.online, !c.online, true);
        const RecompOverlayHudRect screen{true, 0.0f, 0.0f, c.w, c.h};
        expect(c.name, insideRect(l.picture, screen) &&
            insideRect(l.skill, l.picture) &&
            insideRect(l.netplay, l.picture) &&
            disjoint(l.skill, l.netplay));
        if (!c.online) {
            /* Offline: top Frame Meter clears top info bar (74/480), bottom Skill Info
               clears Sparring input display (426/480), and lifted Hold Feedback (286..320/480)
               clears both Meter and Skill Info. */
            const float info_bar_bottom = l.picture.y0 + l.picture.height() * (74.0f / 480.0f);
            const float hold_top = l.picture.y0 + l.picture.height() * (286.0f / 480.0f);
            const float hold_bottom = l.picture.y0 + l.picture.height() * (320.0f / 480.0f);
            const float input_top = l.picture.y0 + l.picture.height() * (424.0f / 480.0f);
            expect("offline meter inside picture & below top info bar",
                insideRect(l.meter, l.picture) && l.meter.y0 >= info_bar_bottom &&
                l.meter.y1 <= hold_top);
            expect("offline skill clears lifted hold feedback & bottom input display",
                l.skill.y0 >= hold_bottom && l.skill.y1 <= input_top);
            expect("offline skill and meter disjoint", disjoint(l.skill, l.meter));
        }
    }

    /* 4:3 game in 16:9 window must keep both panels off the pillarbox bars (0..160 and 1120..1280). */
    const RecompOverlayHudLayout pb = recomp_overlay_hud_compute_layout(
        1280.0f, 720.0f, 4.0f / 3.0f, true, true, false, true);
    expect("pillarbox 4:3 panels stay inside active picture",
        pb.picture.x0 >= 159.0f && pb.picture.x1 <= 1121.0f &&
        pb.skill.x0 >= pb.picture.x0 && pb.skill.x1 <= pb.picture.x1 &&
        pb.netplay.x0 >= pb.picture.x0 && pb.netplay.x1 <= pb.picture.x1);
}

}  // namespace

int main()
{
    testLayoutGeometry();

    RecompOverlayImgui state{};
    expect("imgui starts and builds Roboto font atlas",
        recomp_overlay_imgui_start(state, 1080u, stubInit, nullptr));
    expect("four font slots loaded",
        state.font_panel != nullptr && state.font_body != nullptr &&
        state.font_header != nullptr && state.font_small != nullptr);

#ifdef RECOMP_HAS_ROBOTO_FONT
    expect("the font has a glyph for a dash", state.font_panel->FindGlyphNoFallback(0x2014) != nullptr);
#endif

    RecompOverlayText empty_text{};
    recomp_overlay_clear(&empty_text);
    recomp_overlay_hud_set_hidden(false);
    /* Every snapshot is published at 0.0, which never expires, so a slow render still draws it.
       overlay_hud_test.c covers the expiry. */
    recomp_overlay_hud_publish_frame_data_at(nullptr, 0.0);
    recomp_overlay_hud_publish_netplay_at(nullptr, 0.0);

    /* A 16:9 picture in a 640x480 window starts at y=60 and is 360 pixels tall. */
    const uint8_t kid[8] = {1u};
    recomp_live_chat_set_session(kid, true);
    recomp_live_chat_tick(1u, true, false);
    recomp_live_chat_receive(kid, 42u, "Player", "gg", 2u);
    ImDrawData *chat = nullptr;
    for (int frame = 0; frame < 3; ++frame)
        chat = recomp_overlay_imgui_render(state, 640u, 480u, 16.0f / 9.0f, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
    float chat_bottom = 0.0f;
    if (chat != nullptr) {
        for (const auto *list : chat->CmdLists)
            for (const auto &v : list->VtxBuffer)
                if (v.pos.y > chat_bottom) chat_bottom = v.pos.y;
    }
    expect("TV chat renders above the watching bar", chat_bottom > 0.0f && chat_bottom < 60.0f + 412.0f * 0.75f);
    recomp_live_chat_reset();

    expect("no notice, no overlay", !recomp_overlay_imgui_has_content(&empty_text));
    recomp_host_notice_show("Update v9.9.9 is available. Open the Launcher to update; online play needs the same version.",
        recomp_host_monotonic_ms_u64());
    expect("a notice alone needs the overlay", recomp_overlay_imgui_has_content(&empty_text));
    ImDrawData *notice = nullptr;
    for (int frame = 0; frame < 3; ++frame)
        notice = recomp_overlay_imgui_render(state, 640u, 480u, 16.0f / 9.0f, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
    float left = 640.0f, right = 0.0f, top = 480.0f, bottom = 0.0f;
    if (notice != nullptr) {
        for (const auto *list : notice->CmdLists)
            for (const auto &v : list->VtxBuffer) {
                left = std::min(left, v.pos.x);
                right = std::max(right, v.pos.x);
                top = std::min(top, v.pos.y);
                bottom = std::max(bottom, v.pos.y);
            }
    }
    expect("the notice is centered below the life bars and wraps", left > 60.0f && right < 580.0f &&
        std::abs(left + right - 640.0f) < 4.0f && top > 80.0f && bottom > top + 20.0f && bottom < 240.0f);
    recomp_host_notice_show("", 0u);

    /* Worst-case strings across all 3 pages + top Frame Meter */
    RecompOverlayFrameData fd{};
    fd.visible = true;
    fd.side[0].valid = true;
    fd.side[0].startup = 14u;
    fd.side[0].active = 4u;
    fd.side[0].recovery = 25u;
    fd.side[0].outcome = 2u;
    fd.side[0].advantage = -12;
    fd.side[0].counter = 2u;
    fd.side[0].damage = 137u;
    fd.side[0].damage_pct = 150u;
    fd.side[0].combo_damage = 137u;
    fd.side[0].max_combo = 240u;
    fd.side[0].crit_damage = 45u;
    fd.side[0].crit_limit = 60u;
    fd.side[0].status = RECOMP_FIGHTER_STATUS_CRITICAL_STUN;
    fd.side[0].facing = 1u;
    fd.side[0].move_category = RECOMP_MOVE_CAT_MID_K;
    fd.side[0].move_kind = RECOMP_MOVE_KIND_DOWN_ATTACK;
    fd.side[0].tracking = RECOMP_MOVE_TRACKING_NO;
    fd.side[1] = fd.side[0];
    fd.side[1].move_category = RECOMP_MOVE_CAT_HIGH;
    fd.side[1].move_kind = RECOMP_MOVE_KIND_HOLD;
    fd.meter.visible = true;
    fd.meter.length = 24u;
    for (unsigned i = 0u; i < 24u; ++i) {
        fd.meter.phases[0][i] = i < 14u ? 1u : i < 18u ? 2u : 3u;
        fd.meter.phases[1][i] = i >= 14u ? 4u : 0u;
    }
    fd.meter.summary_valid = true;
    fd.meter.attacker = 0u;
    fd.meter.startup = 14u;
    fd.meter.has_total = true;
    fd.meter.total = 23u;
    fd.meter.has_advantage = true;
    fd.meter.advantage = 2;

    for (uint8_t page = 0u; page < RECOMP_FRAME_DATA_PAGES; ++page) {
        fd.page = page;
        fd.locked = (page == RECOMP_FRAME_DATA_PAGE_RIGHT);
        recomp_overlay_hud_publish_frame_data_at(&fd, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("frame data page emits draw commands",
            dd != nullptr && dd->CmdListsCount > 0 && dd->TotalVtxCount > 100);
    }

    /* Reworked Netplay Data UI rendered simultaneously with Frame Data */
    RecompOverlayNetplayStats ns{};
    ns.visible = true;
    ns.ping_known = true;
    ns.ping_ms = 37u;
    ns.jitter_ms = 4u;
    ns.delay = 2u;
    ns.window = 4u;
    ns.rollback_last = 2u;
    ns.rollback_max_1s = 5u;
    ns.stalled = true;
    ns.relay = true;
    ns.history_count = 16u;
    for (unsigned i = 0u; i < 16u; ++i) {
        ns.history[i].ping_ms = static_cast<uint16_t>(30u + i * 2u);
        ns.history[i].rollback = static_cast<uint8_t>(i % 4u);
        ns.history[i].stalled = (i == 15u) ? 1u : 0u;
        ns.history[i].ping_known = i >= 2u ? 1u : 0u; /* first buckets predate the ping */
    }
    recomp_overlay_hud_publish_netplay_at(&ns, 0.0);

    /* Test 480p, 4:3 720p, 1080p, 4K, 21:9, and narrow 400x600 without crashing */
    const uint32_t sizes[6][2] = {
        {640u, 480u}, {960u, 720u}, {1920u, 1080u},
        {3840u, 2160u}, {3440u, 1440u}, {400u, 600u},
    };
    for (const auto &sz : sizes) {
        const float aspect = static_cast<float>(sz[0]) / static_cast<float>(sz[1]);
        recomp_overlay_hud_publish_frame_data_at(&fd, 0.0);
        recomp_overlay_hud_publish_netplay_at(&ns, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, sz[0], sz[1], aspect, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("combined frame data + netplay renders cleanly across resolutions",
            dd != nullptr && dd->CmdListsCount > 0 && dd->TotalVtxCount > 200);
    }

    RecompOverlayText suits{};
    suits.suits[0].visible = true;
    suits.suits[0].columns = RECOMP_SUIT_TILE_COLUMNS;
    // An empty title isolates the badge from the row's text. Look for filled
    // geometry inside the swimsuit, away from the rim and the SWIM lettering.
    // Single-side browsing docks the browser on the opposite box (x >= 329 at
    // 640x480) and keeps the fighter's own portrait (x < 320, y in 96..288)
    // completely unobstructed, with a highlighted SWIM footer below it.
    for (int mode = 0; mode < 3; ++mode) {
        suits.suits[0].active = mode != 0;
        suits.suits[0].browsing = mode == 2;
        ImDrawData *dd = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &suits,
            stubInvalidateFonts, stubNewFrame, nullptr);
        const float badgeX = suits.suits[0].browsing ? 329.f : 41.f;
        const float center = suits.suits[0].browsing ? 108.f : 300.5f;
        bool icon = false;
        bool ownPortraitCovered = false;
        for (int i = 0; dd && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer) {
                if (v.pos.x > badgeX + 2.f && v.pos.x < badgeX + 16.f && v.pos.y > center - 8.f &&
                    v.pos.y < center + 8.f && (v.col >> IM_COL32_A_SHIFT) == 255 &&
                    ((v.col >> IM_COL32_R_SHIFT) & 255) > 200)
                    icon = true;
                if (suits.suits[0].browsing && v.pos.x < 320.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    ownPortraitCovered = true;
            }
        expect("swimsuit icon on idle row, selected row and docked browser header", icon);
        expect("single-side browser leaves active fighter portrait unobstructed", !ownPortraitCovered);
    }
    /* An inactive COS. row with a non-empty hint renders the bottom variant hint bar (y = 449). */
    {
        RecompOverlayText idleHint{};
        idleHint.suits[0].visible = true;
        idleHint.suits[0].active = false;
        idleHint.suits[0].browsing = false;
        std::strcpy(idleHint.suits[0].title, "All costumes   Up from COS. 1");
        auto hasBottomBar = [](const ImDrawData *dd) {
            for (int i = 0; dd && i < dd->CmdListsCount; ++i)
                for (const auto &v : dd->CmdLists[i]->VtxBuffer)
                    if (v.pos.y >= 448.f && v.pos.y <= 472.f) return true;
            return false;
        };
        ImDrawData *noHint = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &idleHint,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("idle COS. row without hint omits bottom hint bar", !hasBottomBar(noHint));
        std::strcpy(idleHint.suits[0].hint, "< Left/Right >   COS. 2   1/4");
        ImDrawData *withHint = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &idleHint,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("idle COS. row with non-empty hint renders bottom hint bar", hasBottomBar(withHint));
    }
    suits.suits[0].browsing = false;
    std::strcpy(suits.suits[0].title, "DOAXBV   < Alpha >  1/307");
    suits.suits[1].visible = suits.suits[1].browsing = true;
    suits.suits[1].columns = RECOMP_SUIT_TILE_COLUMNS_NARROW;
    suits.suits[1].tile_count = RECOMP_SUIT_TILE_COLUMNS_NARROW * RECOMP_SUIT_TILE_ROWS;
    std::strcpy(suits.suits[1].tiles[0].label, "A very long suit name");
    // When both sides have costume lists visible, the browsing side uses a
    // narrow left-margin drawer (width 132 at 640x480), leaving the right half
    // of its portrait box (x > 329 + 132 = 461, y in 96..288) unobstructed.
    {
        ImDrawData *dd = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &suits,
            stubInvalidateFonts, stubNewFrame, nullptr);
        bool rightHalfCovered = false;
        for (int i = 0; dd && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer)
                if (v.pos.x > 462.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    rightHalfCovered = true;
        expect("dual-side browser narrows to left drawer leaving fighter visible", !rightHalfCovered);
    }
    {
        const RecompOverlayText saved = suits;
        suits.suits[0].visible = suits.suits[0].browsing = true;
        suits.suits[1].visible = suits.suits[1].browsing = true;
        suits.suits[0].tile_count = suits.suits[1].tile_count = RECOMP_SUIT_TILE_COLUMNS_NARROW;
        suits.suits[0].columns = suits.suits[1].columns = RECOMP_SUIT_TILE_COLUMNS_NARROW;
        std::strcpy(suits.suits[0].title, "DOAXBV   WWWWWWWWWWWWWWWWWWWWWWWW   307");
        std::strcpy(suits.suits[1].title, "DOAXBV   WWWWWWWWWWWWWWWWWWWWWWWW   307");
        std::strcpy(suits.suits[0].tiles[2].label, "WWWWWWWWWWWWWWWWWWWWWWW");
        std::strcpy(suits.suits[1].tiles[2].label, "WWWWWWWWWWWWWWWWWWWWWWW");
        ImDrawData *dd = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &suits,
            stubInvalidateFonts, stubNewFrame, nullptr);
        bool overflow = false;
        bool drawerText = false;
        for (int i = 0; dd && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer) {
                if (v.pos.x > 176.f && v.pos.x < 326.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    overflow = true;
                if (v.pos.x > 462.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    overflow = true;
                if (v.pos.x > 391.f && v.pos.x < 455.f && v.pos.y >= 96.f && v.pos.y < 144.f)
                    drawerText = true;
            }
        expect("dual-side drawer header and tiles stay within drawer width", !overflow);
        expect("dual-side drawer still draws clipped label text", drawerText);

        /* An unsupported opponent's native costume list has no swimsuit
           overlay, but still keeps the browsing side in its narrow drawer. */
        suits = saved;
        suits.suits[0].visible = suits.suits[0].browsing = true;
        suits.suits[1].visible = false;
        suits.suits[1].browsing = false;
        suits.suits[1].native_list = true;
        suits.suits[0].columns = RECOMP_SUIT_TILE_COLUMNS_NARROW;
        suits.suits[0].tile_count = RECOMP_SUIT_TILE_COLUMNS_NARROW;
        dd = recomp_overlay_imgui_render(state, 640u, 480u, 4.f / 3.f, &suits,
            stubInvalidateFonts, stubNewFrame, nullptr);
        bool oppositePortraitCovered = false;
        bool ownDrawerCovered = false;
        for (int i = 0; dd && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer) {
                if (v.pos.x > 329.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    oppositePortraitCovered = true;
                if (v.pos.x >= 41.f && v.pos.x <= 173.f && v.pos.y >= 96.f && v.pos.y < 288.f)
                    ownDrawerCovered = true;
            }
        expect("native opposite costume list keeps browsing side in narrow drawer",
            !oppositePortraitCovered);
        expect("native-list opponent still draws browsing side's own drawer",
            ownDrawerCovered);
        suits = saved;
    }
    for (const auto &sz : sizes) {
        const float aspect = static_cast<float>(sz[0]) / static_cast<float>(sz[1]);
        ImDrawData *dd = recomp_overlay_imgui_render(state, sz[0], sz[1], aspect, &suits,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("both costume lists draw", dd && dd->TotalVtxCount > 100);
        if (!dd) continue;
        for (int i = 0; i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer)
                expect("costume rows stay on screen", v.pos.x >= 0 && v.pos.y >= 0 &&
                    v.pos.x < sz[0] && v.pos.y < sz[1]);
    }

    /* Each ready picture is copied into its own cell once, and drawn from it. */
    {
        struct Upload { unsigned count; uint32_t x, y; uint8_t first; bool fails; } upload{};
        recomp_overlay_set_picture_source([](uint32_t picture, uint8_t *rgba) {
            rgba[0] = static_cast<uint8_t>(picture);
            return picture != 9u;
        });
        state.picture_texture = 1234u;
        state.upload_user = &upload;
        state.upload_picture = [](void *user, uint32_t x, uint32_t y, const uint8_t *rgba) {
            auto &u = *static_cast<Upload *>(user);
            u = {u.count + 1u, x, y, rgba[0], u.fails};
            return !u.fails;
        };
        RecompOverlayText pictures{};
        pictures.suits[1].visible = pictures.suits[1].active = pictures.suits[1].browsing = true;
        pictures.suits[1].columns = RECOMP_SUIT_TILE_COLUMNS;
        pictures.suits[1].tile_count = 2u;
        pictures.suits[1].tiles[0].picture = 9u; /* not ready */
        pictures.suits[1].tiles[1].picture = 5u;
        auto images = [&] {
            unsigned count = 0u;
            ImDrawData *dd = recomp_overlay_imgui_render(state, 1280u, 720u, 16.f / 9.f, &pictures,
                stubInvalidateFonts, stubNewFrame, nullptr);
            for (int i = 0; dd && i < dd->CmdListsCount; ++i)
                for (const auto &command : dd->CmdLists[i]->CmdBuffer)
                    if (command.ElemCount && command.GetTexID() == 1234u) ++count;
            return count;
        };
        expect("a ready picture draws and a pending one does not", images() == 1u && upload.count == 1u);
        expect("side 2's second tile has cell 13", upload.x == 5u * RECOMP_OVERLAY_PICTURE_WIDTH &&
            upload.y == RECOMP_OVERLAY_PICTURE_HEIGHT && upload.first == 5u);
        expect("a picture is copied once", images() == 1u && upload.count == 1u);
        pictures.suits[1].tiles[1].picture = 6u;
        upload.fails = true;
        expect("a failed copy draws no picture", images() == 0u && upload.count == 2u);
        upload.fails = false;
        expect("a new page replaces it", images() == 1u && upload.count == 3u && upload.first == 6u);
        state.upload_picture = nullptr;
        recomp_overlay_set_picture_source(nullptr);
    }

    /* Photo mode / hide suppresses both HUD panels completely */
    recomp_overlay_hud_set_hidden(true);
    ImDrawData *dd_hidden = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("photo mode hide draws nothing", dd_hidden == nullptr);
    /* The screenshot toast and the netplay notice still show there. */
    const auto drawnVertices = [&](const RecompOverlayText &text) {
        const ImDrawData *dd = recomp_overlay_imgui_render(state, 1280u, 720u, 4.0f / 3.0f, &text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        for (int i = 0; dd != nullptr && i < dd->CmdListsCount; ++i)
            for (const ImDrawVert &v : dd->CmdLists[i]->VtxBuffer)
                expect("messages stay inside the picture", v.pos.x >= 160.0f && v.pos.x <= 1120.0f &&
                    v.pos.y >= 0.0f && v.pos.y <= 720.0f);
        return dd != nullptr ? dd->TotalVtxCount : 0;
    };
    expect("no overlay content without a message", !recomp_overlay_imgui_has_content(&empty_text));
    recomp_overlay_hud_show_toast("Screenshot saved");
    expect("a toast is overlay content", recomp_overlay_imgui_has_content(&empty_text));
    const int toast_vertices = drawnVertices(empty_text);
    expect("the toast draws in photo mode", toast_vertices > 0);
    recomp_overlay_hud_publish_notice_at("WAITING FOR OPPONENT", "ENDING THE SESSION IN 14 S", 0.0);
    expect("the netplay notice draws", drawnVertices(empty_text) > toast_vertices);
    recomp_overlay_hud_publish_notice_at(nullptr, nullptr, 0.0);
    recomp_overlay_hud_show_toast_at("", -1e9); /* over long ago */
    recomp_overlay_hud_set_hidden(false);

    /* Free camera modal text suppresses fight HUDs so hint never overlaps Skill Info.
       Dear ImGui defers brand-new AlwaysAutoResize windows by one frame to measure
       their size, so frame 1 returning nullptr also confirms the ForegroundDrawList
       fight HUDs were suppressed; frame 2 then emits the modal panel draw lists. */
    RecompOverlayText cam_text{};
    recomp_overlay_clear(&cam_text);
    recomp_overlay_set_title(&cam_text, "Free Camera");
    recomp_overlay_set_hint(&cam_text, "WASD move");
    ImDrawData *dd_cam_first = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &cam_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("modal text suppresses fight HUDs on first frame", dd_cam_first == nullptr);
    ImDrawData *dd_cam = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &cam_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("modal text renders cleanly", dd_cam != nullptr && dd_cam->CmdListsCount > 0);

    /* Netplay alone (lockstep + loopback variants) */
    recomp_overlay_hud_publish_frame_data_at(nullptr, 0.0);
    ns.window = 0u;
    ns.stalled = false;
    ns.loopback = true;
    recomp_overlay_hud_publish_netplay_at(&ns, 0.0);
    ImDrawData *dd_net = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("netplay alone renders cleanly",
        dd_net != nullptr && dd_net->CmdListsCount > 0 && dd_net->TotalVtxCount > 80);

    /* The desync banner alone, inside every window and near the top of the picture. */
    RecompOverlayNetplayStats banner{};
    banner.banner = RECOMP_DESYNC_BANNER_VOID;
    for (const auto &sz : sizes) {
        const float aspect = static_cast<float>(sz[0]) / static_cast<float>(sz[1]);
        recomp_overlay_imgui_render(state, sz[0], sz[1], aspect, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        recomp_overlay_hud_publish_netplay_at(&banner, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, sz[0], sz[1], aspect, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        bool inside = dd != nullptr && dd->TotalVtxCount > 80;
        if (dd != nullptr)
            for (const auto *list : dd->CmdLists)
                for (const auto &v : list->VtxBuffer)
                    inside = inside && v.pos.x >= 0.0f && v.pos.x <= static_cast<float>(sz[0]) &&
                        v.pos.y >= 0.0f && v.pos.y <= static_cast<float>(sz[1]) * 0.4f;
        expect("desync banner renders without the netplay card", inside);
    }

    recomp_overlay_hud_publish_netplay_at(nullptr, 0.0);

    /* Stage Select variant discoverability cue renders inside layout.hud across
       resolutions and aspect ratios (including pillarboxed 4:3, letterboxed 16:9,
       ultrawide 21:9/32:9, 4K, and narrow portrait), and suppresses under modal text. */
    RecompOverlayStageVariant sv{};
    sv.visible = true;
    sv.index = 3u;
    sv.count = 4u;
    sv.icon = RECOMP_STAGE_ICON_SNOW_SNOWMAN;
    sv.input_style = RECOMP_OVERLAY_INPUT_KEYBOARD;
    std::strcpy(sv.label, "Snowing + Snowman");
    std::strcpy(sv.key_up, "Up");
    std::strcpy(sv.key_down, "Down");
    recomp_overlay_hud_publish_stage_variant_at(&sv, 0.0);
    expect("stage variant cue reports overlay content",
        recomp_overlay_imgui_has_content(&empty_text));

    struct StageViewportCase {
        uint32_t w, h;
        float aspect;
    };
    const StageViewportCase sv_cases[] = {
        {640u, 480u, 4.0f / 3.0f},
        {640u, 480u, 16.0f / 9.0f},
        {1280u, 720u, 4.0f / 3.0f},
        {1920u, 1080u, 16.0f / 9.0f},
        {3440u, 1440u, 3440.0f / 1440.0f},
        {5120u, 1440u, 5120.0f / 1440.0f},
        {3840u, 2160u, 16.0f / 9.0f},
        {400u, 600u, 400.0f / 600.0f},
    };
    for (const auto &c : sv_cases) {
        const RecompOverlayHudLayout l = recomp_overlay_hud_compute_layout(
            static_cast<float>(c.w), static_cast<float>(c.h), c.aspect, false, false, false, false);
        recomp_overlay_hud_publish_stage_variant_at(&sv, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, c.w, c.h, c.aspect, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("stage variant pill emits draw commands",
            dd != nullptr && dd->CmdListsCount > 0 && dd->TotalVtxCount > 40);
        bool all_inside = true;
        if (dd != nullptr) {
            for (int i = 0; i < dd->CmdListsCount; ++i) {
                for (const auto &v : dd->CmdLists[i]->VtxBuffer) {
                    if (v.pos.x < l.hud.x0 - 1.5f || v.pos.x > l.hud.x1 + 1.5f ||
                        v.pos.y < l.hud.y0 - 1.5f || v.pos.y > l.hud.y1 + 1.5f) {
                        all_inside = false;
                    }
                }
            }
        }
        expect("stage variant pill stays inside layout.hud", all_inside);
    }

    /* Exercise all remaining icons + confirming read-only mode (no prompt chips). */
    const uint8_t all_icons[] = {
        RECOMP_STAGE_ICON_VARIANT, RECOMP_STAGE_ICON_CLEAR, RECOMP_STAGE_ICON_SNOW,
        RECOMP_STAGE_ICON_SNOWMAN, RECOMP_STAGE_ICON_DAY, RECOMP_STAGE_ICON_NIGHT,
        RECOMP_STAGE_ICON_FIRE, RECOMP_STAGE_ICON_CALM,
    };
    for (uint8_t icon : all_icons) {
        sv.icon = icon;
        sv.confirming = (icon == RECOMP_STAGE_ICON_CALM);
        sv.input_style = (icon & 1u) ? RECOMP_OVERLAY_INPUT_PLAYSTATION : RECOMP_OVERLAY_INPUT_XBOX;
        recomp_overlay_hud_publish_stage_variant_at(&sv, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("stage variant icon renders cleanly",
            dd != nullptr && dd->CmdListsCount > 0 && dd->TotalVtxCount > 20);
    }

    /* Hidden flag suppresses stage variant cue. */
    recomp_overlay_hud_set_hidden(true);
    ImDrawData *dd_sv_hidden = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("hidden flag suppresses stage variant pill", dd_sv_hidden == nullptr);
    recomp_overlay_hud_set_hidden(false);

    /* Modal text suppresses stage variant cue (identical vertex count with or without it). */
    RecompOverlayText modal_text{};
    recomp_overlay_clear(&modal_text);
    recomp_overlay_set_title(&modal_text, "Quit Game");
    recomp_overlay_set_hint(&modal_text, "Confirm");
    ImDrawData *dd_sv_modal = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &modal_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    const int vtx_with_sv = dd_sv_modal != nullptr ? dd_sv_modal->TotalVtxCount : 0;
    recomp_overlay_hud_publish_stage_variant_at(nullptr, 0.0);
    ImDrawData *dd_no_sv_modal = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &modal_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    const int vtx_without_sv = dd_no_sv_modal != nullptr ? dd_no_sv_modal->TotalVtxCount : 0;
    expect("modal text suppresses stage variant pill", vtx_with_sv > 0 && vtx_with_sv == vtx_without_sv);

    /* Modal text (such as the quit prompt) suppresses the host notice so it never covers the title,
       and the notice returns once the modal panel closes. */
    recomp_host_notice_show("Update v9.9.9 is available. Open the Launcher to update; online play needs the same version.",
        recomp_host_monotonic_ms_u64());
    ImDrawData *dd_notice_modal = nullptr;
    for (int frame = 0; frame < 3; ++frame)
        dd_notice_modal = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &modal_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
    const int vtx_notice_modal = dd_notice_modal != nullptr ? dd_notice_modal->TotalVtxCount : 0;
    expect("modal quit prompt suppresses the host notice", vtx_notice_modal == vtx_without_sv);
    ImDrawData *dd_notice_after = nullptr;
    for (int frame = 0; frame < 3; ++frame)
        dd_notice_after = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
    expect("host notice draws again after modal quit prompt closes",
        dd_notice_after != nullptr && dd_notice_after->TotalVtxCount > 0);
    recomp_host_notice_show("", 0u);

    /* Random hint pill renders inside layout.hud on normal viewports and skips
       drawing rather than overflowing a very narrow HUD window. */
    RecompOverlayRandomHint rh{};
    rh.visible = true;
    rh.input_style = RECOMP_OVERLAY_INPUT_KEYBOARD;
    std::strcpy(rh.key, "Space");
    recomp_overlay_hud_publish_random_hint_at(&rh, 0.0);
    {
        const RecompOverlayHudLayout normal = recomp_overlay_hud_compute_layout(
            1920.0f, 1080.0f, 16.0f / 9.0f, false, false, false, false);
        ImDrawData *dd_rh = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f,
            &empty_text, stubInvalidateFonts, stubNewFrame, nullptr);
        expect("random hint pill emits draw commands on normal HUD",
            dd_rh != nullptr && dd_rh->CmdListsCount > 0 && dd_rh->TotalVtxCount > 20);
        bool rh_inside = true;
        if (dd_rh != nullptr) {
            for (int i = 0; i < dd_rh->CmdListsCount; ++i) {
                for (const auto &v : dd_rh->CmdLists[i]->VtxBuffer) {
                    if (v.pos.x < normal.hud.x0 - 1.5f || v.pos.x > normal.hud.x1 + 1.5f ||
                        v.pos.y < normal.hud.y0 - 1.5f || v.pos.y > normal.hud.y1 + 1.5f) {
                        rh_inside = false;
                    }
                }
            }
        }
        expect("random hint pill stays inside layout.hud", rh_inside);

        ImDrawData *dd_rh_narrow = recomp_overlay_imgui_render(state, 64u, 480u, 64.0f / 480.0f,
            &empty_text, stubInvalidateFonts, stubNewFrame, nullptr);
        expect("random hint pill skipped when wider than narrow HUD", dd_rh_narrow == nullptr);
    }
    recomp_overlay_hud_publish_random_hint_at(nullptr, 0.0);

    /* The Sparring record pill sits under the Frame Meter when that shows. */
    RecompOverlaySparringRecord record{true, RECOMP_OVERLAY_SPARRING_PLAYING, "PLAY 1.2s / 3.5s [LOOP]"};
    recomp_overlay_hud_publish_sparring_record_at(&record, 0.0);
    {
        const RecompOverlayHudLayout normal = recomp_overlay_hud_compute_layout(
            1920.0f, 1080.0f, 16.0f / 9.0f, false, false, false, false);
        ImDrawData *dd = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f,
            &empty_text, stubInvalidateFonts, stubNewFrame, nullptr);
        expect("sparring record pill draws", dd != nullptr && dd->TotalVtxCount > 20);
        bool below_bar = true;
        for (int i = 0; dd != nullptr && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer)
                below_bar = below_bar && v.pos.y >= normal.hud.y0 + normal.hud.height() * (79.0f / 480.0f) &&
                    v.pos.y <= normal.hud.y0 + normal.hud.height() * 0.25f;
        expect("sparring record pill clears the info bar", below_bar);
        expect("sparring record pill skipped on a narrow HUD", recomp_overlay_imgui_render(state, 64u, 480u,
            64.0f / 480.0f, &empty_text, stubInvalidateFonts, stubNewFrame, nullptr) == nullptr);
    }
    recomp_overlay_hud_publish_sparring_record_at(nullptr, 0.0);

    /* The disconnect notice, em dash and all, fits a 4:3 and a narrow picture. */
    recomp_overlay_hud_publish_hud_notice("Controller disconnected \xe2\x80\x94 reconnect pad or use keyboard");
    for (const uint32_t width : {1920u, 640u, 320u}) {
        const RecompOverlayHudLayout area = recomp_overlay_hud_compute_layout(
            static_cast<float>(width), 480.0f, static_cast<float>(width) / 480.0f, false, false, false, false);
        ImDrawData *dd = recomp_overlay_imgui_render(state, width, 480u, static_cast<float>(width) / 480.0f,
            &empty_text, stubInvalidateFonts, stubNewFrame, nullptr);
        bool inside = dd != nullptr && dd->TotalVtxCount > 100;
        for (int i = 0; inside && i < dd->CmdListsCount; ++i)
            for (const auto &v : dd->CmdLists[i]->VtxBuffer)
                inside = inside && v.pos.x >= area.hud.x0 && v.pos.x <= area.hud.x1;
        expect("disconnect notice stays inside layout.hud", inside);
    }
#ifdef RECOMP_HAS_ROBOTO_FONT
    expect("notice font has the em dash", state.font_body->FindGlyphNoFallback(0x2014) != nullptr);
#endif
    recomp_overlay_hud_publish_hud_notice(nullptr);

    /* Shattered Glass Stage Select (23 stages + variant pills + online countdown) */
    RecompOverlayStageSelect ss{};
    ss.visible = true;
    ss.style = RECOMP_STAGE_SELECT_SHATTERED;
    ss.online = true;
    ss.cursor = 4u;
    ss.player_slot = 0u;
    ss.input_style = RECOMP_OVERLAY_INPUT_XBOX;
    ss.count = 23u;
    ss.countdown_sec = 14;
    for (uint8_t i = 0u; i < 23u; ++i) {
        ss.entries[i].entry_id = i < 21u ? i : (i == 21u ? 22u : 21u);
        ss.entries[i].variant_count = (i == 4u || i == 9u) ? 2u : (i == 8u || i == 21u ? 4u : 1u);
        ss.entries[i].is_tag_arena = (i >= 16u && i <= 20u);
    }
    recomp_overlay_stage_select_publish_at(&ss, 0.0);
    expect("stage select marks overlay active", recomp_overlay_imgui_has_content(&empty_text));
    ImDrawData *dd_ss = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &empty_text,
        stubInvalidateFonts, stubNewFrame, nullptr);
    expect("shattered glass stage select renders draw commands",
        dd_ss != nullptr && dd_ss->CmdListsCount > 0 && dd_ss->TotalVtxCount > 300);

    /* Wide Hero: every list length and screen shape stays inside the window, and
       the card samples the scene only while the cursor row is the stage behind it. */
    ss.style = RECOMP_STAGE_SELECT_WIDE_HERO;
    state.scene = 0x1234u;
    const auto sceneDraws = [&](uint32_t w, uint32_t h) {
        const float aspect = static_cast<float>(w) / static_cast<float>(h);
        recomp_overlay_imgui_render(state, w, h, aspect, &empty_text, stubInvalidateFonts, stubNewFrame, nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(16)); /* the live scene fades in over time */
        recomp_overlay_stage_select_publish_at(&ss, 0.0);
        ImDrawData *dd = recomp_overlay_imgui_render(state, w, h, aspect, &empty_text,
            stubInvalidateFonts, stubNewFrame, nullptr);
        expect("wide hero renders", dd != nullptr && dd->TotalVtxCount > 300);
        int found = 0;
        for (int l = 0; dd != nullptr && l < dd->CmdListsCount; ++l) {
            for (const ImDrawCmd &cmd : dd->CmdLists[l]->CmdBuffer) {
                if (cmd.GetTexID() == static_cast<ImTextureID>(0x1234u)) {
                    ++found;
                    ImVec2 p0(1e9f, 1e9f), p1(-1e9f, -1e9f), t0(1e9f, 1e9f), t1(-1e9f, -1e9f);
                    for (unsigned i = 0u; i < cmd.ElemCount; ++i) {
                        const ImDrawVert &v = dd->CmdLists[l]->VtxBuffer[
                            cmd.VtxOffset + dd->CmdLists[l]->IdxBuffer[cmd.IdxOffset + i]];
                        p0 = ImVec2(std::min(p0.x, v.pos.x), std::min(p0.y, v.pos.y));
                        p1 = ImVec2(std::max(p1.x, v.pos.x), std::max(p1.y, v.pos.y));
                        t0 = ImVec2(std::min(t0.x, v.uv.x), std::min(t0.y, v.uv.y));
                        t1 = ImVec2(std::max(t1.x, v.uv.x), std::max(t1.y, v.uv.y));
                    }
                    const float card = (p1.x - p0.x) / (p1.y - p0.y);
                    const float shown = aspect * (t1.x - t0.x) / (t1.y - t0.y);
                    expect("the card keeps the scene's proportions", std::abs(shown / card - 1.0f) < 0.005f);
                }
                expect("wide hero clips to the window", cmd.ClipRect.x >= 0.0f && cmd.ClipRect.y >= 0.0f &&
                    cmd.ClipRect.z <= static_cast<float>(w) && cmd.ClipRect.w <= static_cast<float>(h));
            }
        }
        return found;
    };
    const uint8_t counts[4] = {23u, 7u, 6u, 1u};
    for (const auto &sz : sizes) {
        for (uint8_t count : counts) {
            ss.count = count;
            ss.cursor = static_cast<uint8_t>(count - 1u);
            expect("no scene before the preview loads", sceneDraws(sz[0], sz[1]) == 0);
        }
    }
    ss.count = 23u;
    ss.cursor = 4u;
    ss.preview_live = true;
    expect("live scene fills the card", sceneDraws(1920u, 1080u) == 1);
    expect("live scene fills the card at 32:9", sceneDraws(5120u, 1440u) == 1);
    ss.preview_live = false;
    expect("no scene while a stage loads", sceneDraws(1920u, 1080u) == 0);

    /* Stage Select and the costume browser keep to their own textures, even with both published. */
    {
        ss.preview_live = true;
        state.stage_atlas = 0x5678u;
        state.upload_picture = [](void *, uint32_t, uint32_t, const uint8_t *) { return true; };
        RecompOverlayText browser{};
        browser.suits[1].visible = browser.suits[1].active = browser.suits[1].browsing = true;
        browser.suits[1].columns = RECOMP_SUIT_TILE_COLUMNS;
        browser.suits[1].tile_count = 2u;
        browser.suits[1].tiles[1].picture = 6u; /* still in its cell from the page above */
        const auto draws = [&](const RecompOverlayText &text, uint64_t texture) {
            recomp_overlay_stage_select_publish_at(&ss, 0.0);
            ImDrawData *dd = recomp_overlay_imgui_render(state, 1920u, 1080u, 16.0f / 9.0f, &text,
                stubInvalidateFonts, stubNewFrame, nullptr);
            for (int i = 0; dd != nullptr && i < dd->CmdListsCount; ++i)
                for (const ImDrawCmd &cmd : dd->CmdLists[i]->CmdBuffer)
                    if (cmd.ElemCount != 0u && cmd.GetTexID() == static_cast<ImTextureID>(texture)) return true;
            return false;
        };
        expect("stage select draws only its own pictures",
            draws(empty_text, state.stage_atlas) && !draws(empty_text, state.picture_texture));
        expect("the costume browser draws only its own pictures", draws(browser, state.picture_texture) &&
            !draws(browser, state.stage_atlas) && !draws(browser, state.scene));
        state.upload_picture = nullptr;
        state.stage_atlas = 0u;
    }
    state.scene = 0u;
    recomp_overlay_stage_select_clear();

    recomp_overlay_imgui_shutdown(state, stubShutdown, nullptr);
    expect("shutdown resets state", !state.ready && state.context == nullptr && state.font_body == nullptr);

    return failures == 0 ? 0 : 1;
}
