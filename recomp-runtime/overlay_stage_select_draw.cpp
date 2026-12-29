/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "overlay_stage_select_draw.h"
#include "overlay_text.h"
#include "stage_select_atlas.h"
#include "stage_select_voronoi.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace {

struct StageMeta {
    const char *name;
    const char *subtitle;
};

/* Indexed by entry_id (0..20 retail, 21 Random, 22 Miyama). */
constexpr StageMeta kStageMeta[RECOMP_STAGE_ATLAS_SLOTS] = {
    {"THE PRAIRIE",           "DESERT CANYON  \xC2\xB7  OPEN ARENA"},
    {"THE CRIMSON",           "SUNSET FORTRESS  \xC2\xB7  MULTI-TIER"},
    {"THE YOZAKURA",          "MOONLIT PAGODA  \xC2\xB7  MULTI-TIER"},
    {"THE BURAI ZENIN",       "STORM TEMPLE  \xC2\xB7  MULTI-TIER"},
    {"THE AERIAL GARDENS",    "SKY PAVILION  \xC2\xB7  MULTI-TIER"},
    {"THE DOATEC GERMANY",    "BIO-LAB  \xC2\xB7  MULTI-TIER"},
    {"THE KOKU AN",           "TATAMI DOJO  \xC2\xB7  MULTI-TIER"},
    {"THE DRAGON HILL",       "MOUNTAIN CITADEL  \xC2\xB7  MULTI-TIER"},
    {"THE WHITE STORM",       "GLACIAL PEAK  \xC2\xB7  MULTI-TIER"},
    {"THE GREAT OPERA",       "GRAND THEATER  \xC2\xB7  MULTI-TIER"},
    {"THE DEMON'S CHURCH",    "GOTHIC CATHEDRAL  \xC2\xB7  MULTI-TIER"},
    {"THE SHRINE",            "FESTIVAL NIGHT  \xC2\xB7  MULTI-TIER"},
    {"THE SUSPENSION BRIDGE", "MOUNTAIN GORGE  \xC2\xB7  MULTI-TIER"},
    {"THE SAFARI",            "SAVANNA PLAINS  \xC2\xB7  OPEN ARENA"},
    {"THE GREAT WALL",        "ANCIENT RAMPART  \xC2\xB7  MULTI-TIER"},
    {"THE ISLAND",            "TROPICAL LAGOON  \xC2\xB7  WATER EDGE"},
    {"THE DANGERZONE",        "TAG ARENA  \xC2\xB7  EXPLOSIVE FLOOR"},
    {"THE CYCLOTRON",         "TAG ARENA  \xC2\xB7  ENERGY RING"},
    {"THE DOWNTOWN",          "TAG ARENA  \xC2\xB7  NIGHT STREET"},
    {"THE RAY HOUSE",         "TAG ARENA  \xC2\xB7  NEON CLUB"},
    {"THE AQUARIUM",          "TAG ARENA  \xC2\xB7  GLASS DOME"},
    {"RANDOM",                "SURPRISE ARENA  \xC2\xB7  ALL STAGES"},
    {"THE MIYAMA",            "BOSS ARENA  \xC2\xB7  4 VARIANTS"},
};

/* Fallback crystalline facet colors when atlas_tex == 0 (headless tests). */
constexpr ImU32 kFallbackTint[RECOMP_STAGE_ATLAS_SLOTS] = {
    IM_COL32(142,  92,  58, 220), IM_COL32(158,  78,  64, 220),
    IM_COL32( 58,  62, 102, 220), IM_COL32( 74,  86, 106, 220),
    IM_COL32(124,  88,  64, 220), IM_COL32( 54,  96,  72, 220),
    IM_COL32(118,  94,  68, 220), IM_COL32( 88, 106, 134, 220),
    IM_COL32( 76, 124, 184, 220), IM_COL32(162,  84,  44, 220),
    IM_COL32( 66,  86, 108, 220), IM_COL32( 78,  92,  66, 220),
    IM_COL32( 78, 118, 152, 220), IM_COL32(132, 118,  84, 220),
    IM_COL32( 96, 118, 134, 220), IM_COL32( 54, 138, 188, 220),
    IM_COL32( 72,  96,  72, 220), IM_COL32( 96,  68, 148, 220),
    IM_COL32(128,  64,  68, 220), IM_COL32(138,  62, 138, 220),
    IM_COL32( 48, 116, 158, 220), IM_COL32( 74,  82,  98, 228),
    IM_COL32(148,  92,  52, 220),
};

struct PlayerTheme {
    ImU32 core;
    ImU32 mid;
    ImU32 soft;
    ImU32 badge_bg;
    const char *label;
};

constexpr PlayerTheme kPlayerThemes[4] = {
    /* P1: Electric Cyan */
    {IM_COL32(170, 246, 255, 255), IM_COL32(48, 224, 255, 235),
     IM_COL32(36, 192, 255, 68),   IM_COL32(12, 46, 68, 238),  "P1"},
    /* P2: Electric Crimson */
    {IM_COL32(255, 184, 196, 255), IM_COL32(255, 68, 98, 235),
     IM_COL32(248, 46, 84, 68),    IM_COL32(64, 14, 26, 238),  "P2"},
    /* P3: Emerald */
    {IM_COL32(180, 255, 214, 255), IM_COL32(62, 232, 154, 235),
     IM_COL32(42, 210, 128, 68),   IM_COL32(12, 54, 38, 238),  "P3"},
    /* P4: Solar Gold */
    {IM_COL32(255, 238, 178, 255), IM_COL32(252, 200, 68, 235),
     IM_COL32(240, 176, 44, 68),   IM_COL32(62, 44, 12, 238),  "P4"},
};

struct StageSelectAnim {
    uint8_t last_count = 0u;
    uint8_t last_cursor = 0xffu;
    bool was_confirming = false;
    float time_sec = 0.0f;
    float select_pop = 1.0f;      /* 0 -> 1 spring on cursor move */
    float confirm_flash = 0.0f;   /* 1 -> 0 shatter burst on confirm */
    float slide = 0.0f;           /* -1 or 1: the way the cursor last stepped */
    float live_mix = 0.0f;        /* 0 -> 1 open frame to live scene */
    float confirmed_sec = 0.0f;   /* since an offline confirm */
    RecompStageVoronoiLayout layout{};
};

StageSelectAnim g_anim;

StageMeta stageMetaFor(uint8_t entry_id)
{
    if (const char *name = recomp_overlay_stage_select_name(entry_id)) return {name, "CUSTOM STAGE"};
    return kStageMeta[entry_id < RECOMP_STAGE_ATLAS_SLOTS ? entry_id : 21u];
}

const char *modeSubtitle(const RecompOverlayStageSelect &state)
{
    if (state.online) return state.tag_list ? "ONLINE  \xC2\xB7  TAG BATTLE" : "ONLINE  \xC2\xB7  VERSUS";
    if (state.tag_list) return state.game_mode == 8u ? "TEAM BATTLE" : "TAG BATTLE";
    switch (state.game_mode) {
    case 5u: return "VERSUS";
    case 6u: return "SPARRING";
    case 7u: return "WATCH";
    default: return "SELECT ARENA";
    }
}

void variantLabels(const RecompOverlayStageEntry &entry, const char *&heading,
    const char *labels[4])
{
    heading = "VARIANT";
    if (entry.entry_id == 22u) { /* The Miyama */
        heading = "SEASON";
        labels[0] = "TENGU"; /* 18, the dark red one his story fight loads */
        labels[1] = "AUTUMN";
        labels[2] = "SPRING";
        labels[3] = "WINTER";
    } else if (entry.entry_id == 4u) { /* The Aerial Gardens */
        heading = "TIME";
        labels[0] = "DAY";
        labels[1] = "NIGHT";
    } else if (entry.entry_id == 9u) { /* The Great Opera */
        heading = "STATE";
        labels[0] = "FIRE";
        labels[1] = "CALM";
    } else if (entry.entry_id == 8u) { /* The White Storm */
        heading = "WEATHER";
        labels[0] = "CLEAR";
        labels[1] = "SNOWING";
        labels[2] = "SNOWMAN";
        labels[3] = "BOTH";
    }
}

/* Converts normalized shard vertices into pixel coordinates, optionally scaled
   about the shard centroid and offset outward for the confirm shatter burst. */
void buildShardScreenPoly(const RecompStageShard &shard, const RecompOverlayHudRect &hud,
    float scale_about_center, float drift_px, float cluster_cx, float cluster_cy,
    ImVec2 *out_pts, ImVec2 &out_center, ImVec2 &out_min, ImVec2 &out_max)
{
    const float hw = hud.width();
    const float hh = hud.height();
    float cx = hud.x0 + shard.cx * hw;
    float cy = hud.y0 + shard.cy * hh;

    if (drift_px > 0.01f) {
        const float dx = cx - cluster_cx;
        const float dy = cy - cluster_cy;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > 1.0f) {
            cx += (dx / len) * drift_px;
            cy += (dy / len) * drift_px;
        }
    }

    out_center = ImVec2(cx, cy);
    out_min = ImVec2(FLT_MAX, FLT_MAX);
    out_max = ImVec2(-FLT_MAX, -FLT_MAX);
    for (uint8_t i = 0u; i < shard.vert_count; ++i) {
        const float raw_x = hud.x0 + shard.verts_x[i] * hw;
        const float raw_y = hud.y0 + shard.verts_y[i] * hh;
        const float px = cx + (raw_x - (hud.x0 + shard.cx * hw)) * scale_about_center;
        const float py = cy + (raw_y - (hud.y0 + shard.cy * hh)) * scale_about_center;
        out_pts[i] = ImVec2(px, py);
        if (px < out_min.x) out_min.x = px;
        if (py < out_min.y) out_min.y = py;
        if (px > out_max.x) out_max.x = px;
        if (py > out_max.y) out_max.y = py;
    }
}

/* Draws a convex polygon UV-mapped with aspect-preserving cover fit into the
   stage's atlas cell (no squishing or neighbor bleed). */
void drawTexturedShardPoly(ImDrawList *dl, ImTextureID atlas_tex, uint8_t entry_id,
    const ImVec2 *pts, int n, ImVec2 center, ImVec2 pmin, ImVec2 pmax, ImU32 tint)
{
    if (n < 3) return;
    if (atlas_tex == 0) {
        const ImU32 base = kFallbackTint[entry_id < RECOMP_STAGE_ATLAS_SLOTS ? entry_id : 21u];
        const unsigned a = ((base >> 24u) * (tint >> 24u)) / 255u;
        dl->AddConvexPolyFilled(pts, n, (base & 0x00FFFFFFu) | (a << 24u));
        return;
    }

    const RecompStageAtlasUv uv = recomp_stage_select_atlas_uv(entry_id);
    const float uw = uv.u1 - uv.u0;
    const float vh = uv.v1 - uv.v0;
    const float bw = std::max(1.0f, pmax.x - pmin.x);
    const float bh = std::max(1.0f, pmax.y - pmin.y);
    const float icon_aspect = static_cast<float>(RECOMP_STAGE_ATLAS_ICON_W) /
                              static_cast<float>(RECOMP_STAGE_ATLAS_ICON_H);
    const float poly_aspect = bw / bh;

    /* Cover-fit: scale so the icon fills the entire polygon without distortion. */
    float map_w = bw, map_h = bh;
    if (poly_aspect > icon_aspect) {
        map_h = bw / icon_aspect;
    } else {
        map_w = bh * icon_aspect;
    }
    const float mx = 0.5f * (pmin.x + pmax.x);
    const float my = 0.5f * (pmin.y + pmax.y);

    auto calcUv = [&](ImVec2 p) -> ImVec2 {
        const float tx = std::clamp(0.5f + (p.x - mx) / map_w, 0.0f, 1.0f);
        const float ty = std::clamp(0.5f + (p.y - my) / map_h, 0.0f, 1.0f);
        return ImVec2(uv.u0 + tx * uw, uv.v0 + ty * vh);
    };

    dl->PushTextureID(atlas_tex);
    dl->PrimReserve(n * 3, n + 1);
    const ImDrawIdx base_idx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(center, calcUv(center), tint);
    for (int i = 0; i < n; ++i)
        dl->PrimWriteVtx(pts[i], calcUv(pts[i]), tint);
    for (int i = 0; i < n; ++i) {
        dl->PrimWriteIdx(base_idx);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base_idx + 1 + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base_idx + 1 + ((i + 1) % n)));
    }
    dl->PopTextureID();
}

/* Draws a subtle diagonal top-left glass specular reflection wedge across the shard. */
void drawGlassSheen(ImDrawList *dl, const ImVec2 *pts, int n, ImVec2 center,
    float alpha_scale)
{
    if (n < 3 || alpha_scale <= 0.01f) return;
    /* The part of the shard above its centre. */
    ImVec2 sheen[RECOMP_STAGE_SHARD_MAX_VERTS + 2];
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const ImVec2 &a = pts[(i + n - 1) % n];
        const ImVec2 &b = pts[i];
        if ((a.y <= center.y) != (b.y <= center.y))
            sheen[m++] = ImVec2(a.x + (b.x - a.x) * (center.y - a.y) / (b.y - a.y), center.y);
        if (b.y <= center.y) sheen[m++] = b;
    }
    if (m >= 3) {
        const unsigned a = static_cast<unsigned>(std::clamp(alpha_scale * 34.0f, 0.0f, 255.0f));
        dl->AddConvexPolyFilled(sheen, m, IM_COL32(218, 242, 255, a));
    }
}

void drawPromptBadge(ImDrawList *dl, ImFont *font, float font_size, ImVec2 pos,
    float h, const char *key, const RecompOverlayStageSelect &state, float s, float *out_w)
{
    const RecompOverlayInputStyle style = static_cast<RecompOverlayInputStyle>(state.input_style);
    const float r = h * 0.5f;
    const float border = std::max(1.0f, 1.0f * s);
    float w = h;

    if (style == RECOMP_OVERLAY_INPUT_PLAYSTATION) {
        const ImVec2 c(pos.x + r, pos.y + r);
        dl->AddCircleFilled(c, r, IM_COL32(18, 24, 38, 240), 20);
        dl->AddCircle(c, r, IM_COL32(170, 200, 232, 145), 20, border);
        const float sr = r * 0.46f;
        const float th = std::max(1.4f, 1.6f * s);
        if (std::strcmp(key, "A") == 0) {
            const ImU32 col = IM_COL32(112, 186, 255, 255);
            dl->AddLine(ImVec2(c.x - sr, c.y - sr), ImVec2(c.x + sr, c.y + sr), col, th);
            dl->AddLine(ImVec2(c.x + sr, c.y - sr), ImVec2(c.x - sr, c.y + sr), col, th);
        } else if (std::strcmp(key, "B") == 0) {
            dl->AddCircle(c, sr * 1.05f, IM_COL32(255, 108, 108, 255), 18, th);
        } else if (std::strcmp(key, "X") == 0) {
            dl->AddRect(ImVec2(c.x - sr, c.y - sr), ImVec2(c.x + sr, c.y + sr),
                IM_COL32(246, 136, 212, 255), 0.5f * s, 0, th);
        } else if (std::strcmp(key, "Y") == 0) {
            dl->AddTriangle(ImVec2(c.x, c.y - sr * 1.12f),
                ImVec2(c.x + sr * 1.08f, c.y + sr * 0.88f),
                ImVec2(c.x - sr * 1.08f, c.y + sr * 0.88f),
                IM_COL32(82, 226, 170, 255), th);
        }
    } else if (style == RECOMP_OVERLAY_INPUT_KEYBOARD) {
        const char *kb = state.keys[std::strcmp(key, "A") == 0 ? 0 : std::strcmp(key, "B") == 0 ? 1
                                  : std::strcmp(key, "X") == 0 ? 2 : 3];
        if (kb[0] == '\0') kb = "-"; /* unbound */
        const ImVec2 ts = font->CalcTextSizeA(font_size * 0.88f, FLT_MAX, 0.0f, kb);
        w = std::max(h, ts.x + 9.0f * s);
        const float rnd = 3.0f * s;
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), IM_COL32(34, 42, 58, 238), rnd);
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), IM_COL32(180, 210, 240, 145), rnd, 0, border);
        dl->AddText(font, font_size * 0.88f,
            ImVec2(pos.x + (w - ts.x) * 0.5f, pos.y + (h - ts.y) * 0.5f),
            IM_COL32(240, 246, 255, 255), kb);
    } else {
        /* Xbox colored face button */
        const ImVec2 c(pos.x + r, pos.y + r);
        const ImU32 fill = std::strcmp(key, "A") == 0 ? IM_COL32(46, 176, 78, 242)
                         : std::strcmp(key, "B") == 0 ? IM_COL32(214, 62, 62, 242)
                         : std::strcmp(key, "X") == 0 ? IM_COL32(50, 134, 232, 242)
                                                      : IM_COL32(236, 186, 42, 245);
        const ImU32 tcol = std::strcmp(key, "Y") == 0 ? IM_COL32(20, 22, 28, 255)
                                                      : IM_COL32(255, 255, 255, 255);
        dl->AddCircleFilled(c, r, fill, 20);
        dl->AddCircle(c, r, IM_COL32(255, 255, 255, 115), 20, border);
        const ImVec2 ts = font->CalcTextSizeA(font_size * 0.92f, FLT_MAX, 0.0f, key);
        dl->AddText(font, font_size * 0.92f, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), tcol, key);
    }
    if (out_w != nullptr) *out_w = w;
}

/* Draws skewed italic text without a drop shadow (for translucent glass echoes). */
void drawSkewedTextNoShadow(ImDrawList *dl, ImFont *font, float font_size, ImVec2 pos,
    ImU32 col, const char *text, float skew)
{
    const float baseline_y = pos.y + font_size;
    const int start = dl->VtxBuffer.Size;
    dl->AddText(font, font_size, pos, col, text);
    for (int i = start; i < dl->VtxBuffer.Size; ++i)
        dl->VtxBuffer[i].pos.x += (baseline_y - dl->VtxBuffer[i].pos.y) * skew;
}

void updateAnim(const RecompOverlayStageSelect &state, float dt)
{
    g_anim.time_sec += dt;
    if (g_anim.last_count != state.count) {
        recomp_stage_voronoi_build(state.count, &g_anim.layout);
        g_anim.last_count = state.count;
        g_anim.last_cursor = 0xffu;
    }
    if (g_anim.last_cursor != state.cursor) {
        const unsigned moved = (state.cursor + state.count - g_anim.last_cursor) % state.count;
        g_anim.slide = g_anim.last_cursor == 0xffu ? 0.0f
            : moved == 1u ? 1.0f : moved == state.count - 1u ? -1.0f : 0.0f;
        g_anim.last_cursor = state.cursor;
        g_anim.select_pop = 0.0f;
    } else {
        /* Wide Hero scrolls 12 stages a second, so its card settles within one step. */
        const float rate = state.style == RECOMP_STAGE_SELECT_WIDE_HERO ? 12.0f : 6.8f;
        g_anim.select_pop = std::min(1.0f, g_anim.select_pop + dt * rate);
    }
    g_anim.live_mix = state.preview_live ? std::min(1.0f, g_anim.live_mix + dt * 10.0f) : 0.0f;
    if (state.confirming && !g_anim.was_confirming) {
        g_anim.confirm_flash = 1.0f;
    } else if (g_anim.confirm_flash > 0.0f) {
        g_anim.confirm_flash = std::max(0.0f, g_anim.confirm_flash - dt * 2.6f);
    }
    g_anim.was_confirming = state.confirming;
    /* Online the other side may still be choosing, so only an offline confirm ends the menu. */
    g_anim.confirmed_sec = state.confirming && !state.online ? g_anim.confirmed_sec + dt : 0.0f;
}

/* Top-right online countdown badge (only while the online timer is running). */
void drawCountdown(ImDrawList *dl, ImFont *font, const RecompOverlayStageSelect &state,
    const PlayerTheme &theme, float right_x, float y, float s)
{
    if (state.countdown_sec < 0) return;
    char tbuf[24];
    std::snprintf(tbuf, sizeof tbuf, "TIME  %02d", static_cast<int>(state.countdown_sec));
    const bool urgent = state.countdown_sec <= 5;
    const ImU32 tbg = urgent ? IM_COL32(72, 16, 22, 225) : IM_COL32(10, 24, 42, 215);
    const ImU32 trim = urgent ? IM_COL32(255, 92, 92, 245) : theme.mid;
    const ImU32 ttxt = urgent ? IM_COL32(255, 210, 210, 255) : IM_COL32(240, 248, 255, 255);
    const float tfs = 14.0f * s;
    const float pill_w = font->CalcTextSizeA(tfs, FLT_MAX, 0.0f, tbuf).x + 24.0f * s;
    recomp_overlay_hud_draw_pill(dl, font, tfs, ImVec2(right_x - pill_w, y),
        tbuf, s, tbg, trim, ttxt, 12.0f, 5.0f, 4.0f);
}

ImU32 withAlpha(ImU32 col, float alpha)
{
    return (col & 0x00FFFFFFu) | (static_cast<ImU32>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f) << 24u);
}

/* Fills a rectangle with a stage's thumbnail, cropped rather than stretched. */
void drawThumb(ImDrawList *dl, ImTextureID atlas_tex, uint8_t entry_id, ImVec2 a, ImVec2 b,
    float rounding, ImU32 tint)
{
    if (atlas_tex == 0) {
        dl->AddRectFilled(a, b, kFallbackTint[entry_id < RECOMP_STAGE_ATLAS_SLOTS ? entry_id : 21u], rounding);
        return;
    }
    const RecompStageAtlasUv uv = recomp_stage_select_atlas_uv(entry_id);
    const float icon = static_cast<float>(RECOMP_STAGE_ATLAS_ICON_W) / RECOMP_STAGE_ATLAS_ICON_H;
    const float shape = (b.x - a.x) / std::max(1.0f, b.y - a.y);
    const float cut_u = 0.5f * (uv.u1 - uv.u0) * std::max(0.0f, 1.0f - shape / icon);
    const float cut_v = 0.5f * (uv.v1 - uv.v0) * std::max(0.0f, 1.0f - icon / shape);
    dl->AddImageRounded(atlas_tex, a, b, ImVec2(uv.u0 + cut_u, uv.v0 + cut_v),
        ImVec2(uv.u1 - cut_u, uv.v1 - cut_v), tint, rounding);
}

/* This frame's picture scaled down into the card, cropped evenly to its shape. */
void drawLiveScene(ImDrawList *dl, const RecompOverlayImgui &ui, const RecompOverlayHudRect &pic,
    ImVec2 a, ImVec2 b, float rounding, float alpha)
{
    ImVec2 uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
    if (ui.scene_is_window) {
        const ImVec2 window = ImGui::GetIO().DisplaySize;
        uv0 = ImVec2(pic.x0 / window.x, pic.y0 / window.y);
        uv1 = ImVec2(pic.x1 / window.x, pic.y1 / window.y);
    }
    const float wider = (pic.width() / pic.height()) / ((b.x - a.x) / (b.y - a.y));
    const float tall = std::min(wider, 0.7f); /* the game's header is the picture's top 14% */
    const float cut_u = 0.5f * (uv1.x - uv0.x) * (1.0f - tall / wider);
    const float cut_v = 0.5f * (uv1.y - uv0.y) * (1.0f - tall);
    dl->AddImageRounded(static_cast<ImTextureID>(ui.scene), a, b, ImVec2(uv0.x + cut_u, uv0.y + cut_v),
        ImVec2(uv1.x - cut_u, uv1.y - cut_v), withAlpha(IM_COL32_WHITE, alpha), rounding);
}

/* One wide card showing the live stage, slivers of its neighbours at the
   edges, and a filmstrip of every stage along the bottom. Sizes are in 720p
   units, widths a share of the HUD so 4:3 fits. */
void drawWideHero(ImDrawList *dl, const RecompOverlayImgui &ui, const RecompOverlayStageSelect &state,
    const RecompOverlayHudLayout &layout, ImTextureID atlas_tex)
{
    /* Amber for P1; the other slots keep their colours, so online sides differ. */
    static constexpr PlayerTheme kAmber = {IM_COL32(255, 212, 142, 255), IM_COL32(240, 150, 52, 235),
        IM_COL32(240, 140, 40, 68), IM_COL32(186, 86, 18, 245), "P1"};
    const RecompOverlayHudRect &pic = layout.picture;
    const RecompOverlayHudRect &hud = layout.hud;
    const float s = layout.scale;
    const float hud_w = hud.width();
    const float mid_x = 0.5f * (hud.x0 + hud.x1);
    const PlayerTheme &theme = state.player_slot >= 1u && state.player_slot < 4u
        ? kPlayerThemes[state.player_slot] : kAmber;
    const uint8_t cursor = state.cursor < state.count ? state.cursor : 0u;
    const RecompOverlayStageEntry &active = state.entries[cursor];
    ImFont *header_font = ui.font_header != nullptr ? ui.font_header : ui.font_body;
    ImFont *body_font = ui.font_body != nullptr ? ui.font_body : header_font;
    ImFont *small_font = ui.font_small != nullptr ? ui.font_small : body_font;
    const float ease = 1.0f - std::pow(1.0f - g_anim.select_pop, 3.0f);
    const float slide = g_anim.slide * (1.0f - ease) * 46.0f * s;

    const int menu_vertex = dl->VtxBuffer.Size;
    dl->PushClipRect(ImVec2(pic.x0, pic.y0), ImVec2(pic.x1, pic.y1), true);
    const float shade_y0 = hud.y0 + 330.0f * s, shade_y1 = hud.y0 + 600.0f * s;
    const ImU32 shade = IM_COL32(12, 9, 7, 226), clear = IM_COL32(12, 9, 7, 0);
    dl->AddRectFilledMultiColor(ImVec2(pic.x0, shade_y0), ImVec2(pic.x1, shade_y1), clear, clear, shade, shade);
    dl->AddRectFilled(ImVec2(pic.x0, shade_y1), ImVec2(pic.x1, pic.y1), shade);

    /* The game still draws its own header, with the title and mode, so the countdown sits below it. */
    drawCountdown(dl, header_font, state, theme, hud.x1 - 32.0f * s, hud.y0 + 112.0f * s, s);

    /* Neighbours: thumbnails mostly past the edge of the HUD. */
    const float card_half = 0.372f * hud_w;
    const float edge = 0.0735f * hud_w;
    const float side_h = 154.0f * s, side_y = hud.y0 + 373.0f * s;
    const float side_w = side_h * RECOMP_STAGE_ATLAS_ICON_W / RECOMP_STAGE_ATLAS_ICON_H;
    const float round = 7.0f * s;
    for (int side = -1; side <= 1 && state.count > 2u; side += 2) {
        const RecompOverlayStageEntry &entry = state.entries[(cursor + state.count + side) % state.count];
        const float x0 = (side < 0 ? hud.x0 + edge - side_w : hud.x1 - edge) + slide;
        const ImVec2 a(x0, side_y), b(x0 + side_w, side_y + side_h);
        drawThumb(dl, atlas_tex, entry.entry_id, a, b, round, IM_COL32(205, 205, 205, 255));
        dl->AddRect(a, b, IM_COL32(255, 240, 220, 70), round, 0, std::max(1.0f, 1.2f * s));

        const char *name = stageMetaFor(entry.entry_id).name;
        ImVec2 size;
        const float fs = recomp_overlay_hud_fit_font_size(small_font, 12.5f * s, 0.6f,
            0.128f * hud_w - 26.0f * s, name, &size);
        recomp_overlay_hud_draw_italic_text(dl, small_font, fs,
            ImVec2(side < 0 ? hud.x0 + 14.0f * s : hud.x1 - 18.0f * s - size.x, side_y + side_h + 8.0f * s),
            IM_COL32(214, 200, 184, 225), name, s);

        const float ax = side < 0 ? 0.5f * (hud.x0 + edge + mid_x - card_half)
                                  : 0.5f * (hud.x1 - edge + mid_x + card_half);
        const float ay = side_y + 0.5f * side_h;
        const ImVec2 arrow[3] = {ImVec2(ax - side * 5.0f * s, ay - 13.0f * s), ImVec2(ax + side * 6.0f * s, ay),
            ImVec2(ax - side * 5.0f * s, ay + 13.0f * s)};
        dl->AddPolyline(arrow, 3, theme.core, 0, 3.2f * s);
    }

    /* The card: an open frame until the stage behind has loaded, then the live scene. */
    const ImVec2 c0(mid_x - card_half + slide, hud.y0 + 272.0f * s);
    const ImVec2 c1(mid_x + card_half + slide, hud.y0 + 547.0f * s);
    const bool live = ui.scene != 0u && g_anim.live_mix > 0.0f;
    dl->AddRect(c0, c1, theme.soft, round, 0, 12.0f * s);
    if (active.entry_id == 21u && atlas_tex != 0) {
        /* Random has no stage to show: its die, whole, with the icon's edge columns run out to the sides. */
        const RecompStageAtlasUv uv = recomp_stage_select_atlas_uv(active.entry_id);
        const float in_u = 0.03f * (uv.u1 - uv.u0), in_v = 0.03f * (uv.v1 - uv.v0); /* skips its light border */
        const ImVec2 uv0(uv.u0 + in_u, uv.v0 + in_v), uv1(uv.u1 - in_u, uv.v1 - in_v);
        const float half = 0.5f * (c1.y - c0.y) * RECOMP_STAGE_ATLAS_ICON_W / RECOMP_STAGE_ATLAS_ICON_H;
        const float cx = 0.5f * (c0.x + c1.x);
        dl->AddImageRounded(atlas_tex, c0, ImVec2(cx - half, c1.y), uv0, ImVec2(uv0.x, uv1.y),
            IM_COL32_WHITE, round, ImDrawFlags_RoundCornersLeft);
        dl->AddImageRounded(atlas_tex, ImVec2(cx + half, c0.y), c1, ImVec2(uv1.x, uv0.y), uv1,
            IM_COL32_WHITE, round, ImDrawFlags_RoundCornersRight);
        dl->AddImage(atlas_tex, ImVec2(cx - half, c0.y), ImVec2(cx + half, c1.y), uv0, uv1);
    }
    if (live) drawLiveScene(dl, ui, pic, c0, c1, round, g_anim.live_mix);
    if (g_anim.confirm_flash > 0.01f)
        dl->AddRectFilled(c0, c1, withAlpha(IM_COL32(255, 240, 214, 255), g_anim.confirm_flash * 0.6f), round);
    dl->AddRect(c0, c1, theme.mid, round, 0, 3.6f * s);
    dl->AddRect(c0, c1, theme.core, round, 0, std::max(1.0f, 1.4f * s));

    const float tag_w = 58.0f * s, tag_h = 29.0f * s;
    const ImVec2 t0(c0.x + 2.0f * s, c0.y + 2.0f * s);
    const ImVec2 tag[4] = {t0, ImVec2(t0.x + tag_w, t0.y), ImVec2(t0.x + tag_w - 10.0f * s, t0.y + tag_h),
        ImVec2(t0.x, t0.y + tag_h)};
    dl->AddConvexPolyFilled(tag, 4, theme.badge_bg);
    recomp_overlay_hud_draw_italic_text(dl, header_font, 19.0f * s, ImVec2(t0.x + 13.0f * s, t0.y + 5.0f * s),
        IM_COL32(255, 250, 242, 255), theme.label, s);

    /* Stage name over its ghost. */
    const char *name = stageMetaFor(active.entry_id).name;
    ImVec2 size;
    const float name_y = hud.y0 + 560.0f * s;
    const float name_fs = recomp_overlay_hud_fit_font_size(header_font, 34.0f * s, 0.6f, 0.5f * hud_w, name, &size);
    drawSkewedTextNoShadow(dl, header_font, name_fs * 1.5f,
        ImVec2(mid_x - 0.75f * size.x, name_y - 0.25f * name_fs), IM_COL32(255, 236, 210, 22), name, 0.22f);
    recomp_overlay_hud_draw_italic_text(dl, header_font, name_fs, ImVec2(mid_x - 0.5f * size.x, name_y),
        IM_COL32(255, 252, 246, 255), name, s, 0.22f);

    const char *heading = nullptr;
    const char *labels[4] = {};
    variantLabels(active, heading, labels);
    const bool variants = active.variant_count > 1u && labels[0] != nullptr;
    const float row_y = hud.y0 + 604.0f * s, row_h = 21.0f * s;

    /* Prompts: laid out from the left edge, then moved to end at the right one. */
    const ImU32 prompt_col = IM_COL32(240, 230, 218, 245);
    const float prompt_fs = 13.0f * s, badge_h = 19.0f * s;
    const int first_vertex = dl->VtxBuffer.Size;
    float px = hud.x0;
    const auto label = [&](const char *text) {
        recomp_overlay_hud_draw_shadow_text(dl, body_font, prompt_fs,
            ImVec2(px, row_y + 0.5f * (badge_h - prompt_fs)), prompt_col, text, s);
        px += body_font->CalcTextSizeA(prompt_fs, FLT_MAX, 0.0f, text).x + 16.0f * s;
    };
    const auto arrows = [&](bool vertical, const char *text) {
        const float cx = px + 12.0f * s, cy = row_y + 0.5f * badge_h, half = 4.0f * s;
        dl->AddRect(ImVec2(px, row_y), ImVec2(px + 24.0f * s, row_y + badge_h), prompt_col, 3.0f * s, 0,
            std::max(1.0f, 1.2f * s));
        for (float d : {-1.0f, 1.0f}) {
            const float base = 1.5f * s * d, tip = 7.0f * s * d;
            if (vertical)
                dl->AddTriangleFilled(ImVec2(cx, cy + tip), ImVec2(cx - half, cy + base),
                    ImVec2(cx + half, cy + base), prompt_col);
            else
                dl->AddTriangleFilled(ImVec2(cx + tip, cy), ImVec2(cx + base, cy - half),
                    ImVec2(cx + base, cy + half), prompt_col);
        }
        px += 30.0f * s;
        label(text);
    };
    const auto button = [&](const char *key, const char *text) {
        float w = 0.0f;
        drawPromptBadge(dl, small_font, prompt_fs, ImVec2(px, row_y), badge_h, key, state, s, &w);
        px += w + 6.0f * s;
        label(text);
    };
    arrows(false, "Browse");
    if (variants) arrows(true, "Variant");
    button("A", "Select");
    button("B", "Back");
    const float shift = hud.x1 - 8.0f * s - px;
    for (int i = first_vertex; i < dl->VtxBuffer.Size; ++i) dl->VtxBuffer[i].pos.x += shift;

    if (variants) {
        const float fs = 13.0f * s, pad = 12.0f * s;
        float widths[4] = {}, total = 0.0f;
        const unsigned count = std::min<unsigned>(active.variant_count, 4u);
        for (unsigned i = 0u; i < count; ++i)
            total += widths[i] = small_font->CalcTextSizeA(fs, FLT_MAX, 0.0f, labels[i]).x + 2.0f * pad;
        /* Centred, or as far left as long key names push it. */
        const float left = std::min(mid_x - 0.5f * total, hud.x0 + shift - 12.0f * s - total);
        const ImVec2 p0(left, row_y), p1(left + total, row_y + row_h);
        dl->AddRectFilled(p0, p1, IM_COL32(34, 26, 20, 225), row_h * 0.5f);
        float x = p0.x;
        for (unsigned i = 0u; i < count; ++i) {
            const bool on = i == active.variant_index;
            if (on) dl->AddRectFilled(ImVec2(x, row_y), ImVec2(x + widths[i], p1.y), theme.badge_bg, row_h * 0.5f);
            dl->AddText(small_font, fs, ImVec2(x + pad, row_y + 0.5f * (row_h - fs)),
                on ? IM_COL32(255, 250, 242, 255) : IM_COL32(200, 184, 166, 235), labels[i]);
            x += widths[i];
        }
        dl->AddRect(p0, p1, withAlpha(theme.core, 0.4f), row_h * 0.5f, 0, std::max(1.0f, 1.0f * s));
    }

    /* Filmstrip of the whole list. */
    const float strip_y0 = hud.y0 + 640.0f * s, strip_y1 = hud.y0 + 712.0f * s;
    for (float y : {strip_y0, strip_y1})
        dl->AddLine(ImVec2(pic.x0, y), ImVec2(pic.x1, y), IM_COL32(255, 236, 210, 42), std::max(1.0f, 1.0f * s));
    const float pitch = std::min(54.0f * s, (hud_w - 40.0f * s) / state.count);
    const float half = 0.46f * pitch;
    const float strip_mid = 0.5f * (strip_y0 + strip_y1);
    const auto cell = [&](uint8_t i) {
        const float cx = mid_x + (i - 0.5f * (state.count - 1u)) * pitch;
        const bool on = i == cursor;
        const float r = on ? half * (1.0f + 0.14f * ease) : half;
        const ImVec2 a(cx - r, strip_mid - r), b(cx + r, strip_mid + r);
        if (on) dl->AddRect(a, b, theme.soft, 5.0f * s, 0, 9.0f * s);
        drawThumb(dl, atlas_tex, state.entries[i].entry_id, a, b, 4.0f * s,
            on ? IM_COL32_WHITE : IM_COL32(188, 188, 188, 255));
        dl->AddRect(a, b, on ? theme.mid : IM_COL32(255, 240, 220, 46), 4.0f * s, 0,
            on ? 2.6f * s : std::max(1.0f, 1.0f * s));
    };
    for (uint8_t i = 0u; i < state.count; ++i)
        if (i != cursor) cell(i);
    cell(cursor);
    dl->PopClipRect();

    /* The game is black about 0.6 s after a confirm; fade out with it. */
    const float shown = 1.0f - std::clamp((g_anim.confirmed_sec - 0.2f) / 0.35f, 0.0f, 1.0f);
    for (int i = menu_vertex; i < dl->VtxBuffer.Size && shown < 1.0f; ++i) {
        ImU32 &col = dl->VtxBuffer[i].col;
        col = withAlpha(col, shown * static_cast<float>(col >> 24u) / 255.0f);
    }
}

}  // namespace

void recomp_overlay_stage_select_draw(ImDrawList *dl, const RecompOverlayImgui &ui,
    const RecompOverlayStageSelect &state, const RecompOverlayHudLayout &layout,
    ImTextureID atlas_tex, float dt_sec)
{
    if (dl == nullptr || !state.visible || state.count == 0u || !layout.hud.valid) return;

    updateAnim(state, std::clamp(dt_sec, 0.0f, 0.1f));
    if (state.style == RECOMP_STAGE_SELECT_WIDE_HERO) {
        drawWideHero(dl, ui, state, layout, atlas_tex);
        return;
    }

    const RecompOverlayHudRect &pic = layout.picture;
    const RecompOverlayHudRect &hud = layout.hud;
    const float s = layout.scale;
    const PlayerTheme &theme = kPlayerThemes[state.player_slot < 4u ? state.player_slot : 0u];
    const uint8_t active_idx = state.cursor < state.count ? state.cursor : 0u;
    const RecompOverlayStageEntry &active_entry = state.entries[active_idx];
    const StageMeta active_meta = stageMetaFor(active_entry.entry_id);

    /* 1. Soft atmospheric dark vignette on the left & bottom edges so the live
       3D arena stays vivid while white italic typography reads cleanly over
       both snowy and dark stages. */
    const float vig_x1 = hud.x0 + hud.width() * 0.48f;
    dl->AddRectFilledMultiColor(ImVec2(pic.x0, pic.y0), ImVec2(vig_x1, pic.y1),
        IM_COL32(6, 10, 20, 185), IM_COL32(6, 10, 20, 0),
        IM_COL32(6, 10, 20, 0),   IM_COL32(6, 10, 20, 205));
    dl->AddRectFilledMultiColor(ImVec2(pic.x0, pic.y1 - hud.height() * 0.22f),
        ImVec2(pic.x1, pic.y1),
        IM_COL32(4, 7, 15, 0),   IM_COL32(4, 7, 15, 0),
        IM_COL32(4, 7, 15, 165), IM_COL32(4, 7, 15, 165));

    /* Compute constellation center for confirm-burst outward drift. */
    float cluster_cx = hud.x0 + hud.width() * 0.70f;
    float cluster_cy = hud.y0 + hud.height() * 0.50f;
    const float confirm_drift = state.confirming
        ? (1.0f - g_anim.confirm_flash) * 14.0f * s : 0.0f;

    /* 2. Soft feathered crystal aura behind the active shard (multi-ring falloff,
       no hard circular boundary). */
    {
        const RecompStageShard &as = g_anim.layout.shards[active_idx];
        const ImVec2 ac(hud.x0 + as.cx * hud.width(), hud.y0 + as.cy * hud.height());
        const float max_r = (state.count <= 8u ? 175.0f : 132.0f) * s;
        const ImU32 aura_rgb = theme.mid & 0x00FFFFFFu;
        for (int ring = 5; ring >= 1; --ring) {
            const float frac = static_cast<float>(ring) / 5.0f;
            const unsigned a = static_cast<unsigned>(4u + (6u - static_cast<unsigned>(ring)) * 3u);
            dl->AddCircleFilled(ac, max_r * frac, aura_rgb | (a << 24u), 36);
        }
    }

    /* 3. Unselected Voronoi crystal shards. */
    const unsigned unselected_alpha = state.confirming ? 170u : 238u;
    const ImU32 unselected_tint = IM_COL32(216, 228, 246, unselected_alpha);

    for (uint8_t i = 0u; i < g_anim.layout.count && i < state.count; ++i) {
        if (i == active_idx) continue;
        const RecompStageShard &shard = g_anim.layout.shards[i];
        if (shard.vert_count < 3u) continue;

        ImVec2 pts[RECOMP_STAGE_SHARD_MAX_VERTS];
        ImVec2 center{}, pmin{}, pmax{};
        buildShardScreenPoly(shard, hud, 1.0f, confirm_drift, cluster_cx, cluster_cy,
            pts, center, pmin, pmax);

        /* Soft drop shadow behind each floating crystal shard. */
        ImVec2 sh_pts[RECOMP_STAGE_SHARD_MAX_VERTS];
        for (uint8_t v = 0u; v < shard.vert_count; ++v)
            sh_pts[v] = ImVec2(pts[v].x + 2.2f * s, pts[v].y + 3.2f * s);
        dl->AddConvexPolyFilled(sh_pts, shard.vert_count, IM_COL32(2, 4, 10, 128));

        /* Textured stage icon fill + beveled glass sheen. */
        const RecompOverlayStageEntry &entry = state.entries[i];
        drawTexturedShardPoly(dl, atlas_tex, entry.entry_id, pts, shard.vert_count,
            center, pmin, pmax, unselected_tint);
        drawGlassSheen(dl, pts, shard.vert_count, center, 0.85f);

        /* Dark outer bevel + frosted prismatic inner rim. */
        dl->AddPolyline(pts, shard.vert_count, IM_COL32(6, 12, 24, 215),
            ImDrawFlags_Closed, std::max(1.8f, 2.2f * s));
        dl->AddPolyline(pts, shard.vert_count,
            entry.entry_id == 21u ? IM_COL32(214, 232, 255, 165) : IM_COL32(154, 194, 235, 118),
            ImDrawFlags_Closed, std::max(1.0f, 1.15f * s));

        /* Subtle corner crystal pips: gold diamond for variant stages, teal for Tag arenas.
           Anchored inside the shard along center -> lowest vertex so convexity guarantees containment. */
        if (entry.variant_count > 1u || entry.is_tag_arena) {
            int bot_v = 0;
            for (int v = 1; v < shard.vert_count; ++v) {
                if (pts[v].y > pts[bot_v].y) bot_v = v;
            }
            const float pr = 3.6f * s;
            const ImVec2 pip(
                center.x + (pts[bot_v].x - center.x) * 0.72f,
                center.y + (pts[bot_v].y - center.y) * 0.72f);
            const ImU32 pip_col = entry.variant_count > 1u
                ? IM_COL32(252, 210, 92, 235)
                : IM_COL32(72, 224, 210, 215);
            ImVec2 diamond[4] = {
                ImVec2(pip.x, pip.y - pr), ImVec2(pip.x + pr, pip.y),
                ImVec2(pip.x, pip.y + pr), ImVec2(pip.x - pr, pip.y),
            };
            dl->AddConvexPolyFilled(diamond, 4, pip_col);
            dl->AddPolyline(diamond, 4, IM_COL32(10, 16, 28, 220), ImDrawFlags_Closed, 1.0f);
        }
    }

    /* 4. Active Selected Shard (surges forward ~1.22x with multi-pass electric fracture glow). */
    {
        const RecompStageShard &shard = g_anim.layout.shards[active_idx];
        if (shard.vert_count >= 3u) {
            /* Smooth ease-out cubic spring. */
            const float inv = 1.0f - g_anim.select_pop;
            const float ease = 1.0f - inv * inv * inv;
            const float pulse = 0.015f * std::sin(g_anim.time_sec * 4.5f);
            const float pop_scale = 1.04f + ease * 0.19f + pulse + g_anim.confirm_flash * 0.08f;

            ImVec2 pts[RECOMP_STAGE_SHARD_MAX_VERTS];
            ImVec2 center{}, pmin{}, pmax{};
            buildShardScreenPoly(shard, hud, pop_scale, 0.0f, cluster_cx, cluster_cy,
                pts, center, pmin, pmax);

            /* Elevated floating drop shadow. */
            ImVec2 sh_pts[RECOMP_STAGE_SHARD_MAX_VERTS];
            for (uint8_t v = 0u; v < shard.vert_count; ++v)
                sh_pts[v] = ImVec2(pts[v].x + 4.5f * s, pts[v].y + 7.0f * s);
            dl->AddConvexPolyFilled(sh_pts, shard.vert_count, IM_COL32(0, 4, 14, 178));

            /* Electric fracture spurs radiating outward from shard vertices. */
            const float spur_boost = 1.0f + g_anim.confirm_flash * 1.6f;
            for (uint8_t v = 0u; v < shard.vert_count; ++v) {
                const float vx = pts[v].x - center.x;
                const float vy = pts[v].y - center.y;
                const float len = std::sqrt(vx * vx + vy * vy);
                if (len < 1.0f) continue;
                const float nx = vx / len, ny = vy / len;
                const float spur_len = ((v & 1u) ? 16.0f : 10.0f) * s * spur_boost *
                    (0.85f + 0.15f * std::sin(g_anim.time_sec * 6.0f + static_cast<float>(v) * 1.3f));
                const ImVec2 tip(pts[v].x + nx * spur_len, pts[v].y + ny * spur_len);
                dl->AddLine(pts[v], tip, theme.mid, std::max(1.2f, 1.6f * s));
                dl->AddLine(pts[v], tip, theme.core, std::max(0.8f, 0.9f * s));
            }

            /* Outer luminous bloom around the active crystal polygon. */
            dl->AddPolyline(pts, shard.vert_count, theme.soft, ImDrawFlags_Closed, 11.0f * s);
            dl->AddPolyline(pts, shard.vert_count,
                (theme.mid & 0x00FFFFFFu) | (135u << 24u), ImDrawFlags_Closed, 5.5f * s);

            /* Full-brightness stage icon + crystal sheen + confirm flash tint. */
            drawTexturedShardPoly(dl, atlas_tex, active_entry.entry_id, pts, shard.vert_count,
                center, pmin, pmax, IM_COL32(255, 255, 255, 255));
            drawGlassSheen(dl, pts, shard.vert_count, center, 1.35f);
            if (g_anim.confirm_flash > 0.01f) {
                const unsigned fa = static_cast<unsigned>(g_anim.confirm_flash * 165.0f);
                dl->AddConvexPolyFilled(pts, shard.vert_count, IM_COL32(210, 250, 255, fa));
            }

            /* Razor-sharp glowing inner crystal rim + vertex glints. */
            dl->AddPolyline(pts, shard.vert_count, theme.mid, ImDrawFlags_Closed, 3.0f * s);
            dl->AddPolyline(pts, shard.vert_count, theme.core, ImDrawFlags_Closed, 1.4f * s);
            for (uint8_t v = 0u; v < shard.vert_count; ++v) {
                const float gr = ((v & 1u) ? 2.6f : 1.9f) * s;
                dl->AddCircleFilled(pts[v], gr, IM_COL32(255, 255, 255, 235), 8);
            }

            /* Chamfered glowing player tag (P1 / P2 / P3 / P4) anchored onto the
               top-right-most crystal vertex so it always hugs the shard rim. */
            int tr_v = 0;
            float best_score = pts[0].x - pts[0].y;
            for (int v = 1; v < shard.vert_count; ++v) {
                const float sc = pts[v].x - pts[v].y;
                if (sc > best_score) { best_score = sc; tr_v = v; }
            }
            ImFont *tag_font = ui.font_small != nullptr ? ui.font_small : ui.font_body;
            const float tag_fs = 12.0f * s;
            const ImVec2 ts = tag_font->CalcTextSizeA(tag_fs, FLT_MAX, 0.0f, theme.label);
            const float tw = ts.x + 12.0f * s;
            const float th = ts.y + 5.0f * s;
            const float tx = std::clamp(pts[tr_v].x - tw * 0.45f,
                hud.x0 + 6.0f * s, hud.x1 - tw - 6.0f * s);
            const float ty = std::clamp(pts[tr_v].y - th * 0.72f,
                hud.y0 + 6.0f * s, hud.y1 - th - 6.0f * s);
            const float cut = 4.5f * s;
            ImVec2 tag_poly[6] = {
                ImVec2(tx + cut, ty),         ImVec2(tx + tw, ty),
                ImVec2(tx + tw, ty + th - cut), ImVec2(tx + tw - cut, ty + th),
                ImVec2(tx, ty + th),          ImVec2(tx, ty + cut),
            };
            dl->AddConvexPolyFilled(tag_poly, 6, theme.badge_bg);
            dl->AddPolyline(tag_poly, 6, theme.core, ImDrawFlags_Closed, std::max(1.2f, 1.4f * s));
            dl->AddText(tag_font, tag_fs,
                ImVec2(tx + (tw - ts.x) * 0.5f, ty + (th - ts.y) * 0.5f),
                theme.core, theme.label);
        }
    }

    /* 5. Left-Side Editorial Typography (matches Concept 10). */
    const float left_x = hud.x0 + 38.0f * s;
    const float left_max_w = hud.width() * 0.38f;
    ImFont *header_font = ui.font_header != nullptr ? ui.font_header : ui.font_body;
    ImFont *body_font = ui.font_body != nullptr ? ui.font_body : header_font;
    ImFont *small_font = ui.font_small != nullptr ? ui.font_small : body_font;

    /* Top-left: STAGE SELECT + glowing cyan slash rule + mode subtitle. */
    const float top_y = hud.y0 + 32.0f * s;
    recomp_overlay_hud_draw_italic_text(dl, header_font, 26.0f * s,
        ImVec2(left_x, top_y), IM_COL32(246, 250, 255, 255), "STAGE SELECT", s, 0.22f);
    recomp_overlay_hud_draw_faded_hline(dl, left_x, left_x + 210.0f * s, top_y + 31.0f * s,
        std::max(1.5f, 2.0f * s), theme.mid, (theme.mid & 0x00FFFFFFu), 0.35f);
    recomp_overlay_hud_draw_shadow_text(dl, small_font, 11.5f * s,
        ImVec2(left_x + 2.0f * s, top_y + 38.0f * s),
        IM_COL32(174, 206, 232, 225), modeSubtitle(state), s);

    drawCountdown(dl, header_font, state, theme, hud.x1 - 32.0f * s, top_y + 4.0f * s, s);

    /* Lower-left hero stage title + subtle glass-refraction ghost echo + metadata. */
    const float hero_y = hud.y1 - 168.0f * s;
    const float title_fs = recomp_overlay_hud_fit_font_size(header_font, 34.0f * s, 0.58f,
        left_max_w, active_meta.name);
    /* Ghost glass refraction echo slightly above/right (no black drop shadow). */
    drawSkewedTextNoShadow(dl, header_font, title_fs * 1.16f,
        ImVec2(left_x + 4.0f * s, hero_y - 12.0f * s),
        IM_COL32(150, 224, 255, 34), active_meta.name, 0.22f);
    /* Primary bold italic stage title. */
    recomp_overlay_hud_draw_italic_text(dl, header_font, title_fs,
        ImVec2(left_x, hero_y), IM_COL32(248, 252, 255, 255), active_meta.name, s, 0.22f);

    const float sub_y = hero_y + title_fs + 6.0f * s;
    recomp_overlay_hud_draw_faded_hline(dl, left_x, left_x + std::min(left_max_w, 290.0f * s),
        sub_y, std::max(1.2f, 1.6f * s), theme.mid, (theme.mid & 0x00FFFFFFu), 0.30f);
    recomp_overlay_hud_draw_shadow_text(dl, small_font, 12.0f * s,
        ImVec2(left_x, sub_y + 8.0f * s), IM_COL32(184, 214, 238, 238),
        active_meta.subtitle, s);

    /* Variant switcher pills (shown cleanly whenever the active stage has variants). */
    if (active_entry.variant_count > 1u) {
        const char *vhead = nullptr;
        const char *vlabels[4] = {};
        variantLabels(active_entry, vhead, vlabels);
        const float vy = sub_y + 32.0f * s;
        float vx = left_x;
        const float vfs = 11.5f * s;
        recomp_overlay_hud_draw_shadow_text(dl, small_font, vfs,
            ImVec2(vx, vy + 3.0f * s), IM_COL32(252, 212, 102, 240), vhead, s);
        vx += small_font->CalcTextSizeA(vfs, FLT_MAX, 0.0f, vhead).x + 10.0f * s;
        for (uint8_t k = 0u; k < active_entry.variant_count && k < 4u; ++k) {
            if (vlabels[k] == nullptr) continue;
            const bool active_v = (k == active_entry.variant_index);
            const ImU32 bg = active_v ? theme.badge_bg : IM_COL32(16, 22, 34, 185);
            const ImU32 rim = active_v ? theme.core : IM_COL32(130, 154, 184, 95);
            const ImU32 txt = active_v ? IM_COL32(255, 255, 255, 255) : IM_COL32(162, 182, 206, 210);
            float pw = 0.0f;
            recomp_overlay_hud_draw_pill(dl, small_font, vfs, ImVec2(vx, vy),
                vlabels[k], s, bg, rim, txt, 8.0f, 2.8f, 3.0f, &pw);
            vx += pw + 6.0f * s;
        }
    }

    /* 6. Bottom-left controller prompt strip. */
    const float prompt_y = hud.y1 - 44.0f * s;
    const float badge_h = 18.0f * s;
    const float prompt_fs = 12.0f * s;
    float px = left_x;

    auto drawPromptItem = [&](const char *btn, const char *label) {
        float bw = 0.0f;
        drawPromptBadge(dl, small_font, prompt_fs, ImVec2(px, prompt_y),
            badge_h, btn, state, s, &bw);
        px += bw + 6.0f * s;
        const ImVec2 ls = body_font->CalcTextSizeA(prompt_fs, FLT_MAX, 0.0f, label);
        recomp_overlay_hud_draw_shadow_text(dl, body_font, prompt_fs,
            ImVec2(px, prompt_y + (badge_h - ls.y) * 0.5f),
            IM_COL32(226, 236, 248, 245), label, s);
        px += ls.x + 18.0f * s;
    };

    drawPromptItem("A", "Select");
    if (active_entry.variant_count > 1u) drawPromptItem("Y", "Variant");
    drawPromptItem("X", "Random");
    drawPromptItem("B", "Back");
}
