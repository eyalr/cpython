/* Stable sorting by monotone prefixes. Distinct prefixes settle the
 * comparison. Within a tie, compare the original keys before publishing
 * any values. Only accept types whose comparisons cannot call Python. */
#include "list_sort_string.h"

typedef enum {
    PREFIX_FLOAT, PREFIX_STRING, PREFIX_INTEGER, PREFIX_PAIR, PREFIX_WIDE
} PrefixKind;

typedef struct {
    PrefixKind kind;
    StringPlan strings;
    bool tuples;
    /* Index zero was checked by list_sort_impl. NULL rejects an
       unexpected suffix type, including a longer heterogeneous row. */
    PyTypeObject *fields[8];
} PrefixPlan;

/* list_sort_impl proved the type of the leading field. Verify each
 * subsequent field before using a packed permutation. In particular,
 * a NaN or a user-defined comparison must see the original input. */
static inline bool
valid_field(PyObject *field, PyTypeObject *type)
{
    if (!Py_IS_TYPE(field, type)) {
        return false;
    }
    if (type == &PyFloat_Type) {
        return !isnan(PyFloat_AS_DOUBLE(field));
    }
    return type == &PyUnicode_Type || type == &PyLong_Type;
}

static inline bool
sort_prefix(PyObject *obj, const PrefixPlan *plan, uint32_t *prefix)
{
    if (plan->tuples) {
        Py_ssize_t n = PyTuple_GET_SIZE(obj);
        if (n < 2 || n > (Py_ssize_t)Py_ARRAY_LENGTH(plan->fields)) {
            return false;
        }
        for (Py_ssize_t i = 1; i < n; ++i) {
            if (!valid_field(PyTuple_GET_ITEM(obj, i), plan->fields[i])) {
                return false;
            }
        }
        if (plan->kind == PREFIX_PAIR) {
            PyObject *second = PyTuple_GET_ITEM(obj, 1);
            if (!_PyLong_IsCompact((PyLongObject *)second)) {
                return false;
            }
            uint32_t first = compact_int_object_key(PyTuple_GET_ITEM(obj, 0));
            uint32_t other = compact_int_object_key(second);
            uint32_t bias = (UINT32_C(1) << 30) - 32768;
            if (first - bias > UINT16_MAX || other - bias > UINT16_MAX) {
                return false;
            }
            *prefix = ((first - bias) << 16) | (other - bias);
            return true;
        }
        obj = PyTuple_GET_ITEM(obj, 0);
    }
    if (plan->kind == PREFIX_FLOAT) {
        double x = PyFloat_AS_DOUBLE(obj);
        if (isnan(x)) {
            return false;
        }
        /* Map both zeroes to the same key. Negative magnitudes run in
           reverse order, positive magnitudes follow them. */
        uint64_t bits;
        memcpy(&bits, &x, sizeof(bits));
        uint32_t high = x == 0 ? 0 : (uint32_t)(bits >> 32);
        *prefix = high ^ (high >> 31 ? UINT32_MAX : UINT32_C(0x80000000));
        return true;
    }
    if (plan->kind == PREFIX_STRING) {
        return string_prefix(obj, &plan->strings, prefix);
    }
    if (plan->kind == PREFIX_WIDE) {
        int overflow;
        long long value = PyLong_AsLongLongAndOverflow(obj, &overflow);
        if (overflow || value < INT32_MIN || value > INT32_MAX) {
            return false;
        }
        *prefix = (uint32_t)value ^ UINT32_C(0x80000000);
        return true;
    }
    *prefix = compact_int_object_key(obj);
    return true;
}

/* Sample adjacent pairs so already ordered data and long natural runs
 * retain the ordinary sort's cheap scan. */
static bool
prefix_is_useful(PyObject **keys, size_t size, const PrefixPlan *plan)
{
    uint32_t last;
    if (!sort_prefix(keys[size - 1], plan, &last)) {
        return false;
    }
    /* Require more than one change of direction. A single peak or
       valley is two cheap natural runs even when both slopes are long. */
    int direction = 0;
    unsigned changes = 0;
    uint64_t seen = 0;
    size_t step = (size - 1) / 16;
    for (size_t i = 0; i < 16 * step; i += step) {
        uint32_t a, b;
        if (!sort_prefix(keys[i], plan, &a) ||
            !sort_prefix(keys[i + 1], plan, &b)) {
            return false;
        }
        /* Reject low-cardinality inputs before allocating scratch. */
        seen |= UINT64_C(1) << ((a * UINT32_C(2654435769)) >> 26);
        if (a != b) {
            int next = a < b ? 1 : -1;
            changes += direction != 0 && direction != next;
            direction = next;
        }
    }
    /* Text often has a few common roots. Larger tie groups can still
       be sorted with the existing scratch space. */
    int minimum = plan->kind == PREFIX_STRING ? 4 : 10;
    return changes >= 2 && __builtin_popcountll(seen) >= minimum;
}

static inline PyObject *
prefix_object(const sortslice *slice, const uintptr_t base[2], uint32_t payload)
{
    return slice->values ? slice->keys[payload] : unpack_pointer(base, payload);
}

/* Full comparisons for the exact types validated during packing. These
 * never enter a user comparison while the list contains encoded slots. */
static inline Py_ssize_t
compare_field(PyObject *a, PyObject *b)
{
    assert(Py_TYPE(a) == Py_TYPE(b));
    if (a == b) {
        return 0;
    }
    if (PyUnicode_CheckExact(a)) {
        return PyUnicode_Compare(a, b);
    }
    if (PyLong_CheckExact(a)) {
        return _PyLong_Compare((PyLongObject *)a, (PyLongObject *)b);
    }
    assert(PyFloat_CheckExact(a));
    double x = PyFloat_AS_DOUBLE(a), y = PyFloat_AS_DOUBLE(b);
    return (x > y) - (x < y);
}

static int
tuple_fields_less(PyObject *a, PyObject *b, MergeState *ms)
{
    Py_ssize_t n = PyTuple_GET_SIZE(a);
    Py_ssize_t m = PyTuple_GET_SIZE(b);
    for (Py_ssize_t i = 0; i < n && i < m; ++i) {
        Py_ssize_t diff = compare_field(PyTuple_GET_ITEM(a, i),
                                        PyTuple_GET_ITEM(b, i));
        if (diff) {
            return diff < 0;
        }
    }
    return n < m;
}

typedef struct {
    const sortslice *slice;
    const uintptr_t *base;
    bool reverse;
    CompactIntRecord *scratch;
    const CompactIntKernels *kernels;
    MergeState *ms;
    int (*less)(PyObject *, PyObject *, MergeState *);
} TieSort;

static inline bool
comes_before(const TieSort *sort, uint64_t left, uint64_t right)
{
    PyObject *a = prefix_object(sort->slice, sort->base, (uint32_t)left);
    PyObject *b = prefix_object(sort->slice, sort->base, (uint32_t)right);
    return sort->reverse ? sort->less(b, a, sort->ms)
                         : sort->less(a, b, sort->ms);
}

/* A frequent prefix can cover thousands of strings. Use insertion sort
 * only for small groups, and reuse the packed merge buffer for the rest. */
static void
sort_ties(const TieSort *sort, CompactIntRecord *a, size_t n)
{
    if (n <= 16) {
        for (size_t i = 1; i < n; ++i) {
            uint64_t token = compact_int_load(a + i);
            size_t j = i;
            while (j) {
                uint64_t prev = compact_int_load(a + j - 1);
                if (!comes_before(sort, token, prev)) {
                    break;
                }
                compact_int_store(a + j, prev);
                --j;
            }
            compact_int_store(a + j, token);
        }
        return;
    }
    size_t mid = n / 2;
    sort_ties(sort, a, mid);
    sort_ties(sort, a + mid, n - mid);
    if (!comes_before(sort, compact_int_load(a + mid),
                      compact_int_load(a + mid - 1))) {
        return;
    }
    CompactIntRecord *left = sort->scratch;
    memcpy(left, a, mid * sizeof(*left));
    size_t i = 0, j = mid;
    CompactIntRecord *out = a;
    while (i < mid && j < n) {
        uint64_t x = compact_int_load(left + i);
        uint64_t y = compact_int_load(a + j);
        if (comes_before(sort, y, x)) {
            compact_int_store(out++, y);
            ++j;
        }
        else {
            compact_int_store(out++, x);
            ++i;
        }
    }
    memcpy(out, left + i, (mid - i) * sizeof(*left));
}

/* Several directories can each share a longer prefix than the whole
 * input. Reuse the same sorter inside a large text group. A partial
 * encoding is harmless: payloads have not moved and full comparisons
 * ignore the high word. */
static bool
repack_text(const TieSort *sort, CompactIntRecord *records, size_t size)
{
    PyObject *sample[16];
    for (size_t i = 0; i < Py_ARRAY_LENGTH(sample); ++i) {
        size_t pos = i * (size - 1) / (Py_ARRAY_LENGTH(sample) - 1);
        uint32_t payload = (uint32_t)compact_int_load(records + pos);
        sample[i] = prefix_object(sort->slice, sort->base, payload);
    }
    bool tuples = PyTuple_CheckExact(sample[0]);
    StringPlan plan;
    plan_strings(sample, Py_ARRAY_LENGTH(sample), tuples, &plan);
    if (plan.common_length == 0) {
        return false;
    }
    uint32_t first = 0;
    bool different = false;
    for (size_t i = 0; i < size; ++i) {
        uint32_t payload = (uint32_t)compact_int_load(records + i);
        PyObject *obj = prefix_object(sort->slice, sort->base, payload);
        PyObject *key = tuples ? PyTuple_GET_ITEM(obj, 0) : obj;
        uint32_t word;
        if (!string_prefix(key, &plan, &word)) {
            return false;
        }
        if (i == 0) {
            first = word;
        }
        different |= word != first;
        uint32_t prefix = sort->reverse ? ~word : word;
        compact_int_store(records + i, ((uint64_t)prefix << 32) | payload);
    }
    if (!different) {
        return false;
    }
    packed_powersort(records, size, sort->scratch, (size + 3) / 4,
                     sort->kernels);
    return true;
}

static bool
refine_prefixes(CompactIntRecord *records, size_t size, const TieSort *sort,
                size_t capacity, unsigned passes)
{
    for (size_t start = 0; start < size;) {
        uint32_t prefix = compact_int_key(records + start);
        size_t end = start + 1;
        while (end < size && compact_int_key(records + end) == prefix) {
            ++end;
        }
        size_t n = end - start;
        if (n == 2) {
            uint64_t a = compact_int_load(records + start);
            uint64_t b = compact_int_load(records + start + 1);
            if (comes_before(sort, b, a)) {
                compact_int_store(records + start, b);
                compact_int_store(records + start + 1, a);
            }
        }
        else if (n >= 256 && passes && repack_text(sort, records + start, n)) {
            if (!refine_prefixes(records + start, n, sort, capacity, passes - 1)) {
                return false;
            }
        }
        else if (n > 1) {
            if (n / 2 > capacity) {
                return false;
            }
            sort_ties(sort, records + start, n);
        }
        start = end;
    }
    return true;
}

static bool __attribute__((noinline))
prefix_sort(PyListObject *self, const sortslice *slice, size_t size,
            MergeState *ms, bool reverse)
{
    PrefixPlan plan = {0};
    PyObject *first = slice->keys[0];
    plan.tuples = ms->key_compare == unsafe_compact_int_tuple_compare ||
                  ms->key_compare == unsafe_tuple_compare;
    if (plan.tuples) {
        Py_ssize_t n = PyTuple_GET_SIZE(first);
        if (n < 2 || n > (Py_ssize_t)Py_ARRAY_LENGTH(plan.fields)) {
            return false;
        }
        /* Retain support for mixed-length integer pairs and triples. */
        plan.fields[2] = &PyLong_Type;
        for (Py_ssize_t i = 1; i < n; ++i) {
            plan.fields[i] = Py_TYPE(PyTuple_GET_ITEM(first, i));
        }
        first = PyTuple_GET_ITEM(first, 0);
    }
    int (*compare)(PyObject *, PyObject *, MergeState *) =
        plan.tuples ? ms->tuple_elem_compare : ms->key_compare;
    if (compare == unsafe_float_compare) {
        plan.kind = PREFIX_FLOAT;
    }
    else if (compare == unsafe_latin_compare ||
             compare == unsafe_latin_prefix_compare ||
             (compare == unsafe_object_compare && PyUnicode_CheckExact(first))) {
        plan.kind = PREFIX_STRING;
        if (!plan_strings(slice->keys, size, plan.tuples, &plan.strings)) {
            return false;
        }
    }
    else if (plan.tuples && compare == unsafe_long_compare) {
        plan.kind = plan.fields[1] == &PyLong_Type ? PREFIX_PAIR : PREFIX_INTEGER;
    }
    else if (plan.tuples && compare == unsafe_wide_long_compare) {
        plan.kind = PREFIX_WIDE;
    }
    else {
        return false;
    }
    const CompactIntKernels *kernels = compact_int_kernels();
    if (kernels == NULL || size > UINT32_MAX ||
        !compact_int_items_are_private(self)) {
        return false;
    }
    if (!prefix_is_useful(slice->keys, size, &plan)) {
        if (plan.kind != PREFIX_PAIR) {
            return false;
        }
        plan.kind = PREFIX_INTEGER;
        if (!prefix_is_useful(slice->keys, size, &plan)) {
            return false;
        }
    }

    /* With key=, keep the original keys for tie comparisons. The tokens
       carry indices into both keys and a side array of compressed values. */
    bool keyed = slice->values != NULL;
    PyObject **values = keyed ? slice->values : slice->keys;
    size_t capacity = (size + 3) / 4;
    size_t bytes = capacity * sizeof(CompactIntRecord);
    size_t extra = keyed ? size * sizeof(uint32_t) : 0;
    CompactIntRecord *scratch = PyMem_Malloc(bytes + extra);
    if (scratch == NULL) {
        return false;
    }
    if (!compact_int_items_are_private(self) ||
        (keyed && PyRefTracer_GetTracer(NULL) != NULL)) {
        PyMem_Free(scratch);
        return false;
    }
    uint32_t *saved = (uint32_t *)(scratch + capacity);
    uintptr_t window = (uintptr_t)values[0] & ~POINTER_WINDOW_MASK;
    uintptr_t base[2] = {window, window};
    CompactIntRecord *records = (CompactIntRecord *)values;
    size_t packed = 0;
    for (; packed < size; ++packed) {
        uint32_t prefix, payload;
        if (!sort_prefix(slice->keys[packed], &plan, &prefix) ||
            !pack_pointer(base, values[packed], &payload)) {
            break;
        }
        if (keyed) {
            saved[packed] = payload;
            payload = (uint32_t)packed;
        }
        uint32_t key = reverse ? ~prefix : prefix;
        compact_int_store(records + packed, ((uint64_t)key << 32) | payload);
    }
    bool done = false;
    if (packed == size) {
        packed_powersort(records, size, scratch, capacity, kernels);
        TieSort sort = {slice, base, reverse, scratch, kernels, ms,
                        plan.tuples ? tuple_fields_less : ms->key_compare};
        unsigned passes = plan.kind == PREFIX_STRING ? 2 : 0;
        done = refine_prefixes(records, size, &sort, capacity, passes);
    }
    for (size_t i = 0; i < packed; ++i) {
        uint32_t payload = (uint32_t)compact_int_load(records + i);
        if (keyed) {
            /* On fallback restore the original pairing with untouched keys. */
            payload = saved[done ? payload : i];
        }
        values[i] = unpack_pointer(base, payload);
    }
    PyMem_Free(scratch);
    return done;
}
