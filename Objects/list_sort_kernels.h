/* Vector scans and stable merges for records with unsigned 32-bit keys. */
#if defined(__x86_64__)
#include <immintrin.h>

#define COMPACT_AVX512 __attribute__((target("avx512f,popcnt")))
#define COMPACT_AVX2 __attribute__((target("avx2,popcnt")))
#endif

#if defined(__x86_64__)
static inline COMPACT_AVX512 __m512i
compact_int_load8(const CompactIntRecord *record)
{
    __m512i tokens;
    memcpy(&tokens, record, sizeof(tokens));
    return tokens;
}

static inline COMPACT_AVX2 __m256i
compact_int_load4(const CompactIntRecord *record)
{
    __m256i tokens;
    memcpy(&tokens, record, sizeof(tokens));
    return tokens;
}

static COMPACT_AVX512 size_t
compact_int_scan8(const CompactIntRecord *records, size_t end, size_t size)
{
    for (; end + 8 <= size; end += 8) {
        __m512i prev = _mm512_srli_epi64(compact_int_load8(records + end - 1), 32);
        __m512i next = _mm512_srli_epi64(compact_int_load8(records + end), 32);
        unsigned drops = _mm512_cmpgt_epu64_mask(prev, next);
        if (drops) {
            return end + __builtin_ctz(drops);
        }
    }
    return end;
}

static COMPACT_AVX2 size_t
compact_int_scan4(const CompactIntRecord *records, size_t end, size_t size)
{
    for (; end + 4 <= size; end += 4) {
        __m256i prev = _mm256_srli_epi64(compact_int_load4(records + end - 1), 32);
        __m256i next = _mm256_srli_epi64(compact_int_load4(records + end), 32);
        __m256i signs = _mm256_cmpgt_epi64(prev, next);
        unsigned drops = _mm256_movemask_pd(_mm256_castsi256_pd(signs));
        if (drops) {
            return end + __builtin_ctz(drops);
        }
    }
    return end;
}
#endif

#if defined(__x86_64__)
/* Eight records from each sorted run are enough to choose the first or last
 * eight of their union. Add temporary slot numbers to break key ties in
 * memory order. Reversing one input makes the selected minima or maxima
 * bitonic, so three compare-exchange stages order them. Slot numbers then
 * gather the original tokens without altering their payload.
 */
static inline COMPACT_AVX512 __attribute__((always_inline)) unsigned
compact_int_window8(CompactIntRecord *out, const CompactIntRecord *left,
                   const CompactIntRecord *right, bool back)
{
    __m512i l = compact_int_load8(left);
    __m512i r = compact_int_load8(right);
    __m512i slots = _mm512_set_epi64(7, 6, 5, 4, 3, 2, 1, 0);
    __m512i reverse = _mm512_set_epi64(0, 1, 2, 3, 4, 5, 6, 7);
    __m512i mask = _mm512_set1_epi64(-16);
    __m512i x = _mm512_or_si512(
        _mm512_and_si512(_mm512_srli_epi64(l, 28), mask), slots);
    __m512i y = _mm512_or_si512(
        _mm512_and_si512(_mm512_srli_epi64(r, 28), mask),
        _mm512_add_epi64(slots, _mm512_set1_epi64(8)));
    y = _mm512_permutexvar_epi64(reverse, y);
    unsigned left_first = _mm512_cmplt_epu64_mask(x, y);
    if (left_first != 0 && left_first != 255) {
        __m512i chosen = back ? _mm512_max_epu64(x, y)
                              : _mm512_min_epu64(x, y);
        __m512i other = _mm512_shuffle_i64x2(chosen, chosen, 0x4e);
        chosen = _mm512_mask_max_epu64(_mm512_min_epu64(chosen, other),
                                      0xf0, chosen, other);
        other = _mm512_shuffle_i64x2(chosen, chosen, 0xb1);
        chosen = _mm512_mask_max_epu64(_mm512_min_epu64(chosen, other),
                                      0xcc, chosen, other);
        other = _mm512_shuffle_epi32(chosen, 0x4e);
        chosen = _mm512_mask_max_epu64(_mm512_min_epu64(chosen, other),
                                      0xaa, chosen, other);
        __m512i output = _mm512_permutex2var_epi64(l, chosen, r);
        memcpy(out, &output, sizeof(output));
    }
    return __builtin_popcount(back ? 255 ^ left_first : left_first);
}

/* AVX2 uses the same window construction with four lanes. The tagged
 * keys fit in 35 bits, so signed 64-bit comparisons give the same order.
 */
static inline COMPACT_AVX2 __attribute__((always_inline)) unsigned
compact_int_window4(CompactIntRecord *out, const CompactIntRecord *left,
                    const CompactIntRecord *right, bool back)
{
    __m256i l = compact_int_load4(left);
    __m256i r = compact_int_load4(right);
    __m256i mask = _mm256_set1_epi64x(-8);
    __m256i x = _mm256_or_si256(
        _mm256_and_si256(_mm256_srli_epi64(l, 29), mask),
        _mm256_set_epi64x(3, 2, 1, 0));
    __m256i y = _mm256_or_si256(
        _mm256_and_si256(_mm256_srli_epi64(r, 29), mask),
        _mm256_set_epi64x(7, 6, 5, 4));
    y = _mm256_permute4x64_epi64(y, 0x1b);
    __m256i left_first = _mm256_cmpgt_epi64(y, x);
    unsigned selected = _mm256_movemask_pd(_mm256_castsi256_pd(left_first));
    if (selected != 0 && selected != 15) {
        __m256i chosen = back ? _mm256_blendv_epi8(x, y, left_first)
                              : _mm256_blendv_epi8(y, x, left_first);
        __m256i other = _mm256_permute4x64_epi64(chosen, 0x4e);
        __m256i swap = _mm256_xor_si256(_mm256_cmpgt_epi64(chosen, other),
                                      _mm256_set_epi64x(-1, -1, 0, 0));
        chosen = _mm256_blendv_epi8(chosen, other, swap);
        other = _mm256_permute4x64_epi64(chosen, 0xb1);
        swap = _mm256_xor_si256(_mm256_cmpgt_epi64(chosen, other),
                              _mm256_set_epi64x(-1, 0, -1, 0));
        chosen = _mm256_blendv_epi8(chosen, other, swap);

        /* Map each 64-bit slot to two 32-bit lane indices. The low two
           slot bits index within a source, and bit two chooses a source. */
        __m256i indices = _mm256_shuffle_epi32(chosen, 0xa0);
        indices = _mm256_add_epi32(_mm256_slli_epi32(indices, 1),
                                   _mm256_set1_epi64x(INT64_C(1) << 32));
        l = _mm256_permutevar8x32_epi32(l, indices);
        r = _mm256_permutevar8x32_epi32(r, indices);
        __m256i source = _mm256_slli_epi64(chosen, 61);
        __m256d output = _mm256_blendv_pd(_mm256_castsi256_pd(l),
                                         _mm256_castsi256_pd(r),
                                         _mm256_castsi256_pd(source));
        memcpy(out, &output, sizeof(output));
    }
    return __builtin_popcount(back ? 15 ^ selected : selected);
}

#define COMPACT_MERGE_TARGET COMPACT_AVX512
#define COMPACT_MERGE_WIDTH 8
#define COMPACT_MERGE_WINDOW compact_int_window8
#define COMPACT_MERGE_INLINE compact_int_merge_inline8
#define COMPACT_MERGE_KERNEL compact_int_merge8
#include "list_sort_compact_int_merge.h"
#undef COMPACT_MERGE_KERNEL
#undef COMPACT_MERGE_INLINE
#undef COMPACT_MERGE_WINDOW
#undef COMPACT_MERGE_WIDTH
#undef COMPACT_MERGE_TARGET

#define COMPACT_MERGE_TARGET COMPACT_AVX2
#define COMPACT_MERGE_WIDTH 4
#define COMPACT_MERGE_WINDOW compact_int_window4
#define COMPACT_MERGE_INLINE compact_int_merge_inline4
#define COMPACT_MERGE_KERNEL compact_int_merge4
#include "list_sort_compact_int_merge.h"
#undef COMPACT_MERGE_KERNEL
#undef COMPACT_MERGE_INLINE
#undef COMPACT_MERGE_WINDOW
#undef COMPACT_MERGE_WIDTH
#undef COMPACT_MERGE_TARGET

static const CompactIntKernels compact_int_avx512 = {
    compact_int_merge8, compact_int_scan8
};
static const CompactIntKernels compact_int_avx2 = {
    compact_int_merge4, compact_int_scan4
};
#else
#include "list_sort_compact_int_aarch64.h"
#endif

static inline const CompactIntKernels *
compact_int_kernels(void)
{
    const CompactIntKernels *kernels;
#if defined(__x86_64__)
    if (!__builtin_cpu_supports("popcnt")) {
        return NULL;
    }
    if (__builtin_cpu_supports("avx512f")) {
        kernels = &compact_int_avx512;
    }
    else if (__builtin_cpu_supports("avx2")) {
        kernels = &compact_int_avx2;
    }
    else {
        return NULL;
    }
#elif defined(__ARM_FEATURE_SVE)
    kernels = &compact_int_sve;
#else
    kernels = &compact_int_neon;
#endif

    return kernels;
}

#undef COMPACT_AVX2
#undef COMPACT_AVX512
