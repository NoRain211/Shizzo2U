/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "custom_stage_bundle.h"
#include "xpr_header.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#endif

enum {
    JSON_LIMIT = 0x100000,
    SFX_BANK_DEFAULT = 18,
    THUMBNAIL_DEFAULT = 18,
};

/* ---- Host files ------------------------------------------------------------ */

static void join(char *out, size_t size, const char *a, const char *b)
{
#ifdef _WIN32
    snprintf(out, size, "%s\\%s", a, b);
#else
    snprintf(out, size, "%s/%s", a, b);
#endif
}

/* The whole file, NUL-terminated, or NULL when missing, empty or past limit. */
uint8_t *custom_stage_read_file(const char *path, size_t limit, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) return NULL;
    uint8_t *data = NULL;
    long length = -1;
    if (fseek(file, 0, SEEK_END) == 0) length = ftell(file);
    if (length > 0 && (unsigned long)length <= limit && fseek(file, 0, SEEK_SET) == 0) {
        data = malloc((size_t)length + 1u);
        if (data != NULL && fread(data, 1u, (size_t)length, file) != (size_t)length) {
            free(data);
            data = NULL;
        }
    }
    fclose(file);
    if (data != NULL) data[length] = '\0';
    *size = data != NULL ? (size_t)length : 0u;
    return data;
}

typedef void (*ListEntry)(void *context, const char *name, bool directory);
static void list_directory(const char *path, ListEntry each, void *context)
{
#ifdef _WIN32
    char pattern[CUSTOM_PATH_SIZE];
    WIN32_FIND_DATAA data;
    snprintf(pattern, sizeof pattern, "%s\\*", path);
    HANDLE find = FindFirstFileA(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (strcmp(data.cFileName, ".") == 0 || strcmp(data.cFileName, "..") == 0) continue;
        each(context, data.cFileName, (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
    } while (FindNextFileA(find, &data));
    FindClose(find);
#else
    DIR *dir = opendir(path);
    if (dir == NULL) return;
    for (struct dirent *entry; (entry = readdir(dir)) != NULL;) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char full[CUSTOM_PATH_SIZE];
        struct stat info;
        snprintf(full, sizeof full, "%s/%s", path, entry->d_name);
        each(context, entry->d_name, stat(full, &info) == 0 && S_ISDIR(info.st_mode));
    }
    closedir(dir);
#endif
}

typedef struct NameList { char **names; unsigned count; } NameList;

/* Folders that are on: not starting with '.' or '_', as in mod_loader.c. */
static void add_folder(void *context, const char *name, bool directory)
{
    NameList *list = context;
    if (!directory || name[0] == '.' || name[0] == '_') return;
    char **grown = realloc(list->names, (list->count + 1u) * sizeof *grown);
    char *copy = malloc(strlen(name) + 1u);
    if (grown != NULL) list->names = grown;
    if (grown == NULL || copy == NULL) {
        free(copy);
        return;
    }
    strcpy(copy, name);
    list->names[list->count++] = copy;
}

static void free_names(NameList *list)
{
    for (unsigned i = 0u; i < list->count; ++i) free(list->names[i]);
    free(list->names);
    list->names = NULL;
    list->count = 0u;
}

static int ci_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        const int diff = tolower((unsigned char)*a) - tolower((unsigned char)*b);
        if (diff != 0 || *a == '\0') return diff;
    }
}

static int compare_names(const void *a, const void *b)
{
    return ci_cmp(*(char *const *)a, *(char *const *)b);
}

/* order.txt's folders first, in its order, then the rest by name: the order
   mod_loader.c loads mods in. */
static void order_mods(const char *mods_root, NameList *list)
{
    qsort(list->names, list->count, sizeof *list->names, compare_names);
    char path[CUSTOM_PATH_SIZE];
    join(path, sizeof path, mods_root, "order.txt");
    FILE *file = fopen(path, "r");
    if (file == NULL) return;
    unsigned placed = 0u;
    char line[512];
    while (fgets(line, sizeof line, file) != NULL) {
        line[strcspn(line, "\r\n")] = '\0';
        for (unsigned i = placed; i < list->count; ++i) {
            if (ci_cmp(list->names[i], line) != 0) continue;
            char *name = list->names[i];
            memmove(list->names + placed + 1u, list->names + placed, (i - placed) * sizeof *list->names);
            list->names[placed++] = name;
            break;
        }
    }
    fclose(file);
}

static uint64_t fnv(uint64_t hash, const void *data, size_t size)
{
    const uint8_t *p = data;
    for (size_t i = 0u; i < size; ++i) hash = (hash ^ p[i]) * 0x100000001b3ull;
    return hash;
}

/* Length first, so two fields never hash like one. */
static uint64_t fnv_field(uint64_t hash, const void *data, size_t size)
{
    const uint64_t length = size;
    return fnv(fnv(hash, &length, sizeof length), data, size);
}

uint32_t custom_stage_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- stage.json ------------------------------------------------------------ */

typedef struct Json { const char *p, *end; bool ok; } Json;

static void json_fail(Json *j)
{
    j->ok = false;
    j->p = j->end;
}

static void json_space(Json *j)
{
    while (j->p < j->end && isspace((unsigned char)*j->p)) ++j->p;
}

static bool json_take(Json *j, char c)
{
    json_space(j);
    if (j->p >= j->end || *j->p != c) return false;
    ++j->p;
    return true;
}

static bool json_word(Json *j, const char *word)
{
    const size_t length = strlen(word);
    json_space(j);
    if ((size_t)(j->end - j->p) < length || memcmp(j->p, word, length) != 0) return false;
    j->p += length;
    return true;
}

/* shortcut: a \u escape reads as '?'; raw UTF-8 passes through. Decode it if
   names need escaped non-ASCII. */
static void json_string(Json *j, char *out, size_t size)
{
    size_t n = 0u;
    if (!json_take(j, '"')) {
        json_fail(j);
        return;
    }
    while (j->p < j->end && *j->p != '"') {
        char c = *j->p++;
        if (c == '\\' && j->p < j->end) {
            c = *j->p++;
            switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u':
                j->p = j->end - j->p >= 4 ? j->p + 4 : j->end;
                c = '?';
                break;
            default: break;
            }
        }
        if (out != NULL && n + 1u < size) out[n++] = c;
    }
    if (out != NULL && size > 0u) out[n] = '\0';
    if (j->p >= j->end) json_fail(j);
    else ++j->p;
}

static double json_number(Json *j)
{
    char buffer[64];
    size_t n = 0u;
    json_space(j);
    while (j->p < j->end && *j->p != '\0' && strchr("+-0123456789.eE", *j->p) != NULL && n + 1u < sizeof buffer)
        buffer[n++] = *j->p++;
    buffer[n] = '\0';
    char *end = NULL;
    const double value = strtod(buffer, &end);
    if (n == 0u || *end != '\0' || !isfinite(value)) {
        json_fail(j);
        return 0.0;
    }
    return value;
}

static bool json_bool(Json *j)
{
    if (json_word(j, "true")) return true;
    if (!json_word(j, "false")) json_fail(j);
    return false;
}

static int64_t json_int_range(Json *j, int64_t low, int64_t high)
{
    const double value = json_number(j);
    const int64_t iv = (int64_t)value;
    if (value < (double)low || value > (double)high || (double)iv != value) json_fail(j);
    return j->ok ? iv : 0;
}

static uint32_t json_uint(Json *j, uint32_t limit) { return (uint32_t)json_int_range(j, 0, limit); }
static int32_t json_int(Json *j, int32_t low, int32_t high) { return (int32_t)json_int_range(j, low, high); }

static void json_skip(Json *j, unsigned depth)
{
    json_space(j);
    if (j->p >= j->end || depth > 32u) {
        json_fail(j);
        return;
    }
    const char c = *j->p;
    if (c == '"') {
        json_string(j, NULL, 0u);
        return;
    }
    if (c == '{' || c == '[') {
        const char close = c == '{' ? '}' : ']';
        ++j->p;
        if (json_take(j, close)) return;
        do {
            if (c == '{') {
                json_string(j, NULL, 0u);
                if (!json_take(j, ':')) json_fail(j);
            }
            json_skip(j, depth + 1u);
        } while (j->ok && json_take(j, ','));
        if (!json_take(j, close)) json_fail(j);
        return;
    }
    if (json_word(j, "true") || json_word(j, "false") || json_word(j, "null")) return;
    (void)json_number(j);
}

static bool json_member(Json *j, bool *first, char *key, size_t size)
{
    if (*first) {
        *first = false;
        if (!json_take(j, '{')) {
            json_fail(j);
            return false;
        }
        if (json_take(j, '}')) return false;
    } else {
        if (json_take(j, '}')) return false;
        if (!json_take(j, ',')) {
            json_fail(j);
            return false;
        }
    }
    json_string(j, key, size);
    if (!json_take(j, ':')) json_fail(j);
    return j->ok;
}

static bool json_element(Json *j, bool *first)
{
    if (*first) {
        *first = false;
        if (!json_take(j, '[')) {
            json_fail(j);
            return false;
        }
        return !json_take(j, ']');
    }
    if (json_take(j, ']')) return false;
    if (!json_take(j, ',')) json_fail(j);
    return j->ok;
}

static void json_vec3(Json *j, float out[3])
{
    bool first = true;
    unsigned n = 0u;
    while (json_element(j, &first)) {
        const float value = (float)json_number(j);
        if (n < 3u) out[n] = value;
        ++n;
    }
    if (n != 3u) json_fail(j);
}

static void mul3(const float a[9], const float b[9], float out[9])
{
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned c = 0u; c < 3u; ++c)
            out[r * 3u + c] = a[r * 3u] * b[c] + a[r * 3u + 1u] * b[3u + c] + a[r * 3u + 2u] * b[6u + c];
}

/* The renderer transforms row vectors (p' = p * M), so a model's local basis
   is scale * Rx * Ry * Rz, rotations in degrees. */
static void model_basis(const float rot[3], const float sc[3], float basis[9])
{
    const float radians = 3.14159265358979f / 180.0f;
    const float cx = cosf(rot[0] * radians), sx = sinf(rot[0] * radians);
    const float cy = cosf(rot[1] * radians), sy = sinf(rot[1] * radians);
    const float cz = cosf(rot[2] * radians), sz = sinf(rot[2] * radians);
    const float scale[9] = {sc[0], 0.0f, 0.0f, 0.0f, sc[1], 0.0f, 0.0f, 0.0f, sc[2]};
    const float rx[9] = {1.0f, 0.0f, 0.0f, 0.0f, cx, sx, 0.0f, -sx, cx};
    const float ry[9] = {cy, 0.0f, -sy, 0.0f, 1.0f, 0.0f, sy, 0.0f, cy};
    const float rz[9] = {cz, sz, 0.0f, -sz, cz, 0.0f, 0.0f, 0.0f, 1.0f};
    float a[9], b[9];
    mul3(scale, rx, a);
    mul3(a, ry, b);
    mul3(b, rz, basis);
}

static void parse_model(Json *j, CustomModel *m)
{
    char key[32];
    bool first = true;
    float rot[3] = {0.0f, 0.0f, 0.0f}, sc[3] = {1.0f, 1.0f, 1.0f};
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "model_index") == 0) m->model_index = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "pos") == 0) json_vec3(j, m->pos);
        else if (strcmp(key, "rot") == 0) json_vec3(j, rot);
        else if (strcmp(key, "scale") == 0) {
            json_space(j);
            if (j->p < j->end && *j->p == '[') {
                json_vec3(j, sc);
            } else {
                const float s = (float)json_number(j);
                sc[0] = sc[1] = sc[2] = s;
            }
        } else {
            json_skip(j, 0u);
        }
    }
    model_basis(rot, sc, m->basis);
}

/* Between min and max numbers of an array into out; how many it held. */
static unsigned json_floats(Json *j, float *out, unsigned min, unsigned max)
{
    bool first = true;
    unsigned n = 0u;
    while (json_element(j, &first)) {
        const float value = (float)json_number(j);
        if (n < max) out[n] = value;
        ++n;
    }
    if (n < min || n > max) json_fail(j);
    return n;
}

static void parse_next_area(Json *j, CustomNextArea *n)
{
    char key[32];
    bool first = true;
    n->min_x = -INFINITY;
    n->max_z = INFINITY;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "to") == 0) n->to = (uint8_t)json_uint(j, CUSTOM_AREA_MAX - 1u);
        else if (strcmp(key, "min_x") == 0) n->min_x = (float)json_number(j);
        else if (strcmp(key, "max_z") == 0) n->max_z = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static void parse_light(Json *j, uint32_t row[CUSTOM_LIGHT_WORDS], CustomLightMotion *motion);

static void parse_area(Json *j, CustomArea *a)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "grid_w") == 0) a->grid_w = json_uint(j, 0xffffu);
        else if (strcmp(key, "grid_h") == 0) a->grid_h = json_uint(j, 0xffffu);
        else if (strcmp(key, "cell_size") == 0) a->cell_size = (float)json_number(j);
        else if (strcmp(key, "height_scale") == 0) a->height_scale = (float)json_number(j);
        else if (strcmp(key, "base_y") == 0) a->base_y = (float)json_number(j);
        else if (strcmp(key, "min_x") == 0) a->min_x = (float)json_number(j);
        else if (strcmp(key, "min_z") == 0) a->min_z = (float)json_number(j);
        else if (strcmp(key, "max_x") == 0) a->max_x = (float)json_number(j);
        else if (strcmp(key, "max_z") == 0) a->max_z = (float)json_number(j);
        else if (strcmp(key, "subarea_index") == 0) a->subarea_index = json_uint(j, CUSTOM_BIN_LIMIT / 4u);
        else if (strcmp(key, "wall_count") == 0) a->wall_count = json_uint(j, CUSTOM_BIN_LIMIT / 8u);
        else if (strcmp(key, "allow_fall") == 0) a->allow_fall = json_bool(j);
        else if (strcmp(key, "next") == 0) {
            bool each = true;
            while (json_element(j, &each)) {
                CustomNextArea next = {0};
                parse_next_area(j, &next);
                if (a->next_count == CUSTOM_NEXT_AREA_MAX) json_fail(j);
                else a->next[a->next_count++] = next;
            }
        } else if (strcmp(key, "danger_walls") == 0) a->danger_walls = json_bool(j);
        else if (strcmp(key, "danger_slam") == 0) a->danger_slam = json_bool(j);
        else if (strcmp(key, "danger_throws") == 0) a->danger_throws = json_bool(j);
        else if (strcmp(key, "danger_floor") == 0) a->danger_floor = (float)json_number(j);
        else if (strcmp(key, "danger_through") == 0) a->danger_through = json_bool(j);
        else if (strcmp(key, "ceiling") == 0) {
            a->ceiling = (float)json_number(j);
            a->has_ceiling = true;
        }
        else if (strcmp(key, "mirror_y") == 0) {
            a->mirror_y = (float)json_number(j);
            a->has_mirror_y = true;
        }
        else if (strcmp(key, "fighter_lights") == 0) {
            bool each = true;
            unsigned n = 0u;
            while (json_element(j, &each)) {
                if (n == CUSTOM_LIGHT_COUNT) json_fail(j);
                else parse_light(j, a->lights[n++], NULL);
            }
            a->has_lights = true;
        }
        else if (strcmp(key, "bounce_damage") == 0) a->bounce_damage = json_uint(j, 0xffu);
        else if (strcmp(key, "bounce_z") == 0) a->bounce_z = (float)json_number(j);
        else if (strcmp(key, "lane") == 0) json_floats(j, a->lane, 4u, 4u);
        else json_skip(j, 0u);
    }
}

static void parse_transition(Json *j, CustomTransition *t)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "from_area") == 0) t->from_area = json_uint(j, 0xffu);
        else if (strcmp(key, "dx") == 0) t->dx = (float)json_number(j);
        else if (strcmp(key, "dy") == 0) t->dy = (float)json_number(j);
        else if (strcmp(key, "dz") == 0) t->dz = (float)json_number(j);
        else if (strcmp(key, "yaw") == 0) t->yaw = json_uint(j, 0xffffu);
        else if (strcmp(key, "swap_slot") == 0) t->swap_slot = json_int(j, 0, 1);
        else if (strcmp(key, "mode_override") == 0) t->mode_override = json_int(j, -128, 127);
        else if (strcmp(key, "skip_xform") == 0) t->skip_xform = json_int(j, 0, 1);
        else if (strcmp(key, "land") == 0) json_floats(j, t->land, 4u, 4u);
        else if (strcmp(key, "posts") == 0) t->post_count = json_floats(j, t->posts, 1u, 4u);
        else if (strcmp(key, "follow") == 0) json_floats(j, t->follow, 4u, 4u);
        else json_skip(j, 0u);
    }
}

static void parse_start(Json *j, CustomStart *start)
{
    char key[32];
    bool first = true;
    start->distance = 2.0f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "x") == 0) start->x = (float)json_number(j);
        else if (strcmp(key, "z") == 0) start->z = (float)json_number(j);
        else if (strcmp(key, "yaw") == 0) start->yaw = json_uint(j, 0xffffu);
        else if (strcmp(key, "distance") == 0) start->distance = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static void json_vec3_words(Json *j, uint32_t *out)
{
    float v[3] = {0.0f, 0.0f, 0.0f};
    json_floats(j, v, 3u, 3u);
    memcpy(out, v, sizeof v);
}

static void light_defaults(uint32_t row[CUSTOM_LIGHT_WORDS])
{
    /* attenuation, range, falloff, theta, phi, specular: as in every retail row */
    static const float defaults[8] = {1.0f, 0.05f, 0.001f, 100.0f, 1.0f, 0.52333337f, 1.04666674f, 0.3f};
    memcpy(row + 12, defaults, sizeof defaults);
}

static unsigned json_ints(Json *j, int32_t *out, unsigned min, unsigned max, int32_t low, int32_t high);

static void parse_light_orbit(Json *j, CustomLightMotion *m)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "center") == 0) json_floats(j, m->orbit_center, 3u, 3u);
        else if (strcmp(key, "radius") == 0) m->orbit_radius = (float)json_number(j);
        else if (strcmp(key, "period") == 0) m->orbit_period = json_uint(j, 0x7fffffffu);
        else json_skip(j, 0u);
    }
    if (m->orbit_period == 0u || m->orbit_radius < 0.0f) json_fail(j);
    m->has_orbit = true;
}

/* One g_stage_light_table row (0x6c9bf8): type (0 off, 1 directional, 2 point,
   3 spot), ambient, diffuse, u16 pitch and yaw, position, attenuation, range,
   falloff, theta, phi, specular. Only light 0's ambient is read (the stage's
   ambient, "ambient" here), so a light object has none. */
static void parse_light(Json *j, uint32_t row[CUSTOM_LIGHT_WORDS], CustomLightMotion *motion)
{
    static const char *const types[4] = {"off", "directional", "point", "spot"};
    static const char *const scalars[5] = {"range", "falloff", "theta", "phi", "specular"};
    char key[32], text[16];
    bool first = true;
    light_defaults(row);
    if (motion != NULL) memset(motion, 0, sizeof *motion);
    while (json_member(j, &first, key, sizeof key)) {
        unsigned k = 0u;
        if (strcmp(key, "type") == 0) {
            json_string(j, text, sizeof text);
            while (k < 4u && strcmp(text, types[k]) != 0) ++k;
            if (k == 4u) json_fail(j);
            row[0] = k;
        } else if (strcmp(key, "diffuse") == 0) json_vec3_words(j, row + 4);
        else if (strcmp(key, "pitch") == 0) row[7] = json_uint(j, 0xffffu);
        else if (strcmp(key, "yaw") == 0) row[8] = json_uint(j, 0xffffu);
        else if (strcmp(key, "position") == 0) json_vec3_words(j, row + 9);
        else if (strcmp(key, "attenuation") == 0) json_vec3_words(j, row + 12);
        else if (strcmp(key, "ambient") == 0) json_vec3_words(j, row + 1); /* only light 0's is seen */
        else if (motion != NULL && strcmp(key, "spin") == 0) {
            int32_t spin[2] = {0, 0};
            json_ints(j, spin, 2u, 2u, -65536, 65536);
            motion->spin_pitch = spin[0];
            motion->spin_yaw = spin[1];
        } else if (motion != NULL && strcmp(key, "orbit") == 0) {
            parse_light_orbit(j, motion);
        } else {
            while (k < 5u && strcmp(key, scalars[k]) != 0) ++k;
            if (k == 5u) {
                json_skip(j, 0u);
                continue;
            }
            const float value = (float)json_number(j);
            memcpy(row + 15 + k, &value, 4u);
        }
    }
}

/* g_stage_fog_table row (0x6c9318): mode (D3DFOG_*, 3 linear, 0 off), alpha,
   color (0..255), start, end, density. Here the color is 0..1 and the range
   near..far, as the stage editors write them. */
static void parse_fog(Json *j, uint32_t fog[CUSTOM_FOG_WORDS])
{
    char key[32];
    bool first = true;
    float row[7] = {255.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1000.0f, 0.0f};
    fog[0] = 3u;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "mode") == 0) fog[0] = json_uint(j, 3u);
        else if (strcmp(key, "color") == 0) {
            json_floats(j, row + 1, 3u, 3u);
            for (unsigned c = 1u; c <= 3u; ++c) row[c] = (float)((double)row[c] * 255.0);
        } else if (strcmp(key, "near") == 0) row[4] = (float)json_number(j);
        else if (strcmp(key, "far") == 0) row[5] = (float)json_number(j);
        else if (strcmp(key, "density") == 0) row[6] = (float)json_number(j);
        else json_skip(j, 0u);
    }
    memcpy(fog + 1, row, sizeof row);
}

/* The pitch and yaw a light row holds for a light shining along d: light_set
   (0x285be0) points it at -(sin yaw cos pitch, sin pitch, cos yaw cos pitch). */
static void sun_angles(const float d[3], uint32_t *pitch, uint32_t *yaw)
{
    const double length = sqrt((double)d[0] * d[0] + (double)d[1] * d[1] + (double)d[2] * d[2]);
    const double to_u16 = 32768.0 / 3.14159265358979323846;
    if (!(length > 0.0)) return;
    *pitch = (uint32_t)(int32_t)lround(asin(-d[1] / length) * to_u16) & 0xffffu;
    *yaw = (uint32_t)(int32_t)lround(atan2(-d[0], -d[2]) * to_u16) & 0xffffu;
}

/* Fog by distance from the eye: "amount" of the middle color at "middle", all of
   the far color at "far". */
static void parse_scenery_fog_fields(Json *j, float fog_far[4], float fog_middle[4], float *fog_near, float *fog_amount)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "far") == 0) fog_far[3] = (float)json_number(j);
        else if (strcmp(key, "far_color") == 0) json_floats(j, fog_far, 3u, 3u);
        else if (strcmp(key, "middle") == 0) fog_middle[3] = (float)json_number(j);
        else if (strcmp(key, "middle_color") == 0) json_floats(j, fog_middle, 3u, 3u);
        else if (strcmp(key, "near") == 0) *fog_near = (float)json_number(j);
        else if (strcmp(key, "amount") == 0) *fog_amount = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static const char *parse_scenery_keyframe(Json *j, CustomSceneryKeyframe *kf)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "hold") == 0) kf->hold = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "blend") == 0) kf->blend = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "sky") == 0) json_floats(j, kf->sky, 3u, 3u);
        else if (strcmp(key, "ground") == 0) json_floats(j, kf->ground, 3u, 3u);
        else if (strcmp(key, "fog") == 0) {
            parse_scenery_fog_fields(j, kf->fog_far, kf->fog_middle, &kf->fog_near, &kf->fog_amount);
            kf->has_fog = true;
        } else if (strcmp(key, "lights") == 0) {
            while (json_element(j, &each)) {
                if (kf->light_count == CUSTOM_LIGHT_COUNT) return "more than 4 scenery keyframe lights";
                parse_light(j, kf->lights[kf->light_count++], NULL);
            }
        } else json_skip(j, 0u);
    }
    if (kf->hold == 0u && kf->blend == 0u) return "a scenery keyframe has no hold or blend frames";
    return NULL;
}

static void parse_scenery_rig(Json *j, CustomSceneryRigSpec *r)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "base") == 0) json_floats(j, r->base, 3u, 3u);
        else if (strcmp(key, "amp") == 0) json_floats(j, r->amp, 3u, 3u);
        else if (strcmp(key, "period") == 0) r->period = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "swap_ground_rb") == 0) r->swap_ground_rb = json_bool(j);
        else if (strcmp(key, "pulse") == 0) r->pulse_count = json_floats(j, r->pulse, 1u, CUSTOM_RIG_PULSE_MAX);
        else json_skip(j, 0u);
    }
}

static void parse_light_sway(Json *j, CustomLightMotion *m)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "period") == 0) m->sway_period = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "yaw") == 0) m->sway_yaw = (float)json_number(j);
        else if (strcmp(key, "pitch") == 0) m->sway_pitch = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static const char *parse_scenery(Json *j, CustomScenery *s)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "sky") == 0) json_floats(j, s->sky, 3u, 3u);
        else if (strcmp(key, "ground") == 0) json_floats(j, s->ground, 3u, 3u);
        else if (strcmp(key, "fog") == 0) {
            parse_scenery_fog_fields(j, s->fog_far, s->fog_middle, &s->fog_near, &s->fog_amount);
            s->has_fog = true;
        } else if (strcmp(key, "lights") == 0) {
            while (json_element(j, &each)) {
                if (s->light_count == CUSTOM_LIGHT_COUNT) return "more than 4 scenery lights";
                const unsigned idx = s->light_count++;
                parse_light(j, s->lights[idx], &s->light_motion[idx]);
            }
        } else if (strcmp(key, "keyframes") == 0) {
            while (json_element(j, &each)) {
                if (s->keyframe_count == CUSTOM_SCENERY_KEYFRAME_MAX) return "more than 8 scenery keyframes";
                const char *why = parse_scenery_keyframe(j, &s->keyframes[s->keyframe_count++]);
                if (why != NULL) return why;
            }
        } else if (strcmp(key, "rigs") == 0) {
            while (json_element(j, &each)) {
                if (s->rig_count == CUSTOM_SCENERY_RIG_MAX) return "more than 4 scenery rigs";
                parse_scenery_rig(j, &s->rigs[s->rig_count++]);
            }
        } else if (strcmp(key, "light_sway") == 0) {
            unsigned n = 0u;
            while (json_element(j, &each)) {
                if (n == CUSTOM_LIGHT_COUNT) return "more than 4 light_sway entries";
                parse_light_sway(j, &s->light_motion[n++]);
            }
        } else json_skip(j, 0u);
    }
    s->enabled = true;
    return NULL;
}

static const char *parse_glow(Json *j, CustomGlow *g)
{
    char key[32];
    bool first = true;
    g->gain[0] = g->gain[1] = g->gain[2] = 1.0f;
    g->radius = 4.0f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "threshold") == 0) json_floats(j, g->threshold, 3u, 3u);
        else if (strcmp(key, "gain") == 0) json_floats(j, g->gain, 3u, 3u);
        else if (strcmp(key, "radius") == 0) g->radius = (float)json_number(j);
        else json_skip(j, 0u);
    }
    g->enabled = g->gain[0] > 0.0f || g->gain[1] > 0.0f || g->gain[2] > 0.0f;
    return g->radius > 0.0f ? NULL : "a glow's radius is not over 0";
}

/* "lighting": the stage's ambient, up to four lights (or a sun as light 0), the
   shadow intensity and fog. */
static const char *parse_lighting(Json *j, CustomStage *s)
{
    char key[32];
    bool first = true, lights = false, sun = false;
    float sun_dir[3] = {0.0f, -1.0f, 0.0f}, sun_color[3] = {1.0f, 1.0f, 1.0f}, ambient[4];
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "ambient") == 0) {
            json_floats(j, ambient, 3u, 4u); /* an alpha is ignored */
            memcpy(s->lights[0] + 1, ambient, 12u);
            s->has_lights = true;
        } else if (strcmp(key, "sun_dir") == 0 || strcmp(key, "sun_color") == 0) {
            json_floats(j, key[4] == 'd' ? sun_dir : sun_color, 3u, 3u);
            sun = true;
        } else if (strcmp(key, "shadow") == 0) {
            s->shadow = (float)json_number(j);
        } else if (strcmp(key, "lights") == 0) {
            unsigned n = 0u;
            while (json_element(j, &each)) {
                if (n == CUSTOM_LIGHT_COUNT) return "more than 4 lights";
                parse_light(j, s->lights[n], &s->light_motion[n]);
                ++n;
            }
            lights = true;
        } else if (strcmp(key, "fog") == 0) {
            parse_fog(j, s->fog);
            s->has_fog = true;
        } else if (strcmp(key, "scenery") == 0) {
            const char *why = parse_scenery(j, &s->scenery);
            if (why != NULL) return why;
        } else if (strcmp(key, "glow") == 0) {
            const char *why = parse_glow(j, &s->glow);
            if (why != NULL) return why;
        } else {
            json_skip(j, 0u);
        }
    }
    if (sun && !lights) {
        uint32_t *row = s->lights[0];
        row[0] = 1u;
        memcpy(row + 4, sun_color, sizeof sun_color);
        sun_angles(sun_dir, &row[7], &row[8]);
        light_defaults(row);
    }
    s->has_lights = s->has_lights || sun || lights;
    return NULL;
}

/* ---- "effects" ------------------------------------------------------------- */

/* Between min and max integers in [low, high] of an array into out; how many. */
static unsigned json_ints(Json *j, int32_t *out, unsigned min, unsigned max, int32_t low, int32_t high)
{
    bool first = true;
    unsigned n = 0u;
    while (json_element(j, &first)) {
        const int32_t value = json_int(j, low, high);
        if (n < max) out[n] = value;
        ++n;
    }
    if (n < min || n > max) json_fail(j);
    return n;
}

/* A fade piece's occluder lands in the stage's shared vertex and triangle pools. */
static const char *parse_fade_piece(Json *j, CustomEffects *e, CustomFadePiece *p)
{
    char key[32];
    bool first = true;
    p->min_alpha = 0.0f;
    p->first_vertex = (uint16_t)e->occluder_vertex_count;
    p->first_triangle = (uint16_t)e->occluder_triangle_count;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "model_index") == 0) p->model_index = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "min_alpha") == 0) p->min_alpha = (float)json_number(j);
        else if (strcmp(key, "sphere") == 0) json_floats(j, p->sphere, 4u, 4u);
        else if (strcmp(key, "vertices") == 0) {
            while (json_element(j, &each)) {
                if (e->occluder_vertex_count == CUSTOM_OCCLUDER_VERTEX_MAX) return "more than 1024 occluder vertices";
                json_vec3(j, e->occluder_vertices[e->occluder_vertex_count++]);
            }
        } else if (strcmp(key, "triangles") == 0) {
            while (json_element(j, &each)) {
                int32_t t[3] = {0, 0, 0};
                if (e->occluder_triangle_count == CUSTOM_OCCLUDER_TRIANGLE_MAX) return "more than 1024 occluder triangles";
                json_ints(j, t, 3u, 3u, 0, 0xffff);
                for (unsigned k = 0u; k < 3u; ++k) e->occluder_triangles[e->occluder_triangle_count][k] = (uint16_t)t[k];
                ++e->occluder_triangle_count;
            }
        } else {
            json_skip(j, 0u);
        }
    }
    p->vertex_count = (uint16_t)(e->occluder_vertex_count - p->first_vertex);
    p->triangle_count = (uint16_t)(e->occluder_triangle_count - p->first_triangle);
    for (unsigned t = p->first_triangle; t < e->occluder_triangle_count; ++t)
        for (unsigned k = 0u; k < 3u; ++k)
            if (e->occluder_triangles[t][k] >= p->vertex_count) return "an occluder triangle names a missing vertex";
    return NULL;
}

static const char *parse_fade(Json *j, CustomEffects *e)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "reach") == 0) e->fade_reach = (float)json_number(j);
        else if (strcmp(key, "rate") == 0) e->fade_rate = (float)json_number(j);
        else if (strcmp(key, "cut") == 0) e->fade_cut = (float)json_number(j);
        else if (strcmp(key, "near") == 0) e->fade_near = (float)json_number(j);
        else if (strcmp(key, "pieces") == 0) {
            while (json_element(j, &each)) {
                if (e->fade_count == CUSTOM_FADE_MAX) return "more than 192 fade pieces";
                const char *why = parse_fade_piece(j, e, &e->fades[e->fade_count++]);
                if (why != NULL) return why;
            }
        } else {
            json_skip(j, 0u);
        }
    }
    return NULL;
}

/* An instance names the piece it fades with by model index ("fade_model"); the
   piece list may come later in the file, so it is resolved after parsing. */
static void parse_flipbook_instance(Json *j, CustomFlipbookInstance *in)
{
    char key[32];
    bool first = true;
    in->scale[0] = in->scale[1] = in->scale[2] = 1.0f;
    in->fade = -1;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "pos") == 0) json_vec3(j, in->pos);
        else if (strcmp(key, "rot") == 0) json_vec3(j, in->rot);
        else if (strcmp(key, "scale") == 0) json_vec3(j, in->scale);
        else if (strcmp(key, "phase") == 0) in->phase = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "fade_model") == 0) in->fade = json_int(j, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else json_skip(j, 0u);
    }
}

static const char *parse_flipbook(Json *j, CustomFlipbook *f)
{
    char key[32];
    bool first = true;
    f->period = 1u;
    f->blend_into = -1;
    strcpy(f->rot_order, "xyz");
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "frames") == 0) {
            int32_t frames[CUSTOM_FLIPBOOK_FRAME_MAX];
            f->frame_count = json_ints(j, frames, 1u, CUSTOM_FLIPBOOK_FRAME_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < f->frame_count && i < CUSTOM_FLIPBOOK_FRAME_MAX; ++i) f->frames[i] = (uint32_t)frames[i];
        } else if (strcmp(key, "period") == 0) f->period = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "clear") == 0) f->clear = (float)json_number(j);
        else if (strcmp(key, "blend_into") == 0) f->blend_into = json_int(j, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "scene") == 0) f->hidden = !json_bool(j);
        else if (strcmp(key, "mirror") == 0) f->unmirrored = !json_bool(j);
        else if (strcmp(key, "rot") == 0) json_vec3(j, f->rot);
        else if (strcmp(key, "spin") == 0) json_vec3(j, f->spin);
        else if (strcmp(key, "wobble") == 0) json_vec3(j, f->wobble);
        else if (strcmp(key, "wobble_period") == 0) {
            int32_t periods[3] = {0, 0, 0};
            json_ints(j, periods, 3u, 3u, 0, 0x7fffffff);
            for (unsigned k = 0u; k < 3u; ++k) f->wobble_period[k] = (uint32_t)periods[k];
        } else if (strcmp(key, "rot_order") == 0) {
            json_string(j, f->rot_order, sizeof f->rot_order);
            const char *o = f->rot_order;
            if (strlen(o) != 3u || strchr(o, 'x') == NULL || strchr(o, 'y') == NULL || strchr(o, 'z') == NULL)
                return "a flipbook's rot_order is not an order of x, y and z";
        } else if (strcmp(key, "instances") == 0) {
            while (json_element(j, &each)) {
                if (f->instance_count == CUSTOM_FLIPBOOK_INSTANCE_MAX) return "more than 64 flipbook instances";
                parse_flipbook_instance(j, &f->instances[f->instance_count++]);
            }
        } else {
            json_skip(j, 0u);
        }
    }
    if (f->period == 0u) return "a flipbook's period is 0";
    return NULL;
}

static void parse_rig(Json *j, CustomLightRig *r, unsigned pool_limit)
{
    char key[32];
    bool first = true;
    memset(r->lights, -1, sizeof r->lights);
    while (json_member(j, &first, key, sizeof key)) {
        int32_t slots[CUSTOM_LIGHT_COUNT] = {-1, -1, -1, -1};
        if (strcmp(key, "models") == 0) {
            int32_t models[CUSTOM_RIG_MODEL_MAX];
            r->model_count = json_ints(j, models, 1u, CUSTOM_RIG_MODEL_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < r->model_count && i < CUSTOM_RIG_MODEL_MAX; ++i) r->models[i] = (uint32_t)models[i];
        } else if (strcmp(key, "lights") == 0 || strcmp(key, "flash_lights") == 0) {
            json_ints(j, slots, CUSTOM_LIGHT_COUNT, CUSTOM_LIGHT_COUNT, -1, (int32_t)CUSTOM_LIGHT_POOL_MAX - 1);
            for (unsigned k = 0u; k < CUSTOM_LIGHT_COUNT; ++k) {
                if (slots[k] >= (int32_t)pool_limit) json_fail(j);
                (key[0] == 'l' ? r->lights : r->flash_lights)[k] = (int8_t)slots[k];
            }
            if (key[0] == 'f') r->has_flash = true;
        } else {
            json_skip(j, 0u);
        }
    }
}

static unsigned json_points(Json *j, float out[][3], unsigned max)
{
    bool first = true;
    unsigned n = 0u;
    while (json_element(j, &first)) {
        float p[3] = {0.0f, 0.0f, 0.0f};
        json_vec3(j, p);
        if (n < max) memcpy(out[n], p, sizeof p);
        ++n;
    }
    if (n > max) json_fail(j);
    return n;
}

static void parse_storm(Json *j, CustomStorm *s)
{
    char key[32];
    bool first = true;
    s->enabled = true;
    s->flash_light = s->dim_light = -1;
    /* stage_pancratium_flash_update (DOA3 0x130e30)'s */
    s->flash_peak = 60u;
    s->ambient_dim = 0.75f;
    s->flash_base = 0.75f;
    s->flash_flicker = 0.25f;
    s->light_dim = 0.5f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "delay") == 0) s->delay = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "flash_peak") == 0) s->flash_peak = json_uint(j, 0x7fffu);
        else if (strcmp(key, "ambient_dim") == 0) s->ambient_dim = (float)json_number(j);
        else if (strcmp(key, "flash_base") == 0) s->flash_base = (float)json_number(j);
        else if (strcmp(key, "flash_flicker") == 0) s->flash_flicker = (float)json_number(j);
        else if (strcmp(key, "light_dim") == 0) s->light_dim = (float)json_number(j);
        else if (strcmp(key, "cooldown") == 0) s->cooldown = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "duration") == 0) s->duration = json_uint(j, 0x7fffu);
        else if (strcmp(key, "flash_frames") == 0) s->flash_frames = json_uint(j, 0x7fffu);
        else if (strcmp(key, "flash_fade") == 0) s->flash_fade = json_uint(j, 0x7fffu);
        else if (strcmp(key, "chance") == 0) s->chance = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "far_chance") == 0) s->far_chance = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "flash_height") == 0) s->flash_height = (float)json_number(j);
        else if (strcmp(key, "strikes") == 0) s->strike_count = json_points(j, s->strikes, CUSTOM_STRIKE_MAX);
        else if (strcmp(key, "far_strikes") == 0) s->far_strike_count = json_points(j, s->far_strikes, CUSTOM_STRIKE_MAX);
        else if (strcmp(key, "flash_light") == 0) s->flash_light = json_int(j, -1, CUSTOM_LIGHT_POOL_MAX - 1);
        else if (strcmp(key, "dim_light") == 0) s->dim_light = json_int(j, -1, CUSTOM_LIGHT_POOL_MAX - 1);
        else json_skip(j, 0u);
    }
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static const char *parse_arc_gap(Json *j, CustomArcGap *g)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "pins") == 0) {
            if (json_points(j, g->pins, 6u) != 6u) return "an arc gap must have 6 pins";
        } else if (strcmp(key, "fade_models") == 0) {
            int32_t ids[CUSTOM_ARC_GAP_FADE_MAX];
            g->fade_model_count = json_ints(j, ids, 0u, CUSTOM_ARC_GAP_FADE_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < g->fade_model_count && i < CUSTOM_ARC_GAP_FADE_MAX; ++i)
                g->fade_models[i] = (uint32_t)ids[i];
        } else {
            json_skip(j, 0u);
        }
    }
    return NULL;
}

static void parse_arc_pylon(Json *j, CustomArcPylon *py)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "pos") == 0) json_vec3(j, py->pos);
        else if (strcmp(key, "gap_index") == 0) py->gap_index = json_int(j, 0, CUSTOM_ARC_GAP_MAX - 1);
        else json_skip(j, 0u);
    }
}

static const char *parse_arcs(Json *j, CustomArcs *a)
{
    char key[32];
    bool first = true;
    custom_ribbons_config_defaults(a);
    a->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "orb_model") == 0) a->orb_model = json_int(j, -1, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "thin_models") == 0 || strcmp(key, "thick_models") == 0) {
            int32_t ids[CUSTOM_ARC_MODELS_PER_STYLE];
            json_ints(j, ids, CUSTOM_ARC_MODELS_PER_STYLE, CUSTOM_ARC_MODELS_PER_STYLE, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            uint32_t *dst = key[2] == 'i' && key[3] == 'n' ? a->thin_models : a->thick_models;
            for (unsigned i = 0u; i < CUSTOM_ARC_MODELS_PER_STYLE; ++i) dst[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "sphere_scale") == 0) a->sphere_scale = (float)json_number(j);
        else if (strcmp(key, "gaps") == 0) {
            while (json_element(j, &each)) {
                if (a->gap_count == CUSTOM_ARC_GAP_MAX) return "more than 16 arc gaps";
                const char *why = parse_arc_gap(j, &a->gaps[a->gap_count++]);
                if (why != NULL) return why;
            }
        } else if (strcmp(key, "pylons") == 0) {
            while (json_element(j, &each)) {
                if (a->pylon_count == CUSTOM_ARC_PYLON_MAX) return "more than 16 arc pylons";
                parse_arc_pylon(j, &a->pylons[a->pylon_count++]);
            }
        } else if (strcmp(key, "ambient_chance") == 0) a->ambient_chance = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "ambient_width") == 0) a->ambient_width = (float)json_number(j);
        else if (strcmp(key, "ambient_jitter") == 0) a->ambient_jitter = (float)json_number(j);
        else if (strcmp(key, "ambient_orb_scale") == 0) a->ambient_orb_scale = (float)json_number(j);
        else if (strcmp(key, "ambient_sag") == 0) a->ambient_sag = (float)json_number(j);
        else if (strcmp(key, "ambient_segments") == 0) a->ambient_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "ambient_lifetime") == 0) a->ambient_lifetime = (uint16_t)json_uint(j, 0x7fffu);
        else if (strcmp(key, "fence_width") == 0) a->fence_width = (float)json_number(j);
        else if (strcmp(key, "fence_jitter") == 0) a->fence_jitter = (float)json_number(j);
        else if (strcmp(key, "fence_orb_scale") == 0) a->fence_orb_scale = (float)json_number(j);
        else if (strcmp(key, "fence_segments") == 0) a->fence_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "fence_lifetime") == 0) a->fence_lifetime = (uint16_t)json_uint(j, 0x7fffu);
        else if (strcmp(key, "branch_width") == 0) a->branch_width = (float)json_number(j);
        else if (strcmp(key, "branch_jitter") == 0) a->branch_jitter = (float)json_number(j);
        else if (strcmp(key, "branch_orb_scale") == 0) a->branch_orb_scale = (float)json_number(j);
        else if (strcmp(key, "branch_segments") == 0) a->branch_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "branch_lifetime") == 0) a->branch_lifetime = (uint16_t)json_uint(j, 0x7fffu);
        else if (strcmp(key, "bolt_width") == 0) a->bolt_width = (float)json_number(j);
        else if (strcmp(key, "bolt_jitter") == 0) a->bolt_jitter = (float)json_number(j);
        else if (strcmp(key, "bolt_orb_scale") == 0) a->bolt_orb_scale = (float)json_number(j);
        else if (strcmp(key, "bolt_top_y") == 0) a->bolt_top_y = (float)json_number(j);
        else if (strcmp(key, "bolt_segments") == 0) a->bolt_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "bolt_lifetime") == 0) a->bolt_lifetime = (uint16_t)json_uint(j, 0x7fffu);
        else if (strcmp(key, "far_bolt_segments") == 0) a->far_bolt_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "far_fork_segments") == 0) a->far_fork_segments = (uint16_t)json_uint(j, 64u);
        else if (strcmp(key, "far_fork_min") == 0) a->far_fork_min = (uint16_t)json_uint(j, 12u);
        else if (strcmp(key, "far_fork_max") == 0) a->far_fork_max = (uint16_t)json_uint(j, 12u);
        else json_skip(j, 0u);
    }
    return NULL;
}

static void parse_electrocution(Json *j, CustomElectrocution *e)
{
    char key[32];
    bool first = true;
    custom_electrocution_defaults(e);
    e->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "arcs") == 0) e->arcs = (uint8_t)json_uint(j, CUSTOM_SHOCK_ARC_MAX);
        else if (strcmp(key, "segments") == 0) e->segments = (uint8_t)json_int(j, 1, 64);
        else if (strcmp(key, "life") == 0) e->life = (int16_t)json_int(j, 1, 0x7fff);
        else if (strcmp(key, "width") == 0) e->width = (float)json_number(j);
        else if (strcmp(key, "jitter") == 0) e->jitter = (float)json_number(j);
        else if (strcmp(key, "orb_scale") == 0) e->orb_scale = (float)json_number(j);
        else if (strcmp(key, "glow_scale") == 0) e->glow_scale = (float)json_number(j);
        else if (strcmp(key, "glow_bone") == 0) e->glow_bone = (uint8_t)json_uint(j, CUSTOM_SHOCK_BONE_MAX - 1u);
        else if (strcmp(key, "bones") == 0) {
            int32_t ids[CUSTOM_SHOCK_BONE_MAX];
            e->bone_count = json_ints(j, ids, 1u, CUSTOM_SHOCK_BONE_MAX, 0, CUSTOM_SHOCK_BONE_MAX - 1);
            for (unsigned i = 0u; i < e->bone_count && i < CUSTOM_SHOCK_BONE_MAX; ++i) e->bones[i] = (uint8_t)ids[i];
        } else json_skip(j, 0u);
    }
}

static unsigned json_model_ids(Json *j, uint32_t *out, unsigned max)
{
    int32_t ids[CUSTOM_BURST_ARC_MAX];
    const unsigned n = json_ints(j, ids, 1u, max, 0, CUSTOM_MODEL_TABLE_MAX - 1);
    for (unsigned i = 0u; i < n && i < max; ++i) out[i] = (uint32_t)ids[i];
    return n < max ? n : max;
}

static void parse_wall_burst(Json *j, CustomWallBurst *b)
{
    char key[32];
    bool first = true;
    memset(b, 0, sizeof *b);
    b->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "flash_model") == 0) b->flash_model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "arc_models") == 0) b->arc_count = json_model_ids(j, b->arc_models, CUSTOM_BURST_ARC_MAX);
        else if (strcmp(key, "shard_models") == 0)
            b->shard_model_count = json_model_ids(j, b->shard_models, CUSTOM_BURST_SHARD_MODEL_MAX);
        else if (strcmp(key, "shards") == 0) b->shards = json_uint(j, CUSTOM_BURST_SHARD_MAX);
        else json_skip(j, 0u);
    }
}

static unsigned json_vec2s(Json *j, float out[][2], unsigned max)
{
    bool first = true;
    unsigned n = 0u;
    while (json_element(j, &first)) {
        float v[2] = {0.0f, 0.0f};
        json_floats(j, v, 2u, 2u);
        if (n < max) memcpy(out[n], v, sizeof v);
        ++n;
    }
    if (n > max) json_fail(j);
    return n;
}

static void parse_dust_preset(Json *j, CustomDustPreset *pr)
{
    char key[32];
    bool first = true;
    memset(pr, 0, sizeof *pr);
    pr->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "times") == 0) {
            int32_t t[3] = {0, 0, 0};
            json_ints(j, t, 3u, 3u, 0, 0x7fff);
            for (unsigned k = 0u; k < 3u; ++k) pr->t[k] = (int16_t)t[k];
        } else if (strcmp(key, "velocities") == 0) {
            if (json_points(j, pr->v, 3u) != 3u) json_fail(j);
        } else if (strcmp(key, "scales") == 0) {
            if (json_vec2s(j, pr->s, 5u) != 5u) json_fail(j);
        } else if (strcmp(key, "alpha") == 0) pr->alpha = (float)json_number(j);
        else if (strcmp(key, "alpha_mul") == 0) pr->alpha_mul = (float)json_number(j);
        else if (strcmp(key, "t_grow") == 0) pr->t_grow = (int16_t)json_int(j, 0, 0x7fff);
        else if (strcmp(key, "t_fade") == 0) pr->t_fade = (int16_t)json_int(j, 0, 0x7fff);
        else if (strcmp(key, "life") == 0) pr->life = (int16_t)json_int(j, 1, 0x7fff);
        else json_skip(j, 0u);
    }
}

static void parse_dust_ambient(Json *j, CustomDustAmbient *amb)
{
    char key[32];
    bool first = true;
    memset(amb, 0, sizeof *amb);
    amb->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "t_min") == 0 || strcmp(key, "t_max") == 0) {
            int32_t t[3] = {0, 0, 0};
            json_ints(j, t, 3u, 3u, 0, 0x7fff);
            int16_t *dst = key[3] == 'i' ? amb->t_min : amb->t_max;
            for (unsigned k = 0u; k < 3u; ++k) dst[k] = (int16_t)t[k];
        } else if (strcmp(key, "v_min") == 0) {
            if (json_points(j, amb->v_min, 3u) != 3u) json_fail(j);
        } else if (strcmp(key, "v_max") == 0) {
            if (json_points(j, amb->v_max, 3u) != 3u) json_fail(j);
        } else if (strcmp(key, "s_min") == 0) {
            if (json_vec2s(j, amb->s_min, 5u) != 5u) json_fail(j);
        } else if (strcmp(key, "s_max") == 0) {
            if (json_vec2s(j, amb->s_max, 5u) != 5u) json_fail(j);
        } else if (strcmp(key, "alpha") == 0) {
            float r[2] = {0.0f, 0.0f};
            json_floats(j, r, 2u, 2u);
            amb->alpha_min = r[0];
            amb->alpha_max = r[1];
        } else if (strcmp(key, "alpha_mul") == 0) {
            float r[2] = {1.0f, 1.0f};
            json_floats(j, r, 2u, 2u);
            amb->alpha_mul_min = r[0];
            amb->alpha_mul_max = r[1];
        } else if (strcmp(key, "t_grow") == 0) {
            int32_t r[2] = {0, 0};
            json_ints(j, r, 2u, 2u, 0, 0x7fff);
            amb->t_grow_min = (int16_t)r[0];
            amb->t_grow_max = (int16_t)r[1];
        } else if (strcmp(key, "t_fade") == 0) {
            int32_t r[2] = {0, 0};
            json_ints(j, r, 2u, 2u, 0, 0x7fff);
            amb->t_fade_min = (int16_t)r[0];
            amb->t_fade_max = (int16_t)r[1];
        } else if (strcmp(key, "life") == 0) {
            int32_t r[2] = {1, 1};
            json_ints(j, r, 2u, 2u, 1, 0x7fff);
            amb->life_min = (int16_t)r[0];
            amb->life_max = (int16_t)r[1];
        } else if (strcmp(key, "spawn_radius") == 0) amb->spawn_radius = (int16_t)json_int(j, 0, 0x7fff);
        else if (strcmp(key, "spawn_rate") == 0) amb->spawn_rate = (int16_t)json_int(j, 0, 0x7fff);
        else if (strcmp(key, "spawn_offset") == 0) json_vec3(j, amb->spawn_offset);
        else json_skip(j, 0u);
    }
}

static const char *parse_particles(Json *j, CustomParticles *p)
{
    char key[32];
    bool first = true;
    custom_particles_config_defaults(p);
    p->enabled = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "frame_models") == 0) {
            json_ints(j, p->frame_models, CUSTOM_DUST_FRAMES, CUSTOM_DUST_FRAMES, -1, CUSTOM_MODEL_TABLE_MAX - 1);
        } else if (strcmp(key, "cloud_model") == 0) {
            p->cloud_model = json_int(j, -1, CUSTOM_MODEL_TABLE_MAX - 1);
        } else if (strcmp(key, "speck_models") == 0) {
            json_ints(j, p->speck_models, CUSTOM_DUST_SPECKS, CUSTOM_DUST_SPECKS, -1, CUSTOM_MODEL_TABLE_MAX - 1);
        } else if (strcmp(key, "scale_factor") == 0) {
            p->scale_factor = (float)json_number(j);
        } else if (strcmp(key, "cloud_sphere_scale") == 0) {
            p->cloud_sphere_scale = (float)json_number(j);
        } else if (strcmp(key, "presets") == 0) {
            unsigned n = 0u;
            while (json_element(j, &each)) {
                if (n == CUSTOM_DUST_PRESETS) return "more than 7 dust presets";
                json_space(j);
                if (json_word(j, "null")) {
                    ++n;
                } else {
                    parse_dust_preset(j, &p->presets[n++]);
                }
            }
        } else if (strcmp(key, "ambient") == 0) {
            parse_dust_ambient(j, &p->ambient);
        } else if (strcmp(key, "ring_models") == 0) {
            p->ring_count = json_ints(j, p->ring_models, 1u, CUSTOM_DUST_RINGS, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        } else if (strcmp(key, "splash_models") == 0) {
            p->splash_count = json_ints(j, p->splash_models, 1u, CUSTOM_DUST_SPLASHES, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        } else if (strcmp(key, "water_y") == 0) {
            p->water_y = (float)json_number(j);
        } else if (strcmp(key, "shore") == 0) {
            while (json_element(j, &each)) {
                if (p->shore_count == CUSTOM_SHORE_POINTS) return "more than 16 shore points";
                json_vec3(j, p->shore[p->shore_count++]);
            }
            if (p->shore_count < 2u) return "a shore has fewer than 2 points";
            for (unsigned i = 1u; i < p->shore_count; ++i)
                if (!(p->shore[i][0] > p->shore[i - 1u][0])) return "the shore's points are not in the order of x";
        } else {
            json_skip(j, 0u);
        }
    }
    return NULL;
}

static const char *parse_vehicle(Json *j, CustomTraffic *t)
{
    if (t->type_count == CUSTOM_VEHICLE_TYPE_MAX) return "more than 8 vehicle types";
    CustomVehicleType *v = &t->types[t->type_count];
    uint32_t count = 1u;
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "models") == 0)
            v->model_count = json_ints(j, (int32_t *)v->models, 1u, CUSTOM_VEHICLE_MODEL_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "count") == 0) count = json_uint(j, CUSTOM_VEHICLE_MAX);
        else if (strcmp(key, "wheel_models") == 0)
            v->wheel_model_count = json_ints(j, (int32_t *)v->wheel_models, 1u, CUSTOM_VEHICLE_MODEL_MAX, 0,
                CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "wheels") == 0) v->wheel_count = json_points(j, v->wheels, CUSTOM_WHEEL_MAX);
        else if (strcmp(key, "wheel_spin") == 0) v->wheel_spin = (float)json_number(j);
        else if (strcmp(key, "hit_low") == 0) json_vec3(j, v->hit_low);
        else if (strcmp(key, "hit_high") == 0) json_vec3(j, v->hit_high);
        else if (strcmp(key, "body_low") == 0) json_vec3(j, v->body_low);
        else if (strcmp(key, "body_high") == 0) json_vec3(j, v->body_high);
        else if (strcmp(key, "siren") == 0) v->siren = json_bool(j);
        else if (strcmp(key, "hit_direct") == 0) v->hit_direct = (float)json_number(j);
        else if (strcmp(key, "hit_damage") == 0) v->hit_damage = json_uint(j, 1000u);
        else json_skip(j, 0u);
    }
    if (v->model_count == 0u) return "a vehicle has no models";
    if (v->body_high[2] <= v->body_low[2]) {
        memcpy(v->body_low, v->hit_low, sizeof v->body_low);
        memcpy(v->body_high, v->hit_high, sizeof v->body_high);
    }
    if (t->vehicle_count + count > CUSTOM_VEHICLE_MAX) return "more than 32 vehicles";
    for (; count > 0u; --count) t->vehicles[t->vehicle_count++] = (uint8_t)t->type_count;
    ++t->type_count;
    return NULL;
}

/* Without tangents a segment is straight. */
static void parse_lane_segment(Json *j, CustomLaneSegment *s)
{
    char key[32];
    bool first = true, curved = false;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "from") == 0) json_floats(j, s->from, 3u, 3u);
        else if (strcmp(key, "to") == 0) json_floats(j, s->to, 3u, 3u);
        else if (strcmp(key, "from_tangent") == 0 || strcmp(key, "to_tangent") == 0) {
            json_floats(j, key[0] == 'f' ? s->from_tangent : s->to_tangent, 3u, 3u);
            curved = true;
        } else if (strcmp(key, "frames") == 0) s->frames = json_uint(j, 100000u);
        else if (strcmp(key, "swerve") == 0) json_ints(j, s->swerve, 3u, 3u, 0, 100000);
        else json_skip(j, 0u);
    }
    for (unsigned k = 0u; !curved && k < 3u; ++k) s->from_tangent[k] = s->to_tangent[k] = s->to[k] - s->from[k];
}

static void parse_swerve(Json *j, CustomTraffic *t)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "ahead") == 0) t->swerve_ahead = (float)json_number(j);
        else if (strcmp(key, "aside") == 0) t->swerve_aside = (float)json_number(j);
        else if (strcmp(key, "every") == 0) t->swerve_every = json_uint(j, 1000u);
        else if (strcmp(key, "frames") == 0) t->swerve_frames = json_uint(j, 255u); /* counted in a byte */
        else if (strcmp(key, "advance") == 0) t->swerve_advance = json_uint(j, 100000u);
        else json_skip(j, 0u);
    }
}

/* A swerve ends within the same segment of the other lane. */
static bool swerves_ok(const CustomTraffic *t)
{
    for (unsigned lane = 0u; t->swerve_frames != 0u && lane < t->lane_count; ++lane)
        for (unsigned i = 0u; i < t->segment_counts[lane]; ++i) {
            const int32_t *swerve = t->lanes[lane][i].swerve;
            if (swerve[1] == 0) continue;
            const unsigned to = (unsigned)swerve[2];
            if (to >= t->lane_count || i >= t->segment_counts[to] || t->lanes[to][i].swerve[2] != (int32_t)lane ||
                (uint32_t)swerve[1] + t->swerve_advance >= t->lanes[to][i].frames ||
                (uint32_t)swerve[1] >= t->lanes[lane][i].frames) return false;
        }
    return t->swerve_frames == 0u || t->swerve_every != 0u;
}

static const char *parse_traffic(Json *j, CustomTraffic *t)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "interval") == 0) t->interval = json_uint(j, 100000u);
        else if (strcmp(key, "chances") == 0) t->chance_count = json_ints(j, t->chances, 1u, CUSTOM_CHANCE_MAX, 1, 1000000);
        else if (strcmp(key, "vehicles") == 0) {
            while (json_element(j, &each)) {
                const char *why = parse_vehicle(j, t);
                if (why != NULL) return why;
            }
        } else if (strcmp(key, "lanes") == 0) {
            while (json_element(j, &each)) {
                if (t->lane_count == CUSTOM_LANE_MAX) return "more than 8 lanes";
                unsigned *n = &t->segment_counts[t->lane_count];
                bool part = true;
                while (json_element(j, &part)) {
                    if (*n == CUSTOM_LANE_SEGMENT_MAX) return "more than 8 segments in a lane";
                    CustomLaneSegment *s = &t->lanes[t->lane_count][(*n)++];
                    parse_lane_segment(j, s);
                    if (s->frames == 0u) return "a lane segment has no frames";
                }
                if (*n == 0u) return "a lane has no segments";
                ++t->lane_count;
            }
        } else if (strcmp(key, "swerve") == 0) parse_swerve(j, t);
        else json_skip(j, 0u);
    }
    if (t->vehicle_count == 0u || t->lane_count == 0u || t->chance_count == 0u)
        return "traffic needs vehicles, lanes and chances";
    if (!swerves_ok(t)) return "vehicles cannot change lanes like this";
    return NULL;
}

static const char *parse_projector_light(Json *j, CustomProjectorLight *l)
{
    char key[32];
    bool first = true;
    l->base[3] = 1.0f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "base") == 0) json_floats(j, l->base, 4u, 4u);
        else if (strcmp(key, "amp") == 0) json_floats(j, l->amp, 4u, 4u);
        else if (strcmp(key, "period") == 0) l->period = (float)json_number(j);
        else json_skip(j, 0u);
    }
    if (l->period < 0.0f) return "a projector light's period is negative";
    return NULL;
}

static const char *parse_projectors(Json *j, CustomProjectors *p)
{
    char key[32];
    bool first = true;
    p->enabled = true;
    p->target_y = 3.5f;
    p->dist_min = 12.0f;
    p->dist_max = 16.0f;
    p->half_size = 2.0f;
    p->vel_min = 0.003f;
    p->vel_max = 0.0033f;
    p->init_vel_max = 0.006f;
    p->step = 2u;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "model_index") == 0) p->model_index = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "origin") == 0) json_vec3(j, p->origin);
        else if (strcmp(key, "target_y") == 0) p->target_y = (float)json_number(j);
        else if (strcmp(key, "dist_min") == 0) p->dist_min = (float)json_number(j);
        else if (strcmp(key, "dist_max") == 0) p->dist_max = (float)json_number(j);
        else if (strcmp(key, "half_size") == 0) p->half_size = (float)json_number(j);
        else if (strcmp(key, "vel_min") == 0) p->vel_min = (float)json_number(j);
        else if (strcmp(key, "vel_max") == 0) p->vel_max = (float)json_number(j);
        else if (strcmp(key, "init_vel_max") == 0) p->init_vel_max = (float)json_number(j);
        else if (strcmp(key, "step") == 0) p->step = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "sequences") == 0) {
            while (json_element(j, &each)) {
                if (p->sequence_count == CUSTOM_PROJECTOR_SEQ_MAX) return "more than 8 projector sequences";
                int32_t seq[2] = {0, 0};
                json_ints(j, seq, 2u, 2u, 0, 0x7fff);
                if (seq[1] <= 0) return "a projector sequence has no frames";
                p->sequences[p->sequence_count++] = (CustomProjectorSeq){(uint32_t)seq[0], (uint32_t)seq[1]};
            }
        } else if (strcmp(key, "lights") == 0) {
            while (json_element(j, &each)) {
                if (p->light_count == CUSTOM_PROJECTOR_LIGHT_MAX) return "more than 2 projector lights";
                const char *why = parse_projector_light(j, &p->lights[p->light_count++]);
                if (why != NULL) return why;
            }
        } else json_skip(j, 0u);
    }
    if (p->step == 0u || !(p->half_size > 0.0f) || p->dist_max < p->dist_min || p->vel_max < p->vel_min ||
        p->init_vel_max < p->vel_min || p->sequence_count == 0u || p->light_count == 0u)
        return "projectors have invalid bounds, step, sequences or lights";
    return NULL;
}

static int base64_digit(char c)
{
    static const char DIGITS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *at = c != '\0' ? strchr(DIGITS, c) : NULL;
    return at != NULL ? (int)(at - DIGITS) : -1;
}

/* A string of base64 of little-endian 16-bit numbers. */
static uint32_t json_int16s(Json *j, int16_t *out, uint32_t max)
{
    uint32_t count = 0u, bits = 0u, have = 0u;
    if (!json_take(j, '"')) {
        json_fail(j);
        return 0u;
    }
    for (; j->p < j->end && base64_digit(*j->p) >= 0; ++j->p) {
        bits = bits << 6 | (uint32_t)base64_digit(*j->p);
        have += 6u;
        if (have < 16u) continue;
        have -= 16u;
        if (count == max) {
            json_fail(j);
            return 0u;
        }
        const uint32_t pair = bits >> have & 0xffffu;
        out[count++] = (int16_t)(uint16_t)(pair >> 8 | pair << 8);
    }
    while (j->p < j->end && *j->p == '=') ++j->p;
    if (!json_take(j, '"')) json_fail(j);
    return count;
}

/* The debris of a prop: 18 numbers a piece, in base64. */
static const char *parse_shards(Json *j, CustomProps *all, CustomProp *p)
{
    enum { FIELDS = 18 };
    static int16_t rows[CUSTOM_PROP_SHARD_MAX * FIELDS]; /* the packages are read on one thread, once */
    const uint32_t count = json_int16s(j, rows, sizeof rows / sizeof rows[0]);
    if (count % FIELDS != 0u) return "a shard is not 18 numbers";
    if (count / FIELDS > CUSTOM_PROP_SHARD_MAX - all->shard_count) return "more than 2048 shards";
    p->shard_first = (uint16_t)all->shard_count;
    p->shard_count = (uint16_t)(count / FIELDS);
    for (unsigned i = 0u; i < p->shard_count; ++i) {
        const int16_t *row = rows + i * FIELDS;
        CustomPropShard *s = &all->shards[all->shard_count++];
        if (row[0] < 0 || row[0] >= CUSTOM_MODEL_TABLE_MAX) return "a shard's model is out of range";
        if (row[17] < 0 || row[17] > (int)i) return "a shard is part of a later one";
        s->model = (uint32_t)row[0];
        for (unsigned k = 0u; k < 3u; ++k) s->pos[k] = (float)row[1u + k] / 1024.0f;
        for (unsigned k = 0u; k < 4u; ++k) s->turn[k] = (float)row[4u + k] / 32767.0f;
        for (unsigned k = 0u; k < 3u; ++k) s->launch[k] = (float)row[8u + k] / 65536.0f;
        for (unsigned k = 0u; k < 3u; ++k) s->spread[k] = (float)row[11u + k] / 65536.0f;
        s->vary = (float)row[14] / 1000.0f;
        s->bounce = (float)row[15] / 1000.0f;
        s->stays = (row[16] & 1) != 0;
        s->breaks = (row[16] & 2) != 0;
        s->parent = (uint16_t)row[17];
    }
    return NULL;
}

static const char *parse_prop(Json *j, CustomProps *all, CustomProp *p)
{
    char key[32], text[16];
    bool first = true, has_trigger = false;
    memset(p, 0, sizeof *p);
    p->scale[0] = p->scale[1] = p->scale[2] = 1.0f;
    strcpy(p->rot_order, "xyz");
    p->fade = -1;
    p->shard_life = CUSTOM_PROP_SHARD_LIFE;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "kind") == 0) {
            json_string(j, text, sizeof text);
            if (strcmp(text, "swing") == 0) p->kind = CUSTOM_PROP_SWING;
            else if (strcmp(text, "break") == 0) p->kind = CUSTOM_PROP_BREAK;
            else if (strcmp(text, "shatter") == 0) p->kind = CUSTOM_PROP_SHATTER;
            else if (strcmp(text, "door") == 0) p->kind = CUSTOM_PROP_DOOR;
            else return "a prop's kind is not swing, break, shatter or door";
        } else if (strcmp(key, "axis") == 0) {
            json_string(j, text, sizeof text);
            if (strcmp(text, "x") == 0) p->axis = 0u;
            else if (strcmp(text, "y") == 0) p->axis = 1u;
            else if (strcmp(text, "z") == 0) p->axis = 2u;
            else return "a prop's axis is not x, y or z";
        } else if (strcmp(key, "models") == 0) {
            int32_t ids[CUSTOM_PROP_MODEL_MAX];
            p->model_count = json_ints(j, ids, 1u, CUSTOM_PROP_MODEL_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < p->model_count && i < CUSTOM_PROP_MODEL_MAX; ++i) p->models[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "broken_models") == 0) {
            int32_t ids[CUSTOM_PROP_MODEL_MAX];
            p->broken_count = json_ints(j, ids, 1u, CUSTOM_PROP_MODEL_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < p->broken_count && i < CUSTOM_PROP_MODEL_MAX; ++i) p->broken_models[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "shards") == 0) {
            const char *why = parse_shards(j, all, p);
            if (why != NULL) return why;
        } else if (strcmp(key, "pos") == 0) json_vec3(j, p->pos);
        else if (strcmp(key, "rot") == 0) json_vec3(j, p->rot);
        else if (strcmp(key, "scale") == 0) {
            json_space(j);
            if (j->p < j->end && *j->p == '[') json_vec3(j, p->scale);
            else p->scale[0] = p->scale[1] = p->scale[2] = (float)json_number(j);
        } else if (strcmp(key, "rot_order") == 0) {
            json_string(j, p->rot_order, sizeof p->rot_order);
            const char *o = p->rot_order;
            if (strlen(o) != 3u || strchr(o, 'x') == NULL || strchr(o, 'y') == NULL || strchr(o, 'z') == NULL)
                return "a prop's rot_order is not an order of x, y and z";
        } else if (strcmp(key, "trigger_pos") == 0) {
            json_vec3(j, p->trigger_pos);
            has_trigger = true;
        } else if (strcmp(key, "trigger_radius") == 0) p->trigger_radius = (float)json_number(j);
        else if (strcmp(key, "ambient_amp") == 0) p->ambient_amp = (float)json_number(j);
        else if (strcmp(key, "ambient_period") == 0) p->ambient_period = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "phase") == 0) p->phase = json_uint(j, 0x7fffffffu);
        else if (strcmp(key, "impulse") == 0) p->impulse = (float)json_number(j);
        else if (strcmp(key, "stiffness") == 0) p->stiffness = (float)json_number(j);
        else if (strcmp(key, "damping") == 0) p->damping = (float)json_number(j);
        else if (strcmp(key, "max_angle") == 0) p->max_angle = (float)json_number(j);
        else if (strcmp(key, "turn") == 0) p->turn_count = json_floats(j, p->turn, 1u, CUSTOM_PROP_TURN_MAX);
        else if (strcmp(key, "fall_angle") == 0) p->fall_angle = (float)json_number(j);
        else if (strcmp(key, "fall_accel") == 0) p->fall_accel = (float)json_number(j);
        else if (strcmp(key, "fall_slide") == 0) json_vec3(j, p->fall_slide);
        else if (strcmp(key, "fall_drop") == 0) p->fall_drop = (float)json_number(j);
        else if (strcmp(key, "walls") == 0) {
            int32_t walls[4] = {0};
            json_ints(j, walls, 3u, 4u, 0, 0xffff);
            p->wall_first = (uint16_t)walls[0];
            p->wall_count = (uint16_t)walls[1];
            p->wall_type = (uint8_t)walls[2];
            p->wall_total = (uint16_t)walls[3];
        } else if (strcmp(key, "sound") == 0) json_string(j, p->sound, sizeof p->sound);
        else if (strcmp(key, "land_sound") == 0) json_string(j, p->land_sound, sizeof p->land_sound);
        else if (strcmp(key, "sound_pos") == 0) json_vec3(j, p->sound_pos);
        else if (strcmp(key, "shard_life") == 0) p->shard_life = (uint16_t)json_uint(j, 0xffffu);
        else if (strcmp(key, "wall_stays") == 0) p->wall_stays = json_bool(j);
        else if (strcmp(key, "trigger_half") == 0) p->trigger_half = (float)json_number(j);
        else if (strcmp(key, "fade_model") == 0) p->fade = json_int(j, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "mirror") == 0) p->mirror = json_bool(j);
        else json_skip(j, 0u);
    }
    if (p->kind == CUSTOM_PROP_SHATTER) {
        if (p->wall_count == 0u || !(p->trigger_radius > 0.0f)) return "a shatter prop needs walls and a trigger_radius";
    } else if (p->wall_count != 0u && (p->kind != CUSTOM_PROP_BREAK || p->axis == 1u))
        return "only a break prop on axis x or z has walls";
    if (!has_trigger) memcpy(p->trigger_pos, p->pos, sizeof p->trigger_pos);
    if (p->model_count == 0u) return "a prop has no models";
    return NULL;
}

static CustomActorAct json_act(Json *j)
{
    int32_t pair[2] = {0};
    json_ints(j, pair, 2u, 2u, 0, 0xffff);
    if (pair[0] >= CUSTOM_ACTOR_CLIP_MAX) json_fail(j);
    return (CustomActorAct){(uint8_t)pair[0], (uint16_t)pair[1]};
}

static const char *parse_actor_rig(Json *j, CustomActorRig *r)
{
    char key[32];
    bool first = true;
    int32_t ids[CUSTOM_ACTOR_BONE_MAX] = {0};
    unsigned parents = 0u, binds = 0u;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "models") == 0) {
            r->bone_count = json_ints(j, ids, 1u, CUSTOM_ACTOR_BONE_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_ACTOR_BONE_MAX; ++i) r->models[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "parents") == 0) {
            parents = json_ints(j, ids, 1u, CUSTOM_ACTOR_BONE_MAX, -1, CUSTOM_ACTOR_BONE_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_ACTOR_BONE_MAX; ++i) r->parents[i] = (int8_t)ids[i];
        } else if (strcmp(key, "binds") == 0) binds = json_points(j, r->binds, CUSTOM_ACTOR_BONE_MAX);
        else json_skip(j, 0u);
    }
    return parents != r->bone_count || binds != r->bone_count ? "a rig needs a parent and a bind for every model" : NULL;
}

static const char *parse_actor_clip(Json *j, CustomActors *a, CustomActorClip *c)
{
    char key[32];
    bool first = true;
    c->first = a->key_values;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "frames") == 0) c->frames = json_uint(j, 0x7fffu);
        else if (strcmp(key, "step") == 0) c->step = json_uint(j, 0xffu);
        else if (strcmp(key, "bones") == 0) c->bone_count = json_uint(j, CUSTOM_ACTOR_BONE_MAX);
        else if (strcmp(key, "keys") == 0)
            a->key_values = c->first + json_int16s(j, a->keys + c->first, CUSTOM_ACTOR_KEY_VALUES - c->first);
        else json_skip(j, 0u);
    }
    return NULL;
}

static void parse_vendor(Json *j, CustomVendor *v)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "rig") == 0) v->rig = (uint8_t)json_uint(j, CUSTOM_ACTOR_RIG_MAX - 1u);
        else if (strcmp(key, "prop") == 0) v->prop = (uint8_t)json_uint(j, CUSTOM_PROP_MAX - 1u);
        else if (strcmp(key, "pos") == 0) json_vec3(j, v->pos);
        else if (strcmp(key, "yaw") == 0) v->yaw = (float)json_number(j);
        else if (strcmp(key, "idle") == 0) v->idle = json_act(j);
        else if (strcmp(key, "still") == 0) v->still = json_act(j);
        else json_skip(j, 0u);
    }
}

static const char *parse_chickens(Json *j, CustomChickens *c)
{
    char key[32];
    bool first = true;
    unsigned acts = 0u;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "rig") == 0) c->rig = (uint8_t)json_uint(j, CUSTOM_ACTOR_RIG_MAX - 1u);
        else if (strcmp(key, "prop") == 0) c->prop = (uint8_t)json_uint(j, CUSTOM_PROP_MAX - 1u);
        else if (strcmp(key, "clips") == 0) {
            int32_t ids[CUSTOM_CHICKEN_ACTS] = {0};
            acts = json_ints(j, ids, CUSTOM_CHICKEN_ACTS, CUSTOM_CHICKEN_ACTS, 0, CUSTOM_ACTOR_CLIP_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_CHICKEN_ACTS; ++i) c->clips[i] = (uint8_t)ids[i];
        } else if (strcmp(key, "homes") == 0) c->count = json_points(j, c->homes, CUSTOM_CHICKEN_MAX);
        else if (strcmp(key, "scatter") == 0) json_vec3(j, c->scatter);
        else if (strcmp(key, "roam") == 0) json_vec3(j, c->roam);
        else if (strcmp(key, "walls_of") == 0) c->wall_total = (uint16_t)json_uint(j, 0xffffu);
        else json_skip(j, 0u);
    }
    return c->count == 0u || acts == 0u ? "chickens need homes and clips" : NULL;
}

static void parse_flock(Json *j, CustomGullFlock *f)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "count") == 0) f->count = json_uint(j, 64u);
        else if (strcmp(key, "center") == 0) json_floats(j, f->center, 2u, 2u);
        else if (strcmp(key, "stretch") == 0) f->stretch = (float)json_number(j);
        else if (strcmp(key, "turn") == 0) f->turn = (float)json_number(j) * 3.14159265358979f / 180.0f;
        else if (strcmp(key, "radius") == 0) json_floats(j, f->radius, 2u, 2u);
        else if (strcmp(key, "height") == 0) json_floats(j, f->height, 2u, 2u);
        else if (strcmp(key, "speed") == 0) f->speed = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static const char *parse_crowd(Json *j, CustomCrowd *c)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "rig") == 0) c->rig = (uint8_t)json_uint(j, CUSTOM_ACTOR_RIG_MAX - 1u);
        else if (strcmp(key, "clips") == 0) {
            int32_t ids[CUSTOM_CROWD_CLIP_MAX] = {0};
            c->clip_count = json_ints(j, ids, 1u, CUSTOM_CROWD_CLIP_MAX, 0, CUSTOM_ACTOR_CLIP_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_CROWD_CLIP_MAX; ++i) c->clips[i] = (uint8_t)ids[i];
        } else if (strcmp(key, "clear") == 0) c->clear = (float)json_number(j);
        else if (strcmp(key, "orbit") == 0) json_floats(j, c->orbit, 2u, 2u);
        else if (strcmp(key, "spin") == 0) c->spin = (float)json_number(j);
        else if (strcmp(key, "members") == 0) {
            bool each = true;
            while (json_element(j, &each)) {
                float row[6] = {0}; /* x, y, z, yaw, phase, fade_model */
                json_floats(j, row, 6u, 6u);
                if (c->count == CUSTOM_CROWD_MEMBER_MAX) return "more than 16 members of a crowd";
                if (!(row[4] >= 0.0f && row[4] < 65536.0f) || !(row[5] >= -1.0f && row[5] < (float)CUSTOM_MODEL_TABLE_MAX))
                    return "a member of a crowd has a phase or fade_model out of range";
                c->members[c->count++] = (CustomCrowdMember){{row[0], row[1], row[2]}, row[3], (uint32_t)row[4], (int32_t)row[5]};
            }
        } else json_skip(j, 0u);
    }
    return NULL;
}

static const char *parse_perch(Json *j, CustomPerch *p)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "pos") == 0) json_vec3(j, p->pos);
        else if (strcmp(key, "yaw") == 0) p->yaw = (float)json_number(j);
        else if (strcmp(key, "time") == 0) p->time = (uint16_t)json_uint(j, 0xffffu);
        else if (strcmp(key, "steps") == 0) {
            bool each = true;
            while (json_element(j, &each)) {
                float row[10] = {0}; /* from, to, clip, start, blend, x, y, z, turn, own */
                json_floats(j, row, 10u, 10u);
                if (p->step_count == CUSTOM_HOP_STEP_MAX) return "more than 6 steps of a hop";
                if (!(row[2] >= -1.0f && row[2] < (float)CUSTOM_ACTOR_CLIP_MAX) || !(row[4] >= 0.0f && row[4] < 256.0f))
                    return "a step of a hop has a clip or blend out of range";
                for (unsigned k = 0u; k < 4u; ++k)
                    if (k != 2u && !(row[k] >= 0.0f && row[k] < 65536.0f)) return "a step of a hop has a time out of range";
                p->steps[p->step_count++] = (CustomHopStep){(uint16_t)row[0], (uint16_t)row[1], (uint16_t)row[3], (int8_t)row[2],
                    (uint8_t)row[4], row[9] != 0.0f, {row[5], row[6], row[7]}, row[8]};
            }
        } else json_skip(j, 0u);
    }
    return NULL;
}

static const char *parse_hopper(Json *j, CustomHopper *h)
{
    char key[32];
    const char *why = NULL;
    bool first = true;
    unsigned perches = 0u;
    h->fade = -1;
    while (why == NULL && json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "rig") == 0) h->rig = (uint8_t)json_uint(j, CUSTOM_ACTOR_RIG_MAX - 1u);
        else if (strcmp(key, "clip") == 0) h->clip = (uint8_t)json_uint(j, CUSTOM_ACTOR_CLIP_MAX - 1u);
        else if (strcmp(key, "fade_model") == 0) h->fade = json_int(j, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "perches") == 0) {
            bool each = true;
            while (why == NULL && json_element(j, &each)) {
                if (perches == 2u) return "a hopper has more than 2 perches";
                why = parse_perch(j, &h->perches[perches++]);
            }
        } else json_skip(j, 0u);
    }
    return why != NULL ? why : perches != 2u ? "a hopper needs 2 perches" : NULL;
}

static const char *parse_actors(Json *j, CustomActors *a)
{
    char key[32];
    const char *why = NULL;
    bool first = true;
    while (why == NULL && json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "rigs") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (a->rig_count == CUSTOM_ACTOR_RIG_MAX) return "more than 8 rigs of actors";
                why = parse_actor_rig(j, &a->rigs[a->rig_count++]);
            }
        } else if (strcmp(key, "clips") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (a->clip_count == CUSTOM_ACTOR_CLIP_MAX) return "more than 32 clips";
                why = parse_actor_clip(j, a, &a->clips[a->clip_count++]);
            }
        } else if (strcmp(key, "reactions") == 0) {
            while (json_element(j, &each)) {
                if (a->reaction_count == CUSTOM_VENDOR_REACTION_MAX) return "more than 8 reactions";
                a->reactions[a->reaction_count++] = json_act(j);
            }
        } else if (strcmp(key, "vendors") == 0) {
            while (json_element(j, &each)) {
                if (a->vendor_count == CUSTOM_VENDOR_MAX) return "more than 8 vendors";
                parse_vendor(j, &a->vendors[a->vendor_count++]);
            }
        } else if (strcmp(key, "chickens") == 0) {
            why = parse_chickens(j, &a->chickens);
        } else if (strcmp(key, "gull_frames") == 0) {
            int32_t ids[CUSTOM_GULL_FRAMES] = {0};
            json_ints(j, ids, CUSTOM_GULL_FRAMES, CUSTOM_GULL_FRAMES, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_GULL_FRAMES; ++i) a->gull_frames[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "flocks") == 0) {
            while (json_element(j, &each)) {
                if (a->flock_count == CUSTOM_GULL_FLOCK_MAX) return "more than 4 flocks";
                parse_flock(j, &a->flocks[a->flock_count++]);
            }
        } else if (strcmp(key, "crowds") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (a->crowd_count == CUSTOM_CROWD_MAX) return "more than 16 crowds";
                why = parse_crowd(j, &a->crowds[a->crowd_count++]);
            }
        } else if (strcmp(key, "hoppers") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (a->hopper_count == CUSTOM_HOPPER_MAX) return "more than 4 hoppers";
                why = parse_hopper(j, &a->hoppers[a->hopper_count++]);
            }
        } else json_skip(j, 0u);
    }
    return why;
}

static const char *parse_balloon_group(Json *j, CustomLoose *l, CustomBalloonGroup *g)
{
    char key[32];
    bool first = true;
    int32_t ids[CUSTOM_BALLOON_CART_MODEL_MAX] = {0};
    g->first = l->balloon_count;
    g->fade = -1;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "cart_models") == 0) {
            g->cart_model_count = json_ints(j, ids, 0u, CUSTOM_BALLOON_CART_MODEL_MAX, 0, CUSTOM_MODEL_TABLE_MAX - 1);
            for (unsigned i = 0u; i < CUSTOM_BALLOON_CART_MODEL_MAX; ++i) g->cart_models[i] = (uint32_t)ids[i];
        } else if (strcmp(key, "pos") == 0) json_vec3(j, g->pos);
        else if (strcmp(key, "yaw") == 0) g->yaw = (float)json_number(j);
        else if (strcmp(key, "string_model") == 0) g->string_model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "walls") == 0) {
            int32_t walls[3] = {0};
            json_ints(j, walls, 3u, 3u, 0, 0xffff);
            g->wall_first = (uint16_t)walls[0];
            g->wall_count = (uint16_t)walls[1];
            g->wall_total = (uint16_t)walls[2];
        } else if (strcmp(key, "sound") == 0) json_string(j, g->sound, sizeof g->sound);
        else if (strcmp(key, "touch") == 0) g->touch = json_bool(j);
        else if (strcmp(key, "pop_sound") == 0) json_string(j, g->pop_sound, sizeof g->pop_sound);
        else if (strcmp(key, "fall_areas") == 0) {
            int32_t areas[8] = {0};
            const unsigned count = json_ints(j, areas, 0u, 8u, 0, 31);
            for (unsigned i = 0u; i < count && i < 8u; ++i) g->fall_areas |= 1u << areas[i];
        } else if (strcmp(key, "lift") == 0) g->lift = (float)json_number(j);
        else if (strcmp(key, "drift") == 0) json_floats(j, g->drift, 2u, 2u);
        else if (strcmp(key, "drift_time") == 0) g->drift_time = json_uint(j, 0xffffu);
        else if (strcmp(key, "fade_model") == 0) g->fade = json_int(j, 0, CUSTOM_MODEL_TABLE_MAX - 1);
        else if (strcmp(key, "items") == 0) {
            bool each = true;
            while (json_element(j, &each)) {
                float row[5] = {0}; /* model, x, y, z, string */
                json_floats(j, row, 5u, 5u);
                if (l->balloon_count == CUSTOM_BALLOON_MAX) return "more than 160 balloons";
                if (!(row[0] >= 0.0f && row[0] < (float)CUSTOM_MODEL_TABLE_MAX)) return "a balloon's model is out of range";
                CustomBalloon *const b = &l->balloons[l->balloon_count++];
                *b = (CustomBalloon){(uint32_t)row[0], {row[1], row[2], row[3]}, row[4]};
                ++g->count;
            }
        } else json_skip(j, 0u);
    }
    return g->count == 0u && !g->touch ? "a group of balloons is empty" : NULL;
}

static const char *parse_loose(Json *j, CustomLoose *l)
{
    char key[32];
    const char *why = NULL;
    bool first = true;
    while (why == NULL && json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "balloons") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (l->group_count == CUSTOM_BALLOON_GROUP_MAX) return "more than 4 groups of balloons";
                why = parse_balloon_group(j, l, &l->groups[l->group_count++]);
            }
        } else if (strcmp(key, "coconut_model") == 0) l->coconut_model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "palm_walls_of") == 0) l->tree_wall_total = (uint16_t)json_uint(j, 0xffffu);
        else if (strcmp(key, "palms") == 0) {
            while (json_element(j, &each)) {
                if (l->tree_count == CUSTOM_COCONUT_TREE_MAX) return "more than 4 palms";
                CustomCoconutTree *const t = &l->trees[l->tree_count++];
                bool inner = true;
                while (json_member(j, &inner, key, sizeof key)) {
                    int32_t walls[2] = {0};
                    if (strcmp(key, "foot") == 0) json_vec3(j, t->foot);
                    else if (strcmp(key, "top") == 0) json_vec3(j, t->top);
                    else if (strcmp(key, "walls") == 0) {
                        json_ints(j, walls, 2u, 2u, 0, 0xffff);
                        t->wall_first = (uint16_t)walls[0];
                        t->wall_count = (uint16_t)walls[1];
                    } else json_skip(j, 0u);
                }
            }
        } else json_skip(j, 0u);
    }
    return why;
}

static const char *parse_vault(Json *j, CustomVault *v)
{
    char key[32];
    bool first = true;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "rails") == 0) {
            while (json_element(j, &each)) {
                if (v->rail_count == CUSTOM_RAIL_MAX) return "more than 8 rails";
                float *r = v->rails[v->rail_count++];
                json_floats(j, r, 4u, 4u);
                if (!(r[0] < r[1]) || !(r[2] < r[3])) return "a rail is empty";
            }
        } else if (strcmp(key, "motions") == 0) {
            while (json_element(j, &each)) {
                if (v->fighter_count == CUSTOM_VAULT_FIGHTER_MAX) return "more than 32 fighters vault";
                int32_t row[5] = {0};
                json_ints(j, row, 5u, 5u, 0, CUSTOM_BIN_LIMIT);
                CustomVaultFighter *f = &v->fighters[v->fighter_count++];
                f->character = (uint32_t)row[0];
                for (unsigned i = 0u; i < 2u; ++i)
                    f->motions[i] = (CustomVaultMotion){(uint32_t)row[1u + 2u * i], (uint32_t)row[2u + 2u * i]};
            }
        } else json_skip(j, 0u);
    }
    return NULL;
}

static const char *parse_rain_lane(Json *j, CustomRainLane *l)
{
    char key[32];
    bool first = true;
    l->cylinder_model = CUSTOM_MODEL_TABLE_MAX;
    l->sheet_model = CUSTOM_MODEL_TABLE_MAX;
    l->cylinder_graze[0] = 0.9f;
    l->cylinder_graze[1] = 0.95f;
    l->sheet_graze[0] = 0.4f;
    l->sheet_graze[1] = 0.6f;
    l->sheet_yaw = 90.0f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "cylinder_model") == 0) l->cylinder_model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "sheet_model") == 0) l->sheet_model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "cylinder_graze") == 0) json_floats(j, l->cylinder_graze, 2u, 2u);
        else if (strcmp(key, "sheet_graze") == 0) json_floats(j, l->sheet_graze, 2u, 2u);
        else if (strcmp(key, "sheet_yaw") == 0) l->sheet_yaw = (float)json_number(j);
        else if (strcmp(key, "stations") == 0) l->station_count = json_points(j, l->stations, CUSTOM_RAIN_STATION_MAX);
        else json_skip(j, 0u);
    }
    if (l->station_count == 0u || (l->cylinder_model >= CUSTOM_MODEL_TABLE_MAX && l->sheet_model >= CUSTOM_MODEL_TABLE_MAX))
        return "a rain lane needs stations and at least one model";
    return NULL;
}

static const char *parse_rain_fixed(Json *j, CustomRainFixed *f)
{
    char key[32];
    bool first = true;
    f->model = CUSTOM_MODEL_TABLE_MAX;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "model") == 0) f->model = json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u);
        else if (strcmp(key, "pos") == 0) json_vec3(j, f->pos);
        else if (strcmp(key, "yaw") == 0) f->yaw = (float)json_number(j);
        else if (strcmp(key, "graze") == 0) json_floats(j, f->graze, 2u, 2u);
        else if (strcmp(key, "distance_fade") == 0) f->distance_fade = json_bool(j);
        else json_skip(j, 0u);
    }
    if (f->model >= CUSTOM_MODEL_TABLE_MAX) return "a fixed rain curtain needs a model";
    return NULL;
}

static const char *parse_rain(Json *j, CustomRain *r)
{
    char key[32];
    bool first = true;
    r->enabled = true;
    r->near_min = 2.0f;
    r->near_max = 4.0f;
    r->far_min = 45.0f;
    r->far_max = 50.0f;
    r->fade_step = 0.2f;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        const char *why = NULL;
        if (strcmp(key, "near_min") == 0) r->near_min = (float)json_number(j);
        else if (strcmp(key, "near_max") == 0) r->near_max = (float)json_number(j);
        else if (strcmp(key, "far_min") == 0) r->far_min = (float)json_number(j);
        else if (strcmp(key, "far_max") == 0) r->far_max = (float)json_number(j);
        else if (strcmp(key, "fade_step") == 0) r->fade_step = (float)json_number(j);
        else if (strcmp(key, "lanes") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (r->lane_count == CUSTOM_RAIN_LANE_MAX) return "more than 4 rain lanes";
                why = parse_rain_lane(j, &r->lanes[r->lane_count++]);
            }
        } else if (strcmp(key, "fixed") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (r->fixed_count == CUSTOM_RAIN_FIXED_MAX) return "more than 32 fixed rain curtains";
                why = parse_rain_fixed(j, &r->fixed[r->fixed_count++]);
            }
        } else {
            json_skip(j, 0u);
        }
        if (why != NULL) return why;
    }
    if (r->lane_count == 0u && r->fixed_count == 0u) return "rain needs lanes or fixed curtains";
    return NULL;
}

static void parse_room(Json *j, CustomEffects *e)
{
    char key[32];
    bool first = true;
    e->room = true;
    e->room_ceiling = 10000.0f; /* none */
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "ceiling") == 0) e->room_ceiling = (float)json_number(j);
        else json_skip(j, 0u);
    }
}

static const char *parse_effects(Json *j, CustomEffects *e)
{
    char key[32];
    bool first = true;
    e->fade_reach = 7.5f;
    e->fade_rate = 0.1f;
    e->fade_cut = 0.8f;
    e->fade_near = 0.1f;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        const char *why = NULL;
        if (strcmp(key, "fade") == 0) why = parse_fade(j, e);
        else if (strcmp(key, "flipbooks") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (e->flipbook_count == CUSTOM_FLIPBOOK_MAX) return "more than 64 flipbooks";
                why = parse_flipbook(j, &e->flipbooks[e->flipbook_count++]);
                e->mirrors |= e->flipbooks[e->flipbook_count - 1u].hidden;
            }
        } else if (strcmp(key, "light_pool") == 0) {
            while (json_element(j, &each)) {
                if (e->light_pool_count == CUSTOM_LIGHT_POOL_MAX) return "more than 16 pool lights";
                parse_light(j, e->light_pool[e->light_pool_count++], NULL);
            }
        } else if (strcmp(key, "light_rigs") == 0) {
            /* rigs name pool lights, so the pool comes first in the file */
            while (json_element(j, &each)) {
                if (e->rig_count == CUSTOM_LIGHT_RIG_MAX) return "more than 8 light rigs";
                parse_rig(j, &e->rigs[e->rig_count++], e->light_pool_count);
            }
        } else if (strcmp(key, "storm") == 0) {
            parse_storm(j, &e->storm);
        } else if (strcmp(key, "arcs") == 0) {
            why = parse_arcs(j, &e->arcs);
        } else if (strcmp(key, "particles") == 0) {
            why = parse_particles(j, &e->particles);
        } else if (strcmp(key, "traffic") == 0) {
            why = parse_traffic(j, &e->traffic);
        } else if (strcmp(key, "projectors") == 0) {
            why = parse_projectors(j, &e->projectors);
        } else if (strcmp(key, "props") == 0) {
            while (why == NULL && json_element(j, &each)) {
                if (e->props.count == CUSTOM_PROP_MAX) return "more than 32 props";
                why = parse_prop(j, &e->props, &e->props.items[e->props.count++]);
            }
        } else if (strcmp(key, "actors") == 0) {
            why = parse_actors(j, &e->actors);
        } else if (strcmp(key, "loose") == 0) {
            why = parse_loose(j, &e->loose);
        } else if (strcmp(key, "vault") == 0) {
            why = parse_vault(j, &e->vault);
        } else if (strcmp(key, "rain") == 0) {
            why = parse_rain(j, &e->rain);
        } else if (strcmp(key, "mirror_y") == 0) {
            e->has_mirror_y = true;
            e->mirror_y = (float)json_number(j);
        } else if (strcmp(key, "room") == 0) {
            parse_room(j, e);
        } else if (strcmp(key, "electrocution") == 0) {
            parse_electrocution(j, &e->electrocution);
        } else if (strcmp(key, "wall_burst") == 0) {
            parse_wall_burst(j, &e->wall_burst);
        } else if (strcmp(key, "wind") == 0) {
            char text[2 * CUSTOM_WIND_BYTES + 2];
            json_string(j, text, sizeof text);
            if (strlen(text) != 2u * CUSTOM_WIND_BYTES) return "wind is not 52 bytes of hex";
            for (unsigned i = 0u; i < CUSTOM_WIND_BYTES; ++i) {
                const int hi = hex_digit(text[2 * i]), lo = hex_digit(text[2 * i + 1]);
                if (hi < 0 || lo < 0) return "wind is not 52 bytes of hex";
                e->wind[i] = (uint8_t)(hi << 4 | lo);
            }
            e->has_wind = true;
        } else {
            json_skip(j, 0u);
        }
        if (why != NULL) return why;
    }
    for (unsigned f = 0u; f < e->flipbook_count; ++f) {
        for (unsigned i = 0u; i < e->flipbooks[f].instance_count; ++i) {
            CustomFlipbookInstance *in = &e->flipbooks[f].instances[i];
            if (in->fade < 0) continue;
            unsigned p = 0u;
            while (p < e->fade_count && e->fades[p].model_index != (uint32_t)in->fade) ++p;
            if (p == e->fade_count) return "a flipbook instance fades with a model that is not a fade piece";
            in->fade = (int32_t)p;
        }
    }
    for (unsigned i = 0u; i < e->props.count; ++i) {
        CustomProp *pr = &e->props.items[i];
        if (pr->fade < 0) continue;
        unsigned p = 0u;
        while (p < e->fade_count && e->fades[p].model_index != (uint32_t)pr->fade) ++p;
        if (p == e->fade_count) return "a prop fades with a model that is not a fade piece";
        pr->fade = (int32_t)p;
    }
    for (unsigned i = 0u; i < e->loose.group_count; ++i) {
        CustomBalloonGroup *g = &e->loose.groups[i];
        if (g->fade < 0) continue;
        unsigned p = 0u;
        while (p < e->fade_count && e->fades[p].model_index != (uint32_t)g->fade) ++p;
        if (p == e->fade_count) return "balloons fade with a model that is not a fade piece";
        g->fade = (int32_t)p;
    }
    for (unsigned i = 0u; i < e->actors.crowd_count + e->actors.hopper_count; ++i) {
        const bool hopper = i >= e->actors.crowd_count;
        CustomCrowd *c = hopper ? NULL : &e->actors.crowds[i];
        for (unsigned k = 0u; k < (hopper ? 1u : c->count); ++k) {
            int32_t *fade = hopper ? &e->actors.hoppers[i - e->actors.crowd_count].fade : &c->members[k].fade;
            if (*fade < 0) continue;
            unsigned p = 0u;
            while (p < e->fade_count && e->fades[p].model_index != (uint32_t)*fade) ++p;
            if (p == e->fade_count) return "an actor fades with a model that is not a fade piece";
            *fade = (int32_t)p;
        }
    }
    if (!custom_actors_valid(&e->actors, e->props.count)) return "the actors name a missing rig, clip, key or prop";
    const CustomStorm *s = &e->storm;
    if (s->enabled && (s->flash_light >= (int32_t)e->light_pool_count || s->dim_light >= (int32_t)e->light_pool_count))
        return "the storm names a missing pool light";
    if (s->enabled && (s->strike_count == 0u || s->duration == 0u || s->flash_peak == 0u || s->flash_fade == 0u))
        return "the storm has no strikes, duration, flash peak or flash fade";
    if (s->enabled && s->far_chance != 0u && s->far_strike_count == 0u) return "the storm has far strikes but no points";
    if (e->electrocution.enabled && e->arcs.gap_count == 0u) return "electrocution needs arcs with gaps";
    return NULL;
}

static bool safe_bundle_filename(const char *name)
{
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    for (const char *p = name; *p != '\0'; ++p)
        if (*p == '/' || *p == '\\' || *p == ':') return false;
    return true;
}

/* Fills stage from a manifest; NULL on success, else why it was refused. */
static const char *parse_manifest(const char *text, size_t size, CustomStage *s,
    char thumb_4x3[CUSTOM_NAME_SIZE], char thumb_16x9[CUSTOM_NAME_SIZE])
{
    Json json = {text, text + size, true}, *j = &json;
    char key[64];
    bool first = true;
    thumb_4x3[0] = '\0';
    thumb_16x9[0] = '\0';
    s->sfx_bank = SFX_BANK_DEFAULT;
    s->thumbnail = THUMBNAIL_DEFAULT;
    s->shadow = 0.5f;
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "name") == 0) json_string(j, s->name, sizeof s->name);
        else if (strcmp(key, "partner") == 0) json_string(j, s->partner, sizeof s->partner);
        else if (strcmp(key, "lower") == 0) s->lower = json_bool(j);
        else if (strcmp(key, "tag_mode_allowed") == 0) s->tag_allowed = json_bool(j);
        else if (strcmp(key, "sfx_bank_stage_id") == 0)
            s->sfx_bank = (uint8_t)json_uint(j, CUSTOM_RETAIL_STAGE_LIMIT - 1u);
        else if (strcmp(key, "thumbnail_stage_id") == 0)
            s->thumbnail = (uint8_t)json_uint(j, CUSTOM_RETAIL_STAGE_LIMIT - 1u);
        else if (strcmp(key, "thumbnail_4x3") == 0) {
            json_string(j, thumb_4x3, CUSTOM_NAME_SIZE);
            if (j->ok && !safe_bundle_filename(thumb_4x3)) return "thumbnail_4x3 must name a file in the stage folder";
        } else if (strcmp(key, "thumbnail_16x9") == 0) {
            json_string(j, thumb_16x9, CUSTOM_NAME_SIZE);
            if (j->ok && !safe_bundle_filename(thumb_16x9)) return "thumbnail_16x9 must name a file in the stage folder";
        } else if (strcmp(key, "shadow_intensity") == 0) s->shadow = (float)json_number(j);
        else if (strcmp(key, "lighting") == 0) {
            const char *why = parse_lighting(j, s);
            if (why != NULL) return why;
        } else if (strcmp(key, "models") == 0) {
            while (json_element(j, &each)) {
                if (s->model_count == CUSTOM_MODEL_MAX) return "more than 640 models";
                parse_model(j, &s->models[s->model_count++]);
            }
        } else if (strcmp(key, "area_models") == 0) {
            for (uint8_t area = 1u; json_element(j, &each); ++area) {
                bool model = true;
                while (json_element(j, &model)) s->model_areas[json_uint(j, CUSTOM_MODEL_TABLE_MAX - 1u)] = area;
            }
            s->has_model_areas = true;
        } else if (strcmp(key, "areas") == 0) {
            while (json_element(j, &each)) {
                if (s->area_count == CUSTOM_AREA_MAX) return "more than 16 areas";
                parse_area(j, &s->areas[s->area_count++]);
            }
        } else if (strcmp(key, "transitions") == 0) {
            while (json_element(j, &each)) {
                if (s->transition_count == CUSTOM_TRANSITION_MAX) return "more than 16 transitions";
                parse_transition(j, &s->transitions[s->transition_count++]);
            }
        } else if (strcmp(key, "starts") == 0) {
            while (json_element(j, &each)) {
                if (s->start_count == CUSTOM_START_MAX) return "more than 8 starts";
                parse_start(j, &s->starts[s->start_count++]);
            }
        } else if (strcmp(key, "effects") == 0) {
            const char *why = parse_effects(j, &s->effects);
            if (why != NULL) return why;
        } else {
            json_skip(j, 0u);
        }
    }
    json_space(j);
    if (!j->ok || j->p != j->end) return "stage.json is not valid";
    if (s->area_count == 0u) return "stage.json has no areas";
    for (unsigned i = 0u; i < s->area_count; ++i) {
        const CustomArea *a = &s->areas[i];
        if (a->grid_w == 0u || a->grid_h == 0u || !(a->max_x > a->min_x) || !(a->max_z > a->min_z) ||
            !(a->cell_size > 0.0f) || a->height_scale == 0.0f)
            return "an area has no grid or bounds";
    }
    s->shadow = s->shadow > 1.0f ? 1.0f : (s->shadow >= 0.0f ? s->shadow : 0.0f);
    return NULL;
}

/* ---- collision.bin --------------------------------------------------------- */

static int64_t span(const uint8_t *bin, size_t size, int64_t base, uint32_t at, uint64_t count)
{
    if (base < 0 || (uint64_t)base + at + 4u > size) return -1;
    const int64_t start = base + (int32_t)custom_stage_le32(bin + base + at);
    return start >= 0 && (uint64_t)start + count <= size ? start : -1;
}

/* Every pointer the ground binding hands the game stays inside the file: the
   offset table entry, the sub-area header, the heightmap, the wall segments
   and every vertex they name. */
static bool collision_valid(const uint8_t *bin, size_t size, const CustomArea *a)
{
    const int64_t sub = span(bin, size, 0, a->subarea_index * 4u, 12u);
    if (sub < 0) return false;
    if (span(bin, size, sub, 0u, (uint64_t)a->grid_w * a->grid_h * 2u) < 0) return false;
    const int64_t segments = span(bin, size, sub, 8u, (uint64_t)a->wall_count * 8u);
    if (segments < 0) return false;
    uint32_t vertex_count = 0u;
    for (uint32_t i = 0u; i < a->wall_count; ++i) {
        const uint8_t *segment = bin + segments + i * 8u;
        const uint32_t v0 = segment[0] | (uint32_t)segment[1] << 8, v1 = segment[2] | (uint32_t)segment[3] << 8;
        if (v0 + 1u > vertex_count) vertex_count = v0 + 1u;
        if (v1 + 1u > vertex_count) vertex_count = v1 + 1u;
    }
    return span(bin, size, sub, 4u, (uint64_t)vertex_count * 12u) >= 0;
}

static void parse_sound(Json *j, CustomSound *s)
{
    char key[32];
    bool first = true;
    s->volume = 1.0f;
    while (json_member(j, &first, key, sizeof key)) {
        if (strcmp(key, "files") == 0) {
            bool each = true;
            while (json_element(j, &each)) {
                if (s->file_count < CUSTOM_SOUND_FILE_MAX) json_string(j, s->files[s->file_count++], sizeof s->files[0]);
                else json_skip(j, 0u);
            }
        } else if (strcmp(key, "volume") == 0) s->volume = (float)json_number(j);
        else if (strcmp(key, "pitch") == 0) s->pitch = (float)json_number(j);
        else if (strcmp(key, "near") == 0) s->near_range = (float)json_number(j);
        else if (strcmp(key, "range") == 0) s->range = (float)json_number(j);
        else if (strcmp(key, "far_volume") == 0) s->far_volume = (float)json_number(j);
        else if (strcmp(key, "every") == 0) json_floats(j, s->every, 2u, 2u);
        else if (strcmp(key, "pos") == 0) {
            json_floats(j, s->pos, 3u, 3u);
            s->has_pos = true;
        } else json_skip(j, 0u);
    }
}

/* custom_stage_sounds_load() checks the values and the files, and leaves out what it cannot use. */
static const char *parse_sounds(Json *j, CustomStageSounds *s)
{
    char key[CUSTOM_SOUND_NAME_SIZE];
    bool first = true;
    memset(s, 0, sizeof *s);
    while (json_member(j, &first, key, sizeof key)) {
        bool each = true;
        if (strcmp(key, "events") == 0) {
            while (json_member(j, &each, key, sizeof key)) {
                if (s->event_count == CUSTOM_SOUND_EVENT_MAX) return "more than 32 sound events";
                CustomSoundEvent *const event = &s->events[s->event_count++];
                memcpy(event->name, key, sizeof event->name);
                parse_sound(j, &event->sound);
            }
        } else if (strcmp(key, "ambience") == 0) {
            while (json_element(j, &each)) {
                if (s->ambience_count == CUSTOM_SOUND_AMBIENCE_MAX) return "more than 16 ambience sounds";
                parse_sound(j, &s->ambience[s->ambience_count++]);
            }
        } else json_skip(j, 0u);
    }
    return NULL;
}

/* ---- Discovery ------------------------------------------------------------- */

/* The game walks the resource list with no limit but its end mark, and adds each
   offset to an address: a wrong one would reach other memory. */
static bool xpr_valid(const uint8_t *xpr, size_t size)
{
    if (size < 20u || custom_stage_le32(xpr) != CUSTOM_XPR_MAGIC) return false;
    const uint32_t total = custom_stage_le32(xpr + 4u), header = custom_stage_le32(xpr + 8u);
    if (total > size || header < 20u || header > CUSTOM_XPR_HEADER_LIMIT || header > total) return false;
    if (size - header > CUSTOM_XPR_DATA_LIMIT) return false;
    uint32_t at = 12u, offset, count = 0u;
    for (; (offset = xpr_next_offset(xpr, header, &at)) != 0u; ++count)
        if (custom_stage_le32(xpr + offset) >= total - header) return false;
    return count != 0u && header - at >= 4u && custom_stage_le32(xpr + at) == 0xffffffffu;
}

uint8_t *custom_stage_read_xpr(const char *path, size_t *size)
{
    uint8_t *xpr = custom_stage_read_file(path, CUSTOM_XPR_HEADER_LIMIT + CUSTOM_XPR_DATA_LIMIT, size);
    if (xpr != NULL && xpr_valid(xpr, *size)) return xpr;
    free(xpr);
    return NULL;
}

/* sounds.json is a file of its own, outside the digest, as a player without ffmpeg converts a stage without it. */
static void load_sounds(const char *folder, CustomStageSounds *sounds)
{
    char path[CUSTOM_PATH_SIZE];
    size_t size = 0u;
    join(path, sizeof path, folder, "sounds.json");
    char *text = (char *)custom_stage_read_file(path, JSON_LIMIT, &size);
    if (text == NULL) return;
    Json j = {text, text + size, true};
    const char *why = parse_sounds(&j, sounds);
    if (why == NULL && !j.ok) why = "it is not valid JSON";
    if (why != NULL) {
        fprintf(stderr, "recomp stages: %s left out: %s\n", path, why);
        memset(sounds, 0, sizeof *sounds);
    }
    free(text);
}

static bool load_bundle(const char *folder, const char *mod, const char *slug, uint8_t id, CustomStage *s,
    uint64_t *hash)
{
    char path[CUSTOM_PATH_SIZE];
    size_t json_size = 0u, xpr_size = 0u, bin_size = 0u;
    join(path, sizeof path, folder, "stage.json");
    uint8_t *json = custom_stage_read_file(path, JSON_LIMIT, &json_size);
    join(s->xpr_path, sizeof s->xpr_path, folder, "stage.xpr");
    uint8_t *xpr = custom_stage_read_xpr(s->xpr_path, &xpr_size);
    join(path, sizeof path, folder, "collision.bin");
    uint8_t *bin = custom_stage_read_file(path, CUSTOM_BIN_LIMIT, &bin_size);
    char thumb_4x3[CUSTOM_NAME_SIZE] = {0}, thumb_16x9[CUSTOM_NAME_SIZE] = {0};
    const char *why = NULL;
    if (json == NULL) why = "stage.json is missing";
    else if (xpr == NULL) why = "stage.xpr is missing, too big, damaged or not an unencrypted XPR0";
    else if (bin == NULL) why = "collision.bin is missing or over 512 KB";
    else why = parse_manifest((const char *)json, json_size, s, thumb_4x3, thumb_16x9);
    for (unsigned i = 0u; why == NULL && i < s->area_count; ++i)
        if (!collision_valid(bin, bin_size, &s->areas[i])) why = "collision.bin does not hold an area's data";
    if (why == NULL && !custom_vault_valid(&s->effects.vault, bin, bin_size)) why = "collision.bin does not hold a vault's data";
    if (why == NULL) {
        load_sounds(folder, &s->sounds);
        s->id = id;
        snprintf(s->slug, sizeof s->slug, "%s", slug);
        if (s->name[0] == '\0') snprintf(s->name, sizeof s->name, "%s", slug);
        if (thumb_4x3[0] != '\0') join(s->thumb_4x3_path, sizeof s->thumb_4x3_path, folder, thumb_4x3);
        if (thumb_16x9[0] != '\0') join(s->thumb_16x9_path, sizeof s->thumb_16x9_path, folder, thumb_16x9);
        s->collision = bin;
        s->collision_size = bin_size;
        bin = NULL;
        *hash = fnv(*hash, &id, 1u);
        *hash = fnv_field(*hash, mod, strlen(mod));
        *hash = fnv_field(*hash, slug, strlen(slug));
        *hash = fnv_field(*hash, json, json_size);
        *hash = fnv_field(*hash, xpr, xpr_size);
        *hash = fnv_field(*hash, s->collision, s->collision_size);
        fprintf(stderr, "recomp stages: %s/%s is stage %u (%s)\n", mod, slug, (unsigned)id, s->name);
    } else {
        fprintf(stderr, "recomp stages: %s/%s skipped: %s\n", mod, slug, why);
    }
    free(json);
    free(xpr);
    free(bin);
    return why == NULL;
}

/* A stage with a "partner" and the stage of that folder name fall into each other. An upper stage whose partner
   did not load would wait for it forever (0xc91e0), so its falls are closed. */
static void link_partners(CustomStage *stages, unsigned count)
{
    for (unsigned i = 0u; i < count; ++i) {
        CustomStage *s = &stages[i];
        if (s->partner[0] == '\0') continue;
        for (unsigned k = 0u; k < count; ++k) {
            if (k == i || !stages[k].lower || stages[k].partner_id != 0u || strcmp(stages[k].slug, s->partner) != 0) continue;
            s->partner_id = stages[k].id;
            stages[k].partner_id = s->id;
            break;
        }
        if (s->partner_id != 0u) continue;
        fprintf(stderr, "recomp stages: %s has no falls: its lower stage %s is not installed\n", s->slug, s->partner);
        for (unsigned a = 0u; a < s->area_count; ++a) {
            const CustomArea *area = &s->areas[a];
            const uint32_t sub = custom_stage_le32(s->collision + area->subarea_index * 4u);
            uint8_t *walls = s->collision + sub + custom_stage_le32(s->collision + sub + 8u);
            for (uint32_t w = 0u; w < area->wall_count; ++w)
                if (walls[w * 8u + 6u] == 0x16u || walls[w * 8u + 6u] == 0x21u) walls[w * 8u + 6u] = 0x12u;
        }
    }
}

unsigned custom_stage_scan_mods(const char *mods_root, CustomStage out[CUSTOM_STAGE_MAX],
    const uint8_t ids[CUSTOM_STAGE_MAX], uint64_t *digest_out)
{
    if (mods_root == NULL) return 0u;
    NameList mods = {0};
    list_directory(mods_root, add_folder, &mods);
    order_mods(mods_root, &mods);
    uint64_t hash = 0xcbf29ce484222325ull;
    unsigned count = 0u;
    for (unsigned m = 0u; m < mods.count && count < CUSTOM_STAGE_MAX; ++m) {
        char mod_folder[CUSTOM_PATH_SIZE], stages_folder[CUSTOM_PATH_SIZE];
        join(mod_folder, sizeof mod_folder, mods_root, mods.names[m]);
        join(stages_folder, sizeof stages_folder, mod_folder, "stages");
        NameList slugs = {0};
        list_directory(stages_folder, add_folder, &slugs);
        qsort(slugs.names, slugs.count, sizeof *slugs.names, compare_names);
        for (unsigned i = 0u; i < slugs.count; ++i) {
            char folder[CUSTOM_PATH_SIZE];
            join(folder, sizeof folder, stages_folder, slugs.names[i]);
            if (count == CUSTOM_STAGE_MAX) {
                fprintf(stderr, "recomp stages: %s/%s skipped: all 8 stage ids are taken\n", mods.names[m],
                    slugs.names[i]);
                continue;
            }
            CustomStage *s = &out[count];
            memset(s, 0, sizeof *s);
            if (load_bundle(folder, mods.names[m], slugs.names[i], ids[count], s, &hash))
                ++count;
        }
        free_names(&slugs);
    }
    free_names(&mods);
    link_partners(out, count);
    *digest_out = count != 0u ? hash : 0u;
    return count;
}
