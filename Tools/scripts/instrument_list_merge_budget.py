#!/usr/bin/env python3
"""Print an instrumented copy of Objects/listobject.c for merge experiments.

Build separately from any timing samples. Set PYLIST_MEASURE_N to the size of
one sort to print its trimmed run sizes, heap requests and pointer writes to
stderr. The stack buffer and separate key projection array are excluded from
heap request counts. Writes to merge scratch and paired values are counted.
"""

from pathlib import Path
import re
import sys


def instrument(source):
    source = source.replace(
        '    Py_ssize_t min_gallop;\n\n    Py_ssize_t listlen;',
        '''    Py_ssize_t min_gallop;
    int measure;
    Py_ssize_t measure_peak;
    Py_ssize_t measure_requests;
    unsigned long long measure_writes;
    unsigned long long measure_rotate_writes;

    Py_ssize_t listlen;''', 1,
    )
    source = source.replace(
        '    ms->listlen = list_size;\n',
        '''    ms->listlen = list_size;
    const char *measure = getenv("PYLIST_MEASURE_N");
    ms->measure = measure != NULL && strtoll(measure, NULL, 10) == list_size;
    ms->measure_peak = 0;
    ms->measure_requests = 0;
    ms->measure_writes = 0;
    ms->measure_rotate_writes = 0;
''', 1,
    )
    source = source.replace(
        '    multiplier = ms->a.values != NULL ? 2 : 1;\n',
        '''    multiplier = ms->a.values != NULL ? 2 : 1;
    if (ms->measure) {
        ms->measure_requests++;
        ms->measure_peak = Py_MAX(ms->measure_peak, need * multiplier);
    }
''', 1,
    )
    start = source.index('\nmerge_lo(')
    end = source.index('\n/*', source.index('    return 0;\n}', source.index('\nmerge_hi(')))
    bodies = source[start:end]
    calls = re.compile(r'^( +)sortslice_(memcpy|memmove|copy\w*)\(([^;]*)\);$', re.M)

    def count_writes(match):
        indent, name, arguments = match.groups()
        count = arguments.rsplit(', ', 1)[-1] if name.startswith('mem') else '1'
        return (f'{indent}{{\n    {match[0]}\n'
                f'{indent}    if (ms->measure) {{\n'
                f'{indent}        ms->measure_writes += ({count}) * '
                '(ms->a.values != NULL ? 2 : 1);\n'
                f'{indent}    }}\n{indent}}}')

    source = source[:start] + calls.sub(count_writes, bodies) + source[end:]
    source = source.replace(
        '    if (nb <= 0)\n        return nb;\n',
        '''    if (ms->measure) {
        fprintf(stderr, "trim %zd %zd\\n", na, nb);
    }
    if (nb <= 0)
        return nb;
''', 1,
    )
    source = source.replace(
        '        PyObject **right = base + Py_MAX(na, nb);\n',
        '''        PyObject **right = base + Py_MAX(na, nb);
        if (ms->measure) {
            ms->measure_rotate_writes += 2ULL * n;
        }
''', 1,
    )
    source = source.replace(
        '    size_t right = (size_t)nb * sizeof(PyObject *);\n',
        '''    size_t right = (size_t)nb * sizeof(PyObject *);
    if (ms->measure) {
        ms->measure_rotate_writes += (unsigned long long)na + nb + Py_MIN(na, nb);
    }
''', 1,
    )
    source = source.replace(
        '    merge_freemem(&ms);\n',
        '''    if (ms.measure) {
        fprintf(stderr, "peak_slots %zd requests %zd merge_writes %llu rotate_writes %llu\\n",
                ms.measure_peak, ms.measure_requests, ms.measure_writes,
                ms.measure_rotate_writes);
    }
    merge_freemem(&ms);
''', 1,
    )
    if source.count('fprintf(stderr, "trim ') != 1 or source.count('fprintf(stderr, "peak_slots ') != 1:
        raise ValueError('unrecognized list sort implementation')
    return source


if __name__ == '__main__':
    print(instrument(Path(sys.argv[1]).read_text(encoding='utf-8')), end='')
