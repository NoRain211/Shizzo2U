/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOA2U_RECOMP_CUSTOM_STAGE_SOUNDS_H
#define DOA2U_RECOMP_CUSTOM_STAGE_SOUNDS_H

#include "audio_output.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A custom stage's own sounds: what breaks, splashes and falls on it, and what is heard there all the time.
   They are WAV files in the stage's folder, mixed here to one stereo host output slot. Host audio only: no
   guest memory is read or written. Call everything on the runtime thread. */

enum {
    CUSTOM_SOUND_EVENT_MAX = 32,
    CUSTOM_SOUND_AMBIENCE_MAX = 16,
    CUSTOM_SOUND_FILE_MAX = 8,
    CUSTOM_SOUND_NAME_SIZE = 64,
    CUSTOM_SOUND_RATE = 48000,
    CUSTOM_SOUND_FILE_BYTES = 0x400000,  /* 21 s of stereo */
    CUSTOM_SOUND_BANK_BYTES = 0x2000000, /* of samples a stage */
    CUSTOM_SOUND_BANKS = 2,              /* a stage and the one below it are loaded together */
    CUSTOM_SOUND_VOICE_MAX = 24,
    CUSTOM_SOUND_MIX_MAX = CUSTOM_SOUND_RATE / 10, /* frames a pump sends at most */
    /* After the last slot audio_output.h has for others. */
    CUSTOM_SOUND_SLOT = RECOMP_AUDIO_OUTPUT_HOST_VOICE_SLOT_BASE + RECOMP_AUDIO_OUTPUT_HOST_VOICE_SLOTS,
};

typedef struct CustomSound {
    char files[CUSTOM_SOUND_FILE_MAX][CUSTOM_SOUND_NAME_SIZE]; /* one of them plays: 16-bit 48 kHz, mono or stereo */
    unsigned file_count;
    float volume;     /* 1: as loud as the game plays its own sounds */
    float pitch;      /* semitones it varies either way */
    float near_range; /* metres of full volume from the camera */
    float range;      /* where only far_volume of it is left; 0: as loud everywhere */
    float far_volume;
    float pos[3];
    bool has_pos;     /* ambience only: without a place it is all around */
    float every[2];   /* ambience only: seconds between two plays, at random; 0, 0: a loop */
} CustomSound;

typedef struct CustomSoundEvent {
    char name[CUSTOM_SOUND_NAME_SIZE];
    CustomSound sound;
} CustomSoundEvent;

typedef struct CustomStageSounds {
    CustomSoundEvent events[CUSTOM_SOUND_EVENT_MAX];
    CustomSound ambience[CUSTOM_SOUND_AMBIENCE_MAX];
    unsigned event_count, ambience_count;
} CustomStageSounds;

/* Whether every value of a sound from a manifest is in range. */
bool custom_sound_valid(const CustomSound *sound);
/* An event's index by its name, or -1. */
int custom_stage_sounds_event(const CustomStageSounds *sounds, const char *name);

/* Reads a stage's files into a bank, at its loading screen; the same stage again is left as it is. NULL or an
   empty config frees the bank. A file that cannot be used is reported and left out. */
void custom_stage_sounds_load(unsigned bank, const CustomStageSounds *sounds, const char *folder);
void custom_stage_sounds_unload(void);
/* The bank of the stage on screen, or -1: its ambience runs and its events play. What the other one has
   started plays on. */
void custom_stage_sounds_show(int bank);
void custom_stage_sounds_play(unsigned event, const float pos[3]);
/* The same by the event's name; one that the stage does not have, or "", is silent. */
void custom_stage_sounds_play_named(const char *name, const float pos[3]);
/* A sound of what moves: carrier is its number, from 1 on. What plays for a carrier follows its last place. A loop
   starts once and lasts while it is asked for again, every update. False if the stage does not have the event. */
bool custom_stage_sounds_carry(const char *name, unsigned carrier, const float pos[3], bool loop);
/* The camera's place and the unit vector to its right, in stage space. */
void custom_stage_sounds_listener(const float eye[3], const float right[3]);
/* The game's S.E. Volume option (0-100) and recomp_dsound_buffer_mix_hint's mute. That hint's volume is no use
   here: it is the last effect's own, so a loop would jump with every punch. */
void custom_stage_sounds_set_mix(unsigned effects_volume, bool muted);
/* Set before each rollback session frame, first run or not: what a frame has played before does not play again
   when it runs again. UINT32_MAX ends the session. */
void custom_stage_sounds_set_rollback_frame(uint32_t frame);
/* Once a presented frame: sends what has become due by now_ms (recomp_host_monotonic_ms). Everything waits
   while paused. */
void custom_stage_sounds_pump(double now_ms, bool paused);

/* ---- Pure helpers ---------------------------------------------------------- */

typedef struct CustomSoundClip {
    int16_t *pcm;
    uint32_t frames, channels;
} CustomSoundClip;

/* Takes a 16-bit 48 kHz mono or stereo WAV apart; false for anything else. The samples are a copy. */
bool custom_sound_parse_wav(const uint8_t *data, size_t size, CustomSoundClip *clip);
/* The left and right gain of a sound at pos. A stereo one only gets quieter. */
void custom_sound_gains(const CustomSound *sound, const float *pos, uint32_t channels, const float eye[3],
    const float right[3], float gains[2]);
/* Adds frames of a clip to stereo samples, from *at (32.32 fixed point) in steps of step, while the gains go
   from from to to. False once a clip that does not loop has ended. */
bool custom_sound_mix(const CustomSoundClip *clip, uint64_t *at, uint64_t step, bool loop, const float from[2],
    const float to[2], float *out, uint32_t frames);

#ifdef __cplusplus
}
#endif

#endif
