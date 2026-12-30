typedef struct {
    const void *common_data;
    int common_kind;
    Py_ssize_t common_length;
    int bits_per_char;
    bool use_radix84;
} StringPlan;

static inline bool
string_prefix(PyObject *str, const StringPlan *plan, uint32_t *prefix)
{
    int kind = PyUnicode_KIND(str);
    const void *data = PyUnicode_DATA(str);
    Py_ssize_t length = PyUnicode_GET_LENGTH(str);
    Py_ssize_t common = plan->common_length;
    if (common != 0) {
        /* Sampling suggests what to skip. Prove it for each packed key. */
        if (length < common) {
            return false;
        }
        if (kind == plan->common_kind) {
            if (memcmp(data, plan->common_data, common * kind) != 0) {
                return false;
            }
        }
        else {
            for (Py_ssize_t i = 0; i < common; ++i) {
                if (PyUnicode_READ(kind, data, i) !=
                    PyUnicode_READ(plan->common_kind, plan->common_data, i)) {
                    return false;
                }
            }
        }
    }

    /* Zero padding can tie a shorter string with a longer one. It cannot
       reverse their order, even if the longer string contains NULs.
       When a code point overflows its field, saturate the rest of the
       prefix so larger code points and their suffixes stay in order. */
    Py_ssize_t remaining = length - common;
    if (plan->use_radix84) {
        /* 84 is the largest radix whose fifth power fits in 32 bits.
           The interval '(' through '{' includes digits and both ASCII
           letter ranges. Outside it, round the entire suffix toward the
           corresponding endpoint. Full comparisons resolve ties. */
        uint32_t word = 0;
        for (int i = 0; i < 5; i++) {
            Py_UCS4 ch = i < length ? PyUnicode_READ(kind, data, i) : 0;
            if (ch < '(' || ch > '{') {
                uint32_t digit = ch < '(' ? 0 : 83;
                for (; i < 5; i++) {
                    word = word * 84 + digit;
                }
                break;
            }
            word = word * 84 + (ch - '(');
        }
        *prefix = word;
        return true;
    }

    if (plan->bits_per_char == 8) {
        Py_ssize_t count = Py_MIN(remaining, 4);
        uint32_t word = 0;
        if (kind == PyUnicode_1BYTE_KIND) {
            const Py_UCS1 *chars = (const Py_UCS1 *)data + common;
            if (count == 4) {
                memcpy(&word, chars, 4);
            }
            else {
                memcpy(&word, chars, count);
            }
#if PY_LITTLE_ENDIAN
            word = _Py_bswap32(word);
#endif
        }
        else {
            for (Py_ssize_t i = 0; i < count; ++i) {
                Py_UCS4 ch = PyUnicode_READ(kind, data, common + i);
                if (ch > UINT8_MAX) {
                    word |= UINT32_MAX >> (8 * i);
                    break;
                }
                word |= ch << (24 - 8 * i);
            }
        }
        *prefix = word;
        return true;
    }

    Py_UCS4 first = remaining > 0 ? PyUnicode_READ(kind, data, common) : 0;
    Py_UCS4 second = remaining > 1 ? PyUnicode_READ(kind, data, common + 1) : 0;
    if (plan->bits_per_char == 16) {
        *prefix = first > UINT16_MAX ? UINT32_MAX
                                   : (first << 16) | Py_MIN(second, (Py_UCS4)UINT16_MAX);
    }
    else {
        /* A full code point needs 21 bits. Use the remaining 11 for the
           high bits of the second point, preserving order across widths. */
        *prefix = (first << 11) | (second >> 10);
    }
    return true;
}

static bool
plan_strings(PyObject **keys, size_t size, bool tuples, StringPlan *plan)
{
    if (size == 0) {
        return false;
    }
    PyObject *reference = tuples ? PyTuple_GET_ITEM(keys[0], 0) : keys[0];
    int reference_kind = PyUnicode_KIND(reference);
    const void *reference_data = PyUnicode_DATA(reference);
    /* Bound the work devoted to matching unusually long shared prefixes. */
    Py_ssize_t common = Py_MIN(PyUnicode_GET_LENGTH(reference), 64);
    size_t step = Py_MAX(size / 32, (size_t)1);
    for (size_t i = 0; i < size - 1 && common != 0;) {
        i += Py_MIN(step, size - 1 - i);
        PyObject *str = tuples ? PyTuple_GET_ITEM(keys[i], 0) : keys[i];
        int kind = PyUnicode_KIND(str);
        const void *data = PyUnicode_DATA(str);
        common = Py_MIN(common, PyUnicode_GET_LENGTH(str));
        for (Py_ssize_t j = 0; j < common; ++j) {
            if (PyUnicode_READ(kind, data, j) !=
                PyUnicode_READ(reference_kind, reference_data, j)) {
                common = j;
                break;
            }
        }
    }

    /* Use the narrowest fields supported by the sampled distinguishing
       characters. The canonical storage kind may reflect later characters. */
    /* For dispersed identifiers, an extra character can avoid many
       ties. Keep the ordinary byte path for short or shared prefixes. */
    bool use_radix84 = !tuples && common == 0;
    int bits = 8;
    for (size_t i = 0;; i += Py_MIN(step, size - 1 - i)) {
        PyObject *str = tuples ? PyTuple_GET_ITEM(keys[i], 0) : keys[i];
        int kind = PyUnicode_KIND(str);
        if (use_radix84) {
            use_radix84 = (kind == PyUnicode_1BYTE_KIND &&
                           PyUnicode_GET_LENGTH(str) >= 5);
            for (int j = 0; use_radix84 && j < 5; j++) {
                Py_UCS1 ch = PyUnicode_1BYTE_DATA(str)[j];
                use_radix84 = ch >= '(' && ch <= '{';
            }
        }
        if (kind != PyUnicode_1BYTE_KIND) {
            const void *data = PyUnicode_DATA(str);
            Py_ssize_t count = Py_MIN(PyUnicode_GET_LENGTH(str) - common, 4);
            for (Py_ssize_t j = 0; j < count; ++j) {
                Py_UCS4 ch = PyUnicode_READ(kind, data, common + j);
                if (j < 2 && ch > UINT16_MAX) {
                    bits = 21;
                    break;
                }
                if (ch > UINT8_MAX) {
                    bits = 16;
                }
            }
        }
        if (i == size - 1 || bits == 21) {
            break;
        }
    }
    *plan = (StringPlan){
        .common_data = reference_data,
        .common_kind = reference_kind,
        .common_length = common,
        .bits_per_char = bits,
        .use_radix84 = use_radix84,
    };
    return true;
}
