/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "hit_voice.h"
#include "audio_output.h"
#include "host_time.h"
#include "kernel_abi.h"
#include "ko_replay.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#else
#include <dirent.h>
#endif

/* apply_pending_life (0x119420) runs once a frame in a fight. For each side
   s, the block at 0x87ae54 + 0x94 s holds the 16-bit life, then at +2 the
   damage that landed since the last frame, which it subtracts (Sparring and
   Training keep the life) and clears. The side's character id is at
   0x87ae31 + 0x94 s; 0xd6ad0 builds a character's file names from the
   three-letter prefix at 0x694210[0x69425c[id]], the same prefixes DOA4 uses
   for its voice banks, except Ein (kte here, ein there) and Helena (hik,
   hel), and Leon and Bayman: DOA2U's Leon (8, costume files leo*) has the
   prefix bay, its Bayman (24, bay*) sam. Tengu (17), Christie (20) and Hitomi
   (21) have no prefix in DOA2U; 17 and 21 follow from the save order at
   0x6959dc, where Hitomi comes last. DOA4 calls Christie cri and Hitomi kor
   (hak is Kokoro, hyt Hayate).

   A hit's damage is scaled before it lands: 0x1159f0 adds to side s's
   pending damage 0x10ce60(s), the move's base damage (a byte), times
   0x1130d0's scale for combos and juggles. The hook on 0x10ce60 keeps the
   base for the frame's 0x119420, so a heavy move grunts as heavy however
   little it takes off. The stage's hazards (0x107170) use 0x10ce60 too.

   Each side plays on its own host output slot. Grunts follow the base damage
   taken: each hit fills a meter, and a grunt plays when it passes a
   threshold drawn anew after each grunt (so a combo grunts once or twice,
   not on a fixed hit); a heavy hit always grunts; grunts are at least gap_ms
   apart. The meter starts partly full after HIT_MEMORY_MS without hits. The
   KO always cries, cutting any grunt, and nothing cuts the cry.

   DOA2U's KO replay plays back recorded snapshots and lands no damage, so
   recomp_hit_voice_frame cries as it shows the KO (see there).

   An online spectator runs neither: while a type-16 stream frame arrives,
   battle_collision_task skips its hit work, and spectator_apply_host_state
   (0x100970) decodes each side with 0xffd90(frame, side), which writes the
   side's life from the frame (0x1ff there means 0xffff). A fall in that
   life is voiced as a hit, its landed damage standing in for the base. */
enum {
    APPLY_LIFE = 0x00119420u,
    BASE_DAMAGE = 0x0010ce60u,
    SPECTATOR_SIDE = 0x000ffd90u,
    SIDE_LIFE = 0x0087ae54u,
    SIDE_CHARACTER = 0x0087ae31u,
    SIDE_STRIDE = 0x94u,
    GAME_MODE_STATE = 0x008a56d0u, /* g_game_mode_state: 5 in a match */

    RATE = 48000u,
    LEAD = RATE / 12u,     /* ~83 ms queued ahead; the output drops past 250 */
    CHUNK = RATE / 100u,   /* 10 ms at least per submission: the output holds few buffers */
    HIT_MEMORY_MS = 2500u,
    RECHECK_MS = 1000u,
    CLIPS = 16u,
    LEVELS = 3u,
    CHARACTERS = 25u,
    STARTED = 16u,
};

/* Hundredths of a dB relative to the game's live 3D voice level (-1000
   default): Off, Quiet, Normal, Loud. Spatialized 3D voices already apply
   distance attenuation via dry[], so Normal matches the game 1:1. */
static const int32_t VOLUME_OFFSETS[4] = {0, -800, -200, 400};
static const int32_t SPATIAL_OFFSETS[4] = {0, -600, 0, 600};
static const int32_t DEFAULT_GAME_VOLUME_DB = -1000;
static const float DEFAULT_WET_SEND = 0.45f;

extern void sub_00119420(void);
extern void sub_0010CE60(void);
extern void sub_000FFD90(void);

static const char *const PREFIX[CHARACTERS] = {
    [0] = "zac", [1] = "tin", [2] = "jan", [3] = "ein", [4] = "ryu", [5] = "kas", [6] = "gen",
    [7] = "hel", [8] = "leo", [9] = "bas", [12] = "lei", [13] = "aya", [17] = "tng",
    [20] = "cri", [21] = "kor", [24] = "bay",
};

typedef struct Clip {
    int16_t *pcm;
    uint32_t frames;
} Clip;

typedef struct Bank {
    bool loaded;
    double checked;          /* when the folder was last looked at */
    long long stamp;         /* the folder's and voice.ini's times */
    RecompHitVoiceTuning tuning;
    unsigned hits[LEVELS + 1u], kos;
    Clip hit[LEVELS + 1u][CLIPS], ko[CLIPS];
} Bank;

typedef struct ClipId {
    bool active;
    uint8_t character;
    uint8_t level;           /* 0 = KO cry, 1..3 = hit level */
    uint8_t clip;
    long long stamp;         /* bank stamp when picked */
    uint32_t origin;         /* rollback_frame when triggered; 0 outside a session */
} ClipId;

/* A clip host output started. Keeping its start time lets a rewind resume one
   a phantom cut short at its elapsed offset while keeping expired ones silent. */
typedef struct StartedClip {
    ClipId id;
    double start_ms;
} StartedClip;

typedef struct Voice {
    const Clip *clip;
    const Bank *bank;
    uint32_t sent;
    bool starting;           /* nothing submitted since play(), which drops the slot's routing */
    double start, last_grunt, last_hit_time;
    uint32_t meter, threshold;
    bool crying;
    int last_hit[LEVELS + 1u], last_ko;
    ClipId logical;          /* active clip in the current simulation timeline */
    ClipId playing;          /* last clip started on host output */
    StartedClip started_clips[STARTED]; /* this session's, outside the rollback state */
    unsigned started_next;
    RecompHrtfVoice hrtf;
    float dry[18], wet[6];
    uint32_t speakers;
    bool spatial;
    bool spatial_routed;
    float applied_wet_send;
    uint32_t applied_speakers;
} Voice;

static Bank banks[CHARACTERS];
static Voice voices[2];
static char root[1024];
static unsigned choice = 2u;
/* One per side: a hit a rewind takes from one fighter must not change the other's clip. */
static uint32_t seeds[2] = {1u, 2u};
static uint32_t base_damage[2];  /* this frame's, from 0x10ce60 */
static int32_t mix_game_volume_db = -1000;
static float mix_wet_send = 0.45f;
static bool mix_muted = false;
static RecompHrtfFilter spatial_hrtf;
static float spatial_dry[18], spatial_wet[6];
static uint32_t spatial_speakers;
static bool spatial_valid;

void recomp_hit_voice_default_tuning(RecompHitVoiceTuning *tuning)
{
    tuning->medium_from = 22u;
    tuning->heavy_from = 35u;
    tuning->meter_low = 28u;
    tuning->meter_high = 46u;
    tuning->gap_ms = 700u;
    tuning->heavy_always = true;
    tuning->volume = 0;
}

void recomp_hit_voice_parse_tuning(const char *text, RecompHitVoiceTuning *tuning)
{
    while (*text != '\0') {
        char key[32] = {0};
        size_t k = 0u;
        while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') ++text;
        while (*text != '\0' && *text != '=' && *text != '\n' && k + 1u < sizeof key)
            if (*text != ' ' && *text != '\t') key[k++] = (char)tolower((unsigned char)*text++);
            else ++text;
        if (*text != '=') {
            while (*text != '\0' && *text != '\n') ++text;
            continue;
        }
        char *end = NULL;
        const double value = strtod(text + 1, &end);
        const bool ok = end != text + 1;
        text = end != NULL && end > text ? end : text + 1;
        while (*text != '\0' && *text != '\n') ++text;
        if (!ok) continue;
        const uint32_t whole = value < 0.0 ? 0u : value > 100000.0 ? 100000u : (uint32_t)(value + 0.5);
        if (strcmp(key, "medium_from") == 0) tuning->medium_from = whole;
        else if (strcmp(key, "heavy_from") == 0) tuning->heavy_from = whole;
        else if (strcmp(key, "meter_low") == 0) tuning->meter_low = whole;
        else if (strcmp(key, "meter_high") == 0) tuning->meter_high = whole;
        else if (strcmp(key, "gap_ms") == 0) tuning->gap_ms = whole;
        else if (strcmp(key, "heavy_always") == 0) tuning->heavy_always = value != 0.0;
        else if (strcmp(key, "volume_db") == 0 && value >= -40.0 && value <= 20.0)
            tuning->volume = (int32_t)(value * 100.0 + (value < 0.0 ? -0.5 : 0.5));
    }
    if (tuning->meter_high < tuning->meter_low) tuning->meter_high = tuning->meter_low;
    if (tuning->heavy_from < tuning->medium_from) tuning->heavy_from = tuning->medium_from;
}

const char *recomp_hit_voice_prefix(uint8_t character)
{
    return character < CHARACTERS ? PREFIX[character] : NULL;
}

unsigned recomp_hit_voice_level(const RecompHitVoiceTuning *tuning, uint32_t base)
{
    return base < tuning->medium_from ? 1u : base < tuning->heavy_from ? 2u : 3u;
}

bool recomp_hit_voice_should_grunt(const RecompHitVoiceTuning *tuning, uint32_t meter, uint32_t threshold,
    unsigned level, double since_grunt)
{
    if (level < 1u || level > LEVELS || since_grunt < tuning->gap_ms) return false;
    return (level == 3u && tuning->heavy_always) || meter >= threshold;
}

unsigned recomp_hit_voice_pick(unsigned count, uint32_t roll, int last)
{
    if (count <= 1u) return 0u;
    unsigned pick = roll % count;
    if ((int)pick == last) pick = (pick + 1u + (roll >> 8) % (count - 1u)) % count;
    return pick;
}

/* Case-blind search for `word` (in capitals) in `name`. */
static const char *find(const char *name, const char *word)
{
    const size_t n = strlen(word);
    for (; *name != '\0'; ++name) {
        size_t i = 0u;
        while (i < n && name[i] != '\0' && toupper((unsigned char)name[i]) == word[i]) ++i;
        if (i == n) return name;
    }
    return NULL;
}

unsigned recomp_hit_voice_kind(const char *name)
{
    const size_t length = strlen(name);
    if (length < 4u || find(name + length - 4u, ".WAV") == NULL) return 0u;
    const char *hit = find(name, "HIT_LV");
    if (hit != NULL) return hit[6] >= '1' && hit[6] <= '3' ? (unsigned)(hit[6] - '0') : 0u;
    /* KO as its own word: at the start or after a separator. */
    for (const char *ko = find(name, "KO"); ko != NULL; ko = find(ko + 1, "KO"))
        if ((ko == name || ko[-1] == '_' || ko[-1] == '-' || ko[-1] == ' ') &&
            (ko[2] == '_' || ko[2] == '-' || ko[2] == '.' || ko[2] == ' '))
            return 4u;
    return 0u;
}

static uint32_t next_random(unsigned side)
{
    uint32_t seed = seeds[side];
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seeds[side] = seed;
}

static double clock_offset;

void recomp_hit_voice_advance_clock(double ms) { clock_offset += ms; }

static double now_ms(void) { return recomp_host_monotonic_ms() + clock_offset; }

static uint32_t draw_threshold(unsigned side, const RecompHitVoiceTuning *tuning)
{
    return tuning->meter_low + next_random(side) % (tuning->meter_high - tuning->meter_low + 1u);
}

static uint32_t le32(const uint8_t *b) { return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; }

enum { SILENCE_THRESHOLD = 256 };
static const double PEAK_CEILING = 29204.0;     /* -1 dBFS */
static const double TARGET_RMS = 0.251188643150958; /* -12 dBFS */
static const double MOST_GAIN = 4.0;            /* 12 dB */

/* Active RMS of x's pre-gain active samples, each times its level[], as full
   scale 1. Gating on x[i] matches step 2 so rising gain never pulls quiet
   tails into the active set. */
static double active_rms(const double *x, const double *level, uint32_t n)
{
    double sum_sq = 0.0;
    uint32_t active = 0u;
    for (uint32_t i = 0u; i < n; ++i) {
        if (fabs(x[i]) < (double)SILENCE_THRESHOLD) continue;
        const double y = x[i] * level[i];
        sum_sq += y * y;
        ++active;
    }
    return active > 0u ? sqrt(sum_sq / (double)active) / 32768.0 : 0.0;
}

/* level[]: `gain`, dipping where x would pass the ceiling and ramping back
   over at most LIMIT_RAMP samples to either side. */
static void limit_peaks(const double *x, double *level, uint32_t n, double gain)
{
    enum { LIMIT_RAMP = 960u }; /* 20 ms */
    const double step = 1.0 / (double)LIMIT_RAMP;
    double dip = 1.0;
    for (uint32_t i = 0u; i < n; ++i) {
        const double a = fabs(x[i]) * gain;
        dip = fmin(dip + step, a > PEAK_CEILING ? PEAK_CEILING / a : 1.0);
        level[i] = dip;
    }
    dip = 1.0;
    for (uint32_t i = n; i-- > 0u;) {
        dip = fmin(dip + step, level[i]);
        level[i] = dip * gain;
    }
}

/* For a clip whose peak allows less than `gain`: limits its peaks instead of
   scaling all of it down to the ceiling. Limiting takes some loudness off, so
   the gain is re-aimed, by up to 6 dB. Leaves x levelled and returns true, or
   untouched and false on allocation failure. */
static bool level_around_peaks(double *x, uint32_t n, double gain)
{
    double *level = malloc((size_t)n * sizeof *level);
    if (level == NULL) return false;
    const double most = fmin(gain * 2.0, MOST_GAIN);
    limit_peaks(x, level, n, gain);
    double rms = active_rms(x, level, n);
    for (unsigned pass = 0u; pass < 3u && rms > 0.0 && rms < TARGET_RMS && gain < most; ++pass) {
        gain = fmin(gain * TARGET_RMS / rms, most);
        limit_peaks(x, level, n, gain);
        rms = active_rms(x, level, n);
    }
    for (uint32_t i = 0u; i < n; ++i) x[i] *= level[i];
    free(level);
    return true;
}

void recomp_hit_voice_process_clip(int16_t *pcm, uint32_t *frames)
{
    if (pcm == NULL || frames == NULL || *frames == 0u) return;
    uint32_t n = *frames;
    /* 1. Trim leading codec/capture silence (~-42 dBFS), keeping 2 ms lead-in
       and a 1 ms fade-in so trimmed clips never click. Pure silence is kept
       intact (e.g. synthetic test clips). */
    enum { LEAD_IN = 96u, FADE_IN = 48u };
    uint32_t onset = 0u;
    while (onset < n) {
        const int v = pcm[onset];
        if (v >= SILENCE_THRESHOLD || v <= -SILENCE_THRESHOLD) break;
        ++onset;
    }
    if (onset == n) return;
    if (onset > LEAD_IN) {
        const uint32_t trim = onset - LEAD_IN;
        n -= trim;
        memmove(pcm, pcm + trim, (size_t)n * sizeof *pcm);
        const uint32_t fade = n < FADE_IN ? n : FADE_IN;
        for (uint32_t i = 0u; i < fade; ++i)
            pcm[i] = (int16_t)((int32_t)pcm[i] * (int32_t)i / (int32_t)fade);
        *frames = n;
    }

    /* 2. 2nd-order Butterworth low-pass at 10.5 kHz (fs = 48 kHz) to match
       DOA2U's 22.05 kHz native combat voice bandwidth (11.025 kHz Nyquist). */
    const double w0 = 2.0 * 3.14159265358979323846 * 10500.0 / (double)RATE;
    const double cos_w0 = cos(w0), sin_w0 = sin(w0);
    const double alpha = sin_w0 / 1.4142135623730950488;
    const double a0 = 1.0 + alpha;
    const double b0 = ((1.0 - cos_w0) * 0.5) / a0;
    const double b1 = (1.0 - cos_w0) / a0;
    const double b2 = b0;
    const double a1 = (-2.0 * cos_w0) / a0;
    const double a2 = (1.0 - alpha) / a0;
    double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;
    double sum_sq = 0.0, max_abs = 0.0;
    uint32_t active = 0u;
    double *filtered = malloc((size_t)n * sizeof *filtered);
    if (filtered == NULL) return;
    for (uint32_t i = 0u; i < n; ++i) {
        const double x0 = (double)pcm[i];
        const double y0 = b0 * x0 + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1; x1 = x0; y2 = y1; y1 = y0;
        filtered[i] = y0;
        const double a = fabs(y0);
        if (a > max_abs) max_abs = a;
        if (a >= (double)SILENCE_THRESHOLD) {
            sum_sq += y0 * y0;
            ++active;
        }
    }

    /* 3. Active-RMS loudness normalization to -12 dBFS (matching DOA2U's
       native combat voice level with headroom), gain clamped to +/-12 dB and
       peaks limited to -1 dBFS. */
    double gain = 1.0;
    if (active > 0u && max_abs > 0.0) {
        const double rms = sqrt(sum_sq / (double)active) / 32768.0;
        if (rms > 1e-6) {
            gain = TARGET_RMS / rms;
            if (gain < 0.25) gain = 0.25;
            if (gain > MOST_GAIN) gain = MOST_GAIN;
        }
        if (max_abs * gain > PEAK_CEILING) {
            gain = level_around_peaks(filtered, n, gain) ? 1.0 : PEAK_CEILING / max_abs;
        }
    }
    for (uint32_t i = 0u; i < n; ++i) {
        const double s = filtered[i] * gain;
        const long rounded = s >= 0.0 ? (long)(s + 0.5) : (long)(s - 0.5);
        pcm[i] = rounded > 32767 ? 32767 : rounded < -32768 ? -32768 : (int16_t)rounded;
    }
    free(filtered);
}

/* A 16-bit mono 48 kHz WAV, or false. */
static bool load_clip(const char *path, Clip *clip)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return false;
    uint8_t header[12];
    bool ok = fread(header, 1, 12, file) == 12 && memcmp(header, "RIFF", 4) == 0 && memcmp(header + 8, "WAVE", 4) == 0;
    bool format = false;
    clip->pcm = NULL;
    while (ok) {
        uint8_t chunk[8];
        if (fread(chunk, 1, 8, file) != 8) { ok = false; break; }
        const uint32_t size = le32(chunk + 4);
        if (memcmp(chunk, "fmt ", 4) == 0 && size >= 16u) {
            uint8_t fmt[16];
            if (fread(fmt, 1, 16, file) != 16) { ok = false; break; }
            format = fmt[0] == 1 && fmt[1] == 0 && fmt[2] == 1 && fmt[3] == 0 && le32(fmt + 4) == RATE &&
                fmt[14] == 16 && fmt[15] == 0;
            const uint64_t skip = (uint64_t)(size - 16u) + (size & 1u);
            if (skip > (uint64_t)LONG_MAX || fseek(file, (long)skip, SEEK_CUR) != 0) ok = false;
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (!format || size < 2u) { ok = false; break; }
            clip->frames = size / 2u;
            clip->pcm = malloc((size_t)clip->frames * 2u);
            ok = clip->pcm != NULL && fread(clip->pcm, 2, clip->frames, file) == clip->frames;
            /* WAV is little-endian, as every host this runs on. */
            break;
        } else {
            const uint64_t skip = (uint64_t)size + (size & 1u);
            if (skip > (uint64_t)LONG_MAX || fseek(file, (long)skip, SEEK_CUR) != 0) ok = false;
        }
    }
    fclose(file);
    if (ok) {
        recomp_hit_voice_process_clip(clip->pcm, &clip->frames);
    } else {
        free(clip->pcm);
        clip->pcm = NULL;
        clip->frames = 0u;
    }
    return ok;
}

static void add_file(Bank *bank, const char *folder, const char *name)
{
    const unsigned kind = recomp_hit_voice_kind(name);
    if (kind == 0u) return;
    unsigned *count = kind == 4u ? &bank->kos : &bank->hits[kind];
    Clip *pool = kind == 4u ? bank->ko : bank->hit[kind];
    if (*count >= CLIPS) return;
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    if (load_clip(path, &pool[*count])) ++*count;
    else fprintf(stderr, "recomp hit voices: %s is not a 16-bit mono 48 kHz WAV\n", path);
}

static long long modified(const char *path)
{
    struct stat info;
    return stat(path, &info) == 0 ? (long long)info.st_mtime : -1;
}

static void folder_of(const char *prefix, char *folder, size_t size)
{
    snprintf(folder, size, "%s/%s/selections", root, prefix);
}

static long long bank_stamp(const char *prefix)
{
    char folder[1100], ini[1120];
    folder_of(prefix, folder, sizeof folder);
    snprintf(ini, sizeof ini, "%s/voice.ini", folder);
    return modified(folder) * 1000003LL + modified(ini);
}

static uint32_t loaded_clips_mask;

static void free_bank(Bank *bank)
{
    const ptrdiff_t index = bank - banks;
    if (index >= 0 && index < (ptrdiff_t)CHARACTERS) loaded_clips_mask &= ~(1u << (unsigned)index);
    for (unsigned side = 0u; side < 2u; ++side)
        if (voices[side].bank == bank) {
            if (voices[side].clip != NULL) recomp_audio_output_reset_voice(RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side);
            voices[side].clip = NULL;
            voices[side].bank = NULL;
            voices[side].crying = false;
            voices[side].logical.active = false;
            memset(&voices[side].playing, 0, sizeof voices[side].playing);
            memset(voices[side].started_clips, 0, sizeof voices[side].started_clips);
        }
    for (unsigned level = 0u; level <= LEVELS; ++level)
        for (unsigned i = 0u; i < bank->hits[level]; ++i) free(bank->hit[level][i].pcm);
    for (unsigned i = 0u; i < bank->kos; ++i) free(bank->ko[i].pcm);
    memset(bank, 0, sizeof *bank);
}

static void load_bank(Bank *bank, const char *prefix, unsigned character)
{
    char folder[1100];
    folder_of(prefix, folder, sizeof folder);
    recomp_hit_voice_default_tuning(&bank->tuning);
    char ini[1120];
    snprintf(ini, sizeof ini, "%s/voice.ini", folder);
    FILE *file = fopen(ini, "rb");
    if (file != NULL) {
        char text[2048];
        const size_t got = fread(text, 1, sizeof text - 1u, file);
        text[got] = '\0';
        fclose(file);
        recomp_hit_voice_parse_tuning(text, &bank->tuning);
    }
#ifdef _WIN32
    char pattern[1110];
    snprintf(pattern, sizeof pattern, "%s/*", folder);
    struct _finddata_t entry;
    const intptr_t handle = _findfirst(pattern, &entry);
    if (handle != -1) {
        do {
            if ((entry.attrib & _A_SUBDIR) == 0) add_file(bank, folder, entry.name);
        } while (_findnext(handle, &entry) == 0);
        _findclose(handle);
    }
#else
    DIR *dir = opendir(folder);
    if (dir != NULL) {
        for (struct dirent *entry; (entry = readdir(dir)) != NULL;) add_file(bank, folder, entry->d_name);
        closedir(dir);
    }
#endif
    if (character < CHARACTERS && bank->hits[1] + bank->hits[2] + bank->hits[3] + bank->kos > 0u)
        loaded_clips_mask |= 1u << character;
    fprintf(stderr, "recomp hit voices: character %u is %s, %u/%u/%u hit and %u KO clips\n",
        character, prefix, bank->hits[1], bank->hits[2], bank->hits[3], bank->kos);
}

static Bank *bank_for(uint8_t character)
{
    const char *prefix = recomp_hit_voice_prefix(character);
    if (prefix == NULL || root[0] == '\0') return NULL;
    Bank *bank = &banks[character];
    const double now = now_ms();
    /* Reloaded when the editor changes the folder, a second at most later. */
    if (!bank->loaded || now - bank->checked >= RECHECK_MS) {
        const long long stamp = bank_stamp(prefix);
        if (!bank->loaded || stamp != bank->stamp) {
            free_bank(bank);
            load_bank(bank, prefix, character);
            bank->loaded = true;
            bank->stamp = stamp;
        }
        bank->checked = now;
    }
    return bank->hits[1] + bank->hits[2] + bank->hits[3] + bank->kos > 0u ? bank : NULL;
}

static void stop_host(unsigned side)
{
    if (voices[side].clip != NULL) recomp_audio_output_reset_voice(RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side);
    voices[side].clip = NULL;
}

static void stop(unsigned side)
{
    stop_host(side);
    voices[side].crying = false;
    voices[side].logical.active = false;
    memset(&voices[side].playing, 0, sizeof voices[side].playing);
    memset(voices[side].started_clips, 0, sizeof voices[side].started_clips);
}

bool recomp_hit_voice_wants_hints(void)
{
    return choice != 0u &&
        (loaded_clips_mask != 0u || voices[0].clip != NULL || voices[1].clip != NULL);
}

void recomp_hit_voice_set_mix_hint(int32_t game_volume_db, float wet_send, bool muted)
{
    if (game_volume_db < -10000) game_volume_db = -10000;
    if (game_volume_db > 0) game_volume_db = 0;
    if (!(wet_send >= 0.0f)) wet_send = 0.0f;
    if (wet_send > 1.0f) wet_send = 1.0f;
    const bool was_muted = mix_muted;
    mix_game_volume_db = game_volume_db;
    mix_wet_send = wet_send;
    mix_muted = muted;
    if (muted && !was_muted) {
        stop(0u);
        stop(1u);
    }
}

void recomp_hit_voice_set_spatial_hint(const RecompHrtfFilter *hrtf,
    const float *dry, const float *wet, uint32_t speakers, bool valid)
{
    if (!valid || hrtf == NULL || hrtf->left == NULL || hrtf->right == NULL ||
        dry == NULL || wet == NULL || (speakers != 2u && speakers != 6u)) {
        spatial_valid = false;
        return;
    }
    spatial_hrtf = *hrtf;
    memcpy(spatial_dry, dry, sizeof spatial_dry);
    memcpy(spatial_wet, wet, sizeof spatial_wet);
    spatial_speakers = speakers;
    spatial_valid = true;
}

/* Routes a 3-channel HRTF hit voice with DOA2U's live 3D dry/wet matrices,
   falling back to dry-only if the stage reverb submix is inactive. */
static bool apply_hit_voice_spatial_routing(unsigned side, const Voice *voice)
{
    const uint32_t slot = RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side;
    if (recomp_audio_output_set_voice_routing(slot, 3u, voice->dry, voice->wet)) return true;
    static const float no_wet[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    (void)recomp_audio_output_set_voice_routing(slot, 3u, voice->dry, no_wet);
    return false;
}

/* Fallback mono routing before any 3D voice has played: constant-power stereo
   separation (or DOA2U-style -12 dB center blend in 5.1) + stage reverb send. */
static bool apply_hit_voice_routing(unsigned side, float *applied_wet)
{
    const uint32_t slot = RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side;
    const uint32_t speakers = recomp_audio_output_speakers();
    const float l = side == 0u ? 0.78f : 0.62f;
    const float r = side == 0u ? 0.62f : 0.78f;
    float dry[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    if (speakers == 6u) {
        dry[0] = l * 0.90f;
        dry[1] = r * 0.90f;
        dry[2] = 0.25f;
    } else {
        dry[0] = l;
        dry[1] = r;
    }
    const float wet[2] = {mix_wet_send * l, mix_wet_send * r};
    *applied_wet = mix_wet_send;
    if (recomp_audio_output_set_voice_routing(slot, 1u, dry, wet)) return true;
    if (mix_wet_send > 0.0f) {
        const float no_wet[2] = {0.0f, 0.0f};
        *applied_wet = 0.0f;
        return recomp_audio_output_set_voice_routing(slot, 1u, dry, no_wet) != 0;
    }
    return false;
}

static bool rollback_replaying; /* a netplay rollback is running frames again */
static bool rollback_pending_sync; /* state restored; reconcile host voices on next visible frame */
static uint32_t rollback_frame;   /* the session frame + 1; 0 outside a session */
static double session_base_ms;    /* host monotonic ms anchored to session frame 0 */

void recomp_hit_voice_pump(void)
{
    if (rollback_replaying) return;
    static float ears[3u * 12000u];
    const double now = now_ms();
    for (unsigned side = 0u; side < 2u; ++side) {
        Voice *voice = &voices[side];
        if (voice->clip == NULL) continue;
        const double played = (now - voice->start) * (RATE / 1000.0);
        uint32_t target = played <= 0.0 ? LEAD : (uint32_t)played + LEAD;
        if (target > voice->clip->frames) target = voice->clip->frames;
        /* Pumped every frame, and unpaced frames come fast: send whole chunks. */
        if (target > voice->sent && (target - voice->sent >= CHUNK || target == voice->clip->frames)) {
            const bool starting = voice->starting;
            voice->starting = false;
            const uint32_t speakers = recomp_audio_output_speakers();
            if (starting) {
                if (spatial_valid && spatial_speakers == speakers &&
                    spatial_hrtf.left != NULL && spatial_hrtf.right != NULL) {
                    memset(&voice->hrtf, 0, sizeof voice->hrtf);
                    voice->hrtf.filter = spatial_hrtf;
                    memcpy(voice->dry, spatial_dry, sizeof voice->dry);
                    memcpy(voice->wet, spatial_wet, sizeof voice->wet);
                    voice->speakers = speakers;
                    voice->spatial = true;
                    voice->spatial_routed = false;
                } else {
                    voice->spatial = false;
                    voice->spatial_routed = false;
                }
            }
            const unsigned idx = choice < 4u ? choice : 2u;
            int32_t volume = mix_muted ? -10000
                : mix_game_volume_db + (voice->spatial ? SPATIAL_OFFSETS[idx] : VOLUME_OFFSETS[idx]) +
                  (voice->bank != NULL ? voice->bank->tuning.volume : 0);
            if (volume > 0) volume = 0;
            if (volume < -10000) volume = -10000;
            if (voice->spatial) {
                if (!voice->spatial_routed)
                    voice->spatial_routed = apply_hit_voice_spatial_routing(side, voice);
                const uint32_t total = target - voice->sent;
                for (uint32_t done = 0u; done < total;) {
                    const uint32_t piece = total - done < 12000u ? total - done : 12000u;
                    const uint32_t rendered = recomp_hrtf_render(&voice->hrtf,
                        voice->clip->pcm + voice->sent + done, piece, RATE, ears, 12000u);
                    if (rendered > 0u) {
                        recomp_audio_output_submit(RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side,
                            (const uint8_t *)(const void *)ears, rendered * 12u, RATE, 3u, 32u, volume);
                    }
                    done += piece;
                }
            } else {
                if (starting || voice->applied_wet_send != mix_wet_send || voice->applied_speakers != speakers) {
                    float applied_wet = 0.0f;
                    const bool ok = apply_hit_voice_routing(side, &applied_wet);
                    voice->applied_wet_send = applied_wet;
                    voice->applied_speakers = ok ? speakers : 0u;
                }
                recomp_audio_output_submit(RECOMP_AUDIO_OUTPUT_HIT_VOICE_SLOT + side,
                    (const uint8_t *)(voice->clip->pcm + voice->sent), (target - voice->sent) * 2u, RATE, 1u, 16u, volume);
            }
            voice->sent = target;
        }
        /* Let the queued tail play out; the slot is reset by the next clip. */
        if (voice->sent == voice->clip->frames && played > voice->clip->frames + RATE / 4u) {
            voice->clip = NULL;
            voice->crying = false;
            voice->logical.active = false;
        }
    }
}

static void play(unsigned side, const Bank *bank, const Clip *clip, bool cry)
{
    stop_host(side);
    Voice *voice = &voices[side];
    voice->clip = clip;
    voice->bank = bank;
    voice->sent = 0u;
    voice->starting = true;
    voice->start = now_ms();
    voice->crying = cry;
    voice->spatial = false;
}

/* The nearest level to `level` with clips, preferring lighter ones. */
static unsigned level_with_clips(const Bank *bank, unsigned level)
{
    for (unsigned d = 0u; d < LEVELS; ++d) {
        if (level > d && bank->hits[level - d] > 0u) return level - d;
        if (level + d <= LEVELS && bank->hits[level + d] > 0u) return level + d;
    }
    return 0u;
}

static void cry(unsigned side, uint8_t character, Bank *bank);
static void note_event(unsigned side, const Bank *bank, unsigned level, unsigned clip);

static bool clip_id_equal(const ClipId *a, const ClipId *b)
{
    return a->active == b->active && a->character == b->character && a->level == b->level &&
        a->clip == b->clip && a->stamp == b->stamp && a->origin == b->origin;
}

static const Clip *resolve_clip(const ClipId *id, const Bank **out_bank)
{
    if (!id->active || id->character >= CHARACTERS) return NULL;
    const Bank *bank = &banks[id->character];
    if (!bank->loaded || bank->stamp != id->stamp) return NULL;
    *out_bank = bank;
    if (id->level == 0u) return id->clip < bank->kos ? &bank->ko[id->clip] : NULL;
    if (id->level <= LEVELS && id->clip < bank->hits[id->level]) return &bank->hit[id->level][id->clip];
    return NULL;
}

/* Compares the whole id: a rerun can turn a frame's grunt into another clip. */
static StartedClip *find_started(Voice *voice, const ClipId *id)
{
    if (!id->active) return NULL;
    for (unsigned i = 0u; i < STARTED; ++i)
        if (clip_id_equal(&voice->started_clips[i].id, id)) return &voice->started_clips[i];
    return NULL;
}

/* Records voice->playing, just started; outside a session ids are not unique. */
static void note_started(Voice *voice)
{
    if (voice->playing.origin == 0u) return;
    StartedClip *started = find_started(voice, &voice->playing);
    if (started == NULL) started = &voice->started_clips[voice->started_next++ % STARTED];
    *started = (StartedClip){voice->playing, voice->start};
}

/* The rewound state says a clip plays that has already ended on the host. */
static void end_logical(Voice *voice)
{
    voice->logical.active = false;
    voice->crying = false;
}

/* Reconciles host audio output with the post-rewind logical timeline: stops
   phantom clips from removed frames, keeps surviving clips playing smoothly,
   resumes one a phantom cut short (even across speculative reruns), and starts
   any new clip produced by corrected rerun frames. */
static void sync_host_voice(unsigned side)
{
    Voice *voice = &voices[side];
    if (!voice->logical.active) {
        stop_host(side);
        memset(&voice->playing, 0, sizeof voice->playing);
        voice->crying = false; /* a cry the KO replay played has no logical clip */
        return;
    }
    if (clip_id_equal(&voice->logical, &voice->playing)) {
        if (voice->clip == NULL) end_logical(voice);
        return;
    }
    stop_host(side);
    const Bank *bank = NULL;
    const Clip *clip = resolve_clip(&voice->logical, &bank);
    const StartedClip *started = find_started(voice, &voice->logical);
    const double elapsed = started != NULL ? (now_ms() - started->start_ms) * (RATE / 1000.0) : 0.0;
    if (clip == NULL || elapsed >= clip->frames) {
        memset(&voice->playing, 0, sizeof voice->playing);
        end_logical(voice);
        return;
    }
    play(side, bank, clip, voice->logical.level == 0u);
    voice->playing = voice->logical;
    if (started != NULL) {
        voice->start = started->start_ms;
        voice->sent = (uint32_t)elapsed;
    } else {
        note_started(voice);
    }
}

static double voice_time_ms(void)
{
    if (rollback_frame != 0u)
        return session_base_ms + clock_offset + (double)(rollback_frame - 1u) * (1000.0 / 60.0);
    return now_ms();
}

/* Tracks the active rollback session frame. Hidden rerun frames update only
   the rewound logical state; returning to a visible frame reconciles host
   audio output so phantom grunts stop and surviving ones continue smoothly. */
void recomp_hit_voice_set_rollback_frame(uint32_t frame, bool replaying)
{
    const bool was_replaying = rollback_replaying;
    const uint32_t previous = rollback_frame;
    if (frame == UINT32_MAX) {
        if (was_replaying || rollback_pending_sync) {
            rollback_replaying = false;
            rollback_pending_sync = false;
            sync_host_voice(0u);
            sync_host_voice(1u);
            recomp_hit_voice_pump();
        }
        rollback_frame = 0u;
        rollback_replaying = false;
        rollback_pending_sync = false;
        memset(&voices[0].playing, 0, sizeof voices[0].playing);
        memset(&voices[1].playing, 0, sizeof voices[1].playing);
        memset(voices[0].started_clips, 0, sizeof voices[0].started_clips);
        memset(voices[1].started_clips, 0, sizeof voices[1].started_clips);
        return;
    }
    if (previous == 0u)
        session_base_ms = recomp_host_monotonic_ms() - (double)frame * (1000.0 / 60.0);
    rollback_frame = frame + 1u;
    rollback_replaying = replaying;
    if (!replaying && (was_replaying || rollback_pending_sync)) {
        rollback_pending_sync = false;
        sync_host_voice(0u);
        sync_host_voice(1u);
        recomp_hit_voice_pump();
    }
}

/* life: the side's life before the hit; after: once it landed; base: the
   hit's base damage (its landed damage when 0x10ce60 gave none). */

static void voice_hit(unsigned side, uint32_t base, uint16_t life, uint16_t after)
{
    const uint8_t character = *recomp_memory(SIDE_CHARACTER + side * SIDE_STRIDE, 1u);
    Bank *bank = bank_for(character);
    if (bank == NULL) return;
    const RecompHitVoiceTuning *tuning = &bank->tuning;
    Voice *voice = &voices[side];
    const double now = voice_time_ms();
    if (voice->threshold < tuning->meter_low || voice->threshold > tuning->meter_high)
        voice->threshold = draw_threshold(side, tuning);
    if (now - voice->last_hit_time >= HIT_MEMORY_MS) {
        /* A fresh exchange: the meter starts partly full, so its first hit may grunt. */
        voice->meter = next_random(side) % (voice->threshold + 1u);
    }
    voice->last_hit_time = now;
    if (life == 0u || voice->crying) return; /* down already, or crying */
    if (after == 0u) {
        cry(side, character, bank);
        return;
    }
    voice->meter += base;
    const unsigned asked = recomp_hit_voice_level(tuning, base);
    if (!recomp_hit_voice_should_grunt(tuning, voice->meter, voice->threshold, asked, now - voice->last_grunt)) return;
    const unsigned level = level_with_clips(bank, asked);
    if (level == 0u) return;
    const unsigned pick = recomp_hit_voice_pick(bank->hits[level], next_random(side), voice->last_hit[level]);
    voice->last_hit[level] = (int)pick;
    voice->last_grunt = now;
    voice->meter = 0u;
    voice->threshold = draw_threshold(side, tuning);
    voice->logical = (ClipId){true, character, (uint8_t)level, (uint8_t)pick, bank->stamp, rollback_frame};
    note_event(side, bank, level, pick);
    if (!rollback_replaying) {
        play(side, bank, &bank->hit[level][pick], false);
        voice->playing = voice->logical;
        note_started(voice);
    }
}

static void cry(unsigned side, uint8_t character, Bank *bank)
{
    Voice *voice = &voices[side];
    voice->meter = 0u;
    if (bank->kos == 0u) return;
    const unsigned pick = recomp_hit_voice_pick(bank->kos, next_random(side), voice->last_ko);
    voice->last_ko = (int)pick;
    voice->crying = true;
    voice->logical = (ClipId){true, character, 0u, (uint8_t)pick, bank->stamp, rollback_frame};
    note_event(side, bank, 0u, pick);
    if (!rollback_replaying) {
        play(side, bank, &bank->ko[pick], true);
        voice->playing = voice->logical;
        note_started(voice);
    }
}

/* ---- DOA2U's replay ----------------------------------------------------
   The game keeps the fight's last RING_LENGTH (0x8a7eec, 300) frames as
   snapshots in a ring, writing frame after frame at RING_WRITE (0x8a7ef8)
   and counting the frames held at RING_HELD (0x8a7f00, which starts again
   from 0 each round). It keeps on for about two seconds after a KO, through
   the fall. The replay then plays the ring back from oldest to newest: its
   frame shown (REPLAY_FRAME, 0x87ae2c, 0..length-1, from the float position
   at 0x87d25c) walks forward from ~60 while the ring stands still. A frame
   written at ring index k is replay frame (k - newest - 1) mod length.

   Every clip a fighter voices is noted with the ring frame it played on;
   as the replay passes that frame the same clip plays again, so the replay
   sounds as the fight did, grunts and KO cry alike. */
enum {
    RING_WRITE = 0x008a7ef8u,
    RING_LENGTH = 0x008a7eecu,
    RING_HELD = 0x008a7f00u,
    REPLAY_FRAME = 0x0087ae2cu,
    EVENTS = 64u,
};

typedef struct Event {
    uint32_t frame;          /* the ring frame it played on, counted from the round's start */
    uint8_t side, level;     /* level 1..3 a grunt, 0 the KO cry */
    uint8_t clip;
    long long stamp;         /* the bank it came from */
} Event;

static Event events[EVENTS];
static unsigned event_count;
static uint32_t ring_frames;     /* frames written this round */
static uint16_t last_write, last_shown, last_held;

static uint32_t ring_now(void)
{
    const uint16_t length = *recomp_memory_u16(RING_LENGTH);
    const uint16_t write = *recomp_memory_u16(RING_WRITE);
    return length == 0u ? ring_frames : ring_frames + (uint32_t)((write + length - last_write) % length);
}

static void note_event(unsigned side, const Bank *bank, unsigned level, unsigned clip)
{
    if (event_count == EVENTS) {
        memmove(events, events + 1, sizeof events - sizeof events[0]);
        --event_count;
    }
    events[event_count++] = (Event){ring_now(), (uint8_t)side, (uint8_t)level, (uint8_t)clip, bank->stamp};
}

static uint8_t last_character[2] = {0xffu, 0xffu}; /* 0xff: none seen this session */

void recomp_hit_voice_frame(void)
{
    /* Any frame outside a match ends a spectated stream: the next one's first
       frame must not read the guest's old life as a fall. */
    if (*recomp_memory(GAME_MODE_STATE, 1u) != 5u) last_character[0] = last_character[1] = 0xffu;
    const uint16_t write = *recomp_memory_u16(RING_WRITE);
    const uint16_t shown = *recomp_memory_u16(REPLAY_FRAME);
    const uint16_t length = *recomp_memory_u16(RING_LENGTH);
    const uint16_t held = *recomp_memory_u16(RING_HELD);
    if (held < last_held) event_count = ring_frames = 0u; /* a new round's recording */
    else if (length != 0u) ring_frames += (uint32_t)((write + length - last_write) % length);
    /* The replay runs while the ring stands still and the shown frame steps on. */
    const bool replaying = write == last_write && shown > last_shown && shown - last_shown <= 3;
    if (!rollback_replaying && replaying && choice != 0u && length != 0u) {
        for (unsigned i = 0u; i < event_count; ++i) {
            const Event *event = &events[i];
            if (ring_frames - event->frame >= length) continue; /* no longer in the ring */
            const unsigned at = length - 1u - (ring_frames - event->frame);
            if (!(last_shown < at && shown >= at)) continue;
            Bank *bank = bank_for(*recomp_memory(SIDE_CHARACTER + event->side * SIDE_STRIDE, 1u));
            if (bank == NULL || bank->stamp != event->stamp) continue;
            if (event->level == 0u && event->clip < bank->kos)
                play(event->side, bank, &bank->ko[event->clip], true);
            else if (event->level >= 1u && event->level <= LEVELS && event->clip < bank->hits[event->level])
                play(event->side, bank, &bank->hit[event->level][event->clip], false);
        }
    }
    last_write = write;
    last_shown = shown;
    last_held = held;
    if (!rollback_replaying) recomp_hit_voice_pump();
}

/* 0x10ce60(side): the base damage of the hit side takes (in al). */
static void note_base_damage(void)
{
    const uint32_t side = *recomp_memory_u32(recomp_runtime.registers.esp + 4u);
    sub_0010CE60();
    if (side < 2u) base_damage[side] += recomp_runtime.registers.eax & 0xffu;
}

static void apply_life(void)
{
    uint16_t life[2], pending[2];
    uint32_t base[2];
    for (unsigned side = 0u; side < 2u; ++side) {
        life[side] = *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE);
        pending[side] = *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE + 2u);
        base[side] = base_damage[side];
        base_damage[side] = 0u;
    }
    sub_00119420();
    for (unsigned side = 0u; side < 2u; ++side)
        if (pending[side] != 0u && life[side] != 0u && *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE) == 0u)
            recomp_ko_replay_note_ko(side);
    if (choice == 0u) return;
    for (unsigned side = 0u; side < 2u; ++side) {
        if (pending[side] == 0u) continue;
        voice_hit(side, base[side] != 0u ? base[side] : pending[side], life[side],
            *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE));
    }
    recomp_hit_voice_pump();
}


/* 0xffd90(frame, side): cdecl. A tag or Team Battle swap changes the side's
   character and life together; that fall is no hit. */
static void spectator_side(void)
{
    const uint32_t side = *recomp_memory(recomp_runtime.registers.esp + 8u, 1u);
    if (side >= 2u) {
        sub_000FFD90();
        return;
    }
    const uint16_t life = *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE);
    sub_000FFD90();
    const uint16_t after = *recomp_memory_u16(SIDE_LIFE + side * SIDE_STRIDE);
    const uint8_t character = *recomp_memory(SIDE_CHARACTER + side * SIDE_STRIDE, 1u);
    const bool same = character == last_character[side];
    last_character[side] = character;
    if (choice == 0u || !same || after >= life || life == 0xffffu) return;
    voice_hit(side, (uint32_t)(life - after), life, after);
    recomp_hit_voice_pump();
}

static void preload_banks(void)
{
    if (choice == 0u || root[0] == '\0') return;
    /* Loaded now: reading a bank on a fight's first hit held that frame
       75-120 ms, which starved netplay audio. Edits still reload in bank_for. */
    for (unsigned character = 0u; character < CHARACTERS; ++character) {
        free_bank(&banks[character]);
        bank_for((uint8_t)character);
    }
}

void recomp_hit_voice_set_choice(unsigned value)
{
    const unsigned previous = choice;
    choice = value < 4u ? value : 2u;
    if (choice == 0u) {
        stop(0u);
        stop(1u);
    } else if (previous == 0u) {
        preload_banks();
    }
}

void recomp_hit_voice_install(const char *directory)
{
    snprintf(root, sizeof root, "%s", directory != NULL ? directory : "");
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    seeds[0] = ((uint32_t)t.tv_sec * 2654435761u ^ (uint32_t)t.tv_nsec) | 1u;
    seeds[1] = seeds[0] * 2654435761u;
    base_damage[0] = base_damage[1] = 0u;
    last_character[0] = last_character[1] = 0xffu;
    event_count = 0u;
    ring_frames = 0u;
    last_write = last_shown = last_held = 0u;
    rollback_replaying = false;
    rollback_pending_sync = false;
    rollback_frame = 0u;
    mix_game_volume_db = DEFAULT_GAME_VOLUME_DB;
    mix_wet_send = DEFAULT_WET_SEND;
    mix_muted = false;
    for (unsigned side = 0u; side < 2u; ++side) {
        Voice *voice = &voices[side];
        voice->clip = NULL;
        voice->bank = NULL;
        voice->crying = false;
        voice->last_grunt = voice->last_hit_time = -1e9;
        voice->meter = voice->threshold = 0u;
        voice->last_ko = -1;
        memset(&voice->logical, 0, sizeof voice->logical);
        memset(&voice->playing, 0, sizeof voice->playing);
        memset(voice->started_clips, 0, sizeof voice->started_clips);
        voice->started_next = 0u;
        for (unsigned level = 0u; level <= LEVELS; ++level) voice->last_hit[level] = -1;
    }
    for (unsigned character = 0u; character < CHARACTERS; ++character) free_bank(&banks[character]);
    preload_banks();
}

typedef struct HitVoiceSideState {
    double last_grunt, last_hit_time;
    uint32_t meter, threshold;
    bool crying;
    int last_hit[LEVELS + 1u], last_ko;
    ClipId logical;
} HitVoiceSideState;

typedef struct HitVoiceState {
    HitVoiceSideState side[2];
    uint32_t seeds[2];
    uint32_t base_damage[2];
    uint8_t last_character[2];
    Event events[EVENTS];
    unsigned event_count;
    uint32_t ring_frames;
    uint16_t last_write, last_shown, last_held;
} HitVoiceState;

size_t recomp_hit_voice_state_size(void) { return sizeof(HitVoiceState); }

void recomp_hit_voice_state_save(void *saved)
{
    HitVoiceState *out = saved;
    memset(out, 0, sizeof *out);
    for (unsigned s = 0u; s < 2u; ++s) {
        out->side[s].last_grunt = voices[s].last_grunt;
        out->side[s].last_hit_time = voices[s].last_hit_time;
        out->side[s].meter = voices[s].meter;
        out->side[s].threshold = voices[s].threshold;
        out->side[s].crying = voices[s].crying;
        memcpy(out->side[s].last_hit, voices[s].last_hit, sizeof voices[s].last_hit);
        out->side[s].last_ko = voices[s].last_ko;
        out->side[s].logical = voices[s].logical;
    }
    memcpy(out->seeds, seeds, sizeof seeds);
    memcpy(out->base_damage, base_damage, sizeof base_damage);
    memcpy(out->last_character, last_character, sizeof last_character);
    memcpy(out->events, events, sizeof events);
    out->event_count = event_count;
    out->ring_frames = ring_frames;
    out->last_write = last_write;
    out->last_shown = last_shown;
    out->last_held = last_held;
}

void recomp_hit_voice_state_restore(const void *saved)
{
    const HitVoiceState *in = saved;
    for (unsigned s = 0u; s < 2u; ++s) {
        voices[s].last_grunt = in->side[s].last_grunt;
        voices[s].last_hit_time = in->side[s].last_hit_time;
        voices[s].meter = in->side[s].meter;
        voices[s].threshold = in->side[s].threshold;
        voices[s].crying = in->side[s].crying;
        memcpy(voices[s].last_hit, in->side[s].last_hit, sizeof voices[s].last_hit);
        voices[s].last_ko = in->side[s].last_ko;
        voices[s].logical = in->side[s].logical;
    }
    memcpy(seeds, in->seeds, sizeof seeds);
    memcpy(base_damage, in->base_damage, sizeof base_damage);
    memcpy(last_character, in->last_character, sizeof last_character);
    memcpy(events, in->events, sizeof events);
    event_count = in->event_count;
    ring_frames = in->ring_frames;
    last_write = in->last_write;
    last_shown = in->last_shown;
    last_held = in->last_held;
    if (rollback_frame != 0u) {
        rollback_pending_sync = true;
    } else {
        sync_host_voice(0u);
        sync_host_voice(1u);
    }
}

RecompFunction recomp_hit_voice_lookup_manual(uint32_t guest_address)
{
    return guest_address == APPLY_LIFE ? apply_life
        : guest_address == BASE_DAMAGE ? note_base_damage
        : guest_address == SPECTATOR_SIDE ? spectator_side
        : NULL;
}
