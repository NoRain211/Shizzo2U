/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_imgui_panel.h"
#include "host_notice.h"
#include "host_time.h"
#include "overlay_hud.h"
#include "overlay_hud_draw.h"
#include "overlay_roboto_font.h"
#include "overlay_stage_select.h"
#include "overlay_stage_select_draw.h"

#include "host_time.h"
#include "imgui.h"
#include "live_chat.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

constexpr float kReferenceHeight = 480.0f;
constexpr float kFontPixels = 13.0f;
constexpr uint32_t kRestyleThreshold = 16u;

constexpr ImGuiWindowFlags kHudWindowFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
    ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;

constexpr ImU32 kBgCol = IM_COL32(10, 15, 25, 218);
constexpr ImU32 kRimCol = IM_COL32(255, 255, 255, 38);
constexpr ImU32 kDivCol = IM_COL32(255, 255, 255, 34);
constexpr ImU32 kMutedCol = IM_COL32(158, 174, 198, 235);
constexpr ImU32 kBrightCol = IM_COL32(244, 248, 255, 255);
constexpr ImU32 kGoldCol = IM_COL32(252, 208, 92, 255);

void applyStyle(RecompOverlayImgui &state, float target_height)
{
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    const float scale = target_height > kReferenceHeight ? target_height / kReferenceHeight : 1.0f;
    /* HUD fonts bake at the window height; the HUD draws at the fitted picture
       height (<= window) and fitted widths, so glyphs are only ever minified,
       never magnified. Re-baking per layout would churn the atlas on resize. */
    const float hud_scale = target_height / 720.0f;
    const float panel_px = std::clamp(kFontPixels * scale, 12.0f, 60.0f);
    const float body_px = std::clamp(13.5f * hud_scale, 9.5f, 44.0f);
    const float header_px = std::clamp(16.5f * hud_scale, 11.0f, 54.0f);
    const float small_px = std::clamp(10.5f * hud_scale, 8.0f, 34.0f);

#ifdef RECOMP_HAS_ROBOTO_FONT
    auto addRoboto = [&](float px) -> ImFont * {
        ImFontConfig cfg{};
        cfg.FontDataOwnedByAtlas = false;
        cfg.OversampleH = 2;
        static const ImWchar glyphs[] = {0x20, 0xff, 0x2014, 0x2014, 0}; /* ImGui's default, and the em dash */
        cfg.GlyphRanges = glyphs;
        cfg.OversampleV = 1; /* ImGui aligns glyphs vertically to integer pixels */
        /* ImGui's default Latin range, and the dashes, quotes and ellipsis it leaves out. */
        static const ImWchar ranges[] = {0x0020, 0x00ff, 0x2010, 0x2027, 0};
        cfg.GlyphRanges = ranges;
        return io.Fonts->AddFontFromMemoryTTF(
            const_cast<unsigned char *>(recomp_overlay_roboto_ttf),
            static_cast<int>(sizeof(recomp_overlay_roboto_ttf)), px, &cfg);
    };
    state.font_panel = addRoboto(panel_px);
    state.font_body = addRoboto(body_px);
    state.font_header = addRoboto(header_px);
    state.font_small = addRoboto(small_px);
#else
    ImFontConfig font{};
    font.SizePixels = panel_px;
    state.font_panel = io.Fonts->AddFontDefault(&font);
    state.font_body = state.font_panel;
    state.font_header = state.font_panel;
    state.font_small = state.font_panel;
#endif
    if (state.font_panel == nullptr) state.font_panel = io.Fonts->AddFontDefault();
    if (state.font_body == nullptr) state.font_body = state.font_panel;
    if (state.font_header == nullptr) state.font_header = state.font_body;
    if (state.font_small == nullptr) state.font_small = state.font_body;
    io.FontDefault = state.font_panel;

    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.WindowBorderSize = 1.0f;
    style.WindowPadding = ImVec2(12.0f, 8.0f);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.04f, 0.06f, 0.10f, 0.84f);
    style.Colors[ImGuiCol_Border] = ImVec4(1.0f, 1.0f, 1.0f, 0.14f);
    style.ScaleAllSizes(scale);
}

enum class BadgeKind {
    PsCross, PsCircle, PsSquare, PsTriangle,
    XboxA, XboxB, XboxX, XboxY,
    Stick, Keycap, Pill,
};

BadgeKind classifyBadge(const char *key, RecompOverlayInputStyle style)
{
    if (style == RECOMP_OVERLAY_INPUT_KEYBOARD) return BadgeKind::Keycap;
    if (style == RECOMP_OVERLAY_INPUT_PLAYSTATION) {
        if (std::strcmp(key, "Cross") == 0) return BadgeKind::PsCross;
        if (std::strcmp(key, "Circle") == 0) return BadgeKind::PsCircle;
        if (std::strcmp(key, "Square") == 0) return BadgeKind::PsSquare;
        if (std::strcmp(key, "Triangle") == 0) return BadgeKind::PsTriangle;
    } else if (style == RECOMP_OVERLAY_INPUT_XBOX) {
        if (std::strcmp(key, "A") == 0) return BadgeKind::XboxA;
        if (std::strcmp(key, "B") == 0) return BadgeKind::XboxB;
        if (std::strcmp(key, "X") == 0) return BadgeKind::XboxX;
        if (std::strcmp(key, "Y") == 0) return BadgeKind::XboxY;
    }
    if (std::strcmp(key, "L-Stick") == 0 || std::strcmp(key, "R-Stick") == 0 ||
        std::strcmp(key, "LS") == 0 || std::strcmp(key, "RS") == 0 ||
        std::strcmp(key, "L3") == 0 || std::strcmp(key, "R3") == 0) {
        return BadgeKind::Stick;
    }
    return BadgeKind::Pill;
}

bool isCircularBadge(BadgeKind kind)
{
    return static_cast<int>(kind) <= static_cast<int>(BadgeKind::XboxY);
}

float badgeWidth(const char *key, RecompOverlayInputStyle style, float s, float badge_h)
{
    const BadgeKind kind = classifyBadge(key, style);
    if (isCircularBadge(kind)) return badge_h;
    const float pad_x = (kind == BadgeKind::Keycap ? 5.0f : 6.0f) * s;
    return std::max(badge_h, ImGui::CalcTextSize(key).x + pad_x * 2.0f);
}

void drawBadge(ImDrawList *dl, ImVec2 pos, float w, float h, const char *key,
    RecompOverlayInputStyle style, float s)
{
    const BadgeKind kind = classifyBadge(key, style);
    const ImVec2 end(pos.x + w, pos.y + h);
    const ImVec2 center(pos.x + w * 0.5f, pos.y + h * 0.5f);
    const float radius = h * 0.5f;
    const float border = std::max(1.0f, 1.0f * s);

    if (static_cast<int>(kind) <= static_cast<int>(BadgeKind::PsTriangle)) {
        dl->AddCircleFilled(center, radius, IM_COL32(22, 27, 40, 245), 24);
        dl->AddCircle(center, radius, IM_COL32(180, 198, 228, 125), 24, border);
        const float r = radius * 0.48f;
        const float thick = std::max(1.5f, 1.8f * s);
        switch (kind) {
        case BadgeKind::PsCross: {
            const ImU32 col = IM_COL32(118, 182, 255, 255);
            dl->AddLine(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), col, thick);
            dl->AddLine(ImVec2(center.x + r, center.y - r), ImVec2(center.x - r, center.y + r), col, thick);
            break;
        }
        case BadgeKind::PsCircle:
            dl->AddCircle(center, r * 1.08f, IM_COL32(255, 108, 108, 255), 20, thick);
            break;
        case BadgeKind::PsSquare:
            dl->AddRect(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r),
                IM_COL32(246, 136, 212, 255), 0.5f * s, 0, thick);
            break;
        case BadgeKind::PsTriangle:
            dl->AddTriangle(ImVec2(center.x, center.y - r * 1.12f),
                ImVec2(center.x + r * 1.08f, center.y + r * 0.90f),
                ImVec2(center.x - r * 1.08f, center.y + r * 0.90f),
                IM_COL32(82, 226, 170, 255), thick);
            break;
        default: break;
        }
        return;
    }

    if (static_cast<int>(kind) <= static_cast<int>(BadgeKind::XboxY)) {
        static constexpr ImU32 kXboxFill[4] = {
            IM_COL32(46, 176, 78, 240), IM_COL32(214, 62, 62, 240),
            IM_COL32(50, 134, 232, 240), IM_COL32(236, 186, 42, 245),
        };
        const int idx = static_cast<int>(kind) - static_cast<int>(BadgeKind::XboxA);
        const ImU32 text_col = kind == BadgeKind::XboxY ? IM_COL32(20, 22, 28, 255) : IM_COL32(255, 255, 255, 255);
        dl->AddCircleFilled(center, radius, kXboxFill[idx], 24);
        dl->AddCircle(center, radius, IM_COL32(255, 255, 255, 95), 24, border);
        const ImVec2 ts = ImGui::CalcTextSize(key);
        dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f), text_col, key);
        return;
    }

    struct RectTheme { ImU32 fill, rim; float round_ratio; bool lip; };
    const RectTheme theme = kind == BadgeKind::Keycap
        ? RectTheme{IM_COL32(48, 56, 72, 242), IM_COL32(205, 220, 245, 115), 0.0f, true}
        : kind == BadgeKind::Stick
            ? RectTheme{IM_COL32(28, 42, 62, 240), IM_COL32(108, 186, 242, 165), 0.48f, false}
            : RectTheme{IM_COL32(40, 48, 66, 238), IM_COL32(178, 194, 222, 118), 0.42f, false};
    const float rounding = theme.lip ? 3.5f * s : h * theme.round_ratio;
    if (theme.lip) {
        dl->AddRectFilled(ImVec2(pos.x, pos.y + 1.5f * s), ImVec2(end.x, end.y + 1.5f * s),
            IM_COL32(18, 22, 32, 245), rounding);
    }
    dl->AddRectFilled(pos, end, theme.fill, rounding);
    dl->AddRect(pos, end, theme.rim, rounding, 0, border);
    const ImVec2 ts = ImGui::CalcTextSize(key);
    dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y - ts.y * 0.5f), kBrightCol, key);
}

float measureControlChip(const RecompOverlayControl &c, RecompOverlayInputStyle style, float s, float badge_h)
{
    float w = badgeWidth(c.key, style, s, badge_h);
    if (c.key2[0] != '\0') {
        const char join[2] = {c.joiner != '\0' ? c.joiner : '/', '\0'};
        w += 5.0f * s + ImGui::CalcTextSize(join).x + badgeWidth(c.key2, style, s, badge_h);
    }
    return w + 5.0f * s + ImGui::CalcTextSize(c.label).x;
}

void drawControlChip(ImDrawList *dl, ImVec2 pos, float badge_h, const RecompOverlayControl &c,
    RecompOverlayInputStyle style, float s)
{
    float x = pos.x;
    const float w1 = badgeWidth(c.key, style, s, badge_h);
    drawBadge(dl, ImVec2(x, pos.y), w1, badge_h, c.key, style, s);
    x += w1;

    if (c.key2[0] != '\0') {
        const char join[2] = {c.joiner != '\0' ? c.joiner : '/', '\0'};
        const ImVec2 js = ImGui::CalcTextSize(join);
        x += 2.5f * s;
        dl->AddText(ImVec2(x, pos.y + (badge_h - js.y) * 0.5f), IM_COL32(150, 166, 192, 220), join);
        x += js.x + 2.5f * s;
        const float w2 = badgeWidth(c.key2, style, s, badge_h);
        drawBadge(dl, ImVec2(x, pos.y), w2, badge_h, c.key2, style, s);
        x += w2;
    }

    x += 5.0f * s;
    const ImVec2 ls = ImGui::CalcTextSize(c.label);
    dl->AddText(ImVec2(x, pos.y + (badge_h - ls.y) * 0.5f), IM_COL32(214, 224, 240, 245), c.label);
}

ImVec2 drawGlassBox(ImDrawList *dl, ImVec2 win_pos, float box_w, float box_h, float s, bool gold_top)
{
    const ImVec2 box0(win_pos.x + 2.0f * s, win_pos.y + 2.0f * s);
    const ImVec2 box1(box0.x + box_w, box0.y + box_h);
    const float rounding = 8.0f * s;
    dl->AddRectFilled(box0, box1, kBgCol, rounding);
    dl->AddRect(box0, box1, kRimCol, rounding, 0, std::max(1.0f, 1.0f * s));
    if (gold_top) {
        dl->AddLine(ImVec2(box0.x + rounding, box0.y + 1.0f), ImVec2(box1.x - rounding, box0.y + 1.0f),
            IM_COL32(252, 208, 92, 150), std::max(1.5f, 1.5f * s));
    }
    return box0;
}

void formatSpeedLabel(char *out, size_t size, float mult)
{
    if (mult >= 1.0f) std::snprintf(out, size, "%dx", static_cast<int>(std::lround(mult)));
    else if (std::fabs(mult - 0.5f) < 0.05f) std::snprintf(out, size, "0.5x");
    else if (std::fabs(mult - 0.25f) < 0.04f) std::snprintf(out, size, "0.25x");
    else std::snprintf(out, size, "%.2fx", mult);
}

ImU32 speedAccentColor(float mult)
{
    if (mult < 0.99f) return IM_COL32(114, 206, 255, 255);
    if (mult <= 1.01f) return kBrightCol;
    if (mult <= 4.01f) return IM_COL32(252, 206, 86, 255);
    return IM_COL32(255, 148, 66, 255);
}

void drawCameraTelemetryBar(const RecompOverlayCameraHud &hud, float width, float height, float s)
{
    const char *mode_title = hud.photo_mode ? "PHOTO MODE" : "FREE CAMERA";
    const char *status_text = hud.frozen ? "FROZEN" : "LIVE";
    char cam_text[16], speed_val[16], fov_val[16], roll_val[16];
    std::snprintf(cam_text, sizeof cam_text, "CAM %u", hud.camera_index);
    formatSpeedLabel(speed_val, sizeof speed_val, hud.speed_multiplier);
    std::snprintf(fov_val, sizeof fov_val, "%d", hud.fov_deg);
    std::snprintf(roll_val, sizeof roll_val, "%d", hud.roll_deg);

    const float text_h = ImGui::GetFontSize();
    const float pad_x = 12.0f * s, pad_y = 6.0f * s, gap = 10.0f * s;
    const float pill_pad_x = 7.0f * s, dot_r = 2.8f * s;
    const float pip_w = 4.0f * s, pip_h = 8.0f * s, pip_gap = 2.0f * s, slider_w = 58.0f * s;

    const float title_w = ImGui::CalcTextSize(mode_title).x;
    const float status_w = pill_pad_x * 2.0f + dot_r * 2.0f + 5.0f * s + ImGui::CalcTextSize(status_text).x;
    const float cam_w = ImGui::CalcTextSize(cam_text).x;
    const float speed_lbl_w = ImGui::CalcTextSize("SPD").x;
    const float speed_val_w = std::max(ImGui::CalcTextSize("0.25x").x, ImGui::CalcTextSize(speed_val).x);
    const float pips_w = hud.speed_step_count > 0u
        ? static_cast<float>(hud.speed_step_count) * pip_w + static_cast<float>(hud.speed_step_count - 1u) * pip_gap
        : 0.0f;
    const float deg_w = 5.5f * s;
    const float fov_lbl_w = ImGui::CalcTextSize("FOV").x;
    const float fov_val_w = ImGui::CalcTextSize("149").x + deg_w;
    const float roll_lbl_w = ImGui::CalcTextSize("ROLL").x;
    const float roll_val_w = ImGui::CalcTextSize("-180").x + deg_w;

    float bar_w = pad_x * 2.0f + title_w + gap + status_w;
    if (hud.has_camera) {
        bar_w += gap * 8.0f + cam_w + speed_lbl_w + speed_val_w + fov_lbl_w + fov_val_w + roll_lbl_w + roll_val_w +
            slider_w + 22.0f * s + (pips_w > 0.0f ? 6.0f * s + pips_w : 0.0f);
    }
    const bool has_suit = hud.suit[0] != '\0';
    const float suit_lbl_w = ImGui::CalcTextSize("SUIT").x;
    const float suit_val_w = has_suit ? ImGui::CalcTextSize(hud.suit).x : 0.0f;
    if (has_suit) bar_w += gap * 2.0f + suit_lbl_w + 5.0f * s + suit_val_w;
    const float bar_h = text_h + pad_y * 2.0f + 4.0f * s;

    ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.025f), 0, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(bar_w + 4.0f * s, bar_h + 4.0f * s));
    ImGui::Begin("recomp-camera-telemetry", nullptr, kHudWindowFlags);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 box0 = drawGlassBox(dl, ImGui::GetWindowPos(), bar_w, bar_h, s, true);
    const float cy = box0.y + bar_h * 0.5f;
    const float border = std::max(1.0f, 1.0f * s);

    auto drawDivider = [&](float &x) {
        x += gap;
        dl->AddLine(ImVec2(x, box0.y + 6.0f * s), ImVec2(x, box0.y + bar_h - 6.0f * s), kDivCol, border);
        x += gap;
    };
    auto drawDegreeText = [&](float tx, const char *num, ImU32 col) {
        dl->AddText(ImVec2(tx, cy - text_h * 0.5f), col, num);
        dl->AddCircle(ImVec2(tx + ImGui::CalcTextSize(num).x + 2.6f * s, cy - text_h * 0.28f),
            1.8f * s, col, 12, std::max(1.0f, 1.1f * s));
    };

    float x = box0.x + pad_x;
    dl->AddText(ImVec2(x, cy - text_h * 0.5f), kGoldCol, mode_title);
    x += title_w + gap;

    const float pill_h = text_h + 4.0f * s;
    const ImVec2 sp0(x, cy - pill_h * 0.5f), sp1(x + status_w, cy + pill_h * 0.5f);
    const ImU32 status_bg = hud.frozen ? IM_COL32(32, 126, 212, 76) : IM_COL32(32, 174, 108, 76);
    const ImU32 status_rim = hud.frozen ? IM_COL32(102, 196, 255, 195) : IM_COL32(88, 230, 154, 195);
    const ImU32 status_fg = hud.frozen ? IM_COL32(146, 218, 255, 255) : IM_COL32(132, 245, 184, 255);
    dl->AddRectFilled(sp0, sp1, status_bg, pill_h * 0.5f);
    dl->AddRect(sp0, sp1, status_rim, pill_h * 0.5f, 0, border);
    dl->AddCircleFilled(ImVec2(sp0.x + pill_pad_x + dot_r, cy), dot_r, status_fg, 12);
    dl->AddText(ImVec2(sp0.x + pill_pad_x + dot_r * 2.0f + 5.0f * s, cy - text_h * 0.5f), status_fg, status_text);
    x += status_w;

    if (hud.has_camera) {
        drawDivider(x);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kBrightCol, cam_text);
        x += cam_w;

        drawDivider(x);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kMutedCol, "SPD");
        x += speed_lbl_w + 5.0f * s;
        const ImU32 spd_col = speedAccentColor(hud.speed_multiplier);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), spd_col, speed_val);
        x += speed_val_w;
        if (hud.speed_step_count > 0u) {
            x += 6.0f * s;
            for (unsigned i = 0u; i < hud.speed_step_count; ++i) {
                const float px = x + static_cast<float>(i) * (pip_w + pip_gap);
                dl->AddRectFilled(ImVec2(px, cy - pip_h * 0.5f), ImVec2(px + pip_w, cy + pip_h * 0.5f),
                    i <= hud.speed_step ? spd_col : IM_COL32(255, 255, 255, 42), 1.5f * s);
            }
            x += pips_w;
        }

        drawDivider(x);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kMutedCol, "FOV");
        x += fov_lbl_w + 5.0f * s;
        drawDegreeText(x, fov_val, kBrightCol);
        x += fov_val_w + 7.0f * s;
        const float track_h = 4.0f * s;
        const float norm = std::clamp(hud.fov_norm, 0.0f, 1.0f);
        const ImVec2 t0(x, cy - track_h * 0.5f), t1(x + slider_w, cy + track_h * 0.5f);
        dl->AddRectFilled(t0, t1, IM_COL32(255, 255, 255, 38), track_h * 0.5f);
        if (norm > 0.0f) dl->AddRectFilled(t0, ImVec2(t0.x + slider_w * norm, t1.y), kGoldCol, track_h * 0.5f);
        dl->AddCircleFilled(ImVec2(t0.x + slider_w * norm, cy), 4.2f * s, kBrightCol, 16);
        dl->AddCircle(ImVec2(t0.x + slider_w * norm, cy), 4.2f * s, IM_COL32(10, 15, 25, 220), 16, border);
        x += slider_w;

        drawDivider(x);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kMutedCol, "ROLL");
        x += roll_lbl_w + 5.0f * s;
        drawDegreeText(x, roll_val, hud.roll_deg != 0 ? IM_COL32(114, 212, 255, 255) : kMutedCol);
        x += roll_val_w;
    }

    if (has_suit) {
        drawDivider(x);
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kMutedCol, "SUIT");
        x += suit_lbl_w + 5.0f * s;
        dl->AddText(ImVec2(x, cy - text_h * 0.5f), kBrightCol, hud.suit);
    }

    ImGui::End();
}

void drawCameraControlsDock(const RecompOverlayCameraHud &hud, float width, float height, float s)
{
    const unsigned count = std::min<unsigned>(hud.control_count, RECOMP_OVERLAY_CONTROLS);
    if (count == 0u) return;

    const float badge_h = ImGui::GetFontSize() + 5.0f * s;
    const float chip_gap = 12.0f * s, row_gap = 6.0f * s;
    const float dock_pad_x = 14.0f * s, dock_pad_y = 8.0f * s;
    const float max_row_w = std::max(240.0f * s, width * 0.94f - dock_pad_x * 2.0f);

    float chip_w[RECOMP_OVERLAY_CONTROLS];
    for (unsigned i = 0u; i < count; ++i) {
        chip_w[i] = measureControlChip(hud.controls[i], hud.input_style, s, badge_h);
    }

    struct DockLine {
        unsigned indices[RECOMP_OVERLAY_CONTROLS];
        unsigned count = 0u;
        float width = 0.0f;
    };
    DockLine lines[RECOMP_OVERLAY_CONTROLS];
    unsigned line_count = 0u;
    for (unsigned target_row = 0u; target_row < 2u; ++target_row) {
        DockLine cur;
        for (unsigned i = 0u; i < count; ++i) {
            if (hud.controls[i].row != target_row) continue;
            const float added = cur.count == 0u ? chip_w[i] : chip_gap + chip_w[i];
            if (cur.count > 0u && cur.width + added > max_row_w && line_count + 1u < RECOMP_OVERLAY_CONTROLS) {
                lines[line_count++] = cur;
                cur = DockLine{};
            }
            cur.width += cur.count == 0u ? chip_w[i] : chip_gap + chip_w[i];
            cur.indices[cur.count++] = i;
        }
        if (cur.count > 0u && line_count < RECOMP_OVERLAY_CONTROLS) lines[line_count++] = cur;
    }
    if (line_count == 0u) return;

    float widest = 0.0f;
    for (unsigned l = 0u; l < line_count; ++l) widest = std::max(widest, lines[l].width);
    const float dock_w = widest + dock_pad_x * 2.0f;
    const float dock_h = static_cast<float>(line_count) * badge_h +
        static_cast<float>(line_count - 1u) * row_gap + dock_pad_y * 2.0f;

    ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.975f), 0, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(dock_w + 4.0f * s, dock_h + 4.0f * s));
    ImGui::Begin("recomp-camera-controls", nullptr, kHudWindowFlags);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 box0 = drawGlassBox(dl, ImGui::GetWindowPos(), dock_w, dock_h, s, false);

    float y = box0.y + dock_pad_y;
    for (unsigned l = 0u; l < line_count; ++l) {
        float x = box0.x + (dock_w - lines[l].width) * 0.5f;
        for (unsigned k = 0u; k < lines[l].count; ++k) {
            const unsigned idx = lines[l].indices[k];
            drawControlChip(dl, ImVec2(x, y), badge_h, hud.controls[idx], hud.input_style, s);
            x += chip_w[idx] + chip_gap;
        }
        y += badge_h + row_gap;
    }

    ImGui::End();
}

/* The stock COS. tabs are about 54 x 18 at 480p. Draw the suit as geometry
   so the badge works with both Roboto and ImGui's fallback font. */
void drawSwimBadge(ImDrawList *dl, ImVec2 pos, float width, float s, bool selected, bool costumesOnly)
{
    const ImVec2 end(pos.x + width, pos.y + 18.f * s);
    const ImU32 fill = selected ? IM_COL32(5, 52, 111, 255) : IM_COL32(54, 59, 68, 255);
    const ImU32 rim = selected ? IM_COL32(134, 211, 255, 255) : IM_COL32(176, 184, 196, 255);
    dl->AddRectFilled(pos, end, fill, 3.f * s);
    dl->AddRectFilled(pos, ImVec2(end.x, pos.y + 8.f * s), IM_COL32(255, 255, 255, 37),
        3.f * s, ImDrawFlags_RoundCornersTop);
    dl->AddRect(pos, end, rim, 3.f * s, 0, s);

    const auto point = [&](float x, float y) { return ImVec2(pos.x + x * s, pos.y + y * s); };
    const ImVec2 suit[] = {
        point(4, 2), point(6, 2), point(7, 5), point(9, 6), point(11, 5), point(12, 2),
        point(14, 2), point(13, 6), point(12, 9), point(14, 12), point(11, 14),
        point(10, 16), point(8, 16), point(7, 14), point(4, 12), point(6, 9), point(5, 6),
    };
    if (!costumesOnly) dl->AddConcavePolyFilled(suit, IM_ARRAYSIZE(suit), selected ? kGoldCol : kBrightCol);
    ImFont *font = ImGui::GetFont();
    ImVec2 label;
    const char *const text = costumesOnly ? "ALL" : "SWIM";
    const float icon = costumesOnly ? 0.f : 14.f * s;
    const float size = recomp_overlay_hud_fit_font_size(font, 13.f * s, 0.7f, width - 6.f * s - icon, text, &label);
    dl->AddText(font, size, ImVec2(pos.x + (width + icon - label.x) * 0.5f,
        pos.y + (18.f * s - size) * 0.5f), kBrightCol, text);
}

/* Copies a tile's picture into its cell the first time it is ready. */
bool pictureReady(RecompOverlayImgui &state, unsigned cell, uint32_t picture)
{
    if (picture == 0u || state.upload_picture == nullptr) return false;
    if (state.picture_cells[cell] == picture) return true;
    static uint8_t pixels[RECOMP_OVERLAY_PICTURE_WIDTH * RECOMP_OVERLAY_PICTURE_HEIGHT * 4];
    if (!recomp_overlay_picture(picture, pixels)) return false;
    if (!state.upload_picture(state.upload_user, cell % RECOMP_OVERLAY_PICTURE_COLUMNS * RECOMP_OVERLAY_PICTURE_WIDTH,
            cell / RECOMP_OVERLAY_PICTURE_COLUMNS * RECOMP_OVERLAY_PICTURE_HEIGHT, pixels)) return false;
    state.picture_cells[cell] = picture;
    return true;
}

/* One costume: its picture (a plain figure until it is drawn) over its name. */
void drawSuitTile(ImDrawList *dl, RecompOverlayImgui &state, unsigned cell, const RecompOverlaySuitTile &tile,
    ImVec2 p0, ImVec2 p1, float s, bool selected, ImU32 background)
{
    dl->AddRectFilled(p0, p1, background, 3.f * s);
    const float width = p1.x - p0.x, height = p1.y - p0.y, middle = (p0.x + p1.x) * 0.5f;
    if (pictureReady(state, cell, tile.picture)) {
        const float w = std::min(width, height * RECOMP_OVERLAY_PICTURE_WIDTH / RECOMP_OVERLAY_PICTURE_HEIGHT);
        const float h = w * RECOMP_OVERLAY_PICTURE_HEIGHT / RECOMP_OVERLAY_PICTURE_WIDTH;
        const float u = static_cast<float>(cell % RECOMP_OVERLAY_PICTURE_COLUMNS) / RECOMP_OVERLAY_PICTURE_COLUMNS;
        const float cellHeight = static_cast<float>(RECOMP_OVERLAY_PICTURE_HEIGHT) / RECOMP_OVERLAY_PICTURES_HEIGHT;
        const float v = static_cast<float>(cell / RECOMP_OVERLAY_PICTURE_COLUMNS) * cellHeight;
        dl->AddImage(state.picture_texture, ImVec2(middle - w * 0.5f, p1.y - h), ImVec2(middle + w * 0.5f, p1.y),
            ImVec2(u, v), ImVec2(u + 1.f / RECOMP_OVERLAY_PICTURE_COLUMNS, v + cellHeight));
    } else {
        const ImU32 figure = IM_COL32(44, 62, 88, 255);
        dl->AddCircleFilled(ImVec2(middle, p0.y + height * 0.22f), height * 0.08f, figure);
        dl->AddRectFilled(ImVec2(middle - height * 0.11f, p0.y + height * 0.33f),
            ImVec2(middle + height * 0.11f, p0.y + height * 0.78f), figure, height * 0.06f);
    }
    ImFont *font = ImGui::GetFont();
    const float bar = 13.f * s, pad = 2.f * s;
    const ImVec4 text(p0.x + pad, p1.y - bar, p1.x - pad, p1.y);
    dl->AddRectFilled(ImVec2(p0.x, text.y), p1, selected ? IM_COL32(15, 83, 156, 255) : IM_COL32(12, 19, 31, 215),
        3.f * s, ImDrawFlags_RoundCornersBottom);
    ImVec2 label;
    const float size = recomp_overlay_hud_fit_font_size(font, 10.f * s, 0.7f, text.z - text.x, tile.label, &label);
    dl->AddText(font, size, ImVec2(std::max(text.x, middle - label.x * 0.5f), text.y + (bar - size) * 0.5f),
        selected ? kGoldCol : kBrightCol, tile.label, nullptr, 0.f, &text);
    if (selected) dl->AddRect(p0, p1, kGoldCol, 3.f * s, 0, 1.5f * s);
}

/* Match the game's 4:3 or centered 16:9 menu layer. The extra row sits
   directly below the ten visible stock rows, inside the portrait footer.
   When browsing, dock the pictures in the inactive side's portrait box so the
   active fighter stays unobstructed; if both sides have costume lists open,
   use a narrow semi-transparent left-margin drawer over the COS. tabs. */
void drawSuitSlots(RecompOverlayImgui &state, const RecompOverlayText &text, const RecompOverlayHudRect &picture)
{
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *font = ImGui::GetFont();
    const float aspect = picture.width() / picture.height() > 4.f / 3.f + 0.001f ? 16.f / 9.f : 4.f / 3.f;
    const float scale = std::min(picture.height(), picture.width() / aspect) / 480.f;
    const float sx = scale * aspect * 0.75f;
    const float cx = (picture.x0 + picture.x1) * 0.5f;
    const float cy = (picture.y0 + picture.y1) * 0.5f;
    for (unsigned side = 0; side < 2; ++side) {
        const auto &slot = text.suits[side];
        if (!slot.visible) continue;
        const float ownX = cx + (side ? 9.f : -279.f) * sx;
        const float oppX = cx + (side ? -279.f : 9.f) * sx;
        const float fullWidth = 270.f * sx;
        auto rowAt = [&](float rx, float rw, float y, float height, const char *label, ImU32 bg, ImU32 fg,
            float px, bool badge = false) {
            const float top = cy + (y - 240.f) * scale;
            dl->AddRectFilled(ImVec2(rx, top), ImVec2(rx + rw, top + height * scale), bg, 3.f * scale);
            const float badgeWidth = badge ? 54.f * sx : 0.f;
            if (badge) drawSwimBadge(dl, ImVec2(rx, top + (height - 18.f) * scale * 0.5f),
                badgeWidth, scale, slot.active, slot.costumes_only);
            const float maxTextWidth = rw - badgeWidth - 16.f * scale;
            if (maxTextWidth <= 0.f) return;
            const float size = recomp_overlay_hud_fit_font_size(font, px * scale, 0.55f,
                maxTextWidth, label);
            const float left = rx + badgeWidth + 8.f * scale;
            const ImVec4 clip(left, top, left + maxTextWidth, top + height * scale);
            dl->AddText(font, size, ImVec2(left, top + (height * scale - size) * 0.5f),
                fg, label, nullptr, 0.f, &clip);
        };
        const ImU32 selected = IM_COL32(15, 83, 156, 255);
        const ImU32 panel = IM_COL32(12, 19, 31, 245);
        if (slot.browsing) {
            const bool dockOpposite = slot.columns == RECOMP_SUIT_TILE_COLUMNS;
            const float listX = dockOpposite ? oppX : ownX;
            const float listW = dockOpposite ? fullWidth : 132.f * sx;
            const ImU32 listBg = dockOpposite ? panel : IM_COL32(12, 19, 31, 195);
            rowAt(listX, listW, 96, 24, slot.title, listBg, kGoldCol, 14, dockOpposite);
            rowAt(listX, listW, 120, 169, slot.tile_count ? "" : slot.current, listBg, kBrightCol, 14);
            const unsigned columns = dockOpposite ? RECOMP_SUIT_TILE_COLUMNS : RECOMP_SUIT_TILE_COLUMNS_NARROW;
            const float tileW = (listW - 4.f * sx) / static_cast<float>(columns);
            for (unsigned i = 0; i < slot.tile_count && i < RECOMP_SUIT_TILES; ++i) {
                const float x = listX + 2.f * sx + static_cast<float>(i % columns) * tileW;
                const float y = cy + (122.f + static_cast<float>(i / columns) * 83.f - 240.f) * scale;
                drawSuitTile(dl, state, side * RECOMP_SUIT_TILES + i, slot.tiles[i], ImVec2(x + sx, y + scale),
                    ImVec2(x + tileW - sx, y + 82.f * scale), scale, i == slot.highlight, IM_COL32(24, 34, 52, 255));
            }
            rowAt(listX, fullWidth, 289, 23, slot.hint, panel, kBrightCol, 12);
            if (dockOpposite) rowAt(ownX, fullWidth, 289, 23, slot.current, selected, kGoldCol, 14, true);
        } else {
            rowAt(ownX, fullWidth, 289, 23, slot.title, slot.active ? selected : panel,
                slot.active ? kGoldCol : kBrightCol, 14, true);
            if (slot.active) rowAt(ownX, fullWidth, 449, 22, slot.hint, panel, kBrightCol, 12);
        }
    }
}

void drawStageVariantIcon(ImDrawList *dl, ImVec2 center, float r, uint8_t icon)
{
    const float stroke = std::max(1.0f, r * 0.22f);
    switch (icon) {
    case RECOMP_STAGE_ICON_CLEAR: {
        const ImU32 col = IM_COL32(244, 232, 180, 255);
        dl->AddCircle(center, r * 0.46f, col, 16, stroke);
        for (int i = 0; i < 4; ++i) {
            const float ang = static_cast<float>(i) * 1.5707963f;
            const float c = std::cos(ang), sn = std::sin(ang);
            dl->AddLine(ImVec2(center.x + c * r * 0.66f, center.y + sn * r * 0.66f),
                ImVec2(center.x + c * r, center.y + sn * r), col, stroke);
        }
        break;
    }
    case RECOMP_STAGE_ICON_SNOW: {
        const ImU32 col = IM_COL32(142, 214, 255, 255);
        for (int i = 0; i < 3; ++i) {
            const float ang = static_cast<float>(i) * 1.0471976f;
            const float c = std::cos(ang) * r, sn = std::sin(ang) * r;
            dl->AddLine(ImVec2(center.x - c, center.y - sn), ImVec2(center.x + c, center.y + sn), col, stroke);
        }
        dl->AddCircleFilled(center, std::max(1.2f, r * 0.24f), kBrightCol, 12);
        break;
    }
    case RECOMP_STAGE_ICON_SNOWMAN:
    case RECOMP_STAGE_ICON_SNOW_SNOWMAN: {
        const ImVec2 base(center.x, center.y + r * 0.36f);
        const ImVec2 head(center.x, center.y - r * 0.34f);
        dl->AddCircleFilled(base, r * 0.50f, kBrightCol, 16);
        dl->AddCircleFilled(head, r * 0.34f, kBrightCol, 16);
        const float eye_r = std::max(0.8f, r * 0.09f);
        dl->AddCircleFilled(ImVec2(head.x - r * 0.12f, head.y - r * 0.04f), eye_r, IM_COL32(16, 22, 34, 255), 8);
        dl->AddCircleFilled(ImVec2(head.x + r * 0.12f, head.y - r * 0.04f), eye_r, IM_COL32(16, 22, 34, 255), 8);
        if (icon == RECOMP_STAGE_ICON_SNOW_SNOWMAN) {
            const ImU32 flake = IM_COL32(142, 214, 255, 255);
            const float dot_r = std::max(1.0f, r * 0.17f);
            dl->AddCircleFilled(ImVec2(center.x - r * 0.80f, center.y - r * 0.62f), dot_r, flake, 10);
            dl->AddCircleFilled(ImVec2(center.x + r * 0.80f, center.y - r * 0.56f), dot_r, flake, 10);
            dl->AddCircleFilled(ImVec2(center.x + r * 0.84f, center.y + r * 0.18f), dot_r, flake, 10);
        }
        break;
    }
    case RECOMP_STAGE_ICON_DAY: {
        dl->AddCircleFilled(center, r * 0.44f, kGoldCol, 16);
        for (int i = 0; i < 8; ++i) {
            const float ang = static_cast<float>(i) * 0.78539816f;
            const float c = std::cos(ang), sn = std::sin(ang);
            dl->AddLine(ImVec2(center.x + c * r * 0.64f, center.y + sn * r * 0.64f),
                ImVec2(center.x + c * r, center.y + sn * r), kGoldCol, stroke);
        }
        break;
    }
    case RECOMP_STAGE_ICON_NIGHT: {
        dl->AddCircleFilled(center, r * 0.72f, IM_COL32(174, 212, 255, 255), 18);
        dl->AddCircleFilled(ImVec2(center.x + r * 0.34f, center.y - r * 0.22f), r * 0.60f, kBgCol, 18);
        dl->AddCircleFilled(ImVec2(center.x + r * 0.58f, center.y - r * 0.58f),
            std::max(1.0f, r * 0.15f), kGoldCol, 10);
        break;
    }
    case RECOMP_STAGE_ICON_FIRE: {
        const ImVec2 outer[4] = {
            ImVec2(center.x, center.y - r),
            ImVec2(center.x + r * 0.72f, center.y + r * 0.22f),
            ImVec2(center.x, center.y + r * 0.92f),
            ImVec2(center.x - r * 0.72f, center.y + r * 0.22f),
        };
        const ImVec2 inner[4] = {
            ImVec2(center.x, center.y - r * 0.38f),
            ImVec2(center.x + r * 0.36f, center.y + r * 0.32f),
            ImVec2(center.x, center.y + r * 0.72f),
            ImVec2(center.x - r * 0.36f, center.y + r * 0.32f),
        };
        dl->AddConvexPolyFilled(outer, 4, IM_COL32(255, 118, 56, 255));
        dl->AddConvexPolyFilled(inner, 4, kGoldCol);
        break;
    }
    case RECOMP_STAGE_ICON_CALM: {
        const ImU32 col = IM_COL32(150, 224, 238, 255);
        dl->AddLine(ImVec2(center.x - r * 0.85f, center.y - r * 0.42f),
            ImVec2(center.x + r * 0.85f, center.y - r * 0.42f), col, stroke);
        dl->AddLine(ImVec2(center.x - r * 0.65f, center.y),
            ImVec2(center.x + r * 0.65f, center.y), col, stroke);
        dl->AddLine(ImVec2(center.x - r * 0.45f, center.y + r * 0.42f),
            ImVec2(center.x + r * 0.45f, center.y + r * 0.42f), col, stroke);
        break;
    }
    case RECOMP_STAGE_ICON_VARIANT:
    default: {
        const ImVec2 outer[4] = {
            ImVec2(center.x, center.y - r * 0.88f),
            ImVec2(center.x + r * 0.88f, center.y),
            ImVec2(center.x, center.y + r * 0.88f),
            ImVec2(center.x - r * 0.88f, center.y),
        };
        const ImVec2 inner[4] = {
            ImVec2(center.x, center.y - r * 0.42f),
            ImVec2(center.x + r * 0.42f, center.y),
            ImVec2(center.x, center.y + r * 0.42f),
            ImVec2(center.x - r * 0.42f, center.y),
        };
        dl->AddPolyline(outer, 4, IM_COL32(214, 224, 240, 220), ImDrawFlags_Closed, stroke);
        dl->AddConvexPolyFilled(inner, 4, kGoldCol);
        break;
    }
    }
}

void drawStageVariantPill(ImDrawList *dl, const RecompOverlayImgui &state,
    const RecompOverlayStageVariant &sv, const RecompOverlayHudLayout &layout)
{
    if (!sv.visible || !layout.hud.valid || sv.count < 2u) return;
    ImFont *font = state.font_body != nullptr ? state.font_body : ImGui::GetFont();
    if (font == nullptr) return;

    const unsigned count = std::min<unsigned>(sv.count, RECOMP_OVERLAY_STAGE_MAX_STEPS);
    const unsigned index = std::min<unsigned>(sv.index, count - 1u);
    const bool show_prompt = !sv.confirming && sv.key_up[0] != '\0';
    const bool has_key2 = show_prompt && sv.key_down[0] != '\0';
    const bool is_keyboard = sv.input_style == RECOMP_OVERLAY_INPUT_KEYBOARD;

    char step_text[16];
    std::snprintf(step_text, sizeof step_text, "%u/%u", index + 1u, count);

    const float base_s = layout.hud.height() / kReferenceHeight;
    const float max_pill_w = std::max(40.0f, layout.hud.width() - 16.0f * base_s);

    auto measure = [&](float s, float &text_sz, float &badge_sz, float &badge_h,
        float &label_w, float &step_w, float &k1_w, float &k2_w, float &slash_w, float &prompt_lbl_w) -> float {
        text_sz = std::clamp(13.0f * s, 8.5f, 44.0f);
        badge_sz = std::clamp(11.0f * s, 7.5f, 38.0f);
        badge_h = badge_sz + 5.0f * s;
        const float pad_x = 11.0f * s;
        const float icon_w = 14.0f * s;
        const float gap = 8.0f * s;
        const float pip_w = 5.0f * s;
        const float pip_gap = 3.0f * s;
        const float pips_w = static_cast<float>(count) * pip_w + static_cast<float>(count - 1u) * pip_gap;
        label_w = font->CalcTextSizeA(text_sz, FLT_MAX, 0.0f, sv.label).x;
        step_w = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, step_text).x;
        float w = pad_x * 2.0f + icon_w + 7.0f * s + label_w + gap + pips_w + 6.0f * s + step_w;
        k1_w = k2_w = slash_w = prompt_lbl_w = 0.0f;
        if (show_prompt) {
            const float bpad = (is_keyboard ? 5.0f : 6.0f) * s;
            k1_w = std::max(badge_h, font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, sv.key_up).x + bpad * 2.0f);
            if (has_key2) {
                slash_w = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, "/").x;
                k2_w = std::max(badge_h, font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, sv.key_down).x + bpad * 2.0f);
            }
            prompt_lbl_w = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, "Variant").x;
            w += gap * 2.0f + k1_w + (has_key2 ? 5.0f * s + slash_w + k2_w : 0.0f) + 6.0f * s + prompt_lbl_w;
        }
        return w;
    };

    float text_sz = 0.0f, badge_sz = 0.0f, badge_h = 0.0f;
    float label_w = 0.0f, step_w = 0.0f, k1_w = 0.0f, k2_w = 0.0f, slash_w = 0.0f, prompt_lbl_w = 0.0f;
    float s = base_s;
    float pill_w = measure(s, text_sz, badge_sz, badge_h, label_w, step_w, k1_w, k2_w, slash_w, prompt_lbl_w);
    if (pill_w > max_pill_w) {
        s = std::max(0.45f, s * (max_pill_w / pill_w));
        pill_w = measure(s, text_sz, badge_sz, badge_h, label_w, step_w, k1_w, k2_w, slash_w, prompt_lbl_w);
    }

    const float pad_x = 11.0f * s;
    const float pad_y = 6.0f * s;
    const float gap = 8.0f * s;
    const float pill_h = std::max(text_sz, badge_h) + pad_y * 2.0f;
    const float cx = (layout.hud.x0 + layout.hud.x1) * 0.5f;
    const float x0 = std::floor(std::clamp(cx - pill_w * 0.5f, layout.hud.x0 + 2.0f,
        std::max(layout.hud.x0 + 2.0f, layout.hud.x1 - pill_w - 2.0f)));
    const float target_y = layout.hud.y0 + layout.hud.height() * (82.0f / kReferenceHeight);
    const float y0 = std::floor(std::clamp(target_y, layout.hud.y0 + 2.0f,
        std::max(layout.hud.y0 + 2.0f, layout.hud.y1 - pill_h - 2.0f)));
    const float x1 = x0 + pill_w;
    const float y1 = y0 + pill_h;
    const float cy = (y0 + y1) * 0.5f;
    const float rounding = 7.0f * s;
    const float border = std::max(1.0f, 1.0f * s);

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), kBgCol, rounding);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), kRimCol, rounding, 0, border);
    dl->AddLine(ImVec2(x0 + rounding, y0 + 1.0f), ImVec2(x1 - rounding, y0 + 1.0f),
        IM_COL32(252, 208, 92, 145), std::max(1.2f, 1.4f * s));

    float x = x0 + pad_x;
    const float icon_w = 14.0f * s;
    drawStageVariantIcon(dl, ImVec2(x + icon_w * 0.5f, cy), icon_w * 0.44f, sv.icon);
    x += icon_w + 7.0f * s;

    const ImVec2 label_sz = font->CalcTextSizeA(text_sz, FLT_MAX, 0.0f, sv.label);
    recomp_overlay_hud_draw_shadow_text(dl, font, text_sz, ImVec2(x, cy - label_sz.y * 0.5f),
        kBrightCol, sv.label, s);
    x += label_w + gap;

    const float pip_w = 5.0f * s;
    const float pip_h = 5.0f * s;
    const float pip_gap = 3.0f * s;
    for (unsigned i = 0u; i < count; ++i) {
        const ImVec2 p0(x, cy - pip_h * 0.5f);
        const ImVec2 p1(x + pip_w, cy + pip_h * 0.5f);
        if (i == index) {
            dl->AddRectFilled(p0, p1, kGoldCol, 1.5f * s);
        } else {
            dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 52), 1.5f * s);
            dl->AddRect(p0, p1, IM_COL32(255, 255, 255, 110), 1.5f * s, 0, std::max(0.8f, 0.8f * s));
        }
        x += pip_w + (i + 1u < count ? pip_gap : 0.0f);
    }
    x += 6.0f * s;

    const ImVec2 step_sz = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, step_text);
    dl->AddText(font, badge_sz, ImVec2(x, cy - step_sz.y * 0.5f), kMutedCol, step_text);
    x += step_w;

    if (show_prompt) {
        x += gap;
        dl->AddLine(ImVec2(x, y0 + 6.0f * s), ImVec2(x, y1 - 6.0f * s), kDivCol, border);
        x += gap;

        auto drawKeyBadge = [&](float bx, float bw, const char *key) {
            const ImVec2 b0(bx, cy - badge_h * 0.5f);
            const ImVec2 b1(bx + bw, cy + badge_h * 0.5f);
            const float br = is_keyboard ? 3.5f * s : badge_h * 0.42f;
            if (is_keyboard) {
                dl->AddRectFilled(ImVec2(b0.x, b0.y + 1.4f * s), ImVec2(b1.x, b1.y + 1.4f * s),
                    IM_COL32(18, 22, 32, 245), br);
            }
            dl->AddRectFilled(b0, b1,
                is_keyboard ? IM_COL32(48, 56, 72, 242) : IM_COL32(40, 48, 66, 238), br);
            dl->AddRect(b0, b1,
                is_keyboard ? IM_COL32(205, 220, 245, 115) : IM_COL32(178, 194, 222, 118), br, 0, border);
            const ImVec2 ks = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, key);
            dl->AddText(font, badge_sz, ImVec2(bx + (bw - ks.x) * 0.5f, cy - ks.y * 0.5f), kBrightCol, key);
        };

        drawKeyBadge(x, k1_w, sv.key_up);
        x += k1_w;
        if (has_key2) {
            x += 2.5f * s;
            const ImVec2 ss = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, "/");
            dl->AddText(font, badge_sz, ImVec2(x, cy - ss.y * 0.5f), IM_COL32(150, 166, 192, 220), "/");
            x += slash_w + 2.5f * s;
            drawKeyBadge(x, k2_w, sv.key_down);
            x += k2_w;
        }
        x += 6.0f * s;
        const ImVec2 ps = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, "Variant");
        dl->AddText(font, badge_sz, ImVec2(x, cy - ps.y * 0.5f), IM_COL32(214, 224, 240, 245), "Variant");
    }
}

void drawSparringRecordPill(ImDrawList *dl, const RecompOverlayImgui &state,
    const RecompOverlaySparringRecord &record, const RecompOverlayHudLayout &layout)
{
    if (!record.visible || !layout.hud.valid) return;
    ImFont *font = state.font_body != nullptr ? state.font_body : ImGui::GetFont();
    if (font == nullptr) return;
    const float s = layout.hud.height() / kReferenceHeight;
    const float text_sz = std::clamp(13.0f * s, 8.5f, 44.0f);
    const float pad_x = 11.0f, pad_y = 5.0f;
    const float w = font->CalcTextSizeA(text_sz, FLT_MAX, 0.0f, record.label).x + pad_x * 2.0f * s;
    if (w > layout.hud.width() - 4.0f) return;
    /* Under Sparring's info bar, or under the Frame Meter that docks there. */
    const float y = layout.meter.valid ? layout.meter.y1 + 6.0f * s
                                       : layout.hud.y0 + layout.hud.height() * (80.0f / 480.0f);
    const ImU32 col = record.state == RECOMP_OVERLAY_SPARRING_RECORDING ? IM_COL32(255, 96, 96, 255)
        : record.state == RECOMP_OVERLAY_SPARRING_PLAYING ? IM_COL32(120, 230, 140, 255)
        : IM_COL32(235, 242, 250, 255);
    recomp_overlay_hud_draw_pill(dl, font, text_sz,
        ImVec2(std::floor((layout.hud.x0 + layout.hud.x1 - w) * 0.5f), std::floor(y)),
        record.label, s, kBgCol, col, col, pad_x, pad_y, 7.0f);
}

void drawRandomHintPill(ImDrawList *dl, const RecompOverlayImgui &state,
    const RecompOverlayRandomHint &rh, const RecompOverlayHudLayout &layout)
{
    if (!rh.visible || !layout.hud.valid || rh.key[0] == '\0') return;
    ImFont *font = state.font_body != nullptr ? state.font_body : ImGui::GetFont();
    if (font == nullptr) return;

    const bool is_keyboard = rh.input_style == RECOMP_OVERLAY_INPUT_KEYBOARD;
    const float s = layout.hud.height() / kReferenceHeight;
    const float text_sz = std::clamp(13.0f * s, 8.5f, 44.0f);
    const float badge_sz = std::clamp(11.0f * s, 7.5f, 38.0f);
    const float badge_h = badge_sz + 5.0f * s;
    const float pad_x = 11.0f * s;
    const float pad_y = 6.0f * s;
    const float bpad = (is_keyboard ? 5.0f : 6.0f) * s;
    const float key_w = std::max(badge_h, font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, rh.key).x + bpad * 2.0f);
    const float lbl_w = font->CalcTextSizeA(text_sz, FLT_MAX, 0.0f, "Random").x;
    const float pill_w = pad_x * 2.0f + key_w + 7.0f * s + lbl_w;
    if (pill_w > layout.hud.width() - 4.0f) return;
    const float pill_h = std::max(text_sz, badge_h) + pad_y * 2.0f;
    const float cx = (layout.hud.x0 + layout.hud.x1) * 0.5f;
    const float x0 = std::floor(std::clamp(cx - pill_w * 0.5f, layout.hud.x0 + 2.0f,
        std::max(layout.hud.x0 + 2.0f, layout.hud.x1 - pill_w - 2.0f)));
    const float target_y = layout.hud.y0 + layout.hud.height() * (82.0f / kReferenceHeight);
    const float y0 = std::floor(std::clamp(target_y, layout.hud.y0 + 2.0f,
        std::max(layout.hud.y0 + 2.0f, layout.hud.y1 - pill_h - 2.0f)));
    const float x1 = x0 + pill_w;
    const float y1 = y0 + pill_h;
    const float cy = (y0 + y1) * 0.5f;
    const float rounding = 7.0f * s;
    const float border = std::max(1.0f, 1.0f * s);

    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), kBgCol, rounding);
    dl->AddRect(ImVec2(x0, y0), ImVec2(x1, y1), kRimCol, rounding, 0, border);
    dl->AddLine(ImVec2(x0 + rounding, y0 + 1.0f), ImVec2(x1 - rounding, y0 + 1.0f),
        IM_COL32(252, 208, 92, 145), std::max(1.2f, 1.4f * s));

    const float bx = x0 + pad_x;
    const ImVec2 b0(bx, cy - badge_h * 0.5f);
    const ImVec2 b1(bx + key_w, cy + badge_h * 0.5f);
    const float br = is_keyboard ? 3.5f * s : badge_h * 0.42f;
    if (is_keyboard) {
        dl->AddRectFilled(ImVec2(b0.x, b0.y + 1.4f * s), ImVec2(b1.x, b1.y + 1.4f * s),
            IM_COL32(18, 22, 32, 245), br);
    }
    dl->AddRectFilled(b0, b1,
        is_keyboard ? IM_COL32(48, 56, 72, 242) : IM_COL32(40, 48, 66, 238), br);
    dl->AddRect(b0, b1,
        is_keyboard ? IM_COL32(205, 220, 245, 115) : IM_COL32(178, 194, 222, 118), br, 0, border);
    const ImVec2 ks = font->CalcTextSizeA(badge_sz, FLT_MAX, 0.0f, rh.key);
    dl->AddText(font, badge_sz, ImVec2(bx + (key_w - ks.x) * 0.5f, cy - ks.y * 0.5f), kBrightCol, rh.key);

    const ImVec2 ls = font->CalcTextSizeA(text_sz, FLT_MAX, 0.0f, "Random");
    recomp_overlay_hud_draw_shadow_text(dl, font, text_sz,
        ImVec2(bx + key_w + 7.0f * s, cy - ls.y * 0.5f), kBrightCol, "Random", s);
}

/* The netplay notice: the netplay card's glass and type, centered over the frozen frame. */
void drawNotice(ImDrawList *dl, const RecompOverlayImgui &state, const RecompOverlayNotice &notice,
    const RecompOverlayHudLayout &layout)
{
    if (!notice.visible || !layout.hud.valid) return;
    const float s = std::min(layout.hud.height() / kReferenceHeight, layout.hud.width() / 440.0f);
    const float w = 400.0f * s, h = 92.0f * s;
    const float cx = (layout.hud.x0 + layout.hud.x1) * 0.5f;
    const float x0 = std::floor(cx - w * 0.5f);
    const float y0 = std::floor((layout.hud.y0 + layout.hud.y1 - h) * 0.5f);
    const ImVec2 end(x0 + w, y0 + h);
    dl->AddRectFilled(ImVec2(x0, y0), end, IM_COL32(17, 21, 28, 236), 3.0f * s);
    dl->AddRect(ImVec2(x0, y0), end, IM_COL32(220, 232, 246, 62), 3.0f * s, 0, std::max(1.0f, 1.1f * s));
    dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + 3.0f * s), IM_COL32(216, 40, 60, 255));
    const auto line = [&](ImFont *font, float size, float mid_y, ImU32 col, const char *text) {
        ImVec2 extent{};
        const float fit = recomp_overlay_hud_fit_font_size(font, size, 0.5f, w - 24.0f * s, text, &extent);
        recomp_overlay_hud_draw_shadow_text(dl, font, fit,
            ImVec2(cx - extent.x * 0.5f, y0 + mid_y * s - extent.y * 0.5f), col, text, s);
    };
    line(state.font_header, 24.0f * s, 35.0f, kBrightCol, notice.title);
    line(state.font_body, 15.0f * s, 65.0f, kMutedCol, notice.detail);
}

/* A toast at the picture's right edge, below the life bars and above the bottom panels. */
void drawToast(ImDrawList *dl, const RecompOverlayImgui &state, const RecompOverlayToast &toast,
    const RecompOverlayHudLayout &layout)
{
    if (!toast.visible || !layout.hud.valid) return;
    const float s = layout.hud.height() / kReferenceHeight;
    const float size = std::clamp(12.0f * s, 8.5f, 44.0f);
    const auto faded = [&](ImU32 col) {
        const auto alpha = static_cast<ImU32>(static_cast<float>(col >> IM_COL32_A_SHIFT) * toast.alpha);
        return (col & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    };
    const ImVec2 text = state.font_body->CalcTextSizeA(size, FLT_MAX, 0.0f, toast.text);
    const ImVec2 pos(std::floor(layout.hud.x1 - 16.0f * s - text.x - 20.0f * s),
        std::floor(layout.hud.y0 + 108.0f * s));
    recomp_overlay_hud_draw_pill(dl, state.font_body, size, pos, toast.text, s,
        faded(kBgCol), faded(kRimCol), faded(kBrightCol), 10.0f, 5.0f, 7.0f);
}

/* A one-line notice under the life bars, shrunk to fit a narrow picture. */
void drawNoticePill(ImDrawList *dl, const RecompOverlayImgui &state,
    const RecompOverlayHudNotice &notice, const RecompOverlayHudLayout &layout)
{
    if (!notice.visible || !layout.hud.valid) return;
    const float s = layout.hud.height() / kReferenceHeight;
    const float pad_x = 11.0f * s, pad_y = 6.0f * s;
    ImVec2 size;
    const float text_sz = recomp_overlay_hud_fit_font_size(state.font_body, std::clamp(13.0f * s, 8.5f, 44.0f), 0.3f,
        layout.hud.width() - pad_x * 2.0f - 4.0f, notice.text, &size);
    const ImVec2 p0(std::floor((layout.hud.x0 + layout.hud.x1 - size.x) * 0.5f - pad_x),
        std::floor(layout.hud.y0 + layout.hud.height() * (82.0f / kReferenceHeight)));
    const ImVec2 p1(p0.x + size.x + pad_x * 2.0f, p0.y + size.y + pad_y * 2.0f);
    dl->AddRectFilled(p0, p1, kBgCol, 7.0f * s);
    dl->AddRect(p0, p1, kGoldCol, 7.0f * s, 0, std::max(1.0f, s));
    recomp_overlay_hud_draw_shadow_text(dl, state.font_body, text_sz, ImVec2(p0.x + pad_x, p0.y + pad_y),
        kBrightCol, notice.text, s);
}

/* Generic text overlay (e.g. the quit prompt) or the dedicated camera HUD. */
void buildTextPanel(const RecompOverlayText &text, float width, float height)
{
    if (text.camera.active) {
        const float s = ImGui::GetFontSize() / kFontPixels;
        drawCameraTelemetryBar(text.camera, width, height, s);
        drawCameraControlsDock(text.camera, width, height, s);
        return;
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (text.title[0] != '\0' || text.count != 0u) {
        ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.17f), 0, ImVec2(0.5f, 0.0f));
        const float fixed = ImGui::CalcTextSize("P1  307 / 307  Carnation (skirt)  ").x +
            ImGui::GetStyle().WindowPadding.x * 2.0f;
        ImGui::SetNextWindowSizeConstraints(ImVec2(fixed, 0.0f), ImVec2(fixed, height));
        ImGui::Begin("recomp-overlay-panel", nullptr, flags);
        if (text.title[0] != '\0') ImGui::TextColored(ImVec4(1.0f, 0.86f, 0.35f, 1.0f), "%s", text.title);
        for (unsigned i = 0u; i < text.count; ++i) ImGui::TextUnformatted(text.line[i]);
        ImGui::End();
    }
    if (text.hint[0] == '\0') return;
    ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.97f), 0, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(width * 0.96f, height));
    ImGui::Begin("recomp-overlay-hint", nullptr, flags);
    ImGui::PushTextWrapPos(width * 0.94f);
    ImGui::TextUnformatted(text.hint);
    ImGui::PopTextWrapPos();
    ImGui::End();
}

/* Chat text; Float has no panel behind it, so it gets a drop shadow laid out
   with ImGui's own wrap width (wrap_x is window-local, as PushTextWrapPos). */
void chatText(const ImVec4 &col, const char *text, float wrap_x, bool shadow)
{
    if (shadow) {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float off = std::max(1.0f, 1.2f * ImGui::GetFontSize() / kFontPixels);
        ImGui::GetWindowDrawList()->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
            ImVec2(pos.x + off, pos.y + off), ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, col.w * 0.8f)),
            text, nullptr, std::max(ImGui::GetWindowPos().x + wrap_x - pos.x, 1.0f));
    }
    ImGui::TextColored(col, "%s", text);
}

/* Twitch-style chat feed, bottom-left (Left) or across the bottom (Stretch with a
   panel, Float without), auto-fading after RECOMP_LIVE_CHAT_HOLD_MS..FADE_MS
   unless the input box is open. */
void buildChatPanel(float width, float height, float display_aspect)
{
    RecompLiveChatSnapshot snap;
    const uint64_t now_ms = recomp_host_monotonic_ms_u64();
    if (!recomp_live_chat_snapshot(&snap, now_ms)) return;
    const bool floating = snap.placement == RECOMP_LIVE_CHAT_FLOAT;

    static const ImVec4 kPalette[] = {
        {0.40f, 0.85f, 1.00f, 1.0f}, {1.00f, 0.50f, 0.50f, 1.0f},
        {0.45f, 0.95f, 0.65f, 1.0f}, {1.00f, 0.85f, 0.35f, 1.0f},
        {0.78f, 0.60f, 1.00f, 1.0f}, {1.00f, 0.68f, 0.42f, 1.0f},
        {0.55f, 0.78f, 1.00f, 1.0f}, {0.72f, 0.95f, 0.42f, 1.0f},
        {1.00f, 0.58f, 0.84f, 1.0f}, {0.42f, 0.92f, 0.88f, 1.0f},
    };
    const float panel_w = snap.placement == RECOMP_LIVE_CHAT_LEFT ? std::clamp(width * 0.34f, 260.0f, 540.0f)
        : width * 0.96f;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
        (floating ? ImGuiWindowFlags_NoBackground : 0);

    float bottom = height * 0.93f;
    if (snap.watching_tv) {
        /* Keep clear of the watching bar at y=412 even when the game is letterboxed. */
        const auto picture = recomp_overlay_hud_compute_layout(
            width, height, display_aspect, false, false, false, false).picture;
        bottom = picture.y0 + picture.height() * (404.0f / kReferenceHeight);
    }
    ImGui::SetNextWindowPos(ImVec2(width * 0.02f, bottom), 0, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(panel_w, 0.0f), ImVec2(panel_w, height * 0.48f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.03f, 0.04f, 0.07f, snap.typing ? 0.82f : 0.58f));
    ImGui::Begin("recomp-live-chat", nullptr, flags);
    const float wrap_w = panel_w - ImGui::GetStyle().WindowPadding.x * 2.0f;

    const uint32_t max_visible = snap.typing ? 10u : 7u;
    const uint32_t first = snap.count > max_visible ? snap.count - max_visible : 0u;
    if (snap.count > 0u) {
        const ImGuiChildFlags child_flags = ImGuiChildFlags_AutoResizeY;
        const ImGuiWindowFlags child_win = ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav;
        ImGui::SetNextWindowSizeConstraints(ImVec2(wrap_w, 0.0f), ImVec2(wrap_w, height * 0.34f));
        ImGui::BeginChild("recomp-live-chat-log", ImVec2(wrap_w, 0.0f), child_flags, child_win);
        ImGui::PushTextWrapPos(wrap_w);
        for (uint32_t i = first; i < snap.count; ++i) {
            const RecompLiveChatMessage &msg = snap.messages[i];
            float alpha = 1.0f;
            if (!snap.typing && now_ms > msg.time_ms + RECOMP_LIVE_CHAT_HOLD_MS) {
                const uint64_t fade = now_ms - (msg.time_ms + RECOMP_LIVE_CHAT_HOLD_MS);
                const uint64_t span = RECOMP_LIVE_CHAT_FADE_MS - RECOMP_LIVE_CHAT_HOLD_MS;
                alpha = fade >= span ? 0.0f : 1.0f - static_cast<float>(fade) / static_cast<float>(span);
            }
            if (alpha <= 0.01f) continue;
            if (msg.xuid == 0u) {
                chatText(ImVec4(1.0f, 0.45f, 0.40f, alpha), msg.text, wrap_w, floating);
            } else {
                const ImVec4 base = kPalette[static_cast<size_t>((msg.xuid ^ (msg.xuid >> 17)) %
                    (sizeof kPalette / sizeof kPalette[0]))];
                char tag[RECOMP_LIVE_CHAT_TAG_MAX + 1];
                std::snprintf(tag, sizeof tag, "%s:", msg.gamertag);
                chatText(ImVec4(base.x, base.y, base.z, alpha), tag, wrap_w, floating);
                ImGui::SameLine(0.0f, 5.0f);
                chatText(ImVec4(0.95f, 0.96f, 0.98f, alpha), msg.text, wrap_w, floating);
            }
        }
        ImGui::SetScrollHereY(1.0f);
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    }

    ImGui::PushTextWrapPos(wrap_w);
    if (snap.typing) {
        if (snap.count > 0u) ImGui::Separator();
        const bool blink = ((now_ms / 500u) & 1u) == 0u;
        char line[RECOMP_LIVE_CHAT_TEXT_MAX + 4];
        std::snprintf(line, sizeof line, "> %s%s", snap.draft, blink ? "_" : " ");
        chatText(ImVec4(0.95f, 0.96f, 0.98f, 1.0f), line, wrap_w, floating);
        chatText(ImVec4(0.60f, 0.66f, 0.74f, 0.9f), "Enter send   Esc cancel   F8 hide   /mute NAME", wrap_w, floating);
    }

    ImGui::PopTextWrapPos();
    ImGui::End();
    ImGui::PopStyleColor();
}

/* The host notice, centered below the life bars. */
void buildNotice(float width, float height)
{
    char text[RECOMP_HOST_NOTICE_TEXT];
    float alpha = 0.0f;
    if (!recomp_host_notice_current(text, sizeof text, &alpha, recomp_host_monotonic_ms_u64())) return;
    const float wrap_w = std::min(ImGui::CalcTextSize(text).x, width * 0.6f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::SetNextWindowPos(ImVec2(width * 0.5f, height * 0.18f), 0, ImVec2(0.5f, 0.0f));
    ImGui::Begin("recomp-host-notice", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_w + 1.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::End();
    ImGui::PopStyleVar();
}

}  // namespace

bool recomp_overlay_imgui_has_content(const RecompOverlayText *text)
{
    RecompOverlayMessages messages;
    return recomp_overlay_hud_take_messages(&messages) || (text != nullptr && !recomp_overlay_empty(text)) ||
        recomp_overlay_hud_any_visible() ||
        recomp_overlay_stage_select_visible() ||
        recomp_live_chat_should_draw(recomp_host_monotonic_ms_u64()) ||
        recomp_host_notice_current(nullptr, 0u, nullptr, recomp_host_monotonic_ms_u64());
}

bool recomp_overlay_imgui_start(RecompOverlayImgui &state, uint32_t height,
    bool (*init_backend)(void *), void *user)
{
    if (state.ready) return true;
    if (state.failed) return false;
    IMGUI_CHECKVERSION();
    state.context = ImGui::CreateContext();
    if (state.context == nullptr) {
        std::fprintf(stderr, "[overlay] ImGui context creation failed\n");
        state.failed = true;
        return false;
    }
    ImGui::SetCurrentContext(state.context);
    applyStyle(state, static_cast<float>(height));
    if (init_backend == nullptr || !init_backend(user)) {
        ImGui::DestroyContext(state.context);
        state.context = nullptr;
        state.font_panel = state.font_body = state.font_header = state.font_small = nullptr;
        state.failed = true;
        return false;
    }
    state.styled_height = height;
    state.ready = true;
    state.last_ms = recomp_host_monotonic_ms();
    return true;
}

ImDrawData *recomp_overlay_imgui_render(RecompOverlayImgui &state, uint32_t width, uint32_t height,
    float display_aspect, const RecompOverlayText *text,
    void (*invalidate_fonts)(void *), void (*new_frame)(void *), void *user)
{
    if (!state.ready) return nullptr;
    ImGui::SetCurrentContext(state.context);

    const uint32_t delta = height > state.styled_height
        ? height - state.styled_height : state.styled_height - height;
    if (delta >= kRestyleThreshold) {
        state.styled_height = height;
        ImGui::GetStyle() = ImGuiStyle();
        ImGui::GetIO().Fonts->Clear();
        applyStyle(state, static_cast<float>(height));
        if (invalidate_fonts != nullptr) invalidate_fonts(user);
    }

    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    const double now = recomp_host_monotonic_ms();
    io.DeltaTime = now > state.last_ms ? static_cast<float>((now - state.last_ms) / 1000.0) : 1.0f / 60.0f;
    state.last_ms = now;

    if (new_frame != nullptr) new_frame(user);
    ImGui::NewFrame();
    const bool has_modal_text = text != nullptr && !recomp_overlay_empty(text);
    RecompOverlayStageSelect stage_sel{};
    if (!has_modal_text && recomp_overlay_stage_select_take(&stage_sel)) {
        const RecompOverlayHudLayout stage_layout = recomp_overlay_hud_compute_layout(
            io.DisplaySize.x, io.DisplaySize.y, display_aspect, false, false, false, false);
        ImDrawList *dl = ImGui::GetBackgroundDrawList();
        recomp_overlay_stage_select_draw(dl, state, stage_sel, stage_layout,
            static_cast<ImTextureID>(state.stage_atlas), io.DeltaTime);
    }
    RecompOverlayHudSnapshot hud{};
    /* Atomically read both fight HUDs under one lock; suppress while hidden or modal text is up. */
    if (!has_modal_text && recomp_overlay_hud_take_all(&hud)) {
        const RecompOverlayHudLayout layout = recomp_overlay_hud_compute_layout(
            io.DisplaySize.x, io.DisplaySize.y, display_aspect,
            hud.frame_data.visible, hud.frame_data.online,
            !hud.frame_data.online && hud.frame_data.meter.visible && hud.frame_data.meter.length > 0u,
            hud.netplay.visible);
        ImDrawList *dl = ImGui::GetForegroundDrawList();
        recomp_overlay_hud_draw_frame_data(dl, state, hud.frame_data, layout);
        recomp_overlay_hud_draw_netplay(dl, state, hud.netplay, layout);
        recomp_overlay_hud_draw_desync_banner(dl, state, hud.netplay.banner, layout);
        drawStageVariantPill(dl, state, hud.stage_variant, layout);
        drawRandomHintPill(dl, state, hud.random_hint, layout);
        drawSparringRecordPill(dl, state, hud.sparring_record, layout);
        drawNoticePill(dl, state, hud.notice, layout);
    }

    if (has_modal_text && width && height && (text->suits[0].visible || text->suits[1].visible)) {
        drawSuitSlots(state, *text, recomp_overlay_hud_compute_layout(io.DisplaySize.x, io.DisplaySize.y,
            display_aspect, false, false, false, false).picture);
    } else if (has_modal_text) {
        buildTextPanel(*text, io.DisplaySize.x, io.DisplaySize.y);
    }
    buildChatPanel(io.DisplaySize.x, io.DisplaySize.y, display_aspect);
    RecompOverlayMessages messages;
    if (recomp_overlay_hud_take_messages(&messages)) {
        const RecompOverlayHudLayout layout = recomp_overlay_hud_compute_layout(
            io.DisplaySize.x, io.DisplaySize.y, display_aspect, false, false, false, false);
        drawNotice(ImGui::GetForegroundDrawList(), state, messages.notice, layout);
        drawToast(ImGui::GetForegroundDrawList(), state, messages.toast, layout);
    }
    buildNotice(io.DisplaySize.x, io.DisplaySize.y);
    ImGui::Render();
    ImDrawData *draw_data = ImGui::GetDrawData();
    return draw_data != nullptr && draw_data->CmdListsCount > 0 ? draw_data : nullptr;
}

void recomp_overlay_imgui_shutdown(RecompOverlayImgui &state, void (*shutdown_backend)(void *),
    void *user)
{
    if (!state.ready) {
        state.failed = false;
        return;
    }
    ImGui::SetCurrentContext(state.context);
    if (shutdown_backend != nullptr) shutdown_backend(user);
    ImGui::DestroyContext(state.context);
    state = {};
}
