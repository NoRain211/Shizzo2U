/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_sounds.h"

#include "custom_stage_bundle.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void expect(const char *name, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

/* ---- The host audio output and the stage folder, as the runner has them ---- */

static float last[CUSTOM_SOUND_MIX_MAX * 2];
static uint32_t last_frames, submits, resets;
static int32_t last_volume;
void recomp_audio_output_submit(uint32_t slot, const uint8_t *pcm, uint32_t bytes, uint32_t rate,
    uint32_t channels, uint32_t bits, int32_t volume)
{
    if (slot != CUSTOM_SOUND_SLOT || rate != 48000u || channels != 2u || bits != 32u || bytes % 8u != 0u ||
        bytes == 0u || bytes > sizeof last || bytes > 160000u) abort();
    memcpy(last, pcm, bytes);
    last_frames = bytes / 8u;
    last_volume = volume;
    ++submits;
}
void recomp_audio_output_reset_voice(uint32_t slot)
{
    if (slot != CUSTOM_SOUND_SLOT) abort();
    ++resets;
}

uint32_t custom_stage_le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put16(uint8_t *at, unsigned value) { at[0] = (uint8_t)value; at[1] = (uint8_t)(value >> 8); }
static void put32(uint8_t *at, uint32_t value) { put16(at, value & 0xffffu); put16(at + 2, value >> 16); }

/* A WAV of one constant sample. */
static uint8_t *make_wav(uint32_t frames, unsigned channels, int sample, size_t *size)
{
    const uint32_t bytes = frames * 2u * channels;
    uint8_t *wav = calloc(1u, 44u + bytes);
    memcpy(wav, "RIFF", 4);
    put32(wav + 4, 36u + bytes);
    memcpy(wav + 8, "WAVEfmt ", 8);
    put32(wav + 16, 16u);
    put16(wav + 20, 1u);
    put16(wav + 22, channels);
    put32(wav + 24, 48000u);
    put32(wav + 28, 96000u * channels);
    put16(wav + 32, 2u * channels);
    put16(wav + 34, 16u);
    memcpy(wav + 36, "data", 4);
    put32(wav + 40, bytes);
    for (uint32_t i = 0u; i < frames * channels; ++i) put16(wav + 44 + 2u * i, (unsigned)sample & 0xffffu);
    *size = 44u + bytes;
    return wav;
}

static unsigned reads;
uint8_t *custom_stage_read_file(const char *path, size_t limit, size_t *size)
{
    ++reads;
    const char *name = strrchr(path, '/') + 1;
    uint8_t *data = NULL;
    if (strcmp(name, "hit.wav") == 0) data = make_wav(4800u, 1u, 16384, size);
    else if (strcmp(name, "soft.wav") == 0) data = make_wav(4800u, 1u, 8192, size);
    else if (strcmp(name, "loop.wav") == 0) data = make_wav(1000u, 2u, 3277, size);
    else if (strcmp(name, "long.wav") == 0) data = make_wav(2100000u, 1u, 1, size) /* over 4 MB */;
    if (data != NULL && *size > limit) {
        free(data);
        return NULL;
    }
    return data;
}

/* ---- Helpers ---------------------------------------------------------------- */

static CustomSound sound(const char *file, float volume)
{
    CustomSound s;
    memset(&s, 0, sizeof s);
    strcpy(s.files[0], file);
    s.file_count = 1u;
    s.volume = volume;
    return s;
}

static double now = 1000.0;
/* A 60 Hz frame; the loudest left sample it sent. */
static float frame(bool paused)
{
    now += 1000.0 / 60.0;
    const uint32_t before = submits;
    custom_stage_sounds_pump(now, paused);
    if (submits == before) return -1.0f;
    float peak = 0.0f;
    for (uint32_t i = 0u; i < last_frames; ++i) peak = fmaxf(peak, fabsf(last[2u * i]));
    return peak;
}
static float frames(unsigned count)
{
    float peak = 0.0f;
    for (unsigned i = 0u; i < count; ++i) peak = frame(false);
    return peak;
}
static int close_to(float a, float b) { return fabsf(a - b) < 0.01f; }

static const float HERE[3] = {0.0f, 0.0f, 0.0f}, RIGHT[3] = {1.0f, 0.0f, 0.0f};
static const float CENTRE = 0.70711f;

static CustomStageSounds stage;
static void two_events(void)
{
    memset(&stage, 0, sizeof stage);
    strcpy(stage.events[0].name, "stall");
    stage.events[0].sound = sound("hit.wav", 1.0f);
    strcpy(stage.events[1].name, "cart");
    stage.events[1].sound = sound("soft.wav", 1.0f);
    stage.event_count = 2u;
}

/* ---- Tests ------------------------------------------------------------------ */

static void test_wav(void)
{
    size_t size;
    uint8_t *wav = make_wav(10u, 2u, -5, &size);
    CustomSoundClip clip;
    expect("a stereo wav parses", custom_sound_parse_wav(wav, size, &clip) && clip.frames == 10u &&
        clip.channels == 2u && clip.pcm[19] == -5);
    free(clip.pcm);
    int refused = 1;
    for (size_t cut = 0u; cut < size; ++cut) {
        uint8_t *part = malloc(cut + 1u); /* its own block, so a read past it shows */
        memcpy(part, wav, cut);
        if (custom_sound_parse_wav(part, cut, &clip)) refused = 0;
        free(part);
    }
    expect("a truncated wav is refused", refused);
    static const struct { unsigned at, value; } bad[] = {{20u, 3u}, {22u, 0u}, {22u, 6u}, {24u, 44100u}, {34u, 8u},
        {16u, 4u}, {16u, 0xffffu}, {42u, 0xffffu}};
    for (unsigned i = 0u; i < sizeof bad / sizeof bad[0]; ++i) {
        uint8_t copy[84];
        memcpy(copy, wav, sizeof copy);
        put16(copy + bad[i].at, bad[i].value);
        expect("another format is refused", !custom_sound_parse_wav(copy, size, &clip) && clip.pcm == NULL);
    }
    put32(wav + 40, 0u);
    expect("an empty wav is refused", !custom_sound_parse_wav(wav, size, &clip));
    free(wav);
}

static void test_valid(void)
{
    CustomSound s = sound("hit.wav", 1.0f);
    expect("a plain sound is valid", custom_sound_valid(&s));
    static const char *const names[] = {"", ".", "..", "../hit.wav", "a/b.wav", "a\\b.wav", "c:hit.wav"};
    for (unsigned i = 0u; i < sizeof names / sizeof names[0]; ++i) {
        s = sound(names[i], 1.0f);
        expect("a name outside the folder is refused", !custom_sound_valid(&s));
    }
    s = sound("hit.wav", 1.0f);
    memset(s.files[0], 'a', sizeof s.files[0]);
    expect("a name without an end is refused", !custom_sound_valid(&s));
    s = sound("hit.wav", NAN);
    expect("no number is refused", !custom_sound_valid(&s));
    s = sound("hit.wav", 1.0f);
    s.file_count = CUSTOM_SOUND_FILE_MAX + 1u;
    expect("too many files are refused", !custom_sound_valid(&s));
    s = sound("hit.wav", 1.0f);
    s.near_range = 20.0f;
    s.range = 10.0f;
    expect("a range nearer than near is refused", !custom_sound_valid(&s));
    s.range = 0.0f;
    s.pos[1] = INFINITY;
    expect("an endless place is refused", !custom_sound_valid(&s));
}

static void test_gains(void)
{
    CustomSound s = sound("hit.wav", 0.5f);
    s.near_range = 20.0f;
    s.range = 220.0f;
    s.far_volume = 0.2f;
    float g[2];
    const float eye[3] = {10.0f, 5.0f, 0.0f};
    custom_sound_gains(&s, NULL, 1u, eye, RIGHT, g);
    expect("no place: as loud on both sides", g[0] == 0.5f && g[1] == 0.5f);
    const float ahead[3] = {10.0f, 5.0f, 10.0f};
    custom_sound_gains(&s, ahead, 1u, eye, RIGHT, g);
    expect("near and ahead: the middle", close_to(g[0], 0.5f * CENTRE) && close_to(g[1], g[0]));
    const float right[3] = {20.0f, 5.0f, 0.0f};
    custom_sound_gains(&s, right, 1u, eye, RIGHT, g);
    expect("right: louder there, not gone here, and as loud in all",
        g[1] > g[0] && g[0] > 0.1f && close_to(g[0] * g[0] + g[1] * g[1], 0.25f));
    const float halfway[3] = {10.0f, 5.0f, 120.0f}, away[3] = {10.0f, 5.0f, 9000.0f};
    custom_sound_gains(&s, halfway, 2u, eye, RIGHT, g);
    expect("halfway: linear, and stereo is not turned", close_to(g[0], 0.5f * 0.6f) && g[0] == g[1]);
    custom_sound_gains(&s, away, 2u, eye, RIGHT, g);
    expect("away: the far volume", close_to(g[0], 0.5f * 0.2f));
    custom_sound_gains(&s, eye, 1u, eye, RIGHT, g);
    expect("at the camera: the middle", close_to(g[0], g[1]) && g[0] > 0.0f);
}

static void test_mix(void)
{
    int16_t pcm[4] = {0, 16384, 0, -16384};
    const CustomSoundClip clip = {pcm, 4u, 1u};
    const float full[2] = {1.0f, 0.5f};
    float out[16] = {0};
    uint64_t at = 0u;
    expect("a clip ends", !custom_sound_mix(&clip, &at, UINT64_C(1) << 32, false, full, full, out, 8u));
    expect("its samples, by gain", out[2] == 0.5f && out[3] == 0.25f && out[6] == -0.5f && out[8] == 0.0f);
    memset(out, 0, sizeof out);
    at = 0u;
    expect("a loop does not end", custom_sound_mix(&clip, &at, UINT64_C(1) << 32, true, full, full, out, 8u));
    expect("and starts again", out[10] == 0.5f && out[14] == -0.5f);
    memset(out, 0, sizeof out);
    at = 0u;
    custom_sound_mix(&clip, &at, UINT64_C(1) << 31, true, full, full, out, 8u);
    expect("half as fast: between the samples", out[2] == 0.25f && out[4] == 0.5f && out[14] == -0.25f);
}

static void test_playing(void)
{
    two_events();
    custom_stage_sounds_load(0u, &stage, "stages/market");
    expect("reads its files once", reads == 2u);
    custom_stage_sounds_load(0u, &stage, "stages/market");
    expect("and not again for the same stage", reads == 2u);
    expect("events by name", custom_stage_sounds_event(&stage, "cart") == 1 &&
        custom_stage_sounds_event(&stage, "gong") == -1);
    custom_stage_sounds_play(0u, HERE);
    expect("nothing plays before the stage shows", frame(false) == -1.0f);
    custom_stage_sounds_show(0);
    expect("silence is not sent", frame(false) == -1.0f && submits == 0u);
    custom_stage_sounds_listener(HERE, RIGHT);
    custom_stage_sounds_set_mix(50u, false);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("a hit sounds, at the game's volume", close_to(frame(false), 0.5f * CENTRE) && last_volume == -1602);
    expect("from its first sample", close_to(last[0], 0.5f * CENTRE));
    expect("and for 100 ms", frames(3u) > 0.3f && frames(3u) == -1.0f);
    frames(3u);
    frame(true);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    frame(false);
    expect("so it is after a pause", close_to(last[0], 0.5f * CENTRE));
    frames(12u);
    custom_stage_sounds_play(7u, HERE);
    expect("no such event: silence", frames(2u) == -1.0f);
    for (unsigned i = 0u; i < 100u; ++i) custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("voices are bounded", close_to(frame(false), CUSTOM_SOUND_VOICE_MAX * 0.5f * CENTRE));
    now += 5000.0; /* a load that held the game up */
    frame(false);
    expect("a held-up game sends 100 ms at most", last_frames == CUSTOM_SOUND_MIX_MAX);
    frames(12u);
}

static void test_carried(void)
{
    static const float AWAY[3] = {1000.0f, 0.0f, 0.0f};
    expect("no such event is not carried", !custom_stage_sounds_carry("gong", 1u, HERE, true));
    for (unsigned i = 0u; i < 30u; ++i) { /* three times as long as the clip */
        expect("a loop is", custom_stage_sounds_carry("cart", 1u, HERE, true));
        frame(false);
    }
    const float near_by = frame(false);
    expect("a carried loop goes on, once", near_by > 0.1f && near_by < 0.4f);
    expect("and ends when it is not asked for", frames(6u) > 0.1f && frames(20u) <= 0.0f);
    custom_stage_sounds_carry("cart", 1u, HERE, false);
    frame(false);
    custom_stage_sounds_carry("cart", 2u, AWAY, false);
    const float both = frame(false);
    custom_stage_sounds_carry("cart", 1u, AWAY, true); /* moves what the first one plays, and starts its loop */
    frame(false);
    expect("a carrier's sounds move with it", frame(false) <= both);
    frames(40u);
}

static void test_rollback(void)
{
    custom_stage_sounds_set_rollback_frame(50u);
    custom_stage_sounds_play(0u, HERE);
    custom_stage_sounds_set_rollback_frame(51u);
    custom_stage_sounds_set_rollback_frame(50u); /* runs again */
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("a frame run again does not sound twice", close_to(frame(false), 0.5f * CENTRE));
    custom_stage_sounds_set_rollback_frame(50u);
    custom_stage_sounds_play(0u, HERE);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("a second one of its kind in that frame does", close_to(frame(false), 2.0f * 0.5f * CENTRE));
    frames(12u);
    custom_stage_sounds_set_rollback_frame(50u);
    custom_stage_sounds_play(1u, HERE);
    frame(false);
    expect("so does what only the corrected run has", close_to(frame(false), 0.25f * CENTRE));
    frames(12u);
    custom_stage_sounds_set_rollback_frame(UINT32_MAX);
    custom_stage_sounds_play(0u, HERE);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("outside a session everything sounds", close_to(frame(false), 0.5f * 2.0f * CENTRE));
    frames(12u);
}

static void test_ambience(void)
{
    memset(&stage, 0, sizeof stage);
    stage.ambience[0] = sound("loop.wav", 1.0f);
    stage.ambience_count = 1u;
    custom_stage_sounds_load(1u, &stage, "stages/beach");
    expect("the other stage's ambience is silent", frames(3u) == -1.0f);
    custom_stage_sounds_show(1);
    const float early = frames(3u);
    expect("ambience comes up", early > 0.0f && early < 0.05f);
    expect("and goes on", close_to(frames(60u), 0.1f));
    frame(true);
    expect("a pause ends it without a jump", fabsf(last[2u * (last_frames - 1u)]) < 0.03f);
    frame(true);
    expect("and sends nothing more", frame(true) == -1.0f && frame(true) == -1.0f);
    frames(3u);
    expect("until the game goes on", close_to(frame(false), 0.1f));
    custom_stage_sounds_set_mix(100u, true);
    frames(3u);
    expect("mute", frame(false) == -1.0f);
    custom_stage_sounds_set_mix(0u, false);
    expect("unmute", close_to(frames(4u), 0.1f));
    expect("no effects volume: silence", last_volume == -10000);
    custom_stage_sounds_set_mix(900u, false);
    frame(false);
    expect("the option ends at 100", last_volume == -1000);
    custom_stage_sounds_show(0);
    expect("the stage goes, and its ambience after it", frame(false) > 0.0f && frames(15u) == -1.0f);

    two_events();
    stage.ambience[0] = sound("hit.wav", 1.0f);
    stage.ambience[0].every[0] = 1.0f;
    stage.ambience[0].every[1] = 2.0f;
    stage.ambience_count = 1u;
    custom_stage_sounds_load(1u, &stage, "stages/awnings");
    custom_stage_sounds_show(1);
    unsigned plays = 0u;
    float before = 0.0f;
    for (unsigned i = 0u; i < 3600u; ++i) {
        const float level = frame(false);
        plays += level > 0.0f && before == 0.0f;
        before = level;
    }
    expect("a sound now and then", plays >= 28u && plays <= 62u);
}

static void test_refused(void)
{
    two_events();
    strcpy(stage.events[0].sound.files[0], "gone.wav");
    strcpy(stage.events[0].sound.files[1], "long.wav");
    strcpy(stage.events[0].sound.files[2], "soft.wav");
    stage.events[0].sound.file_count = 3u;
    strcpy(stage.events[1].sound.files[0], "../hit.wav");
    reads = 0u;
    custom_stage_sounds_load(0u, &stage, "stages/bad");
    expect("a name outside the folder is not read", reads == 3u);
    custom_stage_sounds_show(0);
    frames(20u);
    custom_stage_sounds_play(1u, HERE);
    expect("and does not play", frames(2u) == -1.0f);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    expect("the one file that is there does", close_to(frame(false), 0.25f * CENTRE));
    custom_stage_sounds_load(0u, NULL, NULL);
    expect("a bank that goes takes its sounds along", frames(2u) == -1.0f);
    custom_stage_sounds_play(0u, HERE);
    expect("and its events", frames(2u) == -1.0f);
    stage.event_count = CUSTOM_SOUND_EVENT_MAX + 1u;
    reads = 0u;
    custom_stage_sounds_load(0u, &stage, "stages/bad");
    expect("too many events are refused", reads == 0u);
    custom_stage_sounds_load(CUSTOM_SOUND_BANKS, &stage, "stages/bad");
    custom_stage_sounds_show(99);
    two_events();
    custom_stage_sounds_load(0u, &stage, "stages/market");
    custom_stage_sounds_show(0);
    custom_stage_sounds_play(0u, HERE);
    frame(false);
    frame(false);
    custom_stage_sounds_unload();
    expect("nothing is left", resets == 1u && frames(2u) == -1.0f);
}

int main(void)
{
    test_wav();
    test_valid();
    test_gains();
    test_mix();
    test_playing();
    test_carried();
    test_rollback();
    test_ambience();
    test_refused();
    if (failures == 0) printf("custom stage sounds: ok\n");
    return failures != 0;
}
