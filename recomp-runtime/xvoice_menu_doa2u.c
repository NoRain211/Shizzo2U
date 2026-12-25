/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "xvoice_adapter.h"

#include "kernel_abi.h"

/* Online Settings' VOICE OUTPUT row in DOA2U (voice_settings page, built by
   0x79a90). Its choice list at 0x679860 holds a count, a value-to-slot map
   at +4, a slot-to-value map at +0x1d, and text ID arrays at +0x3c (the row
   draw, 0x7dd80) and +0x40 (0x77de0), both 0x414064 = {XBOX COMMUNICATOR,
   SPEAKER}. live_voice_settings_update (0x2b1e90) steps the profile byte
   0x7ef8e0 + 0xabf5 (saved in ups.dat) with menu_wrap_index (0x2ac340, cdecl
   byte *, dir, lo, hi) and applies it with voicemail_set_speaker (0x2a6a50,
   cdecl value), which writes g_voice_output (0xf24b08) and routes each
   talker (remote_talker_apply_routing 0x2a65c0: 0 headset, else speaker). */
enum {
    VOICE_OUTPUT_CHOICES = 0x00679860u,
    VOICE_OUTPUT_RETAIL_TEXT = 0x00414064u,
    VOICE_OUTPUT_PROFILE = 0x007fa4d5u,
    VOICE_OUTPUT_SPEAKER = 1u,
    VOICE_OUTPUT_OFF = 2u,
    TEXT_OFF = 0x269u,
    TEXT_XBOX_COMMUNICATOR = 0x27bu,
    TEXT_SPEAKER = 0x27cu,
};

extern void sub_00079A90(void);
extern void sub_002A6A50(void);
extern void sub_002AC340(void);

/* Gives VOICE OUTPUT a third choice, OFF (text 0x269, already localized),
   once per boot: the list sits in the image's data, which a reboot reloads.
   The custom voice mask page (0x79c30) also hands this list to its PITCH
   SCALE slider, with values up to 100 that already index past it. */
static void voice_output_add_off(void)
{
    const uint32_t list = VOICE_OUTPUT_CHOICES;
    if (*recomp_memory_u32(list + 0x3cu) != VOICE_OUTPUT_RETAIL_TEXT) return;
    const uint32_t text = recomp_kernel_allocate_pool(12u);
    if (text == 0u) return;
    *recomp_memory_u32(text + 0u) = TEXT_XBOX_COMMUNICATOR;
    *recomp_memory_u32(text + 4u) = TEXT_SPEAKER;
    *recomp_memory_u32(text + 8u) = TEXT_OFF;
    *recomp_memory(list, 1u) = 3u;
    *recomp_memory(list + 0x04u + VOICE_OUTPUT_OFF, 1u) = VOICE_OUTPUT_OFF;
    *recomp_memory(list + 0x1du + VOICE_OUTPUT_OFF, 1u) = VOICE_OUTPUT_OFF;
    *recomp_memory_u32(list + 0x3cu) = text;
    *recomp_memory_u32(list + 0x40u) = text;
}

/* 0x79a90 builds the voice_settings page (thiscall, ret 0). */
static void voice_settings_build(void)
{
    voice_output_add_off();
    sub_00079A90();
}

/* menu_wrap_index wraps the VOICE OUTPUT byte over 0..1; it wraps over 0..2. */
static void menu_wrap_index(void)
{
    const uint32_t esp = recomp_runtime.registers.esp;
    if (*recomp_memory_u32(esp + 4u) == VOICE_OUTPUT_PROFILE && *recomp_memory_u32(esp + 12u) == 0u &&
        *recomp_memory_u32(esp + 16u) == VOICE_OUTPUT_SPEAKER)
        *recomp_memory_u32(esp + 16u) = VOICE_OUTPUT_OFF;
    sub_002AC340();
}

/* The game applies OFF as SPEAKER, so its XHV calls (voicemail_start_play
   0x2a6c90 also hands g_voice_output to XHV) only ever see 0 or 1; the host
   then silences every voice output (recomp_voice_output_off). Also patches
   0x679860 here so readers running before voice_settings_build see OFF. */
static void voicemail_set_speaker(void)
{
    voice_output_add_off();
    uint32_t *value = recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    if (*value == VOICE_OUTPUT_OFF) *value = VOICE_OUTPUT_SPEAKER;
    sub_002A6A50();
}

RecompFunction recomp_xvoice_doa2u_menu_lookup(uint32_t guest_address)
{
    switch (guest_address) {
    case 0x00079a90u: return voice_settings_build;
    case 0x002ac340u: return menu_wrap_index;
    case 0x002a6a50u: return voicemail_set_speaker;
    default: return NULL;
    }
}
