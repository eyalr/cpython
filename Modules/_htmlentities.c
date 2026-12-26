/* Optional accelerator for the HTML5 entity table. */

#include "Python.h"
#include "pycore_dict.h"          // _PyDict_FromItems()

#include <stdint.h>

#include "_htmlentities_data.h"

#define HTML5_CACHE_SIZE 64

typedef struct {
    PyObject *values[HTML5_CACHE_SIZE];
    uint16_t indices[HTML5_CACHE_SIZE];
} HTMLState;

static PyObject *
entity_value(Py_ssize_t index)
{
    uint32_t packed = entity_values[index];
    Py_UCS4 first = packed & ((1U << 21) - 1);
    Py_UCS4 second = entity_second_chars[packed >> 21];
    if (second == 0) {
        return PyUnicode_FromOrdinal(first);
    }
    Py_UCS4 pair[2] = {first, second};
    return PyUnicode_FromKindAndData(PyUnicode_4BYTE_KIND, pair, 2);
}

static PyObject *
lookup_value(PyObject *module, uint16_t index)
{
    /* Single Latin-1 characters already have a runtime cache. */
    if (entity_values[index] < 256) {
        return PyUnicode_FromOrdinal(entity_values[index]);
    }

    HTMLState *state = PyModule_GetState(module);
    assert(state != NULL);
    unsigned int slot = index & (HTML5_CACHE_SIZE - 1);
    PyObject *result = NULL;
    Py_BEGIN_CRITICAL_SECTION(module);
    if (state->values[slot] != NULL && state->indices[slot] == index) {
        result = Py_NewRef(state->values[slot]);
    }
    Py_END_CRITICAL_SECTION();
    if (result != NULL) {
        return result;
    }

    result = entity_value(index);
    if (result == NULL) {
        return NULL;
    }
    PyObject *previous;
    Py_BEGIN_CRITICAL_SECTION(module);
    previous = state->values[slot];
    state->values[slot] = Py_NewRef(result);
    state->indices[slot] = index;
    Py_END_CRITICAL_SECTION();
    Py_XDECREF(previous);
    return result;
}

static Py_ssize_t
entity_name(Py_ssize_t index, const unsigned char **name)
{
    uint16_t start = index == 0 ? 0 : entity_records[index - 1].name_end;
    *name = entity_names + start;
    return entity_records[index].name_end - start;
}

static PyObject *
create_html5(PyObject *module, PyObject *Py_UNUSED(ignored))
{
    const Py_ssize_t entity_count = Py_ARRAY_LENGTH(entity_records);
    const Py_ssize_t value_count = Py_ARRAY_LENGTH(entity_values);
    PyObject **keys = PyMem_New(PyObject *, 2 * entity_count + value_count);
    if (keys == NULL) {
        return PyErr_NoMemory();
    }
    PyObject **values = keys + entity_count;
    PyObject **distinct = values + entity_count;

    PyObject *result = NULL;
    Py_ssize_t value_index = 0;
    Py_ssize_t key_index = 0;
    for (; value_index < value_count; value_index++) {
        PyObject *value = entity_value(value_index);
        if (value == NULL) {
            goto done;
        }
        distinct[value_index] = value;
    }

    uint16_t start = 0;
    for (; key_index < entity_count; key_index++) {
        uint16_t end = entity_records[key_index].name_end;
        PyObject *key = PyUnicode_FromKindAndData(
            PyUnicode_1BYTE_KIND, entity_names + start, end - start);
        if (key == NULL) {
            goto done;
        }
        /* The compiler interns the ASCII identifier-like keys in the Python
           literal. Keep the same behavior for names without semicolons. */
        if (entity_names[end - 1] != ';') {
            PyUnicode_InternInPlace(&key);
        }
        keys[key_index] = key;
        values[key_index] = distinct[entity_records[key_index].value_index];
        start = end;
    }

    result = _PyDict_FromItems(keys, 1, values, 1, entity_count);

done:
    for (Py_ssize_t i = 0; i < key_index; i++) {
        Py_DECREF(keys[i]);
    }
    for (Py_ssize_t i = 0; i < value_index; i++) {
        Py_DECREF(distinct[i]);
    }
    PyMem_Free(keys);
    return result;
}

static uint16_t
find_exact(const unsigned char *query, Py_ssize_t len)
{
    uint16_t common = common_entity(query, len);
    if (common != UINT16_MAX) {
        return common;
    }
    uint32_t hash = 2166136261U;
    for (Py_ssize_t i = 0; i < len; i++) {
        hash = (hash ^ query[i]) * 16777619U;
    }
    const uint32_t mask = Py_ARRAY_LENGTH(exact_entities) - 1;
    uint32_t slot = hash & mask;
    while (exact_entities[slot] != 0) {
        uint16_t index = exact_entities[slot] - 1;
        const unsigned char *name;
        Py_ssize_t size = entity_name(index, &name);
        if (size == len && memcmp(name, query, size) == 0) {
            return index;
        }
        slot = (slot + 1) & mask;
    }
    return UINT16_MAX;
}

static uint16_t
find_predecessor(const unsigned char *query, Py_ssize_t limit)
{
    Py_ssize_t low = 0;
    Py_ssize_t high = Py_ARRAY_LENGTH(sorted_entities);
    while (low < high) {
        Py_ssize_t middle = low + (high - low) / 2;
        const unsigned char *name;
        Py_ssize_t size = entity_name(sorted_entities[middle].record, &name);
        int order = memcmp(name, query, Py_MIN(size, limit));
        if (order < 0 || (order == 0 && size <= limit)) {
            low = middle + 1;
        }
        else {
            high = middle;
        }
    }

    return low == 0 ? UINT16_MAX : low - 1;
}

static PyObject *
has_named(PyObject *module, PyObject *input)
{
    if (!PyUnicode_Check(input)) {
        PyErr_SetString(PyExc_TypeError, "expected a string");
        return NULL;
    }
    Py_ssize_t len = PyUnicode_GET_LENGTH(input);
    if (len > HTML5_MAX_NAME_LENGTH || !PyUnicode_IS_ASCII(input)) {
        Py_RETURN_FALSE;
    }
    const unsigned char *query = PyUnicode_1BYTE_DATA(input);
    return PyBool_FromLong(find_exact(query, len) != UINT16_MAX);
}

static PyObject *
replace_named(PyObject *module, PyObject *input)
{
    if (!PyUnicode_Check(input)) {
        PyErr_SetString(PyExc_TypeError, "expected a string");
        return NULL;
    }
    Py_ssize_t length = PyUnicode_GET_LENGTH(input);
    Py_ssize_t limit = Py_MIN(length, HTML5_MAX_NAME_LENGTH);
    const unsigned char *query;
    unsigned char buffer[HTML5_MAX_NAME_LENGTH];
    int kind = PyUnicode_KIND(input);
    if (kind == PyUnicode_1BYTE_KIND) {
        query = PyUnicode_1BYTE_DATA(input);
    }
    else {
        const void *data = PyUnicode_DATA(input);
        for (Py_ssize_t i = 0; i < limit; i++) {
            Py_UCS4 ch = PyUnicode_READ(kind, data, i);
            buffer[i] = ch < 128 ? ch : 255;
        }
        query = buffer;
    }

    /* Any table key that is a prefix of the query must also be a prefix
       of the greatest table key that is less than or equal to the query. */
    if (limit == length && PyUnicode_IS_ASCII(input)) {
        uint16_t index = find_exact(query, limit);
        if (index != UINT16_MAX) {
            return lookup_value(module, entity_records[index].value_index);
        }
    }
    uint16_t candidate = find_predecessor(query, limit);
    while (candidate != UINT16_MAX) {
        uint16_t index = sorted_entities[candidate].record;
        const unsigned char *name;
        Py_ssize_t size = entity_name(index, &name);
        if (size <= limit && memcmp(name, query, size) == 0) {
            PyObject *value = lookup_value(module, entity_records[index].value_index);
            if (value == NULL || size == length) {
                return value;
            }
            PyObject *tail = PyUnicode_Substring(input, size, length);
            if (tail == NULL) {
                Py_DECREF(value);
                return NULL;
            }
            PyObject *result = PyUnicode_Concat(value, tail);
            Py_DECREF(tail);
            Py_DECREF(value);
            return result;
        }
        candidate = sorted_entities[candidate].parent;
    }
    return PyUnicode_FromFormat("&%U", input);
}

static PyMethodDef htmlentities_methods[] = {
    {"_create_html5", create_html5, METH_NOARGS, NULL},
    {"_replace_named", replace_named, METH_O, NULL},
    {"_has_named", has_named, METH_O, NULL},
    {NULL, NULL}
};

static PyModuleDef_Slot htmlentities_slots[] = {
    _Py_ABI_SLOT,
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL}
};

static int
htmlentities_traverse(PyObject *module, visitproc visit, void *arg)
{
    HTMLState *state = PyModule_GetState(module);
    if (state != NULL) {
        for (size_t i = 0; i < HTML5_CACHE_SIZE; i++) {
            Py_VISIT(state->values[i]);
        }
    }
    return 0;
}

static int
htmlentities_clear(PyObject *module)
{
    HTMLState *state = PyModule_GetState(module);
    if (state != NULL) {
        for (size_t i = 0; i < HTML5_CACHE_SIZE; i++) {
            Py_CLEAR(state->values[i]);
        }
    }
    return 0;
}

static void
htmlentities_free(void *module)
{
    htmlentities_clear((PyObject *)module);
}

static struct PyModuleDef htmlentities_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_htmlentities",
    .m_size = sizeof(HTMLState),
    .m_methods = htmlentities_methods,
    .m_slots = htmlentities_slots,
    .m_traverse = htmlentities_traverse,
    .m_clear = htmlentities_clear,
    .m_free = htmlentities_free,
};

PyMODINIT_FUNC
PyInit__htmlentities(void)
{
    return PyModuleDef_Init(&htmlentities_module);
}
