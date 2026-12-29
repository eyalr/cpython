/* Instantiated once per vector width by list_sort_compact_int.h. */
static inline COMPACT_MERGE_TARGET __attribute__((always_inline)) void
COMPACT_MERGE_INLINE(CompactIntRecord *out,
                     const CompactIntRecord *left, size_t nl,
                     const CompactIntRecord *right, size_t nr,
                     bool back)
{
    int step = back ? -1 : 1;
    Py_ssize_t head = back ? -1 : 0;
    Py_ssize_t window = back ? -COMPACT_MERGE_WIDTH : 0;
    while (nl >= COMPACT_MERGE_WIDTH && nr >= COMPACT_MERGE_WIDTH) {
        size_t ltake = COMPACT_MERGE_WINDOW(out + window, left + window,
                                            right + window, back);
        size_t rtake = COMPACT_MERGE_WIDTH - ltake;
        if (ltake == COMPACT_MERGE_WIDTH) {
            ltake = compact_int_gallop(left, nl, compact_int_key(right + head),
                                      back, !back, COMPACT_MERGE_WIDTH);
            Py_ssize_t offset = back ? -(Py_ssize_t)ltake : 0;
            memmove(out + offset, left + offset, ltake * sizeof(*left));
        }
        else if (rtake == COMPACT_MERGE_WIDTH) {
            rtake = compact_int_gallop(right, nr, compact_int_key(left + head),
                                      back, back, COMPACT_MERGE_WIDTH);
            Py_ssize_t offset = back ? -(Py_ssize_t)rtake : 0;
            memmove(out + offset, right + offset, rtake * sizeof(*right));
        }
        left += step * (Py_ssize_t)ltake;
        right += step * (Py_ssize_t)rtake;
        out += step * (Py_ssize_t)(ltake + rtake);
        nl -= ltake;
        nr -= rtake;
    }
    while (nl && nr) {
        if (compact_int_wins(compact_int_key(left + head),
                             compact_int_key(right + head), back, !back)) {
            compact_int_store(out + head, compact_int_load(left + head));
            left += step;
            --nl;
        }
        else {
            compact_int_store(out + head, compact_int_load(right + head));
            right += step;
            --nr;
        }
        out += step;
    }
    size_t remaining = nl + nr;
    const CompactIntRecord *rest = nl ? left : right;
    Py_ssize_t offset = back ? -(Py_ssize_t)remaining : 0;
    memmove(out + offset, rest + offset, remaining * sizeof(*rest));
}

static COMPACT_MERGE_TARGET void
COMPACT_MERGE_KERNEL(CompactIntRecord *out,
                     const CompactIntRecord *left, size_t nl,
                     const CompactIntRecord *right, size_t nr,
                     bool back)
{
    if (back) {
        COMPACT_MERGE_INLINE(out, left, nl, right, nr, true);
    }
    else {
        COMPACT_MERGE_INLINE(out, left, nl, right, nr, false);
    }
}
