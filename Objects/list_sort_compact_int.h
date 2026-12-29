/* Stable four-way Powersort for exact compact integers.
 *
 * This file is included by listobject.c on x86-64 and AArch64.
 * Replacing detached pointer slots with tokens requires that no lock-free
 * list reader can still hold the old array.
 */
#if defined(__x86_64__)
#include <immintrin.h>

#define COMPACT_AVX512 __attribute__((target("avx512f,popcnt")))
#define COMPACT_AVX2 __attribute__((target("avx2,popcnt")))
#endif

/* Two 32-bit words packed into an unsigned 64-bit value: the transformed key
 * in the high word and the encoded value pointer in the low word.
 * Byte copies allow use of the detached pointer array as the token buffer.
 */
typedef unsigned char CompactIntRecord[sizeof(uint64_t)];

typedef void (*CompactIntMerge)(CompactIntRecord *, const CompactIntRecord *,
                                size_t, const CompactIntRecord *, size_t, bool);
typedef size_t (*CompactIntScan)(const CompactIntRecord *, size_t, size_t);

typedef struct {
    CompactIntMerge merge;
    CompactIntScan scan;
} CompactIntKernels;

static inline uint64_t
compact_int_load(const CompactIntRecord *record)
{
    uint64_t token;
    memcpy(&token, record, sizeof(token));
    return token;
}

static inline void
compact_int_store(CompactIntRecord *record, uint64_t token)
{
    memcpy(record, &token, sizeof(token));
}

static inline uint32_t
compact_int_key(const CompactIntRecord *record)
{
    return compact_int_load(record) >> 32;
}

static inline uint32_t
compact_int_object_key(PyObject *obj)
{
    return (uint32_t)_PyLong_CompactValue((PyLongObject *)obj)
           + (UINT32_C(1) << 30);
}

static void
compact_int_reverse(CompactIntRecord *first, CompactIntRecord *last)
{
    while (first < --last) {
        uint64_t token = compact_int_load(first);
        compact_int_store(first++, compact_int_load(last));
        compact_int_store(last, token);
    }
}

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

static size_t
compact_int_run(CompactIntRecord *records, size_t size, CompactIntScan scan)
{
    size_t end = 1;
    while (end < size &&
           compact_int_key(records + end - 1) == compact_int_key(records + end))
    {
        ++end;
    }

    if (end == size) {
        return end;
    }
    if (compact_int_key(records + end - 1) < compact_int_key(records + end)) {
        ++end;
        if (end + 4 <= size) {
            end = scan(records, end, size);
        }
        while (end < size &&
               compact_int_key(records + end - 1) <= compact_int_key(records + end))
        {
            ++end;
        }
        return end;
    }

    /* Reverse each equal span before reversing a descending run so that
       equal elements stay in their original order. */
    compact_int_reverse(records, records + end);
    size_t equal = end++;
    for (; end < size; ++end) {
        uint32_t prev = compact_int_key(records + end - 1);
        uint32_t next = compact_int_key(records + end);
        if (prev < next) {
            break;
        }
        if (prev > next) {
            compact_int_reverse(records + equal, records + end);
            equal = end;
        }
    }
    compact_int_reverse(records + equal, records + end);
    compact_int_reverse(records, records + end);
    return end;
}

static size_t
compact_int_extend_run(CompactIntRecord *records, size_t size, size_t run)
{
    size_t minrun = Py_MIN(size, (size_t)32);
    for (; run < minrun; ++run) {
        uint64_t token = compact_int_load(records + run);
        uint32_t key = token >> 32;
        size_t pos = run;
        while (pos && compact_int_key(records + pos - 1) > key) {
            compact_int_store(records + pos,
                              compact_int_load(records + pos - 1));
            --pos;
        }
        compact_int_store(records + pos, token);
    }
    return run;
}

static inline bool
compact_int_wins(uint32_t key, uint32_t pivot, bool back, bool inclusive)
{
    if (back) {
        return inclusive ? key >= pivot : key > pivot;
    }
    return inclusive ? key <= pivot : key < pivot;
}

/* Count a winning prefix (or suffix when merging backward). */
static inline size_t
compact_int_gallop(const CompactIntRecord *records, size_t length,
                   uint32_t pivot, bool back, bool inclusive, size_t known)
{
    size_t lo = known;
    size_t hi = known ? known : 1;
    Py_ssize_t step = back ? -1 : 1;
    records += back ? -1 : 0;
    while (hi < length &&
           compact_int_wins(compact_int_key(records + step * (Py_ssize_t)hi),
                            pivot, back, inclusive))
    {
        lo = hi + 1;
        hi = 2 * hi + 1;
    }
    hi = Py_MIN(hi, length);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (compact_int_wins(compact_int_key(records + step * (Py_ssize_t)mid),
                             pivot, back, inclusive)) {
            lo = mid + 1;
        }
        else {
            hi = mid;
        }
    }
    return lo;
}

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
 * keys fit in 34 bits, so signed 64-bit comparisons give the same order.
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

static void
compact_int_binary_merge(CompactIntRecord *records, size_t middle, size_t end,
                         CompactIntRecord *scratch, size_t capacity,
                         CompactIntMerge merge)
{
    if (compact_int_key(records + middle - 1) <= compact_int_key(records + middle)) {
        return;
    }
    size_t first = compact_int_gallop(
        records, middle, compact_int_key(records + middle), false, true, 0);
    size_t skip = compact_int_gallop(
        records + end, end - middle, compact_int_key(records + middle - 1),
        true, true, 0);
    size_t left = middle - first;
    size_t right = end - middle - skip;
    if (left > capacity && right > capacity) {
        /* At the original boundary exactly k records must cross in each
           direction. Find the least k that keeps the last retained left
           key before the first retained right key, including ties. */
        CompactIntRecord *cut = records + middle;
        size_t lo = 0, hi = Py_MIN(left, right);
        while (lo < hi) {
            size_t k = lo + (hi - lo) / 2;
            if (compact_int_key(cut - k - 1) <= compact_int_key(cut + k)) {
                hi = k;
            }
            else {
                lo = k + 1;
            }
        }
        size_t k = lo;
        if (k <= capacity) {
            memcpy(scratch, cut - k, k * sizeof(*scratch));
            merge(cut, cut - k, left - k, cut + k, k, true);
            merge(cut, scratch, k, cut + k, right - k, false);
        }
        else {
            /* Exchange whole blocks without disturbing order within them.
               Each recursion removes more than a quarter of the original
               list, so there are at most two such levels. */
#if defined(__clang__) && defined(__ARM_FEATURE_SVE)
            /* Keep trip-count rounding valid for non-power-of-two SVE
               lengths when Clang vectorizes the block exchange. */
#pragma clang loop vectorize_width(2, fixed)
#endif
            for (size_t i = 0; i < k; ++i) {
                uint64_t tmp = compact_int_load(cut - k + i);
                compact_int_store(cut - k + i, compact_int_load(cut + i));
                compact_int_store(cut + i, tmp);
            }
            if (left > k) {
                compact_int_binary_merge(records + first, left - k, left,
                                         scratch, capacity, merge);
            }
            if (right > k) {
                compact_int_binary_merge(cut, k, right, scratch, capacity, merge);
            }
        }
    }
    else if (left <= right) {
        memcpy(scratch, records + first, left * sizeof(*scratch));
        merge(records + first, scratch, left,
              records + middle, right, false);
    }
    else {
        memcpy(scratch, records + middle, right * sizeof(*scratch));
        merge(records + end - skip, records + middle, left,
              scratch + right, right, true);
    }
}

static void
compact_int_four_merge(CompactIntRecord *records, size_t a, size_t b,
                       size_t c, size_t end, CompactIntRecord *scratch,
                       size_t capacity, CompactIntMerge merge)
{
    if (compact_int_key(records + a - 1) <= compact_int_key(records + a) &&
        compact_int_key(records + b - 1) <= compact_int_key(records + b) &&
        compact_int_key(records + c - 1) <= compact_int_key(records + c)) {
        return;
    }

    /* Merge the smaller pair into scratch and the other pair into the gap
       left by it. The gap must be at least as long as the opposite run from
       which the second merge may copy before consuming any adjacent input. */
    size_t right = end - b;
    if (b <= capacity && b <= right && end - c <= b) {
        merge(scratch, records, a, records + a, b - a, false);
        merge(records, records + b, c - b, records + c, end - c, false);
        merge(records + end, scratch + b, b, records + right, right, true);
    }
    else if (right <= capacity && right < b && a <= right) {
        merge(scratch, records + b, c - b, records + c, end - c, false);
        merge(records + end, records + a, a, records + b, b - a, true);
        merge(records, records + right, b, scratch, right, false);
    }
    else {
        compact_int_binary_merge(records, a, b, scratch, capacity, merge);
        compact_int_binary_merge(records + b, c - b, end - b, scratch, capacity, merge);
        compact_int_binary_merge(records, b, end, scratch, capacity, merge);
    }
}

typedef struct {
    size_t start;
    int power;
} CompactIntPending;

static size_t
compact_int_collapse(CompactIntRecord *records, CompactIntPending *pending,
                     int *height, size_t start, size_t end,
                     CompactIntRecord *scratch, size_t capacity,
                     CompactIntMerge merge)
{
    size_t boundaries[4] = {start};
    int power = pending[*height - 1].power;
    int count = 1;
    do {
        assert(count < 4);
        boundaries[count++] = pending[--(*height)].start;
    } while (*height && pending[*height - 1].power == power);

    size_t first = boundaries[count - 1];
    size_t a = boundaries[count - 2] - first;
    size_t length = end - first;
    records += first;
    if (count == 2) {
        compact_int_binary_merge(records, a, length, scratch, capacity, merge);
    }
    else if (count == 3) {
        size_t b = boundaries[0] - first;
        if (a <= length - b) {
            compact_int_binary_merge(records, a, b, scratch, capacity, merge);
            compact_int_binary_merge(records, b, length, scratch, capacity, merge);
        }
        else {
            compact_int_binary_merge(records + a, b - a, length - a,
                                     scratch, capacity, merge);
            compact_int_binary_merge(records, a, length, scratch, capacity, merge);
        }
    }
    else {
        compact_int_four_merge(records, a, boundaries[1] - first,
                               boundaries[0] - first, length, scratch, capacity, merge);
    }
    return first;
}

static void
compact_int_powersort(CompactIntRecord *records, size_t size,
                      CompactIntRecord *scratch, size_t capacity,
                      const CompactIntKernels *kernels)
{
    /* Three boundaries can share any one base-four level. */
    CompactIntPending pending[3 * (MAX_MERGE_PENDING / 2)];
    int height = 0;
    size_t first = 0;
    size_t middle = compact_int_extend_run(
        records, size, compact_int_run(records, size, kernels->scan));
    while (middle < size) {
        CompactIntRecord *next = records + middle;
        size_t remaining = size - middle;
        size_t run = compact_int_extend_run(
            next, remaining, compact_int_run(next, remaining, kernels->scan));
        /* A base-four midpoint digit occupies two binary positions. */
        int power = (powerloop(first, middle - first, run, size) + 1) / 2;
        while (height && pending[height - 1].power > power) {
            first = compact_int_collapse(records, pending, &height,
                                         first, middle, scratch, capacity,
                                         kernels->merge);
        }
        assert(height < Py_ARRAY_LENGTH(pending));
        pending[height++] = (CompactIntPending){first, power};
        first = middle;
        middle += run;
    }
    while (height) {
        first = compact_int_collapse(records, pending, &height, first, size,
                                     scratch, capacity, kernels->merge);
    }
}

/* Other threads can still have the detached ob_item pointer. As in
   ptr_wise_atomic_memmove(), only the owner of an unshared list can
   assume there are no concurrent lock-free readers. */
static inline bool
compact_int_items_are_private(PyListObject *self)
{
#ifdef Py_GIL_DISABLED
    _Py_CRITICAL_SECTION_ASSERT_OBJECT_LOCKED(self);
    return _Py_IsOwnedByCurrentThread((PyObject *)self) &&
           !_PyObject_GC_IS_SHARED(self);
#else
    return true;
#endif
}

/* Returns true after permuting the list values. The key references, if
 * present, remain owned by the caller.
 */
static bool __attribute__((noinline))
compact_int_sort(PyListObject *self, const sortslice *slice, size_t size,
                 bool reverse)
{
    assert(size >= 1024);
    if (size > UINT32_MAX || !compact_int_items_are_private(self)) {
        return false;
    }

    const CompactIntKernels *kernels;
#if defined(__x86_64__)
    if (!__builtin_cpu_supports("popcnt")) {
        return false;
    }
    if (__builtin_cpu_supports("avx512f")) {
        kernels = &compact_int_avx512;
    }
    else if (__builtin_cpu_supports("avx2")) {
        kernels = &compact_int_avx2;
    }
    else {
        return false;
    }
#elif defined(__ARM_FEATURE_SVE)
    kernels = &compact_int_sve;
#else
    kernels = &compact_int_neon;
#endif

    /* Widely separated samples catch overlapping runs. Neighboring
       samples also find disorder within otherwise ordered groups. */
    unsigned rises = 0, drops = 0;
    uint32_t prev = compact_int_object_key(slice->keys[0]);
    size_t step = (size - 1) / 16;
    for (size_t i = step; i <= 16 * step; i += step) {
        uint32_t key = compact_int_object_key(slice->keys[i]);
        rises += prev < key;
        drops += prev > key;
        prev = key;
    }

    PyObject **values = slice->values != NULL ? slice->values : slice->keys;
    uint32_t transform = reverse ? INT32_MAX : 0;
    if (rises < 2 || drops < 2) {
        unsigned up = 0, down = 0;
        for (size_t i = 0; i < 16 * step; i += step) {
            uint32_t first = compact_int_object_key(slice->keys[i]);
            uint32_t next = compact_int_object_key(slice->keys[i + 1]);
            up += first < next;
            down += first > next;
        }
        if (up < 2 || down < 2) {
            /* Verify a single run without allocating. Reversing a run
               with ties would break stability, so require strict descent. */
            if ((rises && drops) ||
                (slice->values != NULL && PyRefTracer_GetTracer(NULL) != NULL)) {
                return false;
            }
            bool backwards = reverse ? rises != 0 : drops != 0;
            prev = compact_int_object_key(slice->keys[0]) ^ transform;
            for (size_t i = 1; i < size; ++i) {
                uint32_t key = compact_int_object_key(slice->keys[i]) ^ transform;
                if ((key < prev) != backwards) {
                    return false;
                }
                prev = key;
            }
            if (backwards) {
                reverse_slice(values, values + size);
            }
            return true;
        }
    }

    size_t capacity = (size + 3) / 4;
    CompactIntRecord *scratch = PyMem_Malloc(capacity * sizeof(*scratch));
    if (scratch == NULL) {
        return false;
    }

    /* The allocator can be hooked. Check again before writing tokens, and
       preserve the ordinary key destruction order for reference tracers. */
    if (!compact_int_items_are_private(self) ||
        (slice->values != NULL && PyRefTracer_GetTracer(NULL) != NULL)) {
        PyMem_Free(scratch);
        return false;
    }

    /* One bit selects a 16 GiB window and 31 bits hold an aligned
       offset. On an unrepresentable pointer, decode the packed prefix
       in its original order before falling back to the ordinary sort. */
    const uintptr_t window_mask = (UINT64_C(1) << 34) - 1;
    uintptr_t first = (uintptr_t)values[0] & ~window_mask;
    uintptr_t base[2] = {first, first};
    CompactIntRecord *records = (CompactIntRecord *)values;
    /* Runs of identical unkeyed pointers can reuse the entire token. */
    unsigned repeats = 0;
    if (slice->values == NULL) {
        for (size_t i = step; i <= 16 * step; i += step) {
            repeats += values[i - 1] == values[i];
        }
    }
    bool reuse = repeats >= 8;
    size_t packed;
    for (packed = 0; packed < size; ++packed) {
        uintptr_t addr = (uintptr_t)values[packed];
        uintptr_t high = addr & ~window_mask;
        if ((addr & 7) != 0) {
            break;
        }
        if (high != base[0] && high != base[1]) {
            if (base[0] != base[1]) {
                break;
            }
            base[1] = high;
        }
        uint64_t key = compact_int_object_key(slice->keys[packed]) ^ transform;
        uint32_t window = high != base[0];
        uint32_t payload = (window << 31) | ((addr & window_mask) >> 3);
        uint64_t token = (key << 32) | payload;
        compact_int_store(records + packed, token);
        if (reuse) {
            while (packed + 1 < size && values[packed + 1] == (PyObject *)addr) {
                ++packed;
                compact_int_store(records + packed, token);
            }
        }
    }

    if (packed == size) {
        compact_int_powersort(records, size, scratch, capacity, kernels);
    }

#if defined(__clang__) && defined(__ARM_FEATURE_SVE)
    /* As for the block exchange, avoid rounding by a variable lane mask. */
#pragma clang loop vectorize_width(2, fixed)
#endif
    for (size_t i = 0; i < packed; ++i) {
        uint32_t payload = (uint32_t)compact_int_load(records + i);
        uintptr_t addr = base[payload >> 31] |
                         ((uintptr_t)(payload & INT32_MAX) << 3);
        values[i] = (PyObject *)addr;
    }
    PyMem_Free(scratch);
    return packed == size;
}

#undef COMPACT_AVX2
#undef COMPACT_AVX512
