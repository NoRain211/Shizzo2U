/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_manifest.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const recomp_costume_manifests[RECOMP_COSTUME_MANIFEST_COUNT] = {
    "._doa1ps1_manifest.json", "._doa1_manifest.json", "._doa2hc_manifest.json",
    "._doa3_manifest.json", "._doa4_manifest.json", "._doa5_manifest.json",
};

static bool json_skip_ws(const char *buf, size_t len, size_t *pos)
{
    while (*pos < len && (buf[*pos] == ' ' || buf[*pos] == '\t' || buf[*pos] == '\r' || buf[*pos] == '\n'))
        ++(*pos);
    return *pos < len;
}

static bool json_read_string(const char *buf, size_t len, size_t *pos, char *out, size_t out_size)
{
    if (!json_skip_ws(buf, len, pos) || buf[*pos] != '"') return false;
    ++(*pos);
    size_t n = 0u;
    while (*pos < len) {
        char ch = buf[(*pos)++];
        if (ch == '"') {
            if (out != NULL && out_size > 0u) out[n] = '\0';
            return true;
        }
        if (ch == '\\') {
            if (*pos >= len) return false;
            ch = buf[(*pos)++];
            switch (ch) {
            case '"': case '\\': case '/': break;
            case 'b': ch = '\b'; break;
            case 'f': ch = '\f'; break;
            case 'n': ch = '\n'; break;
            case 'r': ch = '\r'; break;
            case 't': ch = '\t'; break;
            case 'u':
            {
                if (len - *pos < 4u) return false;
                char digits[5] = {0};
                for (unsigned i = 0u; i < 4u; ++i) {
                    if (!isxdigit((unsigned char)buf[*pos + i])) return false;
                    digits[i] = buf[*pos + i];
                }
                *pos += 4u;
                const unsigned long code = strtoul(digits, NULL, 16);
                ch = code != 0u && code < 0x80u ? (char)code : '?'; /* costume paths are ASCII: '?' matches none */
                break;
            }
            default: return false;
            }
        } else if ((unsigned char)ch < 0x20u) {
            return false;
        }
        if (out != NULL && n + 1u < out_size) out[n++] = ch;
    }
    return false;
}

static bool json_skip_value(const char *buf, size_t len, size_t *pos, unsigned depth)
{
    if (depth > 8u || !json_skip_ws(buf, len, pos)) return false;
    const char ch = buf[*pos];
    if (ch == '"') return json_read_string(buf, len, pos, NULL, 0u);
    if (ch == '{' || ch == '[') {
        const char close = ch == '{' ? '}' : ']';
        ++(*pos);
        if (!json_skip_ws(buf, len, pos)) return false;
        if (buf[*pos] == close) { ++(*pos); return true; }
        for (;;) {
            if (ch == '{') {
                if (!json_read_string(buf, len, pos, NULL, 0u)) return false;
                if (!json_skip_ws(buf, len, pos) || buf[*pos] != ':') return false;
                ++(*pos);
            }
            if (!json_skip_value(buf, len, pos, depth + 1u)) return false;
            if (!json_skip_ws(buf, len, pos)) return false;
            if (buf[*pos] == close) { ++(*pos); return true; }
            if (buf[*pos] != ',') return false;
            ++(*pos);
        }
    }
    if (ch == 't') {
        if (len - *pos < 4u || memcmp(buf + *pos, "true", 4u) != 0) return false;
        *pos += 4u;
        return true;
    }
    if (ch == 'f') {
        if (len - *pos < 5u || memcmp(buf + *pos, "false", 5u) != 0) return false;
        *pos += 5u;
        return true;
    }
    if (ch == 'n') {
        if (len - *pos < 4u || memcmp(buf + *pos, "null", 4u) != 0) return false;
        *pos += 4u;
        return true;
    }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
        if (buf[*pos] == '-') {
            ++(*pos);
            if (*pos >= len) return false;
        }
        if (buf[*pos] == '0') {
            ++(*pos);
        } else if (buf[*pos] >= '1' && buf[*pos] <= '9') {
            while (*pos < len && buf[*pos] >= '0' && buf[*pos] <= '9') ++(*pos);
        } else {
            return false;
        }
        if (*pos < len && buf[*pos] == '.') {
            ++(*pos);
            if (*pos >= len || buf[*pos] < '0' || buf[*pos] > '9') return false;
            while (*pos < len && buf[*pos] >= '0' && buf[*pos] <= '9') ++(*pos);
        }
        if (*pos < len && (buf[*pos] == 'e' || buf[*pos] == 'E')) {
            ++(*pos);
            if (*pos < len && (buf[*pos] == '+' || buf[*pos] == '-')) ++(*pos);
            if (*pos >= len || buf[*pos] < '0' || buf[*pos] > '9') return false;
            while (*pos < len && buf[*pos] >= '0' && buf[*pos] <= '9') ++(*pos);
        }
        return true;
    }
    return false;
}

static bool rel_path_equals_ci(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0') {
        char ca = *a == '\\' ? '/' : (char)tolower((unsigned char)*a);
        char cb = *b == '\\' ? '/' : (char)tolower((unsigned char)*b);
        if (ca != cb) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

typedef void (*StemVisitor)(void *context, const char *stem, const char *rel);

/* Calls visit for each `"stems"` entry. False if the JSON document is not valid as a
   whole; the caller must then drop what was visited. Sets *out_of_memory, unless NULL,
   if that is why. */
static bool visit_stems(const char *manifest_path, StemVisitor visit, void *context, bool *out_of_memory)
{
    enum { MAX_MANIFEST_BYTES = 65536 };
    FILE *f = fopen(manifest_path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    const long end = ftell(f);
    if (end <= 0 || end > MAX_MANIFEST_BYTES || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    char *buf = malloc((size_t)end + 1u);
    if (buf == NULL) {
        fclose(f);
        if (out_of_memory != NULL) *out_of_memory = true;
        return false;
    }
    const size_t n = fread(buf, 1u, (size_t)end, f);
    fclose(f);
    if (n != (size_t)end) { free(buf); return false; }
    buf[n] = '\0';

    size_t pos = 0u;
    bool valid = false;
    if (json_skip_ws(buf, n, &pos) && buf[pos] == '{') {
        ++pos;
        if (json_skip_ws(buf, n, &pos)) {
            if (buf[pos] == '}') {
                ++pos;
                valid = true;
            } else {
                for (;;) {
                    char key[64];
                    if (!json_read_string(buf, n, &pos, key, sizeof key)) break;
                    if (!json_skip_ws(buf, n, &pos) || buf[pos] != ':') break;
                    ++pos;
                    if (strcmp(key, "stems") == 0) {
                        if (!json_skip_ws(buf, n, &pos) || buf[pos] != '{') break;
                        ++pos;
                        if (!json_skip_ws(buf, n, &pos)) break;
                        if (buf[pos] == '}') {
                            ++pos;
                        } else {
                            bool stems_ok = false;
                            for (;;) {
                                char stem[32], rel[sizeof(RecompCostumeClaim)];
                                if (!json_read_string(buf, n, &pos, stem, sizeof stem)) break;
                                if (!json_skip_ws(buf, n, &pos) || buf[pos] != ':') break;
                                ++pos;
                                if (!json_read_string(buf, n, &pos, rel, sizeof rel)) break;
                                if (stem[0] != '\0') visit(context, stem, rel);
                                if (!json_skip_ws(buf, n, &pos)) break;
                                if (buf[pos] == '}') {
                                    ++pos;
                                    stems_ok = true;
                                    break;
                                }
                                if (buf[pos] != ',') break;
                                ++pos;
                            }
                            if (!stems_ok) break;
                        }
                    } else if (!json_skip_value(buf, n, &pos, 0u)) {
                        break;
                    }
                    if (!json_skip_ws(buf, n, &pos)) break;
                    if (buf[pos] == '}') {
                        ++pos;
                        valid = true;
                        break;
                    }
                    if (buf[pos] != ',') break;
                    ++pos;
                }
            }
        }
    }
    if (valid && json_skip_ws(buf, n, &pos)) valid = false;
    free(buf);
    return valid;
}

typedef struct FindClaim { const char *target_rel; bool found; char stem[32]; } FindClaim;

static void find_claim(void *context, const char *stem, const char *rel)
{
    FindClaim *find = context;
    if (find->found || !rel_path_equals_ci(rel, find->target_rel)) return;
    snprintf(find->stem, sizeof find->stem, "%s", stem);
    find->found = true;
}

bool recomp_costume_manifest_claims(const char *manifest_path, const char *target_rel,
    char *orig_out, size_t orig_size)
{
    FindClaim find = {target_rel, false, ""};
    if (!visit_stems(manifest_path, find_claim, &find, NULL) || !find.found) return false;
    if (orig_out != NULL && orig_size > 0u) snprintf(orig_out, orig_size, "%s", find.stem);
    return true;
}

static void add_claim(void *context, const char *stem, const char *rel)
{
    (void)stem;
    RecompCostumeClaims *claims = context;
    if (claims->failed) return;
    if (claims->count == claims->capacity) {
        const size_t capacity = claims->capacity != 0u ? claims->capacity * 2u : 64u;
        RecompCostumeClaim *grown = realloc(claims->rels, capacity * sizeof *grown);
        if (grown == NULL) { claims->failed = true; return; }
        claims->rels = grown;
        claims->capacity = capacity;
    }
    char *out = claims->rels[claims->count++];
    size_t i = 0u;
    for (; rel[i] != '\0'; ++i) out[i] = rel[i] == '\\' ? '/' : (char)tolower((unsigned char)rel[i]);
    out[i] = '\0';
}

static int compare_claims(const void *a, const void *b)
{
    return strcmp(a, b);
}

bool recomp_costume_claims_load(const char *costumes_dir, RecompCostumeClaims *claims)
{
    memset(claims, 0, sizeof *claims);
    for (unsigned i = 0u; i < RECOMP_COSTUME_MANIFEST_COUNT; ++i) {
        char path[1024];
        const int length = snprintf(path, sizeof path, "%s/%s", costumes_dir, recomp_costume_manifests[i]);
        if (length < 0 || (size_t)length >= sizeof path) continue;
        const size_t before = claims->count;
        if (!visit_stems(path, add_claim, claims, &claims->failed)) claims->count = before;
    }
    if (claims->count > 1u) qsort(claims->rels, claims->count, sizeof *claims->rels, compare_claims);
    return !claims->failed;
}

bool recomp_costume_claims_has(const RecompCostumeClaims *claims, const char *rel)
{
    return claims->count != 0u &&
        bsearch(rel, claims->rels, claims->count, sizeof *claims->rels, compare_claims) != NULL;
}

void recomp_costume_claims_free(RecompCostumeClaims *claims)
{
    free(claims->rels);
    memset(claims, 0, sizeof *claims);
}
