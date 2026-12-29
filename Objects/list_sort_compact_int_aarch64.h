/* Little-endian AArch64 SIMD kernels for the compact integer sorter. */

#ifndef __ARM_FEATURE_SVE
#include <arm_neon.h>

static inline uint32x4_t
compact_int_neon_keys(uint8x16_t low, uint8x16_t high)
{
    return vuzp2q_u32(vreinterpretq_u32_u8(low), vreinterpretq_u32_u8(high));
}

static size_t
compact_int_neon_scan(const CompactIntRecord *records, size_t end, size_t size)
{
    for (; size - end >= 4; end += 4) {
        const unsigned char *prev = (const unsigned char *)(records + end - 1);
        const unsigned char *next = prev + sizeof(*records);
        uint32x4_t a = compact_int_neon_keys(vld1q_u8(prev), vld1q_u8(prev + 16));
        uint32x4_t b = compact_int_neon_keys(vld1q_u8(next), vld1q_u8(next + 16));
        uint32x4_t drops = vcgtq_u32(a, b);
        if (vmaxvq_u32(drops)) {
            if (vgetq_lane_u32(drops, 0)) {
                return end;
            }
            if (vgetq_lane_u32(drops, 1)) {
                return end + 1;
            }
            return end + (vgetq_lane_u32(drops, 2) ? 2 : 3);
        }
    }
    return end;
}

static inline void
compact_int_neon_exchange(uint32x4_t *keys, uint32x4_t *slots,
                          uint32x4_t other_keys, uint32x4_t other_slots,
                          uint32x4_t high)
{
    uint32x4_t greater = vorrq_u32(vcgtq_u32(*keys, other_keys),
        vandq_u32(vceqq_u32(*keys, other_keys), vcgtq_u32(*slots, other_slots)));
    uint32x4_t swap = veorq_u32(greater, high);
    *keys = vbslq_u32(swap, other_keys, *keys);
    *slots = vbslq_u32(swap, other_slots, *slots);
}

static inline __attribute__((always_inline)) size_t
compact_int_neon_window(CompactIntRecord *out, const CompactIntRecord *left,
                        const CompactIntRecord *right, bool back)
{
    uint8x16x4_t tokens;
    memcpy(&tokens.val[0], left, 2 * sizeof(tokens.val[0]));
    memcpy(&tokens.val[2], right, 2 * sizeof(tokens.val[0]));
    uint32x4_t a = compact_int_neon_keys(tokens.val[0], tokens.val[1]);
    uint32x4_t b = compact_int_neon_keys(tokens.val[2], tokens.val[3]);
    b = vrev64q_u32(vextq_u32(b, b, 2));
    uint32x4_t take_left = back ? vcgtq_u32(a, b) : vcleq_u32(a, b);
    size_t count = vaddvq_u32(vshrq_n_u32(take_left, 31));
    if (count && count != 4) {
        uint32x4_t keys = vbslq_u32(take_left, a, b);
        uint32x4_t slots = vbslq_u32(take_left, (uint32x4_t){0, 1, 2, 3},
                                   (uint32x4_t){7, 6, 5, 4});
        compact_int_neon_exchange(&keys, &slots, vextq_u32(keys, keys, 2),
                                 vextq_u32(slots, slots, 2),
                                 (uint32x4_t){0, 0, UINT32_MAX, UINT32_MAX});
        compact_int_neon_exchange(&keys, &slots, vrev64q_u32(keys),
                                 vrev64q_u32(slots),
                                 (uint32x4_t){0, UINT32_MAX, 0, UINT32_MAX});

        /* Repeat each slot's byte offset eight times for the table lookup. */
        uint8x16_t bytes = {0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3, 4, 5, 6, 7};
        uint32x4_t offsets = vmulq_n_u32(slots, 0x08080808);
        uint8x16_t low = vaddq_u8(bytes,
            vreinterpretq_u8_u32(vzip1q_u32(offsets, offsets)));
        uint8x16_t high = vaddq_u8(bytes,
            vreinterpretq_u8_u32(vzip2q_u32(offsets, offsets)));
        uint8x16_t result[2] = {vqtbl4q_u8(tokens, low), vqtbl4q_u8(tokens, high)};
        memcpy(out, result, sizeof(result));
    }
    return count;
}

#define COMPACT_MERGE_TARGET
#define COMPACT_MERGE_WIDTH 4
#define COMPACT_MERGE_WINDOW compact_int_neon_window
#define COMPACT_MERGE_INLINE compact_int_neon_merge_inline
#define COMPACT_MERGE_KERNEL compact_int_neon_merge

#else /* __ARM_FEATURE_SVE */
#include <arm_sve.h>

static inline Py_ssize_t
compact_int_sve_width(void)
{
    Py_ssize_t width = svcntd();
    /* LLVM can assume the lane count is a power of two. Runtime vector
       lengths may also be multiples of 128 such as 384 bits. */
    __asm__("" : "+r"(width));
    return width;
}

static inline svuint64_t
compact_int_sve_load(const CompactIntRecord *records)
{
    /* Byte loads preserve the effective type of the detached pointer array. */
    return svreinterpret_u64_u8(
        svld1_u8(svptrue_b8(), (const unsigned char *)records));
}

static size_t
compact_int_sve_scan(const CompactIntRecord *records, size_t end, size_t size)
{
    size_t width = compact_int_sve_width();
    svbool_t all = svptrue_b64();
    for (; size - end >= width; end += width) {
        svuint64_t prev = svlsr_n_u64_x(all, compact_int_sve_load(records + end - 1), 32);
        svuint64_t next = svlsr_n_u64_x(all, compact_int_sve_load(records + end), 32);
        svbool_t drops = svcmpgt_u64(all, prev, next);
        if (svptest_any(all, drops)) {
            return end + svcntp_b64(all, svbrkb_b_z(all, drops));
        }
    }
    return end;
}

static inline __attribute__((always_inline)) size_t
compact_int_sve_window(CompactIntRecord *out, const CompactIntRecord *left,
                       const CompactIntRecord *right, bool back)
{
    size_t width = compact_int_sve_width();
    svbool_t all = svptrue_b64();
    svuint64_t lanes = svindex_u64(0, 1);
    svuint64_t a = compact_int_sve_load(left);
    svuint64_t b = compact_int_sve_load(right);

    /* At most 32 records per vector. Slots occupy six bits, so a single
       unsigned comparison orders the full key and breaks ties stably. */
    svuint64_t x = svand_n_u64_x(all, svlsr_n_u64_x(all, a, 26),
                                UINT64_MAX << 6);
    x = svorr_u64_x(all, x, lanes);
    svuint64_t right_slots = svsub_u64_x(all, svdup_n_u64(2 * width - 1), lanes);
    svuint64_t y = svand_n_u64_x(all, svlsr_n_u64_x(all, svrev_u64(b), 26),
                                UINT64_MAX << 6);
    y = svorr_u64_x(all, y, right_slots);

    svbool_t take_left = back ? svcmpgt_u64(all, x, y) : svcmplt_u64(all, x, y);
    size_t count = svcntp_b64(all, take_left);
    if (count && count != width) {
        svuint64_t chosen = svsel_u64(take_left, x, y);
        bool padded = (width & (width - 1)) != 0;
        bool descending = padded && !back;

        /* The minima form a peak and the maxima form a valley. When
           padding to a power of two, rank the missing lanes last by
           sorting a peak downward or a valley upward. */
        size_t step = UINT64_C(1) << (63 - __builtin_clzll(width - 1));
        for (; step; step >>= 1) {
            svuint64_t partners = sveor_n_u64_x(all, lanes, step);
            svuint64_t other = svtbl_u64(chosen, partners);
            svbool_t greater = svcmpgt_u64(all, chosen, other);
            svbool_t high = svcmpne_n_u64(all, svand_n_u64_x(all, lanes, step), 0);
            if (descending) {
                high = svnot_b_z(all, high);
            }
            svbool_t swap = sveor_b_z(all, greater, high);
            if (padded) {
                swap = svand_b_z(all, swap, svcmplt_n_u64(all, partners, width));
            }
            chosen = svsel_u64(swap, other, chosen);
        }
        if (descending) {
            chosen = svrev_u64(chosen);
        }

        svuint64_t slots = svand_n_u64_x(all, chosen, 63);
        svbool_t from_right = svcmpge_n_u64(all, slots, width);
        svuint64_t result = svsel_u64(from_right,
            svtbl_u64(b, svsub_n_u64_x(all, slots, width)),
            svtbl_u64(a, slots));
        svst1_u8(svptrue_b8(), (unsigned char *)out, svreinterpret_u8_u64(result));
    }
    return count;
}

#define COMPACT_MERGE_TARGET
#define COMPACT_MERGE_WIDTH compact_int_sve_width()
#define COMPACT_MERGE_WINDOW compact_int_sve_window
#define COMPACT_MERGE_INLINE compact_int_sve_merge_inline
#define COMPACT_MERGE_KERNEL compact_int_sve_merge
#endif /* __ARM_FEATURE_SVE */

#include "list_sort_compact_int_merge.h"
#undef COMPACT_MERGE_KERNEL
#undef COMPACT_MERGE_INLINE
#undef COMPACT_MERGE_WINDOW
#undef COMPACT_MERGE_WIDTH
#undef COMPACT_MERGE_TARGET

#ifdef __ARM_FEATURE_SVE
static const CompactIntKernels compact_int_sve = {
    compact_int_sve_merge, compact_int_sve_scan
};
#else
static const CompactIntKernels compact_int_neon = {
    compact_int_neon_merge, compact_int_neon_scan
};
#endif
