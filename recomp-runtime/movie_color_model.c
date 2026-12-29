/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "movie_color_model.h"

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define MOVIE_COLOR_SSE2 1
#endif

/* Sofdec's luma curve (DOA2.xbe 0x325a20): it darkens, so mid grey 128 shows as 80. */
static int sofdec_luma(int i)
{
    if (i < 16) return 3 * (i / 2) + (i & 1);
    if (i < 176) return 24 + (i - 16) / 2;
    if (i < 192) return 104 + (i - 176);
    return 120 + 2 * (i - 192);
}

/* Its chroma curve: within 24 of neutral a third of the offset is kept, so near-grey stays grey. */
static int sofdec_chroma(int i)
{
    if (i < 104) return i * 120 / 104;
    if (i > 152) return 136 + (i - 152) * 119 / 103;
    return i >= 128 ? 128 + (i - 128) / 3 : 128 - (128 - i) / 3;
}

void recomp_movie_color_sofdec_table(int16_t table[RECOMP_MOVIE_COLOR_TABLE_ENTRIES])
{
    /* Sofdec's RGB-to-YUV matrix, inverted by cofactors in 1/64 steps as 0x325d00 does. */
    static const double m[9] = {
        77 / 256.0, 150 / 256.0, 29 / 256.0, -44 / 256.0, -87 / 256.0, 131 / 256.0,
        131 / 256.0, -110 / 256.0, -21 / 256.0};
    const double r = 1.0 / ((m[7] * m[3] * m[2] + m[6] * m[5] * m[1] + m[8] * m[4] * m[0]) -
        (m[6] * m[4] * m[2] + m[8] * m[3] * m[1] + m[7] * m[5] * m[0]));
    const double inverse[9] = {
        (m[8] * m[4] - m[7] * m[5]) * r * 64.0, (m[8] * m[1] - m[7] * m[2]) * r * -64.0,
        (m[5] * m[1] - m[4] * m[2]) * r * 64.0, (m[8] * m[3] - m[6] * m[5]) * r * -64.0,
        (m[8] * m[0] - m[6] * m[2]) * r * 64.0, (m[5] * m[0] - m[3] * m[2]) * r * -64.0,
        (m[7] * m[3] - m[6] * m[4]) * r * 64.0, (m[7] * m[0] - m[6] * m[1]) * r * -64.0,
        (m[4] * m[0] - m[3] * m[1]) * r * 64.0};
    for (int i = 0; i < 256; ++i) {
        const double in[3] = {sofdec_luma(i), sofdec_chroma(i) - 128, sofdec_chroma(i) - 128};
        for (int plane = 0; plane < 3; ++plane) {
            int16_t *entry = table + plane * 1024 + i * 4;
            /* B, G, R, A; the luma entry carries the opaque alpha. Sofdec adds 0.5 (0x46c038)
               before _ftol truncates, so negative values round toward zero there too. */
            for (int channel = 0; channel < 3; ++channel)
                entry[channel] = (int16_t)(in[plane] * inverse[(2 - channel) * 3 + plane] + 0.5);
            entry[3] = plane == 0 ? 0x3fc0 : 0;
        }
    }
}

static bool span_fits(size_t capacity, size_t stride, size_t row_bytes, uint32_t rows)
{
    return rows != 0u && row_bytes != 0u && stride >= row_bytes &&
        capacity >= row_bytes && (rows - 1u) <= (capacity - row_bytes) / stride;
}

static bool frame_fits(
    const RecompMoviePlane planes[3], uint32_t width, uint32_t height,
    const uint8_t *destination, size_t destination_bytes, size_t destination_pitch)
{
    size_t row_bytes = (size_t)width * 4u;
    uint32_t chroma_width = width / 2u + width % 2u;
    uint32_t chroma_height = height / 2u + height % 2u;

    if (planes == NULL || destination == NULL || width == 0u ||
        height == 0u || row_bytes / 4u != width ||
        !span_fits(destination_bytes, destination_pitch, row_bytes, height)) {
        return false;
    }
    for (unsigned plane = 0u; plane < 3u; ++plane) {
        if (planes[plane].data == NULL ||
            !span_fits(planes[plane].size_bytes, planes[plane].stride_bytes,
                plane == 0u ? width : chroma_width,
                plane == 0u ? height : chroma_height)) {
            return false;
        }
    }
    return true;
}

#ifdef MOVIE_COLOR_SSE2
/* The row kernels return how many pixels they wrote; the scalar loops, which
   are the reference, finish the row. */
static __m128i table_entry(const int16_t *entry)
{
    return _mm_loadl_epi64((const __m128i *)(const void *)entry);
}

static uint32_t table_row_sse2(const uint8_t *luma, const uint8_t *u, const uint8_t *v,
    const int16_t *table, uint8_t *out, uint32_t width)
{
    uint32_t x = 0u;
    for (; width - x >= 4u; x += 4u) {
        __m128i pair[2];
        for (uint32_t i = 0u; i < 2u; ++i) {
            const uint32_t at = x + i * 2u;
            const __m128i uv = _mm_add_epi16(table_entry(table + 1024u + (size_t)u[at / 2u] * 4u),
                table_entry(table + 2048u + (size_t)v[at / 2u] * 4u));
            const __m128i yy = _mm_unpacklo_epi64(table_entry(table + (size_t)luma[at] * 4u),
                table_entry(table + (size_t)luma[at + 1u] * 4u));
            pair[i] = _mm_srai_epi16(_mm_add_epi16(yy, _mm_unpacklo_epi64(uv, uv)), 6);
        }
        _mm_storeu_si128((__m128i *)(void *)(out + (size_t)x * 4u), _mm_packus_epi16(pair[0], pair[1]));
    }
    return x;
}

/* n * k >> 16 is n * (k >> 16) + mulhi(n, k & 0xffff), and where k's low half
   exceeds int16 it is taken 65536 lower with one more n added. */
static uint32_t bt601_row_sse2(const uint8_t *luma, const uint8_t *u, const uint8_t *v,
    uint8_t *out, uint32_t width)
{
    const __m128i zero = _mm_setzero_si128(), opaque = _mm_set1_epi8(-1);
    const __m128i bias = _mm_set1_epi16(128), black = _mm_set1_epi16(16);
    /* 25674 cb + (53278 - 65536) cr */
    const __m128i green = _mm_set1_epi32((int)(((uint32_t)(uint16_t)-12258 << 16u) | 25674u));
    uint32_t x = 0u;
    for (; width - x >= 16u; x += 16u) {
        const __m128i cb = _mm_sub_epi16(_mm_unpacklo_epi8(
            _mm_loadl_epi64((const __m128i *)(const void *)(u + x / 2u)), zero), bias);
        const __m128i cr = _mm_sub_epi16(_mm_unpacklo_epi8(
            _mm_loadl_epi64((const __m128i *)(const void *)(v + x / 2u)), zero), bias);
        const __m128i r = _mm_add_epi16(_mm_add_epi16(cr, cr),
            _mm_mulhi_epi16(cr, _mm_set1_epi16(104597 - 131072)));
        const __m128i b = _mm_add_epi16(_mm_add_epi16(cb, cb),
            _mm_mulhi_epi16(cb, _mm_set1_epi16(132201 - 131072)));
        /* Both products are summed before the shift; two mulhi would round apart. */
        const __m128i g = _mm_add_epi16(cr, _mm_packs_epi32(
            _mm_srai_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(cb, cr), green), 16),
            _mm_srai_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(cb, cr), green), 16)));
        const __m128i row = _mm_loadu_si128((const __m128i *)(const void *)(luma + x));
        __m128i y0 = _mm_sub_epi16(_mm_unpacklo_epi8(row, zero), black);
        __m128i y1 = _mm_sub_epi16(_mm_unpackhi_epi8(row, zero), black);
        y0 = _mm_add_epi16(y0, _mm_mulhi_epi16(y0, _mm_set1_epi16(76309 - 65536)));
        y1 = _mm_add_epi16(y1, _mm_mulhi_epi16(y1, _mm_set1_epi16(76309 - 65536)));
        const __m128i blue = _mm_packus_epi16(_mm_add_epi16(y0, _mm_unpacklo_epi16(b, b)),
            _mm_add_epi16(y1, _mm_unpackhi_epi16(b, b)));
        const __m128i greens = _mm_packus_epi16(_mm_sub_epi16(y0, _mm_unpacklo_epi16(g, g)),
            _mm_sub_epi16(y1, _mm_unpackhi_epi16(g, g)));
        const __m128i red = _mm_packus_epi16(_mm_add_epi16(y0, _mm_unpacklo_epi16(r, r)),
            _mm_add_epi16(y1, _mm_unpackhi_epi16(r, r)));
        const __m128i bg0 = _mm_unpacklo_epi8(blue, greens), bg1 = _mm_unpackhi_epi8(blue, greens);
        const __m128i ra0 = _mm_unpacklo_epi8(red, opaque), ra1 = _mm_unpackhi_epi8(red, opaque);
        __m128i *to = (__m128i *)(void *)(out + (size_t)x * 4u);
        _mm_storeu_si128(to, _mm_unpacklo_epi16(bg0, ra0));
        _mm_storeu_si128(to + 1, _mm_unpackhi_epi16(bg0, ra0));
        _mm_storeu_si128(to + 2, _mm_unpacklo_epi16(bg1, ra1));
        _mm_storeu_si128(to + 3, _mm_unpackhi_epi16(bg1, ra1));
    }
    return x;
}
#endif

bool recomp_movie_color_convert(
    const RecompMoviePlane planes[3], uint32_t width, uint32_t height,
    const int16_t *color_table, size_t table_entries,
    uint8_t *destination, size_t destination_bytes, size_t destination_pitch)
{
    if (color_table == NULL || table_entries < RECOMP_MOVIE_COLOR_TABLE_ENTRIES ||
        !frame_fits(planes, width, height, destination, destination_bytes, destination_pitch)) {
        return false;
    }

    const uint32_t chroma_width = width / 2u + width % 2u;
    const uint32_t pairs = width / 2u;
    for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t *luma = planes[0].data + y * planes[0].stride_bytes;
        const uint8_t *u = planes[1].data + (y / 2u) * planes[1].stride_bytes;
        const uint8_t *v = planes[2].data + (y / 2u) * planes[2].stride_bytes;
        uint8_t *out = destination + y * destination_pitch;
        uint32_t cx = 0u;
#ifdef MOVIE_COLOR_SSE2
        cx = table_row_sse2(luma, u, v, color_table, out, width) / 2u;
#endif
        for (; cx < chroma_width; ++cx) {
            const int16_t *uu = color_table + 1024u + (size_t)u[cx] * 4u;
            const int16_t *vv = color_table + 2048u + (size_t)v[cx] * 4u;
            const int32_t uv[4] = {
                (int32_t)uu[0] + vv[0],
                (int32_t)uu[1] + vv[1],
                (int32_t)uu[2] + vv[2],
                (int32_t)uu[3] + vv[3],
            };
            const uint32_t x = cx * 2u;
            const uint32_t count = cx < pairs ? 2u : 1u;
            for (uint32_t p = 0u; p < count; ++p) {
                const int16_t *yy = color_table + (size_t)luma[x + p] * 4u;
                uint8_t *dst = out + (size_t)(x + p) * 4u;
                for (unsigned channel = 0u; channel < 4u; ++channel) {
                    /* PADDW keeps the low 16 bits after both additions. */
                    uint16_t word = (uint16_t)((int32_t)yy[channel] + uv[channel]);
                    int32_t sum = word < 32768u ? (int32_t)word : (int32_t)word - 65536;
                    /* Clamp before dividing: every negative arithmetic-shift result
                       clamps to zero, without relying on signed right-shift rules. */
                    dst[channel] = sum <= 0 ? 0u :
                        sum >= 255 * 64 ? 255u : (uint8_t)(sum / 64);
                }
            }
        }
    }
    return true;
}

static uint8_t clamp_byte(int value)
{
    return (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
}

bool recomp_movie_color_bt601(
    const RecompMoviePlane planes[3], uint32_t width, uint32_t height,
    uint8_t *destination, size_t destination_bytes, size_t destination_pitch)
{
    if (!frame_fits(planes, width, height, destination, destination_bytes, destination_pitch)) {
        return false;
    }
    for (uint32_t y = 0u; y < height; ++y) {
        const uint8_t *luma = planes[0].data + y * planes[0].stride_bytes;
        const uint8_t *u = planes[1].data + (y / 2u) * planes[1].stride_bytes;
        const uint8_t *v = planes[2].data + (y / 2u) * planes[2].stride_bytes;
        uint8_t *out = destination + y * destination_pitch;
        uint32_t x = 0u;
#ifdef MOVIE_COLOR_SSE2
        x = bt601_row_sse2(luma, u, v, out, width);
#endif
        for (; x < width; ++x) {
            const int cb = u[x / 2u] - 128, cr = v[x / 2u] - 128;
            const int level = ((luma[x] - 16) * 76309) >> 16;
            uint8_t *dst = out + (size_t)x * 4u;
            dst[0] = clamp_byte(level + ((cb * 132201) >> 16));
            dst[1] = clamp_byte(level - ((cb * 25674 + cr * 53278) >> 16));
            dst[2] = clamp_byte(level + ((cr * 104597) >> 16));
            dst[3] = 255u;
        }
    }
    return true;
}
