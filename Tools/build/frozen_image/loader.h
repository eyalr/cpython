#include "pycore_code.h"
#include "pycore_unicodeobject.h"
#include "frozen_image_data.h"

// Only the generated index is interpreted here. The original buffer is
// retained for audit hooks and callers asking for the marshalled bytes.
// All edges lead to earlier entries in v, which owns one reference to
// each constructed object until the root is returned.
static PyObject *
load_index(PyInterpreterState *interp, const char *data, Py_ssize_t size,
           const uint16_t *p)
{
    if (PySys_Audit("marshal.loads", "y#", data, size) < 0) {
        return NULL;
    }
    unsigned n = *p++;
    PyObject **v = PyMem_Malloc(n * sizeof(*v));
    if (v == NULL) {
        return PyErr_NoMemory();
    }
    unsigned i = 0;
    PyObject *result = NULL;
    for (; i < n; i++) {
        PyObject *x;
        int type = *p++;
        switch (type) {
        case 'I': x = Py_NewRef(ids[*p++]); break;
        case 'N': x = Py_NewRef(Py_None); break;
        case 'T': x = Py_NewRef(Py_True); break;
        case 'F': x = Py_NewRef(Py_False); break;
        case '.': x = Py_NewRef(Py_Ellipsis); break;
        case 'i':
            x = PyLong_FromLong((int32_t)(p[0] | ((uint32_t)p[1] << 16)));
            p += 2;
            break;
        case 'l':
            x = PyLong_FromLongLong((int64_t)(p[0] | ((uint64_t)p[1] << 16) |
                    ((uint64_t)p[2] << 32) | ((uint64_t)p[3] << 48)));
            p += 4;
            break;
        case 's': case 'a': case 'A': case 'Z': case 'z': case 'u': case 't': {
            const char *ptr = (const char *)pool + p[0] + ((uint32_t)p[1] << 16);
            int len = p[2];
            p += 3;
            if (type == 's') {
                x = PyBytes_FromStringAndSize(ptr, len);
            }
            else {
                if (type == 'u' || type == 't') {
                    x = PyUnicode_DecodeUTF8(ptr, len, "surrogatepass");
                }
                else {
                    x = PyUnicode_FromKindAndData(PyUnicode_1BYTE_KIND, ptr, len);
                }
                if (x && (type == 'Z' || type == 'A' || type == 't')) {
                    _PyUnicode_InternImmortal(interp, &x);
                }
            }
            break;
        }
        case '(': case '>': {
            int count = *p++;
            x = PyTuple_New(count);
            if (x == NULL) {
                goto done;
            }
            for (int j = 0; j < count; j++) {
                PyTuple_SET_ITEM(x, j, Py_NewRef(v[*p++]));
            }
            if (type == '>') {
                PyObject *fs = PyFrozenSet_New(x);
                Py_DECREF(x);
                x = fs;
            }
            break;
        }
        case ':':
            x = PySlice_New(v[p[0]], v[p[1]], v[p[2]]);
            p += 3;
            break;
        case 'c': {
            struct _PyCodeConstructor con = {
                .argcount = p[0], .posonlyargcount = p[1], .kwonlyargcount = p[2],
                .stacksize = p[3], .flags = p[4] | ((uint32_t)p[5] << 16),
                .firstlineno = p[6], .code = v[p[7]], .consts = v[p[8]], .names = v[p[9]],
                .localsplusnames = v[p[10]], .localspluskinds = v[p[11]],
                .filename = v[p[12]], .name = v[p[13]], .qualname = v[p[14]],
                .linetable = v[p[15]], .exceptiontable = v[p[16]],
            };
            if (_PyCode_Validate(&con) < 0) {
                goto done;
            }
            x = (PyObject *)_PyCode_New(&con);
            p += 17;
            break;
        }
        default: Py_UNREACHABLE();
        }
        if (x == NULL) {
            goto done;
        }
        v[i] = x;
    }
    result = v[--i];
done:
    while (i) {
        Py_DECREF(v[--i]);
    }
    PyMem_Free(v);
    return result;
}
