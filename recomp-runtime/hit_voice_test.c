/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "hit_voice.h"

#include "audio_output.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#endif

static int failures;
static void expect(const char *name, int ok)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
static uint8_t ram[0x100];
static uint8_t stack[0x40];
static uint8_t mode_state; /* 0x8a56d0 */
static uint8_t shown[4], ring[0x24]; /* 0x87ae2c; 0x8a7ee0.. (length +0xc, write +0x18, held +0x20) */
enum { BASE = 0x0087ae30u, STACK = 0x00100000u };
static uint32_t ram_u32_at_esp(uint32_t offset)
{
    const uint8_t *at = stack + (recomp_runtime.registers.esp + offset - STACK);
    return at[0] | at[1] << 8 | at[2] << 16 | (uint32_t)at[3] << 24;
}
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    if (address >= STACK && address + width <= STACK + sizeof stack) return stack + (address - STACK);
    if (address == 0x008a56d0u && width == 1u) return &mode_state;
    if (address >= 0x0087ae2cu && address + width <= 0x0087ae30u) return shown + (address - 0x0087ae2cu);
    if (address >= 0x008a7ee0u && address + width <= 0x008a7f04u) return ring + (address - 0x008a7ee0u);
    if (address < BASE || address + width > BASE + sizeof ram) {
        fprintf(stderr, "unexpected read %08x\n", address);
        abort();
    }
    return ram + (address - BASE);
}

/* As 0x119420: each side's landed damage leaves its life and is cleared. */
void sub_00119420(void)
{
    for (unsigned side = 0; side < 2u; ++side) {
        uint8_t *block = ram + 0x24u + side * 0x94u;
        const unsigned life = block[0] | block[1] << 8, hit = block[2] | block[3] << 8;
        const unsigned left = hit >= life ? 0u : life - hit;
        block[0] = (uint8_t)left;
        block[1] = (uint8_t)(left >> 8);
        block[2] = block[3] = 0u;
    }
}

uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return (uint32_t *)(void *)recomp_memory(address, 4u);
}

void recomp_ko_replay_note_ko(unsigned side) { (void)side; }

/* As 0x10ce60(side): the base damage of the hit the side takes, in al. */
static uint8_t test_base[2];
void sub_0010CE60(void)
{
    const uint32_t side = ram_u32_at_esp(4u);
    recomp_runtime.registers.eax = (recomp_runtime.registers.eax & ~0xffu) | (side < 2u ? test_base[side] : 0u);
}

static unsigned submits[2], resets[2], routing_calls[2], first_bytes;
static int32_t last_volume[2];
static uint32_t test_speakers = 2u;
static int test_allow_wet = 1;
static float last_dry[2][18], last_wet[2][6];
static uint32_t last_channels[2], last_bits[2], last_route_channels[2];
static uint32_t submitted_bytes[2];
static const uint8_t *last_pcm;
uint32_t recomp_audio_output_speakers(void) { return test_speakers; }
int recomp_audio_output_set_voice_routing(uint32_t slot, uint32_t channels, const float *dry, const float *wet)
{
    if (slot < RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT || slot > RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + 1u ||
        (channels != 1u && channels != 3u) || dry == NULL || wet == NULL) abort();
    if (!test_allow_wet) {
        for (uint32_t i = 0; i < channels * 2u; ++i)
            if (wet[i] != 0.0f) return 0;
    }
    const unsigned side = slot - RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT;
    ++routing_calls[side];
    last_route_channels[side] = channels;
    memset(last_dry[side], 0, sizeof last_dry[side]);
    memset(last_wet[side], 0, sizeof last_wet[side]);
    memcpy(last_dry[side], dry, channels * test_speakers * sizeof *dry);
    memcpy(last_wet[side], wet, channels * 2u * sizeof *wet);
    return 1;
}
void recomp_audio_output_submit(uint32_t slot, const uint8_t *pcm, uint32_t bytes, uint32_t rate,
    uint32_t channels, uint32_t bits, int32_t volume)
{
    last_pcm = pcm;
    const int valid_mono = channels == 1u && bits == 16u && bytes % 2u == 0u;
    const int valid_hrtf = channels == 3u && bits == 32u && bytes % 12u == 0u;
    if (slot < RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT || slot > RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + 1u ||
        rate != 48000u || (!valid_mono && !valid_hrtf) || bytes == 0u) abort();
    const unsigned side = slot - RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT;
    if (submits[side]++ == 0u) first_bytes = bytes;
    last_channels[side] = channels;
    last_bits[side] = bits;
    last_volume[side] = volume;
    submitted_bytes[side] = bytes;
}
void recomp_audio_output_reset_voice(uint32_t slot) { ++resets[slot - RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT]; }

static void put16(uint8_t *at, unsigned value) { at[0] = (uint8_t)value; at[1] = (uint8_t)(value >> 8); }
static void put32(uint8_t *at, uint32_t value) { put16(at, value & 0xffffu); put16(at + 2, value >> 16); }

/* As 0xffd90(frame, side): a spectator's stream frame sets the side's life. */
static unsigned stream_life;
void sub_000FFD90(void) { put16(ram + 0x24u + ram_u32_at_esp(8u) * 0x94u, stream_life); }

/* A mono 48 kHz 16-bit WAV of `frames` silent frames. */
static void write_wav_sample(const char *path, uint32_t frames, int16_t sample)
{
    uint8_t header[44] = "RIFF....WAVEfmt ";
    put32(header + 4, 36u + frames * 2u);
    put32(header + 16, 16u);
    put16(header + 20, 1u);
    put16(header + 22, 1u);
    put32(header + 24, 48000u);
    put32(header + 28, 96000u);
    put16(header + 32, 2u);
    put16(header + 34, 16u);
    memcpy(header + 36, "data", 4);
    put32(header + 40, frames * 2u);
    FILE *file = fopen(path, "wb");
    if (file == NULL) abort();
    fwrite(header, 1, 44, file);
    for (uint32_t i = 0; i < frames; ++i) {
        fputc((uint16_t)sample & 0xffu, file);
        fputc((uint16_t)sample >> 8u, file);
    }
    fclose(file);
}

static void write_wav(const char *path, uint32_t frames)
{
    write_wav_sample(path, frames, 0);
}

static void land(unsigned side, unsigned life, unsigned damage)
{
    uint8_t *block = ram + 0x24u + side * 0x94u;
    put16(block, life);
    put16(block + 2, damage);
    recomp_hit_voice_lookup_manual(0x00119420u)();
}

static void make_dir(const char *path)
{
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

/* A hit: 0x10ce60 asked for the side's base damage, then 0x119420 lands `damage`. */
static void hit(unsigned side, unsigned life, unsigned base, unsigned damage)
{
    test_base[side] = (uint8_t)base;
    recomp_runtime.registers.esp = STACK + 0x10u;
    stack[0x14] = (uint8_t)side;
    stack[0x15] = stack[0x16] = stack[0x17] = 0u;
    recomp_hit_voice_lookup_manual(0x0010ce60u)();
    land(side, life, damage);
}

static void spectate(unsigned side, unsigned life)
{
    stream_life = life;
    recomp_runtime.registers.esp = STACK + 0x10u;
    memset(stack + 0x14, 0, 8u);
    stack[0x18] = (uint8_t)side;
    recomp_hit_voice_lookup_manual(0x000ffd90u)();
}

int main(void)
{
    /* The 16 fighters (15 stock + Christie) and their DOA4 banks; no others. */
    const unsigned ids[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 12, 13, 17, 20, 21, 24};
    const char *names[16] = {"zac", "tin", "jan", "ein", "ryu", "kas", "gen", "hel", "leo", "bas",
        "lei", "aya", "tng", "cri", "kor", "bay"};
    for (unsigned i = 0; i < 16u; ++i)
        expect(names[i], recomp_hit_voice_prefix((uint8_t)ids[i]) != NULL &&
            strcmp(recomp_hit_voice_prefix((uint8_t)ids[i]), names[i]) == 0);
    expect("no clone", recomp_hit_voice_prefix(10u) == NULL && recomp_hit_voice_prefix(25u) == NULL &&
        recomp_hit_voice_prefix(255u) == NULL);

    RecompHitVoiceTuning tuning;
    recomp_hit_voice_default_tuning(&tuning);
    expect("levels", recomp_hit_voice_level(&tuning, 21u) == 1u && recomp_hit_voice_level(&tuning, 22u) == 2u &&
        recomp_hit_voice_level(&tuning, 34u) == 2u && recomp_hit_voice_level(&tuning, 35u) == 3u);
    expect("meter", recomp_hit_voice_should_grunt(&tuning, 40u, 35u, 1u, 1e9) &&
        !recomp_hit_voice_should_grunt(&tuning, 30u, 35u, 2u, 1e9));
    expect("heavy always", recomp_hit_voice_should_grunt(&tuning, 0u, 46u, 3u, 800.0));
    expect("gap", !recomp_hit_voice_should_grunt(&tuning, 99u, 28u, 3u, 600.0));
    recomp_hit_voice_parse_tuning("# mine\r\nmedium_from = 10\nheavy_from=20\ngap_ms=1500\nheavy_always=0\n"
        "volume_db=-3.5\nmeter_low=50\nmeter_high=40\nbogus=1\nnot a line\n", &tuning);
    expect("tuning read", tuning.medium_from == 10u && tuning.heavy_from == 20u && tuning.gap_ms == 1500u &&
        !tuning.heavy_always && tuning.volume == -350 && tuning.meter_low == 50u && tuning.meter_high == 50u);
    expect("heavy not always", !recomp_hit_voice_should_grunt(&tuning, 0u, 50u, 3u, 1e9));

    expect("kinds", recomp_hit_voice_kind("ayane_HIT_LV1_01.wav") == 1u &&
        recomp_hit_voice_kind("ayane_hit_lv3_02.WAV") == 3u && recomp_hit_voice_kind("ayane_KO_04.wav") == 4u &&
        recomp_hit_voice_kind("KO_01.wav") == 4u && recomp_hit_voice_kind("kokoro_01.wav") == 0u &&
        recomp_hit_voice_kind("ayane_HIT_LV4_01.wav") == 0u && recomp_hit_voice_kind("ayane_KO_01.txt") == 0u);

    for (uint32_t roll = 0u; roll < 2000u; roll += 7u) {
        const unsigned first = recomp_hit_voice_pick(4u, roll, -1);
        expect("in pool", first < 4u);
        expect("no repeat", recomp_hit_voice_pick(4u, roll, (int)first) != first);
    }
    expect("tiny pools", recomp_hit_voice_pick(0u, 9u, -1) == 0u && recomp_hit_voice_pick(1u, 9u, 0) == 0u);

    /* The hook: Kasumi (5) on side 1, with one heavy grunt and one KO cry. */
    const char *root = "hit_voice_test_clips";
    make_dir(root);
    make_dir("hit_voice_test_clips/kas");
    make_dir("hit_voice_test_clips/kas/selections");
    write_wav("hit_voice_test_clips/kas/selections/kasumi_HIT_LV3_01.wav", 24000u);
    write_wav("hit_voice_test_clips/kas/selections/kasumi_KO_01.wav", 96000u);
    write_wav("hit_voice_test_clips/kas/selections/kasumi_KO_02.wav", 90000u);
    recomp_hit_voice_install(root);
    ram[0x01u + 0x94u] = 5u; /* side 1 */
    ram[0x01u] = 99u;        /* side 0: no bank */
    for (unsigned i = 0u; i < 20u; ++i) land(0u, 200u, 60u);
    expect("unknown character silent", submits[0] == 0u);
    /* The replay ring: full, written at 0 when the fight below starts. */
    put16(ring + 0xc, 300u);
    put16(ring + 0x20, 300u);
    put16(ring + 0x18, 0u);
    recomp_hit_voice_frame();
    /* Scaled to 18, but a 40 base damage move: heavy, so it grunts at once. */
    struct timespec before, after;
    timespec_get(&before, TIME_UTC);
    hit(1u, 200u, 40u, 18u);
    timespec_get(&after, TIME_UTC);
    /* The first send is the 4000-frame lead plus what played since the grunt
       started, 48 frames a millisecond: at most the time hit() took, plus one. */
    double took_ms = (double)(after.tv_sec - before.tv_sec) * 1000.0 +
        (double)(after.tv_nsec - before.tv_nsec) / 1e6;
    if (took_ms < 0.0) took_ms = 0.0; /* the wall clock stepped back */
    expect("heavy base grunts", submits[1] >= 1u && first_bytes >= 4000u * 2u &&
        first_bytes <= (4000u + (unsigned)(took_ms * 48.0) + 1u) * 2u && resets[1] == 0u);
    for (unsigned i = 0u; i < 20u; ++i) hit(1u, 200u, 40u, 18u);
    expect("gap holds", resets[1] == 0u);
    recomp_hit_voice_advance_clock(800.0);
    hit(1u, 200u, 40u, 18u);
    expect("grunts again after the gap", resets[1] == 1u);
    const uint8_t *grunt_pcm = last_pcm;
    for (unsigned write = 1u; write <= 92u; ++write) { /* the ring on to the KO */
        put16(ring + 0x18, write);
        recomp_hit_voice_frame();
    }
    hit(1u, 60u, 40u, 60u);
    expect("ko cries", resets[1] == 2u);
    const uint8_t *ko_pcm = last_pcm;
    hit(1u, 50u, 40u, 60u);
    expect("ko not cut", resets[1] == 2u);
    hit(1u, 0u, 40u, 60u);
    expect("juggle after the KO quiet", resets[1] == 2u);
    /* DOA2U's replay, as logged: the KO above landed at ring 92; the ring went
       on to 216, then the replay walked frames 60..299. The KO is frame 175, the
       grunt at ring 0 frame 83. */
    for (unsigned write = 93u; write <= 216u; ++write) {
        put16(ring + 0x18, write);
        recomp_hit_voice_frame();
    }
    recomp_hit_voice_advance_clock(3000.0);
    recomp_hit_voice_pump(); /* the cry has played out */
    unsigned sent = submits[1];
    for (unsigned frame = 60u; frame <= 299u; ++frame) {
        put16(shown, frame);
        recomp_hit_voice_frame();
        if (frame == 82u) expect("replay quiet before the grunt", submits[1] == sent);
        if (frame == 83u) expect("replay grunts as the fight did", submits[1] > sent && last_pcm == grunt_pcm);
        if (frame == 83u) sent = submits[1];
        if (frame == 174u) expect("replay quiet before the KO", resets[1] == 2u || last_pcm != ko_pcm);
        if (frame == 175u) expect("replay cries the KO's clip", last_pcm == ko_pcm);
    }
    /* A new round's recording forgets the last one's voices. */
    put16(ring + 0x20, 1u);
    recomp_hit_voice_frame();
    put16(shown, 0u);
    recomp_hit_voice_frame();
    const unsigned before_off = resets[1];
    recomp_hit_voice_set_choice(0u);
    expect("off stops", resets[1] == before_off + 1u);
    recomp_hit_voice_set_choice(2u);
    recomp_hit_voice_install(root);
    const unsigned before_online = submits[1];
    for (unsigned i = 0u; i < 20u; ++i) land(1u, 200u, 60u);
    expect("online follows the row", submits[1] > before_online);
    /* Rollback rewind: hit voices must behave after a rewind as if the removed
       frames never ran — a removed predicted hit stops playing and frees the
       gap/replay log, a surviving hit keeps playing smoothly without restarting,
       and a newly-landed rerun hit voices once the visible frame resumes. */
    {
        unsigned char *snap = calloc(1u, recomp_hit_voice_state_size());
        expect("hit voice rollback buffer allocated", snap != NULL);
        if (snap != NULL) {
            /* 1. Phantom predicted hit removed by rewind stops audio and restores gap/KO replay. */
            recomp_hit_voice_install(root);
            put16(ring + 0xc, 300u);
            put16(ring + 0x20, 300u);
            put16(ring + 0x18, 0u);
            recomp_hit_voice_frame();
            recomp_hit_voice_advance_clock(2000.0);
            recomp_hit_voice_state_save(snap);
            const unsigned submits_before = submits[1];
            const unsigned resets_before = resets[1];
            recomp_hit_voice_set_rollback_frame(40u, false);
            land(1u, 200u, 60u);
            expect("predicted frame 40 grunts", submits[1] > submits_before);

            /* Rewind to frame 40: move was held, so frame 40 reruns with no hit. */
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(40u, true);
            recomp_hit_voice_frame();
            /* Returning to visible frame 41 cuts the phantom grunt. */
            recomp_hit_voice_set_rollback_frame(41u, false);
            expect("phantom grunt stopped after rewind", resets[1] == resets_before + 1u);
            /* Because last_grunt was rewound, a real hit 1 frame later still grunts. */
            const unsigned submits_after_cut = submits[1];
            land(1u, 200u, 60u);
            expect("real hit after removed phantom hit still grunts", submits[1] > submits_after_cut);

            /* 2. Same hit survives rewind: continues smoothly without cut or double-play. */
            recomp_hit_voice_advance_clock(2000.0);
            recomp_hit_voice_pump();
            recomp_hit_voice_state_save(snap);
            const unsigned before_same_submits = submits[1];
            const unsigned before_same_resets = resets[1];
            recomp_hit_voice_set_rollback_frame(50u, false);
            land(1u, 200u, 60u);
            expect("surviving hit voices on first run", submits[1] > before_same_submits);
            const unsigned after_first_resets = resets[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(50u, true);
            land(1u, 200u, 60u);
            recomp_hit_voice_set_rollback_frame(51u, false);
            /* A replay resets the voice first; more submits are only the clip playing on. */
            expect("surviving hit not cut or replayed on rewind", resets[1] == after_first_resets);

            /* 3. A hit first landed in a hidden rerun frame voices when visible frame resumes. */
            recomp_hit_voice_advance_clock(2000.0);
            recomp_hit_voice_pump();
            recomp_hit_voice_state_save(snap);
            recomp_hit_voice_set_rollback_frame(60u, false);
            const unsigned before_rerun_hit = submits[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(60u, true);
            land(1u, 200u, 60u);
            expect("hidden rerun defers host audio until visible frame", submits[1] == before_rerun_hit);
            recomp_hit_voice_set_rollback_frame(61u, false);
            expect("a hit first landed in a re-run frame voices", submits[1] > before_rerun_hit);

            /* 4. Phantom KO cry removed by rewind stops and does not silence later grunts. */
            recomp_hit_voice_advance_clock(2000.0);
            recomp_hit_voice_pump();
            recomp_hit_voice_state_save(snap);
            recomp_hit_voice_set_rollback_frame(70u, false);
            land(1u, 60u, 60u);
            const unsigned before_ko_cut = resets[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(70u, true);
            recomp_hit_voice_set_rollback_frame(71u, false);
            expect("phantom KO cry stopped after rewind", resets[1] == before_ko_cut + 1u);
            const unsigned before_post_ko_hit = submits[1];
            land(1u, 200u, 60u);
            expect("hit after removed phantom KO still grunts", submits[1] > before_post_ko_hit);

            /* 5. A rewind to a save where a KO cry still played does not bring back one the host has finished. */
            recomp_hit_voice_advance_clock(2000.0);
            recomp_hit_voice_pump();
            recomp_hit_voice_set_rollback_frame(80u, false);
            land(1u, 60u, 60u);
            recomp_hit_voice_state_save(snap);
            recomp_hit_voice_advance_clock(3000.0);
            recomp_hit_voice_pump();
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(81u, true);
            recomp_hit_voice_set_rollback_frame(82u, false);
            const unsigned before_post_cry_hit = submits[1];
            land(1u, 200u, 60u);
            expect("hit after a finished KO cry and a rewind still grunts", submits[1] > before_post_cry_hit);

            /* 6. A rewind that takes one side's hit away leaves the other side's cry alone. */
            ram[0x01u] = 5u;
            for (unsigned i = 0u; i < 16u; ++i) { /* another random clip each time */
                recomp_hit_voice_install(root);
                recomp_hit_voice_set_rollback_frame(90u, false);
                recomp_hit_voice_state_save(snap);
                land(0u, 200u, 60u);
                land(1u, 60u, 60u);
                const unsigned before_other = resets[1];
                recomp_hit_voice_state_restore(snap);
                recomp_hit_voice_set_rollback_frame(90u, true);
                land(1u, 60u, 60u);
                recomp_hit_voice_set_rollback_frame(91u, false);
                expect("the other side's cry goes on", resets[1] == before_other);
                recomp_hit_voice_set_rollback_frame(UINT32_MAX, false);
            }
            ram[0x01u] = 99u;

            /* 7. A grunt a phantom KO cry cut short resumes where it would be by now. */
            recomp_hit_voice_install(root);
            recomp_hit_voice_set_rollback_frame(100u, false);
            land(1u, 200u, 60u);
            const uint8_t *grunt = last_pcm;
            recomp_hit_voice_advance_clock(60.0);
            recomp_hit_voice_set_rollback_frame(102u, false);
            recomp_hit_voice_state_save(snap);
            land(1u, 60u, 60u);
            recomp_hit_voice_advance_clock(40.0);
            const unsigned before_resume = submits[1], before_resume_resets = resets[1];
            const unsigned before_resume_routes = routing_calls[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(102u, true);
            recomp_hit_voice_set_rollback_frame(103u, false);
            expect("phantom KO cry cut for the grunt it displaced", resets[1] == before_resume_resets + 1u);
            expect("displaced grunt resumes, routed again", submits[1] > before_resume &&
                routing_calls[1] > before_resume_routes);
            /* 100 ms at 48 kHz mono 16-bit, and a 24000-frame clip. */
            expect("displaced grunt resumes at its elapsed offset",
                (uintptr_t)last_pcm - (uintptr_t)grunt >= 4800u * 2u &&
                (uintptr_t)last_pcm - (uintptr_t)grunt < 24000u * 2u);

            /* 8. Once it has finished (even inside its 250 ms tail), no rewind brings it back. */
            unsigned char *quiet = calloc(1u, recomp_hit_voice_state_size());
            if (quiet == NULL) abort();
            recomp_hit_voice_advance_clock(450.0); /* 550 ms elapsed on a 500 ms clip (in its tail) */
            recomp_hit_voice_pump(); /* sends the remaining PCM while voice->clip stays live */
            const unsigned before_tail_rewind = submits[1];
            recomp_hit_voice_state_restore(quiet);
            recomp_hit_voice_set_rollback_frame(104u, true);
            recomp_hit_voice_set_rollback_frame(105u, false);
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(102u, true);
            recomp_hit_voice_set_rollback_frame(106u, false);
            expect("finished grunt in tail not replayed by a later rewind", submits[1] == before_tail_rewind);
            free(quiet);

            /* 9. A frame's predicted grunt, itself cut by a predicted KO cry two frames
               later, turns into the real KO: that cry is another clip, and plays. */
            recomp_hit_voice_install(root);
            recomp_hit_voice_set_rollback_frame(110u, false);
            recomp_hit_voice_state_save(snap);
            land(1u, 200u, 60u);
            recomp_hit_voice_advance_clock(33.0);
            recomp_hit_voice_set_rollback_frame(112u, false);
            land(1u, 60u, 60u);
            /* Past both KO clips (2000 ms / 1875 ms): an origin-only match would treat the real KO as expired. */
            recomp_hit_voice_advance_clock(2100.0);
            const unsigned before_real_ko = submits[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(110u, true);
            land(1u, 60u, 60u);
            recomp_hit_voice_set_rollback_frame(113u, false);
            expect("real KO on the abandoned grunt's frame cries", submits[1] > before_real_ko);

            /* 10. A grunt displaced by a speculative KO introduced during a hidden rerun still
               resumes at its elapsed offset when a second rewind removes that KO. */
            recomp_hit_voice_install(root);
            recomp_hit_voice_set_rollback_frame(120u, false);
            land(1u, 200u, 60u);
            const uint8_t *grunt2 = last_pcm;
            recomp_hit_voice_advance_clock(60.0);
            recomp_hit_voice_set_rollback_frame(122u, false);
            recomp_hit_voice_state_save(snap);
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(122u, true);
            land(1u, 60u, 60u); /* speculative KO during hidden rerun */
            recomp_hit_voice_set_rollback_frame(123u, false);
            recomp_hit_voice_advance_clock(40.0);
            const unsigned before_resume2 = submits[1];
            recomp_hit_voice_state_restore(snap);
            recomp_hit_voice_set_rollback_frame(122u, true);
            recomp_hit_voice_set_rollback_frame(124u, false);
            expect("two-rewind displaced grunt resumes at elapsed offset",
                submits[1] > before_resume2 &&
                (uintptr_t)last_pcm - (uintptr_t)grunt2 >= 4800u * 2u &&
                (uintptr_t)last_pcm - (uintptr_t)grunt2 < 24000u * 2u);

            recomp_hit_voice_set_rollback_frame(UINT32_MAX, false);
            free(snap);
        }
    }
    remove("hit_voice_test_clips/kas/selections/kasumi_HIT_LV3_01.wav");
    remove("hit_voice_test_clips/kas/selections/kasumi_KO_01.wav");
    remove("hit_voice_test_clips/kas/selections/kasumi_KO_02.wav");

    /* Historical guest prefixes are misleading for Leon/Bayman. Exercise
       bank loading and actual PCM routing on BOTH sides, not just PREFIX. */
    const char *pair[2] = {"leo", "bay"};
    const unsigned characters[2] = {8u, 24u};
    for (unsigned fighter = 0u; fighter < 2u; ++fighter) {
        char path[160];
        snprintf(path, sizeof path, "%s/%s", root, pair[fighter]);
        make_dir(path);
        snprintf(path, sizeof path, "%s/%s/selections", root, pair[fighter]);
        make_dir(path);
        for (unsigned level = 1u; level <= 3u; ++level) {
            snprintf(path, sizeof path, "%s/%s/selections/test_HIT_LV%u_01.wav", root, pair[fighter], level);
            /* Distinct frame lengths below LEAD (4000) identify each fighter+level clip
               unambiguously even after load-time filtering and RMS normalization. */
            write_wav_sample(path, 1000u * (fighter + 1u) + 111u * level, 0);
        }
        snprintf(path, sizeof path, "%s/%s/selections/voice.ini", root, pair[fighter]);
        FILE *file = fopen(path, "wb");
        if (file == NULL) abort();
        fputs("meter_low=1\nmeter_high=1\ngap_ms=0\n", file);
        fclose(file);
    }
    for (unsigned swap = 0u; swap < 2u; ++swap) {
        recomp_hit_voice_install(root);
        for (unsigned side = 0u; side < 2u; ++side)
            ram[0x01u + 0x94u * side] = (uint8_t)characters[side ^ swap];
        const unsigned damage[3] = {10u, 25u, 40u};
        for (unsigned level = 1u; level <= 3u; ++level) {
            for (unsigned side = 0u; side < 2u; ++side) {
                const unsigned fighter = side ^ swap, before = submits[side];
                hit(side, 200u, damage[level - 1u], damage[level - 1u]);
                expect(fighter == 0u ? "Leon plays Leon's selected grunt" : "Bayman plays Bayman's selected grunt",
                    submits[side] > before && submitted_bytes[side] == (1000u * (fighter + 1u) + 111u * level) * 2u);
            }
        }
    }
    recomp_hit_voice_set_choice(0u);
    for (unsigned fighter = 0u; fighter < 2u; ++fighter) {
        char path[160];
        for (unsigned level = 1u; level <= 3u; ++level) {
            snprintf(path, sizeof path, "%s/%s/selections/test_HIT_LV%u_01.wav", root, pair[fighter], level);
            remove(path);
        }
        snprintf(path, sizeof path, "%s/%s/selections/voice.ini", root, pair[fighter]);
        remove(path);
    }

    /* Install skips preloading while off, then turning hit voices on loads the
       banks so a fight's first hit reads no files. */
    make_dir("hit_voice_test_clips/gen");
    make_dir("hit_voice_test_clips/gen/selections");
    write_wav("hit_voice_test_clips/gen/selections/gen_HIT_LV3_01.wav", 24000u);
    recomp_hit_voice_set_choice(0u);
    recomp_hit_voice_install(root);
    recomp_hit_voice_set_choice(2u);
    remove("hit_voice_test_clips/gen/selections/gen_HIT_LV3_01.wav");
    ram[0x01u + 0x94u] = 6u; /* Gen Fu, untouched by the cases above */
    const unsigned before_preload = submits[1];
    hit(1u, 200u, 40u, 40u);
    expect("bank preloaded when enabled", submits[1] > before_preload);
    /* Put back: the bank reloads if the folder's whole-second time moved. */
    write_wav("hit_voice_test_clips/gen/selections/gen_HIT_LV3_01.wav", 24000u);

    /* Live mix hint: volume tracks in-game 3D level, mute silences, routing
       applies stereo pan + stage reverb wet send, 5.1 center, and dry fallback. */
    expect("default normal volume -12 dB", last_volume[1] == -1200);
    expect("stereo side 1 pans slightly right with wet send",
        routing_calls[1] > 0u && last_dry[1][1] > last_dry[1][0] && last_wet[1][1] > 0.2f);
    recomp_hit_voice_set_mix_hint(-2200, 0.30f, false);
    test_speakers = 6u;
    recomp_hit_voice_advance_clock(1000.0);
    hit(1u, 200u, 40u, 40u);
    expect("volume follows lowered in-game 3D level", last_volume[1] == -2400);
    expect("5.1 routes frontal center and stage wet send",
        last_dry[1][2] > 0.20f && last_dry[1][2] < 0.30f && last_dry[1][3] == 0.0f && last_wet[1][1] > 0.1f && last_wet[1][1] < 0.3f);
    test_allow_wet = 0;
    const unsigned before_mute_reset = resets[1];
    recomp_hit_voice_set_mix_hint(-1000, 0.45f, true);
    expect("muting mix hint flushes queued hit audio immediately", resets[1] == before_mute_reset + 1u);
    recomp_hit_voice_advance_clock(1000.0);
    hit(1u, 200u, 40u, 40u);
    expect("muted mix hint silences hit voice", last_volume[1] == -10000);
    expect("reverb unavailable falls back to dry routing",
        last_wet[1][0] == 0.0f && last_wet[1][1] == 0.0f && last_dry[1][2] > 0.20f && last_dry[1][2] < 0.30f);
    test_allow_wet = 1;

    /* Live 3D HRTF spatial hint: renders 3-channel float32 [HRTF_L, HRTF_R, wet]
       through DOA2U's own HRTF/crosstalk pipeline with exact 3D routing & level. */
    {
        static int8_t ear[32]; /* the voices keep playing from it after this block */
        ear[0] = 64;
        const RecompHrtfFilter hrtf = {ear, ear, 3};
        float s_dry[18] = {0};
        float s_wet[6] = {0};
        s_dry[0] = 0.42f;
        s_dry[4] = 0.38f;
        s_wet[4] = 0.22f;
        s_wet[5] = 0.22f;
        recomp_hit_voice_set_mix_hint(-1400, 0.35f, false);
        recomp_hit_voice_set_spatial_hint(&hrtf, s_dry, s_wet, 6u, true);
        recomp_hit_voice_advance_clock(1000.0);
        hit(1u, 200u, 40u, 40u);
        expect("3D spatial hint submits 3-channel float32 HRTF audio",
            last_channels[1] == 3u && last_bits[1] == 32u && last_route_channels[1] == 3u);
        expect("3D spatial hint applies live 3D dry/wet routing and 1:1 volume",
            last_dry[1][0] == 0.42f && last_dry[1][4] == 0.38f &&
            last_wet[1][4] == 0.22f && last_wet[1][5] == 0.22f && last_volume[1] == -1400);

        /* Spectated hits share the live 3D HRTF spatial routing and mix level. */
        recomp_hit_voice_advance_clock(5000.0);
        recomp_hit_voice_pump();
        spectate(1u, 200u);
        const unsigned before_spatial_spectate = submits[1];
        spectate(1u, 150u);
        expect("spectator hit uses live 3D HRTF spatial routing",
            submits[1] > before_spatial_spectate &&
            last_channels[1] == 3u && last_bits[1] == 32u && last_route_channels[1] == 3u &&
            last_dry[1][0] == 0.42f && last_dry[1][4] == 0.38f && last_volume[1] == -1400);

        recomp_hit_voice_set_spatial_hint(NULL, NULL, NULL, 0u, false);
    }

    test_speakers = 2u;

    /* A spectator's life comes from the stream: a fall grunts, and a swap to
       another fighter with less life does not. */
    recomp_hit_voice_advance_clock(5000.0);
    recomp_hit_voice_pump();
    unsigned before_spectate = submits[1];
    spectate(1u, 200u);
    spectate(1u, 200u);
    expect("spectator steady life silent", submits[1] == before_spectate);
    spectate(1u, 160u);
    expect("spectator life fall grunts", submits[1] > before_spectate);
    recomp_hit_voice_advance_clock(5000.0);
    recomp_hit_voice_pump();
    before_spectate = submits[1];
    ram[0x01u + 0x94u] = 9u;
    spectate(1u, 100u);
    ram[0x01u + 0x94u] = 6u;
    spectate(1u, 60u);
    expect("spectator swap silent", submits[1] == before_spectate);

    /* A second stream starts after a frame outside the match: its first
       frame, though it drops the guest's old life, is no hit. */
    spectate(1u, 300u);
    mode_state = 5u;
    recomp_hit_voice_frame();
    mode_state = 6u;
    recomp_hit_voice_frame();
    mode_state = 5u;
    recomp_hit_voice_advance_clock(5000.0);
    before_spectate = submits[1];
    spectate(1u, 20u);
    expect("spectator first frame after a new stream silent", submits[1] == before_spectate);
    recomp_hit_voice_set_choice(0u);
    remove("hit_voice_test_clips/gen/selections/gen_HIT_LV3_01.wav");

    /* Load-time clip conditioning: leading silence trim, 10.5 kHz low-pass,
       and active-RMS normalization with -1 dBFS peak ceiling. */
    {
        int16_t buf[6000];
        memset(buf, 0, sizeof buf);
        for (uint32_t i = 2000u; i < 6000u; ++i)
            buf[i] = (int16_t)(8000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 48000.0));
        uint32_t frames = 6000u;
        recomp_hit_voice_process_clip(buf, &frames);
        expect("leading silence trimmed with 2 ms lead-in", frames == 4096u);

        int16_t mix[4096];
        for (uint32_t i = 0u; i < 4096u; ++i) {
            const double t = (double)i / 48000.0;
            mix[i] = (int16_t)(8000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * t) +
                8000.0 * sin(2.0 * 3.14159265358979323846 * 18000.0 * t));
        }
        uint32_t n_mix = 4096u;
        recomp_hit_voice_process_clip(mix, &n_mix);
        double lo_re = 0.0, lo_im = 0.0, hi_re = 0.0, hi_im = 0.0;
        for (uint32_t i = 512u; i < n_mix; ++i) {
            const double t = (double)i / 48000.0;
            const double s = (double)mix[i];
            lo_re += s * cos(2.0 * 3.14159265358979323846 * 1000.0 * t);
            lo_im += s * sin(2.0 * 3.14159265358979323846 * 1000.0 * t);
            hi_re += s * cos(2.0 * 3.14159265358979323846 * 18000.0 * t);
            hi_im += s * sin(2.0 * 3.14159265358979323846 * 18000.0 * t);
        }
        const double lo_mag = hypot(lo_re, lo_im), hi_mag = hypot(hi_re, hi_im);
        expect("10.5 kHz low-pass attenuates 18 kHz vs 1 kHz", lo_mag > 0.0 && hi_mag / lo_mag < 0.25);

        int16_t quiet[4096];
        for (uint32_t i = 0u; i < 4096u; ++i)
            quiet[i] = (int16_t)(2000.0 * sin(2.0 * 3.14159265358979323846 * 500.0 * (double)i / 48000.0));
        uint32_t n_q = 4096u;
        recomp_hit_voice_process_clip(quiet, &n_q);
        double q_sq = 0.0;
        int q_peak = 0;
        for (uint32_t i = 256u; i < n_q; ++i) {
            q_sq += (double)quiet[i] * (double)quiet[i];
            if (abs(quiet[i]) > q_peak) q_peak = abs(quiet[i]);
        }
        const double q_rms = sqrt(q_sq / (double)(n_q - 256u)) / 32768.0;
        expect("quiet clip normalized near -12 dBFS without clipping",
            q_rms > 0.14 && q_rms < 0.30 && q_peak <= 29205);

        /* A spike holds back only itself: a quiet 500 Hz tone still reaches
           -12 dBFS around one, and the spike stays under the ceiling. */
        int16_t spiky[9600];
        for (uint32_t i = 0u; i < 9600u; ++i)
            spiky[i] = (int16_t)((i >= 4800u && i < 4896u ? 24000.0 : 3000.0) *
                sin(2.0 * 3.14159265358979323846 * 500.0 * (double)i / 48000.0));
        uint32_t n_s = 9600u;
        recomp_hit_voice_process_clip(spiky, &n_s);
        double s_sq = 0.0;
        int s_peak = 0;
        for (uint32_t i = 0u; i < n_s; ++i) {
            if (i >= 480u && i < 3840u) s_sq += (double)spiky[i] * (double)spiky[i];
            if (abs(spiky[i]) > s_peak) s_peak = abs(spiky[i]);
        }
        const double s_rms = sqrt(s_sq / 3360.0) / 32768.0;
        expect("spike does not hold the rest of the clip down", s_rms > 0.20 && s_rms < 0.30);
        expect("spike stays under the ceiling", s_peak <= 29205);

        /* A quiet tail below the silence threshold must not skew the re-aim
           loop into overshooting when gain lifts it past 256. */
        int16_t tailed[19200];
        for (uint32_t i = 0u; i < 19200u; ++i) {
            const double amp = i >= 4800u && i < 4896u ? 20000.0 : i < 9600u ? 5600.0 : 180.0;
            tailed[i] = (int16_t)(amp * sin(2.0 * 3.14159265358979323846 * 500.0 * (double)i / 48000.0));
        }
        uint32_t n_t = 19200u;
        recomp_hit_voice_process_clip(tailed, &n_t);
        double t_sq = 0.0;
        int t_peak = 0;
        for (uint32_t i = 0u; i < n_t; ++i) {
            if (i >= 480u && i < 3840u) t_sq += (double)tailed[i] * (double)tailed[i];
            if (abs(tailed[i]) > t_peak) t_peak = abs(tailed[i]);
        }
        const double t_rms = sqrt(t_sq / 3360.0) / 32768.0;
        expect("quiet tail does not skew spiky clip loudness", t_rms > 0.22 && t_rms < 0.29 && t_peak <= 29205);
    }

    if (failures == 0) puts("hit voice tests passed");
    return failures != 0;
}
