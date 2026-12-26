/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_OVERLAY_IMGUI_PANEL_H
#define DOA2U_RECOMP_OVERLAY_IMGUI_PANEL_H

#include "overlay_text.h"

#include <cstdint>

struct ImDrawData;
struct ImFont;
struct ImGuiContext;

/* Shared Dear ImGui lifecycle for the overlay backends: context creation and
   destruction, target-height scaling with 16 px resize hysteresis, timing,
   and panel dispatch (text overlays, DOA6-style frame data and netplay HUD).
   Each graphics backend supplies only its device/draw calls. */
struct RecompOverlayImgui {
    ImGuiContext *context = nullptr;
    ImFont *font_panel = nullptr;  /* free camera & quit prompt (13 px @ 480p) */
    ImFont *font_body = nullptr;   /* Skill Info & Netplay metrics */
    ImFont *font_header = nullptr; /* oblique Skill Info title & page counter */
    ImFont *font_small = nullptr;  /* badges, labels, legend, sparkline */
    bool ready = false;
    bool failed = false;
    uint32_t styled_height = 0u;
    double last_ms = 0.0;
    /* Costume pictures: one texture of cells, kept in step with the tiles on
       screen. A backend without one leaves upload_picture null. */
    uint64_t picture_texture = 0u; /* ImTextureID */
    void (*upload_picture)(void *user, uint32_t x, uint32_t y, const uint8_t *rgba) = nullptr;
    void *upload_user = nullptr;
    uint32_t picture_cells[2 * RECOMP_SUIT_TILES] = {};
};

enum : uint32_t {
    RECOMP_OVERLAY_PICTURE_COLUMNS = 8u, /* 1024 x 768 */
    RECOMP_OVERLAY_PICTURES_WIDTH = RECOMP_OVERLAY_PICTURE_COLUMNS * RECOMP_OVERLAY_PICTURE_WIDTH,
    RECOMP_OVERLAY_PICTURES_HEIGHT = 2u * RECOMP_SUIT_TILES / RECOMP_OVERLAY_PICTURE_COLUMNS *
        RECOMP_OVERLAY_PICTURE_HEIGHT,
};

bool recomp_overlay_imgui_has_content(const RecompOverlayText *text);
bool recomp_overlay_imgui_start(RecompOverlayImgui &state, uint32_t height,
    bool (*init_backend)(void *), void *user);
ImDrawData *recomp_overlay_imgui_render(RecompOverlayImgui &state, uint32_t width, uint32_t height,
    float display_aspect, const RecompOverlayText *text,
    void (*invalidate_fonts)(void *), void (*new_frame)(void *), void *user);
void recomp_overlay_imgui_shutdown(RecompOverlayImgui &state, void (*shutdown_backend)(void *),
    void *user);

#endif
