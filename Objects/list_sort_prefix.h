/* Stable sorting by monotone prefixes. Distinct prefixes settle the
 * comparison. Within a tie, compare the original keys before publishing
 * any values. Only accept types whose comparisons cannot call Python. */
typedef enum {
    PREFIX_FLOAT, PREFIX_LATIN, PREFIX_TUPLE, PREFIX_PAIR
} PrefixKind;

static inline bool
sort_prefix(PyObject *obj, PrefixKind kind, uint32_t *prefix)
{
    if (kind == PREFIX_FLOAT) {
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
    if (kind == PREFIX_LATIN) {
        /* Zero padding may tie a shorter string with a longer one. */
        Py_ssize_t n = PyUnicode_GET_LENGTH(obj);
        const Py_UCS1 *s = PyUnicode_1BYTE_DATA(obj);
        uint32_t word = 0;
        if (n >= 4) {
            memcpy(&word, s, 4);
        }
        else {
            memcpy(&word, s, n);
        }
        *prefix = _Py_bswap32(word);
        return true;
    }

    Py_ssize_t n = PyTuple_GET_SIZE(obj);
    if (n < 2 || n > 3) {
        return false;
    }
    for (Py_ssize_t i = 1; i < n; i++) {
        PyObject *field = PyTuple_GET_ITEM(obj, i);
        if (!PyLong_CheckExact(field) ||
            !_PyLong_IsCompact((PyLongObject *)field)) {
            return false;
        }
    }
    uint32_t first = compact_int_object_key(PyTuple_GET_ITEM(obj, 0));
    if (kind == PREFIX_PAIR) {
        /* When the leading fields fit, both contribute to the prefix. */
        uint32_t second = compact_int_object_key(PyTuple_GET_ITEM(obj, 1));
        uint32_t bias = (UINT32_C(1) << 30) - 32768;
        if (first - bias > UINT16_MAX || second - bias > UINT16_MAX) {
            return false;
        }
        *prefix = ((first - bias) << 16) | (second - bias);
    }
    else {
        *prefix = first;
    }
    return true;
}

/* Sample adjacent pairs so already ordered data and long natural runs
 * retain the ordinary sort's cheap scan. */
static bool
prefix_is_useful(PyObject **keys, size_t size, PrefixKind kind)
{
    uint32_t last;
    if (!sort_prefix(keys[size - 1], kind, &last)) {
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
        if (!sort_prefix(keys[i], kind, &a) ||
            !sort_prefix(keys[i + 1], kind, &b)) {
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
    return changes >= 2 && __builtin_popcountll(seen) >= 10;
}

static inline PyObject *
prefix_object(const sortslice *slice, const uintptr_t base[2], uint32_t payload)
{
    return slice->values ? slice->keys[payload] : unpack_pointer(base, payload);
}

static bool
refine_prefixes(CompactIntRecord *records, size_t size, const sortslice *slice,
                const uintptr_t base[2], MergeState *ms, bool reverse)
{
    for (size_t start = 0; start < size;) {
        uint32_t prefix = compact_int_key(records + start);
        size_t end = start + 1;
        while (end < size && compact_int_key(records + end) == prefix) {
            ++end;
        }
        /* Bound insertion work. The stable prefix permutation is also
           a valid starting order for the ordinary stable sort. */
        if (end - start > 64) {
            return false;
        }
        for (size_t i = start + 1; i < end; ++i) {
            uint64_t token = compact_int_load(records + i);
            PyObject *item = prefix_object(slice, base, (uint32_t)token);
            size_t j = i;
            while (j > start) {
                uint64_t prev = compact_int_load(records + j - 1);
                PyObject *other = prefix_object(slice, base, (uint32_t)prev);
                int before = reverse ? ms->key_compare(other, item, ms)
                                     : ms->key_compare(item, other, ms);
                assert(before >= 0);
                if (!before) {
                    break;
                }
                compact_int_store(records + j, prev);
                --j;
            }
            compact_int_store(records + j, token);
        }
        start = end;
    }
    return true;
}

static bool __attribute__((noinline))
prefix_sort(PyListObject *self, const sortslice *slice, size_t size,
            MergeState *ms, bool reverse)
{
    PrefixKind kind;
    if (ms->key_compare == unsafe_float_compare) {
        kind = PREFIX_FLOAT;
    }
    else if (ms->key_compare == unsafe_latin_compare ||
             ms->key_compare == unsafe_latin_prefix_compare) {
        kind = PREFIX_LATIN;
    }
    else if (ms->key_compare == unsafe_compact_int_tuple_compare) {
        kind = PREFIX_PAIR;
    }
    else {
        return false;
    }
    const CompactIntKernels *kernels = compact_int_kernels();
    if (kernels == NULL || size > UINT32_MAX ||
        !compact_int_items_are_private(self)) {
        return false;
    }
    if (!prefix_is_useful(slice->keys, size, kind)) {
        if (kind != PREFIX_PAIR ||
            !prefix_is_useful(slice->keys, size, PREFIX_TUPLE)) {
            return false;
        }
        kind = PREFIX_TUPLE;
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
    uintptr_t first = (uintptr_t)values[0] & ~POINTER_WINDOW_MASK;
    uintptr_t base[2] = {first, first};
    CompactIntRecord *records = (CompactIntRecord *)values;
    size_t packed = 0;
    for (; packed < size; ++packed) {
        uint32_t prefix, payload;
        if (!sort_prefix(slice->keys[packed], kind, &prefix) ||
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
        done = refine_prefixes(records, size, slice, base, ms, reverse);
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
