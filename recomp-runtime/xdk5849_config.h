/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_XDK5849_CONFIG_H
#define DOA2U_RECOMP_XDK5849_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boot-time vertex program descriptor for presenter shader precompilation. */
typedef struct RecompXdk5849BootProgram {
    uint32_t address;
    uint32_t count;
    uint32_t fvf;
    bool depth_bias;
} RecompXdk5849BootProgram;

/* Per-title XDK 5849 entry points and data addresses for the shared adapters.
   Zero in any optional entry-point field disables that binding. */
typedef struct RecompXdk5849Config {
    struct {
        /* Base of the contiguous D3D8 dirty/stage/render-state/device block
           (D3D__DirtyFlags). All other globals in that block are fixed offsets. */
        uint32_t dirty;
        uint32_t format_table;
        uint32_t state_defaults;
        uint32_t streams;
        uint32_t default_declaration;
        uint32_t deferred_dirty;
        uint32_t simple_encoding;
        uint32_t texcoord_shadow;

        const RecompXdk5849BootProgram *boot_programs;
        size_t boot_program_count;

        /* d3d8_adapter.c */
        uint32_t create_device;
        uint32_t add_ref;
        uint32_t release;
        uint32_t get_back_buffer;
        uint32_t get_depth_surface;
        uint32_t get_render_target;
        uint32_t get_viewport;
        uint32_t set_viewport;
        uint32_t set_render_target;
        uint32_t set_tile;
        uint32_t clear;
        uint32_t swap;
        uint32_t push_buffer_unbound;
        uint32_t kick;
        uint32_t wait_idle;
        uint32_t wait_idle_alt;
        uint32_t insert_fence;
        uint32_t block_on_fence;
        uint32_t insert_callback;
        uint32_t begin_visibility_test;
        uint32_t end_visibility_test;
        uint32_t get_visibility_test_result;
        uint32_t persist_display;
        uint32_t copy_rects;
        uint32_t reset_device;
        uint32_t block_until_vblank[4];
        /* Optional tail-jump bridge calling callee then conditionally vblank. */
        uint32_t vblank_tail_entry;
        uint32_t vblank_tail_return;
        uint32_t vblank_tail_callee;
        uint32_t vblank_tail_flag;

        /* d3d8_resource_adapter.c */
        uint32_t inline_texture_pair;
        uint32_t get_type;
        uint32_t resource_register;
        uint32_t create_vertex_buffer;
        uint32_t vertex_buffer_lock;
        uint32_t get_surface_level;
        uint32_t texture_lock_rect;
        uint32_t surface_get_desc;
        uint32_t surface_lock_rect;
        uint32_t get_texture;
        uint32_t set_texture;
        uint32_t set_palette;
        uint32_t set_indices;
        uint32_t set_stream_source;

        /* d3d8_state_adapter.c */
        uint32_t set_gamma;
        uint32_t set_transform;
        uint32_t get_transform;
        uint32_t set_material;
        uint32_t set_fog_color;
        uint32_t set_light;
        uint32_t light_enable;
        uint32_t set_scissors;
        uint32_t set_screen_space_offset;
        uint32_t set_render_state_simple;
        uint32_t edge_anti_alias;
        uint32_t shadow_func;
        uint32_t cull_mode;
        uint32_t normalize_normals;
        uint32_t texture_factor;
        uint32_t line_width;
        uint32_t vertex_blend;
        uint32_t texcoord_index;
        uint32_t bump_env;
        uint32_t border_color;
        uint32_t stencil_fail;
        uint32_t fill_mode;
        uint32_t z_enable;
        uint32_t stencil_enable;
        uint32_t multi_sample_anti_alias;
        uint32_t back_buffer_sample_mode;
        uint32_t target_sample_mode;
        uint32_t vertex_constant1;
        uint32_t vertex_constant4;
        uint32_t set_vertex_shader;

        /* d3d8_draw_adapter.c */
        uint32_t draw_up;
        uint32_t draw_vertices;
        uint32_t draw_indexed;
        uint32_t pixel_create;
        uint32_t pixel_delete;
        uint32_t pixel_get;
        uint32_t pixel_set;
        uint32_t pixel_constant;
    } d3d8;

    struct {
        /* dsound_api_adapter.c */
        uint32_t singleton;
        uint32_t root_vtable;
        uint32_t settings_vtable;
        uint32_t settings_init_data;
        uint32_t hrtf_mode_global;
        uint32_t create_device;
        uint32_t public_release;
        uint32_t private_add_ref;
        uint32_t private_release;
        uint32_t use_full_hrtf;
        uint32_t cooperative_level;
        uint32_t speaker_config;
        uint32_t do_work;
        uint32_t unsupported_device[2];

        /* dsound_buffer_adapter.c */
        uint32_t buffer_vtable;
        uint32_t hrtf_bank;
        uint32_t hrtf_map;
        uint32_t center_front;
        uint32_t center;
        uint32_t create_buffer;
        uint32_t buf_release;
        uint32_t buf_private_release;
        uint32_t buf_data;
        uint32_t buf_lock;
        uint32_t buf_unlock;
        uint32_t buf_play;
        uint32_t buf_stop;
        uint32_t buf_stop_ex;
        uint32_t buf_status;
        uint32_t buf_position;
        uint32_t buf_seek;
        uint32_t buf_loop;
        uint32_t buf_frequency;
        uint32_t buf_volume;
        uint32_t buf_headroom;
        uint32_t buf_mix_volumes;
        uint32_t buf_mix_bins;
        uint32_t buf_max_distance;
        uint32_t buf_min_distance;
        uint32_t buf_position_3d;
        uint32_t buf_position_3d_alt;
        uint32_t buf_velocity_3d;
        uint32_t buf_velocity_3d_alt;
        uint32_t buf_distance_factor;
        uint32_t buf_rolloff;

        /* dsound_effects_adapter.c */
        uint32_t effects_seed[2];
        uint32_t fx_download;
        uint32_t fx_download_private;
        uint32_t fx_set_effect_data;
        uint32_t fx_set_effect_data_alt;
        uint32_t fx_commit;
        uint32_t fx_set_listener;
        uint32_t fx_headroom;
        uint32_t fx_set_position;
        uint32_t fx_set_position_alt;
        uint32_t fx_set_velocity;
        uint32_t fx_set_velocity_alt;

        /* dsound_stream_adapter.c */
        uint32_t stream_vtable;
        uint32_t stream_create;
        uint32_t stream_add_ref;
        uint32_t stream_release;
        uint32_t stream_get_info;
        uint32_t stream_get_status;
        uint32_t stream_process;
        uint32_t stream_discontinuity;
        uint32_t stream_flush;
        uint32_t stream_set_headroom;
        uint32_t stream_set_mix_volumes;
        uint32_t stream_flush_ex;
        uint32_t stream_set_mix_bins;
    } dsound;

    struct {
        uint32_t tls_index;
        uint32_t create_fiber;
        uint32_t delete_fiber;
        uint32_t switch_to_fiber;
        uint32_t convert_thread_to_fiber;
    } fiber;

    struct {
        uint32_t gamepad_device_type;
        uint32_t voice_mic_device_type;
        uint32_t voice_headphone_device_type;
        uint32_t xinit_devices;
        uint32_t xinit_devices_thunk;
        uint32_t xpeek_devices;
        uint32_t xget_devices;
        uint32_t xget_device_changes;
        uint32_t xinput_open;
        uint32_t xinput_close;
        uint32_t xinput_get_capabilities;
        uint32_t xinput_get_state;
        uint32_t xinput_set_state;
    } input;

    struct {
        uint32_t function_table;
        uint32_t create;
        uint32_t destroy;
        uint32_t start_file;
        uint32_t stop;
        uint32_t get_status;
        uint32_t set_pause;
        uint32_t set_volume;
        uint32_t get_adx_handle;
        uint32_t set_audio;
        uint32_t get_frame;
        uint32_t release_frame;
        uint32_t set_output_size;
        uint32_t convert_frame;
        uint32_t set_subtitle_channel;
        uint32_t get_subtitle;
    } mwply;
} RecompXdk5849Config;

extern const RecompXdk5849Config recomp_xdk5849_doa2u;

/* The draw path reads this on every guest state access, so it stays inline. */
extern const RecompXdk5849Config *recomp_xdk5849_active;
static inline const RecompXdk5849Config *recomp_xdk5849_config(void) { return recomp_xdk5849_active; }
void recomp_xdk5849_set_config(const RecompXdk5849Config *config);

#ifdef __cplusplus
}
#endif

#endif
