/* suit_recipe tests on synthetic archives (no game data): a copied piece and
   a CPU-skinned record with a transform, a weld (normal included) and trimming, read from a
   folder, from an XDVDFS image and through a pack. */
#include "suit_recipe.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#define make_dir(p) _mkdir(p)
#else
#include <pthread.h>
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0755)
#endif

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

typedef struct Buf { unsigned char *p; size_t n, cap; } Buf;
static void put(Buf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) { b->cap = (b->n + n) * 2 + 64; b->p = realloc(b->p, b->cap); }
    memcpy(b->p + b->n, d, n); b->n += n;
}
static void u32(Buf *b, unsigned v) { put(b, &v, 4); }
static void f32(Buf *b, float v) { put(b, &v, 4); }
static void loc(Buf *b, unsigned arc, unsigned entry, unsigned off) { unsigned char a[4] = {(unsigned char)arc}; put(b, a, 4); u32(b, entry); u32(b, off); }
static void identity(Buf *b) { for (int i = 0; i < 16; ++i) f32(b, (i % 5) == 0 ? 1.0f : 0.0f); }

/* entry 0: a copied piece (2 vertices, stride 12) and its 3 indices;
   entry 1: a type-0 record (3 vertices: pos, normal, uv) and its indices. */
static Buf archive_bytes(int which)
{
    Buf e = {0};
    if (which == 0) {
        const float v[6] = {1, 2, 3, 4, 5, 6};
        put(&e, v, sizeof v);
        const unsigned short ix[3] = {0, 1, 0};
        put(&e, ix, sizeof ix);
    } else {
        for (int i = 0; i < 3; ++i) {
            const float row[8] = {(float)i, 0, 0, 0, 0, 2, 0.5f, 0.25f};
            put(&e, row, sizeof row);
        }
        const unsigned short ix[3] = {2, 0, 2};
        put(&e, ix, sizeof ix);
    }
    Buf a = {0};
    put(&a, "AFS\0", 4); u32(&a, 1); u32(&a, 16); u32(&a, (unsigned)e.n);
    put(&a, e.p, e.n);
    free(e.p);
    return a;
}

static Buf recipe(void)
{
    Buf r = {0};
    put(&r, "DXR1", 4); u32(&r, 1);
    u32(&r, 4); put(&r, "HEAD", 4);                 /* header bytes are copied through */
    u32(&r, 0);                                     /* textures */
    u32(&r, 2);                                     /* parts */
    /* part 0: copied, XYZ only */
    u32(&r, 12); u32(&r, 0x002); u32(&r, 4); u32(&r, 2); u32(&r, (unsigned)-1); u32(&r, 2); u32(&r, 1);
    u32(&r, 1); identity(&r);
    u32(&r, 0); for (int i = 0; i < 17; ++i) f32(&r, 0); u32(&r, 0); u32(&r, 0); u32(&r, 0);
    u32(&r, 0);                                     /* weights */
    loc(&r, 0, 0, 24); u32(&r, 6);                  /* indices */
    unsigned char k1[4] = {1}; put(&r, k1, 4); loc(&r, 0, 0, 0); u32(&r, 24); u32(&r, 12); u32(&r, 0x002); u32(&r, 0);
    /* part 1: record, moved +10 in x, vertex 0 welded onto copied vertex 1, trimmed to {0, 2} */
    u32(&r, 32); u32(&r, 0x112); u32(&r, 4); u32(&r, 2); u32(&r, (unsigned)-1); u32(&r, 2); u32(&r, 1);
    u32(&r, 0); identity(&r);
    u32(&r, 0); for (int i = 0; i < 17; ++i) f32(&r, 0); u32(&r, 0); u32(&r, 0); u32(&r, 0);
    u32(&r, 0);
    loc(&r, 1, 0, 96); u32(&r, 6);
    unsigned char k2[4] = {2}; put(&r, k2, 4); loc(&r, 1, 0, 0); u32(&r, 0); u32(&r, 3); u32(&r, 1);
    for (int i = 0; i < 16; ++i) f32(&r, (i % 5) == 0 ? 1.0f : (i == 12 ? 10.0f : 0.0f));
    u32(&r, 32); u32(&r, 0x112); u32(&r, 1);
    u32(&r, 0x80000000u); loc(&r, 0, 0, 0); identity(&r); /* weld: vertex 0 -> (1,2,3), normal (4,5,6) */
    u32(&r, 2); u32(&r, 0); u32(&r, 2);              /* own */
    return r;
}

static void write_file(const char *path, const Buf *b)
{
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(b->p, 1, b->n, f); fclose(f); }
}

static void check_image(const unsigned char *img, size_t n)
{
    CHECK(n > 8 && memcmp(img, "HEAD", 4) == 0);
    /* part 0 header, binds, material, state, vertices, indices */
    size_t at = 4 + 32 + 68 + 72 + 12;
    const float *v0 = (const float *)(img + at);
    CHECK(v0[0] == 1.0f && v0[5] == 6.0f);
    at += 24 + 6;
    unsigned h[8]; memcpy(h, img + at, 32);
    CHECK(h[0] == 32 && h[3] == 2 && h[4] == 3);
    at += 32 + 68 + 72 + 12;
    float p[8]; memcpy(p, img + at, 32);
    CHECK(p[0] == 1.0f && p[1] == 2.0f && p[2] == 3.0f);       /* welded */
    CHECK(fabsf(p[3] * p[3] + p[4] * p[4] + p[5] * p[5] - 1.0f) < 1e-5f && fabsf(p[4] / p[3] - 1.25f) < 1e-5f);  /* parent normal, normalized */
    CHECK(p[6] == 0.5f);                                         /* uv kept */
    memcpy(p, img + at + 32, 32);
    CHECK(p[0] == 12.0f && fabsf(p[5] - 1.0f) < 1e-6f);          /* vertex 2 moved +10, own normal normalized */
    unsigned short ix[3]; memcpy(ix, img + at + 64, 6);
    CHECK(ix[0] == 1 && ix[1] == 0 && ix[2] == 1);               /* remapped to the trimmed vertices */
}

static void build_and_check(const char *disc_path, const Buf *r)
{
    RecompSuitDisc *disc = recomp_suit_disc_open(disc_path);
    CHECK(disc != NULL);
    if (!disc) return;
    unsigned char *img = NULL; size_t n = 0;
    CHECK(recomp_suit_recipe_build(r->p, r->n, disc, &img, &n));
    if (img) check_image(img, n);
    free(img);
    unsigned char bad[16] = "DXR1";
    CHECK(!recomp_suit_recipe_build(bad, sizeof bad, disc, &img, &n));
    recomp_suit_disc_close(disc);
}

/* The game and the costume pictures build suits at the same time, each with
   its own disc handle. */
static void build_often(const char *disc_path, const Buf *r)
{
    for (int i = 0; i < 300; ++i) build_and_check(disc_path, r);
}

static const Buf *side_recipe;
#ifdef _WIN32
static DWORD WINAPI build_beside(void *path) { build_often(path, side_recipe); return 0; }
#else
static void *build_beside(void *path) { build_often(path, side_recipe); return NULL; }
#endif

static void check_two_threads(const char *disc_path, const Buf *r)
{
    side_recipe = r;
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, build_beside, (void *)disc_path, 0, NULL);
    CHECK(thread != NULL);
    build_often(disc_path, r);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
#else
    pthread_t thread;
    const int started = pthread_create(&thread, NULL, build_beside, (void *)disc_path);
    CHECK(started == 0);
    build_often(disc_path, r);
    if (started == 0) pthread_join(thread, NULL);
#endif
}

/* One XYZ part of 2 vertices copied from hdd entry 0 with `stride`, under
   `mirrors` mirror steps. */
static Buf one_part(unsigned stride, unsigned mirrors)
{
    Buf r = {0};
    put(&r, "DXR1", 4); u32(&r, 1); u32(&r, 4); put(&r, "HEAD", 4); u32(&r, 0); u32(&r, 1);
    u32(&r, 12); u32(&r, 0x002); u32(&r, 4); u32(&r, 2); u32(&r, (unsigned)-1); u32(&r, 2); u32(&r, 1);
    u32(&r, 1); identity(&r);
    u32(&r, 0); for (int i = 0; i < 17; ++i) f32(&r, 0); u32(&r, 0); u32(&r, 0); u32(&r, 0);
    u32(&r, 0);
    loc(&r, 0, 0, 24); u32(&r, 6);
    for (unsigned i = 0; i < mirrors; ++i) { unsigned char k3[4] = {3}; put(&r, k3, 4); identity(&r); }
    unsigned char k1[4] = {1}; put(&r, k1, 4); loc(&r, 0, 0, 0); u32(&r, 2 * stride); u32(&r, stride); u32(&r, 0x002); u32(&r, 0);
    return r;
}

static void check_rejected(const char *disc_path)
{
    RecompSuitDisc *disc = recomp_suit_disc_open(disc_path);
    CHECK(disc != NULL);
    if (!disc) return;
    unsigned char *img = NULL; size_t n = 0;
    Buf ok = one_part(12, 2), narrow = one_part(4, 0), deep = one_part(12, 100000);
    CHECK(recomp_suit_recipe_build(ok.p, ok.n, disc, &img, &n));
    free(img); img = NULL;
    CHECK(!recomp_suit_recipe_build(narrow.p, narrow.n, disc, &img, &n));   /* rows narrower than XYZ */
    CHECK(!recomp_suit_recipe_build(deep.p, deep.n, disc, &img, &n));       /* nesting past the limit */
    free(ok.p); free(narrow.p); free(deep.p);

    /* CPU-skinned record with FVF 0x218 (2 blend weights, normal at byte 20,
       TEX2 -> stride 48): both own normal and welded normal land at byte 20. */
    Buf rec = {0};
    put(&rec, "DXR1", 4); u32(&rec, 1); u32(&rec, 4); put(&rec, "HEAD", 4); u32(&rec, 0); u32(&rec, 1);
    u32(&rec, 48); u32(&rec, 0x218); u32(&rec, 4); u32(&rec, 2); u32(&rec, (unsigned)-1); u32(&rec, 2); u32(&rec, 1);
    u32(&rec, 0); identity(&rec);
    u32(&rec, 0); for (int i = 0; i < 17; ++i) f32(&rec, 0); u32(&rec, 0); u32(&rec, 0); u32(&rec, 0);
    u32(&rec, 0);
    loc(&rec, 1, 0, 96); u32(&rec, 6);
    unsigned char k2[4] = {2}; put(&rec, k2, 4); loc(&rec, 1, 0, 0); u32(&rec, 0); u32(&rec, 3); u32(&rec, 0);
    identity(&rec);
    u32(&rec, 48); u32(&rec, 0x218); u32(&rec, 1);
    u32(&rec, 0x80000000u); loc(&rec, 0, 0, 0); identity(&rec);
    u32(&rec, 2); u32(&rec, 0); u32(&rec, 2);
    CHECK(recomp_suit_recipe_build(rec.p, rec.n, disc, &img, &n));
    if (img) {
        const size_t at = 4 + 32 + 68 + 72 + 12;
        float v0[12], v1[12];
        memcpy(v0, img + at, 48);
        memcpy(v1, img + at + 48, 48);
        /* v0 welded normal at floats[5..7] (byte 20), uv0 at floats[8..9] (byte 32) */
        CHECK(fabsf(v0[5] * v0[5] + v0[6] * v0[6] + v0[7] * v0[7] - 1.0f) < 1e-5f && fabsf(v0[6] / v0[5] - 1.25f) < 1e-5f);
        CHECK(v0[8] == 0.5f);
        /* v1 own normal at floats[5..7] (byte 20): (0, 0, 1) */
        CHECK(fabsf(v1[7] - 1.0f) < 1e-6f);
        free(img); img = NULL;
    }
    free(rec.p);
    recomp_suit_disc_close(disc);
}

static void check_soft_capture_residual(const char *disc_path)
{
    RecompSuitDisc *disc = recomp_suit_disc_open(disc_path);
    CHECK(disc != NULL);
    if (!disc) return;
    /* Three single-part recipes reading the same type-0 record (v1=(1,0,0)):
       0: soft part with near-identity residual A -> A ignored, v1 stays (1,0,0).
       1: soft part with large placement A (t=(0,0.07,0.12)) -> A applied.
       2: rigid part with the same near-identity A -> A applied. */
    const unsigned flags[3] = {0x16u, 0x16u, 0x12u};
    const float mats[3][16] = {
        {0.995f,0.006f,-0.01f,0, 0,0.995f,0.006f,0, 0,-0.01f,1.002f,0, 0,0,-0.0005f,1},
        {1,0,0,0,                0,1,0,0,           0,0,1,0,           0,0.07f,0.12f,1},
        {0.995f,0.006f,-0.01f,0, 0,0.995f,0.006f,0, 0,-0.01f,1.002f,0, 0,0,-0.0005f,1},
    };
    const float expect_x[3] = {1.0f, 1.0f, 0.995f};
    const float expect_y[3] = {0.0f, 0.07f, 0.006f};
    const float expect_z[3] = {0.0f, 0.12f, -0.0105f};
    for (int k = 0; k < 3; ++k) {
        Buf rec = {0};
        put(&rec, "DXR1", 4); u32(&rec, 1); u32(&rec, 4); put(&rec, "HEAD", 4); u32(&rec, 0); u32(&rec, 1);
        u32(&rec, 32); u32(&rec, 0x112); u32(&rec, 4); u32(&rec, 2); u32(&rec, (unsigned)-1); u32(&rec, flags[k]); u32(&rec, 1);
        u32(&rec, 0); identity(&rec);
        u32(&rec, 0); for (int i = 0; i < 17; ++i) f32(&rec, 0); u32(&rec, 0); u32(&rec, 0); u32(&rec, 0);
        if (flags[k] & 4u) {
            for (int i = 0; i < 16; ++i) f32(&rec, 0.0f);
            for (int i = 0; i < 2; ++i) f32(&rec, 0.5f);
        }
        u32(&rec, 0);
        loc(&rec, 1, 0, 96); u32(&rec, 6);
        unsigned char k2[4] = {2}; put(&rec, k2, 4); loc(&rec, 1, 0, 0); u32(&rec, 0); u32(&rec, 3); u32(&rec, 1);
        put(&rec, mats[k], sizeof mats[k]);
        u32(&rec, 32); u32(&rec, 0x112); u32(&rec, 0);
        u32(&rec, 2); u32(&rec, 0); u32(&rec, 1);
        unsigned char *img = NULL; size_t n = 0;
        CHECK(recomp_suit_recipe_build(rec.p, rec.n, disc, &img, &n));
        if (img) {
            const size_t soft_bytes = (flags[k] & 4u) ? (64u + 2u * 4u) : 0u;
            const size_t at = 4 + 32 + 68 + 72 + 12 + soft_bytes + 32;
            float v1[8]; memcpy(v1, img + at, sizeof v1);
            CHECK(fabsf(v1[0] - expect_x[k]) < 1e-5f);
            CHECK(fabsf(v1[1] - expect_y[k]) < 1e-5f);
            CHECK(fabsf(v1[2] - expect_z[k]) < 1e-5f);
            free(img);
        }
        free(rec.p);
    }
    recomp_suit_disc_close(disc);
}

int main(void)
{
    const char *dir = "suit_recipe_test_disc";
    make_dir(dir);
    Buf hdd = archive_bytes(0), dvd = archive_bytes(1), r = recipe();
    write_file("suit_recipe_test_disc/datahdd.afs", &hdd);
    write_file("suit_recipe_test_disc/datadvd.afs", &dvd);
    build_and_check(dir, &r);
    check_rejected(dir);
    check_two_threads(dir, &r);
    const unsigned accessory = 2, later = 3; /* an accessory's recipe builds alike; an unknown version does not */
    memcpy(r.p + 4, &accessory, 4);
    build_and_check(dir, &r);
    memcpy(r.p + 4, &later, 4);
    RecompSuitDisc *disc = recomp_suit_disc_open(dir);
    CHECK(disc != NULL);
    unsigned char *none_built = NULL; size_t none_size = 0;
    CHECK(!recomp_suit_recipe_build(r.p, r.n, disc, &none_built, &none_size));
    recomp_suit_disc_close(disc);
    const unsigned suit_version = 1;
    memcpy(r.p + 4, &suit_version, 4);
    check_soft_capture_residual(dir);

    /* The same archives in a minimal XDVDFS image: root directory at sector 33. */
    Buf iso = {0};
    const size_t sector = 2048;
    unsigned char *img = calloc(1, 40 * sector);
    memcpy(img + 32 * sector, "MICROSOFT*XBOX*MEDIA", 20);
    const unsigned root = 33, root_size = 64; memcpy(img + 32 * sector + 20, &root, 4); memcpy(img + 32 * sector + 24, &root_size, 4);
    unsigned char *d = img + 33 * sector;
    /* entry at 0: datahdd.afs, right child at dword 8; entry at 32: datadvd.afs */
    unsigned short right = 8, none = 0; unsigned s1 = 34, s2 = 36, z1 = (unsigned)hdd.n, z2 = (unsigned)dvd.n;
    memcpy(d, &none, 2); memcpy(d + 2, &right, 2); memcpy(d + 4, &s1, 4); memcpy(d + 8, &z1, 4); d[12] = 0x20; d[13] = 11; memcpy(d + 14, "DATAHDD.AFS", 11);
    memcpy(d + 32, &none, 2); memcpy(d + 34, &none, 2); memcpy(d + 36, &s2, 4); memcpy(d + 40, &z2, 4); d[44] = 0x20; d[45] = 11; memcpy(d + 46, "datadvd.afs", 11);
    memcpy(img + 34 * sector, hdd.p, hdd.n); memcpy(img + 36 * sector, dvd.p, dvd.n);
    put(&iso, img, 40 * sector); free(img);
    write_file("suit_recipe_test.iso", &iso);
    build_and_check("suit_recipe_test.iso", &r);

    /* A root directory of 0 or 4 GiB is rejected before it is allocated. */
    const unsigned bad_sizes[] = {0u, 0xFFFFFFFFu};
    for (int i = 0; i < 2; ++i) {
        memcpy(iso.p + 32 * sector + 24, &bad_sizes[i], 4);
        write_file("suit_recipe_test_bad.iso", &iso);
        CHECK(recomp_suit_disc_open("suit_recipe_test_bad.iso") == NULL);
    }

    /* A cyclic XDVDFS directory terminates cleanly instead of looping. */
    memcpy(iso.p + 32 * sector + 24, &root_size, 4);
    unsigned short back_to_root = 8;
    memcpy(iso.p + 33 * sector + 32, &back_to_root, 2); /* entry 1 left -> self */
    memcpy(iso.p + 33 * sector + 46, "other00.afs", 11);
    write_file("suit_recipe_test_bad.iso", &iso);
    CHECK(recomp_suit_disc_open("suit_recipe_test_bad.iso") == NULL);

    /* A pack holding the recipe as two chunks. */
    Buf pk = {0};
    put(&pk, "DXP1", 4); u32(&pk, 1); u32(&pk, 1); u32(&pk, 1); u32(&pk, 2); u32(&pk, 2);
    char name[16] = "kasumi"; put(&pk, name, 16); f32(&pk, 6.75f); f32(&pk, 1.75f);
    u32(&pk, 0); u32(&pk, 40); char suit[48] = "Tulip"; put(&pk, suit, 48); u32(&pk, 0); u32(&pk, 2);
    u32(&pk, 0); u32(&pk, 1);
    const unsigned half = (unsigned)(r.n / 2);
    u32(&pk, 0); u32(&pk, half); u32(&pk, half); u32(&pk, (unsigned)r.n - half);
    put(&pk, r.p, r.n);
    write_file("suit_recipe_test.pack", &pk);
    RecompSuitPack *pack = recomp_suit_pack_open("suit_recipe_test.pack");
    CHECK(pack && recomp_suit_pack_suit_count(pack) == 1 && recomp_suit_pack_girl_count(pack) == 1);
    if (pack) {
        CHECK(strcmp(recomp_suit_pack_girl(pack, 0)->name, "kasumi") == 0 && recomp_suit_pack_suit(pack, 0)->suit == 40);
        unsigned char *got = NULL; size_t n = 0;
        CHECK(recomp_suit_pack_recipe(pack, 0, &got, &n) && n == r.n && memcmp(got, r.p, n) == 0);
        free(got);
        CHECK(!recomp_suit_pack_recipe(pack, 1, &got, &n));
        CHECK(!recomp_suit_pack_refit_sources(pack, 0, NULL, NULL));
        recomp_suit_pack_close(pack);
    }

    /* Multi-girl pack expands girl-exclusive suits across every other girl in suit-ID order. */
    Buf pk2 = {0};
    put(&pk2, "DXP1", 4); u32(&pk2, 1); u32(&pk2, 2); u32(&pk2, 4); u32(&pk2, 1); u32(&pk2, 4);
    char g0[16] = "kasumi", g1[16] = "christie";
    put(&pk2, g0, 16); f32(&pk2, 6.75f); f32(&pk2, 1.75f);
    put(&pk2, g1, 16); f32(&pk2, 7.0f);  f32(&pk2, 2.0f);
    char s40[48] = "Tulip", s47[48] = "Gentian", s299[48] = "Diamond";
    u32(&pk2, 0); u32(&pk2, 40);  put(&pk2, s40, 48);  u32(&pk2, 0); u32(&pk2, 1);
    u32(&pk2, 0); u32(&pk2, 47);  put(&pk2, s47, 48);  u32(&pk2, 1); u32(&pk2, 1);
    u32(&pk2, 1); u32(&pk2, 40);  put(&pk2, s40, 48);  u32(&pk2, 2); u32(&pk2, 1);
    u32(&pk2, 1); u32(&pk2, 299); put(&pk2, s299, 48); u32(&pk2, 3); u32(&pk2, 1);
    u32(&pk2, 0); u32(&pk2, 0); u32(&pk2, 0); u32(&pk2, 0);
    u32(&pk2, 0); u32(&pk2, (unsigned)r.n);
    put(&pk2, r.p, r.n);
    write_file("suit_recipe_test_excl.pack", &pk2);
    RecompSuitPack *pack2 = recomp_suit_pack_open("suit_recipe_test_excl.pack");
    CHECK(pack2 && recomp_suit_pack_suit_count(pack2) == 6u);
    if (pack2 && recomp_suit_pack_suit_count(pack2) == 6u) {
        /* Kasumi: 40 (native), 47 (native), 299 (refit from Christie);
           Christie: 40 (native), 47 (refit from Kasumi), 299 (native). */
        CHECK(recomp_suit_pack_suit(pack2, 0)->girl == 0u && recomp_suit_pack_suit(pack2, 0)->suit == 40u);
        CHECK(recomp_suit_pack_suit(pack2, 1)->girl == 0u && recomp_suit_pack_suit(pack2, 1)->suit == 47u);
        CHECK(recomp_suit_pack_suit(pack2, 2)->girl == 0u && recomp_suit_pack_suit(pack2, 2)->suit == 299u);
        CHECK(recomp_suit_pack_suit(pack2, 3)->girl == 1u && recomp_suit_pack_suit(pack2, 3)->suit == 40u);
        CHECK(recomp_suit_pack_suit(pack2, 4)->girl == 1u && recomp_suit_pack_suit(pack2, 4)->suit == 47u);
        CHECK(recomp_suit_pack_suit(pack2, 5)->girl == 1u && recomp_suit_pack_suit(pack2, 5)->suit == 299u);
        uint32_t bsrc = 99u, ssrc = 99u;
        CHECK(!recomp_suit_pack_refit_sources(pack2, 0u, &bsrc, &ssrc));
        CHECK(!recomp_suit_pack_refit_sources(pack2, 1u, &bsrc, &ssrc));
        CHECK(recomp_suit_pack_refit_sources(pack2, 2u, &bsrc, &ssrc) && bsrc == 0u && ssrc == 5u);
        CHECK(recomp_suit_pack_refit_sources(pack2, 4u, &bsrc, &ssrc) && bsrc == 3u && ssrc == 1u);
        unsigned char *got = NULL; size_t n = 0;
        CHECK(!recomp_suit_pack_recipe(pack2, 2u, &got, &n));
        CHECK(recomp_suit_pack_recipe(pack2, 5u, &got, &n) && n == r.n);
        free(got);
        recomp_suit_pack_close(pack2);
    }
    free(pk2.p);

    /* A version 2 pack (DOAX2) holds finished images: appended, its suits and girls
       follow the first pack's, and both single-girl and shared-shape partial exclusives
       expand to every native girl with properly offset refit sources across pack->more. */
    {
        Buf pk3 = {0};
        char g0[16] = "kasumi", g1[16] = "ayane", g2[16] = "tina";
        char s1000[48] = "DOAX2 Common", s1001[48] = "DOAX2 Shape0 Excl", s1002[48] = "DOAX2 Tina Excl";
        /* 3 girls, 6 raw suits:
           kasumi (0): 1000 (native), 1001 (native shape-0 excl)
           ayane  (1): 1000 (native), 1001 (native shape-0 excl)
           tina   (2): 1000 (native), 1002 (native shape-3 excl)
           After synthesis: 9 suits (3 per girl):
           0: g0 1000 native, 1: g0 1001 native, 2: g0 1002 refit(body=0, suit=8)
           3: g1 1000 native, 4: g1 1001 native, 5: g1 1002 refit(body=3, suit=8)
           6: g2 1000 native, 7: g2 1001 refit(body=6, suit=1), 8: g2 1002 native */
        put(&pk3, "DXP1", 4); u32(&pk3, 2); u32(&pk3, 3); u32(&pk3, 6); u32(&pk3, 2); u32(&pk3, 12);
        put(&pk3, g0, 16); f32(&pk3, 6.75f); f32(&pk3, 1.75f);
        put(&pk3, g1, 16); f32(&pk3, 6.75f); f32(&pk3, 1.75f);
        put(&pk3, g2, 16); f32(&pk3, 7.5f);  f32(&pk3, 1.5f);
        u32(&pk3, 0); u32(&pk3, 1000); put(&pk3, s1000, 48); u32(&pk3, 0);  u32(&pk3, 2);
        u32(&pk3, 0); u32(&pk3, 1001); put(&pk3, s1001, 48); u32(&pk3, 2);  u32(&pk3, 2);
        u32(&pk3, 1); u32(&pk3, 1000); put(&pk3, s1000, 48); u32(&pk3, 4);  u32(&pk3, 2);
        u32(&pk3, 1); u32(&pk3, 1001); put(&pk3, s1001, 48); u32(&pk3, 6);  u32(&pk3, 2);
        u32(&pk3, 2); u32(&pk3, 1000); put(&pk3, s1000, 48); u32(&pk3, 8);  u32(&pk3, 2);
        u32(&pk3, 2); u32(&pk3, 1002); put(&pk3, s1002, 48); u32(&pk3, 10); u32(&pk3, 2);
        for (int i = 0; i < 6; ++i) { u32(&pk3, 1); u32(&pk3, 0); }
        u32(&pk3, 0); u32(&pk3, 4); u32(&pk3, 4); u32(&pk3, 4);
        put(&pk3, "TAILDXC1", 8);
        write_file("suit_recipe_test3.pack", &pk3);
        free(pk3.p);

        RecompSuitPack *first = recomp_suit_pack_open("suit_recipe_test.pack");
        CHECK(first && !recomp_suit_pack_append(first, "suit_recipe_test_missing.pack"));
        const uint32_t suits = recomp_suit_pack_suit_count(first), girls = recomp_suit_pack_girl_count(first);
        CHECK(recomp_suit_pack_append(first, "suit_recipe_test3.pack"));
        CHECK(!recomp_suit_pack_append(first, "suit_recipe_test3.pack"));
        CHECK(recomp_suit_pack_suit_count(first) == suits + 9u && recomp_suit_pack_girl_count(first) == girls + 3u);
        const RecompSuitPackSuit *added = recomp_suit_pack_suit(first, suits);
        CHECK(added && added->suit == 1000u && strcmp(added->name, "DOAX2 Common") == 0);
        CHECK(added && strcmp(recomp_suit_pack_girl(first, added->girl)->name, "kasumi") == 0);
        CHECK(!recomp_suit_pack_suit(first, suits + 9u) && !recomp_suit_pack_girl(first, girls + 3u));
        uint8_t *image = NULL; size_t image_size = 0;
        CHECK(recomp_suit_pack_recipe(first, suits, &image, &image_size) && image_size == 8u &&
            memcmp(image, "DXC1TAIL", 8) == 0);
        free(image);
        CHECK(!recomp_suit_pack_recipe(first, suits + 9u, &image, &image_size));
        CHECK(!recomp_suit_pack_refit_sources(first, suits, NULL, NULL));
        /* Kasumi gets Tina's 1002 via refit; Tina gets shape-0's 1001 via refit. */
        uint32_t bsrc = 0u, ssrc = 0u;
        CHECK(recomp_suit_pack_suit(first, suits + 2u)->suit == 1002u);
        CHECK(recomp_suit_pack_refit_sources(first, suits + 2u, &bsrc, &ssrc) &&
            bsrc == suits + 0u && ssrc == suits + 8u);
        CHECK(!recomp_suit_pack_recipe(first, suits + 2u, &image, &image_size));
        CHECK(recomp_suit_pack_suit(first, suits + 7u)->suit == 1001u);
        CHECK(strcmp(recomp_suit_pack_girl(first, recomp_suit_pack_suit(first, suits + 7u)->girl)->name, "tina") == 0);
        CHECK(recomp_suit_pack_refit_sources(first, suits + 7u, &bsrc, &ssrc) &&
            bsrc == suits + 6u && ssrc == suits + 1u);
        recomp_suit_pack_close(first);
    }
    CHECK(recomp_suit_origin(999u) == -1 && recomp_suit_origin(1000u) == RECOMP_SUIT_ORIGIN_DOAX2);
    CHECK(recomp_suit_origin(1999u) == RECOMP_SUIT_ORIGIN_DOAX2 && recomp_suit_origin(2000u) == -1);
    CHECK(strcmp(recomp_suit_origin_name(RECOMP_SUIT_ORIGIN_DOAX2), "DOAX2") == 0);

    /* DOAXBV suit ID -> original character boundaries (never guessed outside 1..328). */
    CHECK(recomp_suit_origin(0u) == -1 && recomp_suit_origin(329u) == -1);
    CHECK(recomp_suit_origin_name(-1) == NULL && recomp_suit_origin_name(RECOMP_SUIT_ORIGIN_COUNT) == NULL);
    CHECK(recomp_suit_origin(1u) == 3 && strcmp(recomp_suit_origin_name(3), "Tina") == 0);
    CHECK(recomp_suit_origin(39u) == 3);
    CHECK(recomp_suit_origin(40u) == 0 && strcmp(recomp_suit_origin_name(0), "Kasumi") == 0);
    CHECK(recomp_suit_origin(80u) == 0);
    CHECK(recomp_suit_origin(81u) == 4 && strcmp(recomp_suit_origin_name(4), "Helena") == 0);
    CHECK(recomp_suit_origin(115u) == 4);
    CHECK(recomp_suit_origin(116u) == 5 && strcmp(recomp_suit_origin_name(5), "Lei Fang") == 0);
    CHECK(recomp_suit_origin(157u) == 5);
    CHECK(recomp_suit_origin(158u) == 1 && strcmp(recomp_suit_origin_name(1), "Ayane") == 0);
    CHECK(recomp_suit_origin(193u) == 1);
    CHECK(recomp_suit_origin(194u) == 2 && strcmp(recomp_suit_origin_name(2), "Hitomi") == 0);
    CHECK(recomp_suit_origin(245u) == 2 && recomp_suit_origin(246u) == 2 && recomp_suit_origin(247u) == 2);
    CHECK(recomp_suit_origin(248u) == 7 && strcmp(recomp_suit_origin_name(7), "Lisa") == 0);
    CHECK(recomp_suit_origin(291u) == 7);
    CHECK(recomp_suit_origin(292u) == 6 && strcmp(recomp_suit_origin_name(6), "Christie") == 0);
    CHECK(recomp_suit_origin(328u) == 6);

    free(hdd.p); free(dvd.p); free(r.p); free(iso.p); free(pk.p);
    if (failures) return 1;
    printf("suit recipe: ok\n");
    return 0;
}
