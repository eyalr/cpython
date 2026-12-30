/* Stable four-way Powersort for packed keys.
 *
 * This file is included by listobject.c on x86-64 and AArch64.
 * Replacing detached pointer slots with tokens requires that no lock-free
 * list reader can still hold the old array.
 */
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

#include "list_sort_kernels.h"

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

/* The scheduler sees only normalized runs and their boundaries. */
static inline size_t
next_packed_run(CompactIntRecord *records, size_t size, CompactIntScan scan)
{
    size_t run = compact_int_run(records, size, scan);
    return compact_int_extend_run(records, size, run);
}

static void
packed_powersort(CompactIntRecord *records, size_t size,
                 CompactIntRecord *scratch, size_t capacity,
                 const CompactIntKernels *kernels)
{
    /* Three boundaries can share any one base-four level. */
    CompactIntPending pending[3 * (MAX_MERGE_PENDING / 2)];
    int height = 0;
    size_t first = 0;
    size_t middle = next_packed_run(records, size, kernels->scan);
    while (middle < size) {
        CompactIntRecord *next = records + middle;
        size_t remaining = size - middle;
        size_t run = next_packed_run(next, remaining, kernels->scan);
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

/* One bit selects a 16 GiB window and 31 bits hold an aligned offset.
 * A failed pack must restore the prefix before the usual sort can run. */
#define POINTER_WINDOW_MASK ((UINT64_C(1) << 34) - 1)

static inline bool
pack_pointer(uintptr_t base[2], PyObject *value, uint32_t *payload)
{
    uintptr_t addr = (uintptr_t)value;
    uintptr_t high = addr & ~POINTER_WINDOW_MASK;
    if ((addr & 7) != 0) {
        return false;
    }
    if (high != base[0] && high != base[1]) {
        if (base[0] != base[1]) {
            return false;
        }
        base[1] = high;
    }
    uint32_t window = high != base[0];
    *payload = (window << 31) | ((addr & POINTER_WINDOW_MASK) >> 3);
    return true;
}

static inline PyObject *
unpack_pointer(const uintptr_t base[2], uint32_t payload)
{
    uintptr_t addr = base[payload >> 31] | ((uintptr_t)(payload & INT32_MAX) << 3);
    return (PyObject *)addr;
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

    const CompactIntKernels *kernels = compact_int_kernels();
    if (kernels == NULL) {
        return false;
    }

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

    uintptr_t first = (uintptr_t)values[0] & ~POINTER_WINDOW_MASK;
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
        PyObject *value = values[packed];
        uint32_t payload;
        if (!pack_pointer(base, value, &payload)) {
            break;
        }
        uint64_t key = compact_int_object_key(slice->keys[packed]) ^ transform;
        uint64_t token = (key << 32) | payload;
        compact_int_store(records + packed, token);
        if (reuse) {
            while (packed + 1 < size && values[packed + 1] == value) {
                ++packed;
                compact_int_store(records + packed, token);
            }
        }
    }

    if (packed == size) {
        packed_powersort(records, size, scratch, capacity, kernels);
    }

#if defined(__clang__) && defined(__ARM_FEATURE_SVE)
    /* As for the block exchange, avoid rounding by a variable lane mask. */
#pragma clang loop vectorize_width(2, fixed)
#endif
    for (size_t i = 0; i < packed; ++i) {
        uint32_t payload = (uint32_t)compact_int_load(records + i);
        values[i] = unpack_pointer(base, payload);
    }
    PyMem_Free(scratch);
    return packed == size;
}
