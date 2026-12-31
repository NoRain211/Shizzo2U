/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stage_sounds.h"

#include "custom_stage_bundle.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CHUNK = CUSTOM_SOUND_RATE / 100, /* 10 ms at least per submission: the output holds few buffers */
    CLIP_MAX = 64,
    LEAD = CUSTOM_SOUND_RATE / 25, /* 40 ms queued ahead, or a late frame would tear the ambience */
    HEARD_FRAMES = 16, /* past the 8-frame rollback window */
    LEVEL_DB = -1000,  /* 1/100 dB: about where the game's own effects play, as hit_voice.c has it */
};
enum { CARRY_IDLE = CUSTOM_SOUND_RATE / 5 }; /* a carried loop that nobody has asked for this long ends */
static const float PAUSE_STEP = 1.0f / (0.02f * CUSTOM_SOUND_RATE);
static const float SHOW_STEP = 1.0f / (0.17f * CUSTOM_SOUND_RATE); /* DOA4 fades a stage's ambience in 10 frames */

typedef struct Voice {
    const CustomSoundClip *clip; /* NULL: free */
    const CustomSound *sound;
    unsigned bank;
    uint64_t at, step;
    uint32_t serial;
    unsigned carrier; /* 0: none */
    uint32_t idle;    /* frames since a carried loop was last asked for */
    bool ambient, has_pos, started, loop;
    float pos[3], gains[2];
} Voice;

typedef struct Bank {
    bool loaded;
    char folder[CUSTOM_PATH_SIZE];
    CustomStageSounds sounds;
    CustomSoundClip clips[CLIP_MAX];
    char clip_names[CLIP_MAX][CUSTOM_SOUND_NAME_SIZE];
    unsigned clip_count;
    size_t bytes;
    /* The clip of each file, events first and then ambience; NULL for one that could not be used. */
    const CustomSoundClip *files[CUSTOM_SOUND_EVENT_MAX + CUSTOM_SOUND_AMBIENCE_MAX][CUSTOM_SOUND_FILE_MAX];
    int last[CUSTOM_SOUND_EVENT_MAX + CUSTOM_SOUND_AMBIENCE_MAX];
    double wait[CUSTOM_SOUND_AMBIENCE_MAX]; /* frames until it plays again */
    float level;                            /* of its ambience */
} Bank;

static Bank banks[CUSTOM_SOUND_BANKS];
static Voice voices[CUSTOM_SOUND_VOICE_MAX];
static int shown = -1;
static uint32_t seed = 0x2545f491u, serial;
static float listener_eye[3], listener_right[3] = {1.0f, 0.0f, 0.0f};
static int32_t mix_volume_db = LEVEL_DB;
static bool mix_muted;
static bool running;
static double start_ms, sent; /* since the stream runs */
static float pause_level = 1.0f;

static uint32_t rollback_frame; /* the session frame + 1; 0 outside a session */
static struct {
    uint32_t frame;
    uint8_t plays[CUSTOM_SOUND_BANKS][CUSTOM_SOUND_EVENT_MAX];
} heard[HEARD_FRAMES];
static uint8_t run_plays[CUSTOM_SOUND_BANKS][CUSTOM_SOUND_EVENT_MAX];

static uint32_t next_random(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static float random_unit(void) { return (float)(next_random() >> 8) / 16777216.0f; }

static bool in_range(float value, float low, float high) { return value >= low && value <= high; }

static bool file_name_ok(const char *name)
{
    if (memchr(name, '\0', CUSTOM_SOUND_NAME_SIZE) == NULL) return false;
    return name[0] != '\0' && name[0] != '.' && strpbrk(name, "/\\:") == NULL;
}

bool custom_sound_valid(const CustomSound *s)
{
    if (s->file_count == 0u || s->file_count > CUSTOM_SOUND_FILE_MAX) return false;
    for (unsigned i = 0u; i < s->file_count; ++i)
        if (!file_name_ok(s->files[i])) return false;
    for (unsigned i = 0u; i < 3u; ++i)
        if (!in_range(s->pos[i], -100000.0f, 100000.0f)) return false;
    return in_range(s->volume, 0.0f, 4.0f) && in_range(s->pitch, 0.0f, 12.0f) &&
        in_range(s->near_range, 0.0f, 100000.0f) && in_range(s->range, 0.0f, 100000.0f) &&
        (s->range == 0.0f || s->range >= s->near_range) && in_range(s->far_volume, 0.0f, 1.0f) &&
        in_range(s->every[0], 0.0f, 3600.0f) && in_range(s->every[1], s->every[0], 3600.0f);
}

int custom_stage_sounds_event(const CustomStageSounds *sounds, const char *name)
{
    for (unsigned i = 0u; i < sounds->event_count && i < CUSTOM_SOUND_EVENT_MAX; ++i)
        if (strncmp(sounds->events[i].name, name, CUSTOM_SOUND_NAME_SIZE) == 0) return (int)i;
    return -1;
}

static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

bool custom_sound_parse_wav(const uint8_t *data, size_t size, CustomSoundClip *clip)
{
    memset(clip, 0, sizeof *clip);
    if (size < 12u || memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) return false;
    uint32_t channels = 0u;
    for (size_t at = 12u; size - at >= 8u;) {
        const uint8_t *chunk = data + at;
        const size_t length = custom_stage_le32(chunk + 4), left = size - at - 8u;
        if (length > left) return false;
        if (memcmp(chunk, "fmt ", 4) == 0) {
            if (length < 16u || le16(chunk + 8) != 1u || custom_stage_le32(chunk + 12) != CUSTOM_SOUND_RATE ||
                le16(chunk + 22) != 16u) return false;
            channels = le16(chunk + 10);
            if (channels != 1u && channels != 2u) return false;
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (channels == 0u) return false;
            clip->frames = (uint32_t)(length / (2u * channels));
            clip->channels = channels;
            if (clip->frames == 0u) return false;
            const size_t bytes = (size_t)clip->frames * 2u * channels;
            clip->pcm = malloc(bytes);
            if (clip->pcm == NULL) return false;
            memcpy(clip->pcm, chunk + 8, bytes); /* little-endian, as every host this runs on */
            return true;
        }
        if (length + (length & 1u) >= left) return false;
        at += 8u + length + (length & 1u);
    }
    return false;
}

/* The clip of a file, which several sounds may share; NULL when it cannot be used. */
static const CustomSoundClip *load_clip(Bank *bank, const char *name)
{
    for (unsigned i = 0u; i < bank->clip_count; ++i)
        if (strcmp(bank->clip_names[i], name) == 0) return &bank->clips[i];
    char path[CUSTOM_PATH_SIZE + CUSTOM_SOUND_NAME_SIZE];
    snprintf(path, sizeof path, "%s/%s", bank->folder, name);
    const char *why = "is not a 16-bit 48 kHz WAV of at most 4 MB";
    CustomSoundClip clip = {0};
    size_t size = 0u;
    uint8_t *data = custom_stage_read_file(path, CUSTOM_SOUND_FILE_BYTES, &size);
    bool ok = data != NULL && custom_sound_parse_wav(data, size, &clip);
    free(data);
    if (ok && (bank->clip_count == CLIP_MAX ||
            (size_t)clip.frames * clip.channels * 2u > CUSTOM_SOUND_BANK_BYTES - bank->bytes)) {
        why = "is more than a stage may have";
        ok = false;
    }
    if (!ok) {
        free(clip.pcm);
        fprintf(stderr, "recomp stage sounds: %s %s\n", path, why);
        return NULL;
    }
    bank->bytes += (size_t)clip.frames * clip.channels * 2u;
    memcpy(bank->clip_names[bank->clip_count], name, CUSTOM_SOUND_NAME_SIZE);
    bank->clips[bank->clip_count] = clip;
    return &bank->clips[bank->clip_count++];
}

static void free_bank(unsigned index)
{
    for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX; ++i)
        if (voices[i].bank == index) voices[i].clip = NULL;
    for (unsigned i = 0u; i < banks[index].clip_count; ++i) free(banks[index].clips[i].pcm);
    memset(&banks[index], 0, sizeof banks[index]);
}

static void load_files(Bank *bank, unsigned index, const CustomSound *sound)
{
    bank->last[index] = -1;
    if (!custom_sound_valid(sound)) {
        fprintf(stderr, "recomp stage sounds: %s: sound %u has a value out of range\n", bank->folder, index);
        return;
    }
    /* The usable ones move to the front, so a missing file is never picked. */
    unsigned count = 0u;
    for (unsigned i = 0u; i < sound->file_count; ++i) {
        const CustomSoundClip *clip = load_clip(bank, sound->files[i]);
        if (clip != NULL) bank->files[index][count++] = clip;
    }
}

static double ambience_wait(const CustomSound *sound)
{
    return (sound->every[0] + (sound->every[1] - sound->every[0]) * random_unit()) * CUSTOM_SOUND_RATE;
}

void custom_stage_sounds_load(unsigned index, const CustomStageSounds *sounds, const char *folder)
{
    if (index >= CUSTOM_SOUND_BANKS) return;
    Bank *bank = &banks[index];
    const bool empty = sounds == NULL || folder == NULL || (sounds->event_count == 0u && sounds->ambience_count == 0u);
    if (!empty && bank->loaded && strcmp(bank->folder, folder) == 0 &&
        memcmp(&bank->sounds, sounds, sizeof *sounds) == 0) return;
    free_bank(index);
    if (empty || strlen(folder) >= sizeof bank->folder) return;
    if (sounds->event_count > CUSTOM_SOUND_EVENT_MAX || sounds->ambience_count > CUSTOM_SOUND_AMBIENCE_MAX) return;
    strcpy(bank->folder, folder);
    memcpy(&bank->sounds, sounds, sizeof *sounds); /* with its padding, for the comparison above */
    for (unsigned i = 0u; i < sounds->event_count; ++i) load_files(bank, i, &bank->sounds.events[i].sound);
    for (unsigned i = 0u; i < sounds->ambience_count; ++i) {
        load_files(bank, CUSTOM_SOUND_EVENT_MAX + i, &bank->sounds.ambience[i]);
        bank->wait[i] = ambience_wait(&bank->sounds.ambience[i]);
    }
    bank->loaded = true;
    fprintf(stderr, "recomp stage sounds: %s: %u files, %u KB\n", folder, bank->clip_count,
        (unsigned)(bank->bytes / 1024u));
}

void custom_stage_sounds_unload(void)
{
    for (unsigned i = 0u; i < CUSTOM_SOUND_BANKS; ++i) free_bank(i);
    shown = -1;
    if (running) recomp_audio_output_reset_voice(CUSTOM_SOUND_SLOT);
    running = false;
    memset(heard, 0, sizeof heard);
}

void custom_stage_sounds_show(int bank)
{
    shown = bank >= 0 && bank < CUSTOM_SOUND_BANKS && banks[bank].loaded ? bank : -1;
}

void custom_stage_sounds_listener(const float eye[3], const float right[3])
{
    memcpy(listener_eye, eye, sizeof listener_eye);
    memcpy(listener_right, right, sizeof listener_right);
}

void custom_stage_sounds_set_mix(unsigned effects_volume, bool muted)
{
    /* The game's own curve (game_sfx_volume_to_mb, 0xfd870). */
    mix_volume_db = effects_volume == 0u ? -10000
        : LEVEL_DB + (int32_t)lroundf(2000.0f * log10f((float)(effects_volume < 100u ? effects_volume : 100u) / 100.0f));
    mix_muted = muted;
}

void custom_stage_sounds_set_rollback_frame(uint32_t frame)
{
    rollback_frame = frame + 1u; /* UINT32_MAX ends the session: 0 */
    memset(run_plays, 0, sizeof run_plays);
    if (rollback_frame == 0u) memset(heard, 0, sizeof heard);
}

/* Counts the plays of an event in this run of the frame against those of its earlier runs, so two fighters who
   step at once are both heard, and heard once. */
static bool first_playing(unsigned bank, unsigned event)
{
    if (rollback_frame == 0u) return true;
    const unsigned at = rollback_frame % HEARD_FRAMES;
    if (heard[at].frame != rollback_frame) {
        memset(&heard[at], 0, sizeof heard[at]);
        heard[at].frame = rollback_frame;
    }
    if (run_plays[bank][event] == UINT8_MAX) return false;
    if (++run_plays[bank][event] <= heard[at].plays[bank][event]) return false;
    heard[at].plays[bank][event] = run_plays[bank][event];
    return true;
}

/* A free voice, or the one that has played longest. A loop stays. */
static Voice *free_voice(void)
{
    Voice *oldest = NULL;
    for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX; ++i) {
        Voice *voice = &voices[i];
        if (voice->clip == NULL) return voice;
        if (voice->loop) continue;
        if (oldest == NULL || voice->serial - oldest->serial > UINT32_MAX / 2u) oldest = voice;
    }
    return oldest;
}

static Voice *start(unsigned bank_index, unsigned index, const CustomSound *sound, const float *pos, bool ambient,
    bool loop)
{
    Bank *bank = &banks[bank_index];
    unsigned count = 0u;
    while (count < CUSTOM_SOUND_FILE_MAX && bank->files[index][count] != NULL) ++count;
    if (count == 0u) return NULL;
    /* Any but the last one, as DOA4 picks. */
    const unsigned pick = count == 1u ? 0u : bank->last[index] < 0 ? next_random() % count
        : ((unsigned)bank->last[index] + 1u + next_random() % (count - 1u)) % count;
    Voice *voice = free_voice();
    if (voice == NULL) return NULL;
    bank->last[index] = (int)pick;
    memset(voice, 0, sizeof *voice);
    voice->clip = bank->files[index][pick];
    voice->sound = sound;
    voice->bank = bank_index;
    voice->ambient = ambient;
    voice->loop = loop;
    voice->serial = serial++;
    voice->step = (uint64_t)(pow(2.0, sound->pitch * (random_unit() * 2.0 - 1.0) / 12.0) * 4294967296.0);
    if (pos != NULL) {
        voice->has_pos = true;
        memcpy(voice->pos, pos, sizeof voice->pos);
    }
    return voice;
}

void custom_stage_sounds_play(unsigned event, const float pos[3])
{
    if (shown < 0 || event >= banks[shown].sounds.event_count || !first_playing((unsigned)shown, event)) return;
    start((unsigned)shown, event, &banks[shown].sounds.events[event].sound, pos, false, false);
}

void custom_stage_sounds_play_named(const char *name, const float pos[3])
{
    const int event = shown < 0 || name[0] == '\0' ? -1 : custom_stage_sounds_event(&banks[shown].sounds, name);
    if (event >= 0) custom_stage_sounds_play((unsigned)event, pos);
}

bool custom_stage_sounds_carry(const char *name, unsigned carrier, const float pos[3], bool loop)
{
    const int event = shown < 0 ? -1 : custom_stage_sounds_event(&banks[shown].sounds, name);
    if (event < 0) return false;
    const CustomSound *sound = &banks[shown].sounds.events[event].sound;
    bool playing = false;
    for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX; ++i) {
        Voice *voice = &voices[i];
        if (voice->clip == NULL || voice->carrier != carrier) continue;
        memcpy(voice->pos, pos, sizeof voice->pos);
        if (voice->loop && voice->sound == sound) {
            voice->idle = 0u;
            playing = true;
        }
    }
    if (loop ? playing : !first_playing((unsigned)shown, (unsigned)event)) return true;
    Voice *voice = start((unsigned)shown, (unsigned)event, sound, pos, false, loop);
    if (voice != NULL) voice->carrier = carrier;
    return true;
}

void custom_sound_gains(const CustomSound *sound, const float *pos, uint32_t channels, const float eye[3],
    const float right[3], float gains[2])
{
    gains[0] = gains[1] = sound->volume;
    if (pos == NULL) return;
    const float to[3] = {pos[0] - eye[0], pos[1] - eye[1], pos[2] - eye[2]};
    const float distance = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
    if (sound->range > 0.0f && distance > sound->near_range) {
        const float part = distance >= sound->range ? 1.0f
            : (distance - sound->near_range) / (sound->range - sound->near_range);
        gains[0] = gains[1] = sound->volume * (1.0f - (1.0f - sound->far_volume) * part);
    }
    if (channels != 1u) return;
    /* As loud wherever it is; the far ear always hears some of it. */
    float side = distance > 0.01f ? 0.8f * (to[0] * right[0] + to[1] * right[1] + to[2] * right[2]) / distance : 0.0f;
    side = side < -0.8f ? -0.8f : side > 0.8f ? 0.8f : side;
    gains[0] *= sqrtf((1.0f - side) * 0.5f);
    gains[1] *= sqrtf((1.0f + side) * 0.5f);
}

bool custom_sound_mix(const CustomSoundClip *clip, uint64_t *at, uint64_t step, bool loop, const float from[2],
    const float to[2], float *out, uint32_t frames)
{
    const uint64_t end = (uint64_t)clip->frames << 32;
    const float left_step = (to[0] - from[0]) / (float)frames, right_step = (to[1] - from[1]) / (float)frames;
    for (uint32_t i = 0u; i < frames; ++i) {
        if (*at >= end) {
            if (!loop) return false;
            *at %= end;
        }
        const uint32_t frame = (uint32_t)(*at >> 32);
        const uint32_t next = frame + 1u < clip->frames ? frame + 1u : loop ? 0u : frame;
        const float part = (float)(uint32_t)*at / 4294967296.0f;
        const int16_t *a = clip->pcm + (size_t)frame * clip->channels, *b = clip->pcm + (size_t)next * clip->channels;
        const float left = (float)a[0] + (float)(b[0] - a[0]) * part;
        const float right = clip->channels == 2u ? (float)a[1] + (float)(b[1] - a[1]) * part : left;
        out[2u * i] += left * (from[0] + left_step * (float)i) / 32768.0f;
        out[2u * i + 1u] += right * (from[1] + right_step * (float)i) / 32768.0f;
        *at += step;
    }
    return *at < end || loop;
}

static float toward(float value, float target, float step)
{
    return value < target ? (value + step < target ? value + step : target)
        : value - step > target ? value - step : target;
}

/* Starts the ambience that is due on the shown stage. */
static void run_ambience(uint32_t frames)
{
    if (shown < 0) return;
    Bank *bank = &banks[shown];
    for (unsigned i = 0u; i < bank->sounds.ambience_count; ++i) {
        const CustomSound *sound = &bank->sounds.ambience[i];
        bool due = true;
        if (sound->every[1] > 0.0f) {
            bank->wait[i] -= frames;
            due = bank->wait[i] <= 0.0;
            if (due) bank->wait[i] = ambience_wait(sound);
        } else {
            for (unsigned v = 0u; v < CUSTOM_SOUND_VOICE_MAX && due; ++v)
                due = voices[v].clip == NULL || voices[v].sound != sound;
        }
        if (due) start((unsigned)shown, CUSTOM_SOUND_EVENT_MAX + i, sound, sound->has_pos ? sound->pos : NULL, true,
            sound->every[1] == 0.0f);
    }
}

void custom_stage_sounds_pump(double now_ms, bool paused)
{
    static float out[CUSTOM_SOUND_MIX_MAX * 2];
    const float target = paused || mix_muted ? 0.0f : 1.0f;
    bool busy = shown >= 0 && banks[shown].sounds.ambience_count != 0u;
    for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX && !busy; ++i) busy = voices[i].clip != NULL;
    if (!busy) pause_level = 1.0f; /* so the first hit after a pause begins at once */
    if (!busy || (target == 0.0f && pause_level == 0.0f)) {
        /* Muted, the sounds are gone; paused, they wait. */
        if (mix_muted && !paused)
            for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX; ++i) voices[i].clip = NULL;
        running = false;
        return;
    }
    if (!running) {
        running = true;
        start_ms = now_ms;
        sent = -LEAD;
    }
    double due = (now_ms - start_ms) * (CUSTOM_SOUND_RATE / 1000.0) - sent;
    if (due < 0.0 || due > CUSTOM_SOUND_MIX_MAX) { /* the game stood still */
        due = due < 0.0 ? 0.0 : CUSTOM_SOUND_MIX_MAX;
        start_ms = now_ms;
        sent = -due;
    }
    if (due < CHUNK) return;
    const uint32_t frames = (uint32_t)due;
    sent += frames;

    run_ambience(frames);
    memset(out, 0, (size_t)frames * 2u * sizeof *out);
    float levels[CUSTOM_SOUND_BANKS];
    for (unsigned i = 0u; i < CUSTOM_SOUND_BANKS; ++i)
        levels[i] = toward(banks[i].level, (int)i == shown ? 1.0f : 0.0f, SHOW_STEP * (float)frames);
    for (unsigned i = 0u; i < CUSTOM_SOUND_VOICE_MAX; ++i) {
        Voice *voice = &voices[i];
        if (voice->clip == NULL) continue;
        float gains[2];
        custom_sound_gains(voice->sound, voice->has_pos ? voice->pos : NULL, voice->clip->channels, listener_eye,
            listener_right, gains);
        const bool loop = voice->loop, ended = voice->carrier != 0u && loop && (voice->idle += frames) > CARRY_IDLE;
        if (ended) gains[0] = gains[1] = 0.0f;
        if (voice->ambient)
            for (unsigned c = 0u; c < 2u; ++c) gains[c] *= levels[voice->bank];
        /* A hit begins at once; an ambience comes up with its stage. */
        if (!voice->started && !loop) memcpy(voice->gains, gains, sizeof gains);
        voice->started = true;
        const bool more = custom_sound_mix(voice->clip, &voice->at, voice->step, loop, voice->gains, gains, out, frames);
        memcpy(voice->gains, gains, sizeof gains);
        if (!more || ended || (voice->ambient && (int)voice->bank != shown && levels[voice->bank] == 0.0f)) voice->clip = NULL;
    }
    for (unsigned i = 0u; i < CUSTOM_SOUND_BANKS; ++i) banks[i].level = levels[i];
    for (uint32_t i = 0u; i < frames && (pause_level != 1.0f || target != 1.0f); ++i) {
        pause_level = toward(pause_level, target, PAUSE_STEP);
        out[2u * i] *= pause_level;
        out[2u * i + 1u] *= pause_level;
    }
    recomp_audio_output_submit(CUSTOM_SOUND_SLOT, (const uint8_t *)(const void *)out,
        frames * 2u * (uint32_t)sizeof *out, CUSTOM_SOUND_RATE, 2u, 32u, mix_volume_db);
}
