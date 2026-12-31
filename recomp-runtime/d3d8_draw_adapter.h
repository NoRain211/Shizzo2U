/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_D3D8_DRAW_ADAPTER_H
#define DOA2U_RECOMP_D3D8_DRAW_ADAPTER_H

#include "d3d_presenter.h"
#include "runtime.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

RecompFunction recomp_d3d8_draw_lookup_manual(uint32_t address);
/* Draws handed to the presenter so far, including the 2D overlay draws the
   free camera's clean view leaves out (scene_freeze_adapter.c). */
uint32_t recomp_d3d8_draw_submitted(void);
/* Set by program_manual.c around the game's fighter draws, for the draw's fighter field. */
extern uint8_t recomp_d3d8_drawing_fighter;
/* Likewise for the draw's stage_area. */
extern uint16_t recomp_d3d8_stage_area;

/* Un-multiplied scene ambient and active light ambient/specular captured by
   attach_lighting(), so host suit draws can relight with their own material
   without dividing by the triggering DOA2U sub-mesh's material. */
typedef struct RecompD3d8SceneLights {
    bool valid;
    bool specular_enabled;
    float scene_ambient[3];
    float light_ambient[8][3];
    float light_specular[8][3];
} RecompD3d8SceneLights;

/* Optional hook invoked for fixed-function 3D draws (no vertex/pixel program)
   right before submission. Returning true suppresses the original draw. */
typedef bool (*RecompD3d8DrawIntercept)(uint32_t vertex_data,
    const float world[16], const float view[16], const float projection[16],
    const RecompD3dPresenterDrawCommand *template_draw,
    const float *template_material,
    const RecompD3d8SceneLights *scene_lights);
void recomp_d3d8_set_draw_intercept(RecompD3d8DrawIntercept hook);

#ifdef __cplusplus
}
#endif

#endif
