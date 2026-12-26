#include "Python.h"
#include "pycore_fileutils.h"     // _Py_write_noraise()
#include "pycore_gc.h"            // PyGC_Head
#include "pycore_hashtable.h"     // _Py_hashtable_t
#include "pycore_initconfig.h"    // _PyStatus_NO_MEMORY()
#include "pycore_interpframe.h"   // _PyInterpreterFrame
#include "pycore_lock.h"          // PyMutex_LockFlags()
#include "pycore_object.h"        // _PyType_PreHeaderSize()
#include "pycore_pymem.h"         // _Py_tracemalloc_config
#include "pycore_pystate.h"       // _PyInterpreterGuard_TryAcquire()
#include "pycore_runtime.h"       // _Py_ID()
#include "pycore_traceback.h"     // _Py_DumpHexadecimal()

#include <stdlib.h>               // malloc()

#define tracemalloc_config _PyRuntime.tracemalloc.config

_Py_DECLARE_STR(anon_unknown, "<unknown>");

/* Forward declaration */
static void* raw_malloc(size_t size);
static void raw_free(void *ptr);
static int _PyTraceMalloc_TraceRef(PyObject *op, PyRefTracerEvent event,
                                   void* Py_UNUSED(ignore));

#ifdef Py_DEBUG
#  define TRACE_DEBUG
#endif

#define TO_PTR(key) ((const void *)(uintptr_t)(key))
#define FROM_PTR(key) ((uintptr_t)(key))

#define allocators _PyRuntime.tracemalloc.allocators


/* This lock protects the trace tables. It is acquired by threads which may
   not have an attached thread state, such as tracemalloc_free() called from
   PyMem_RawFree(): tracing never acquires the GIL nor attaches a thread
   state. */
#define tables_lock _PyRuntime.tracemalloc.tables_lock
#define TABLES_LOCK() PyMutex_LockFlags(&tables_lock, _Py_LOCK_DONT_DETACH)
#define TABLES_UNLOCK() PyMutex_Unlock(&tables_lock)


#define DEFAULT_DOMAIN 0

typedef struct tracemalloc_frame frame_t;
typedef struct tracemalloc_traceback traceback_t;

/* Filename used when the Python frame filename cannot be captured */
static const char tracemalloc_unknown_filename[] = "<unknown>";
#define UNKNOWN_FILENAME tracemalloc_unknown_filename

#define TRACEBACK_SIZE(NFRAME) \
        (sizeof(traceback_t) + sizeof(frame_t) * (NFRAME))

static const int MAX_NFRAME = UINT16_MAX;


#define tracemalloc_empty_traceback _PyRuntime.tracemalloc.empty_traceback


/* Trace of a memory block */
typedef struct {
    /* Size of the memory block in bytes */
    size_t size;

    /* Traceback where the memory block was allocated */
    traceback_t *traceback;
} trace_t;


#define tracemalloc_traced_memory _PyRuntime.tracemalloc.traced_memory
#define tracemalloc_peak_traced_memory _PyRuntime.tracemalloc.peak_traced_memory
#define tracemalloc_filenames _PyRuntime.tracemalloc.filenames
#define tracemalloc_traceback _PyRuntime.tracemalloc.traceback
#define tracemalloc_tracebacks _PyRuntime.tracemalloc.tracebacks
#define tracemalloc_traces _PyRuntime.tracemalloc.traces
#define tracemalloc_domains _PyRuntime.tracemalloc.domains


#ifdef TRACE_DEBUG
static void
tracemalloc_error(const char *format, ...)
{
    va_list ap;
    fprintf(stderr, "tracemalloc: ");
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fprintf(stderr, "\n");
    fflush(stderr);
}
#endif


#define tracemalloc_reentrant_key _PyRuntime.tracemalloc.reentrant_key

/* Any non-NULL pointer can be used */
#define REENTRANT Py_True

static int
get_reentrant(void)
{
    assert(PyThread_tss_is_created(&tracemalloc_reentrant_key));

    void *ptr = PyThread_tss_get(&tracemalloc_reentrant_key);
    if (ptr != NULL) {
        assert(ptr == REENTRANT);
        return 1;
    }
    else {
        return 0;
    }
}

static void
set_reentrant(int reentrant)
{
    assert(reentrant == 0 || reentrant == 1);
    assert(PyThread_tss_is_created(&tracemalloc_reentrant_key));

    if (reentrant) {
        assert(!get_reentrant());
        PyThread_tss_set(&tracemalloc_reentrant_key, REENTRANT);
    }
    else {
        assert(get_reentrant());
        PyThread_tss_set(&tracemalloc_reentrant_key, NULL);
    }
}


static Py_uhash_t
hashtable_hash_filename(const void *key)
{
    const char *filename = (const char *)key;
    return (Py_uhash_t)Py_HashBuffer(filename, (Py_ssize_t)strlen(filename));
}


static int
hashtable_compare_filename(const void *key1, const void *key2)
{
    const char *filename1 = (const char *)key1;
    const char *filename2 = (const char *)key2;
    return (strcmp(filename1, filename2) == 0);
}


static Py_uhash_t
hashtable_hash_uint(const void *key_raw)
{
    unsigned int key = (unsigned int)FROM_PTR(key_raw);
    return (Py_uhash_t)key;
}


static _Py_hashtable_t *
hashtable_new(_Py_hashtable_hash_func hash_func,
              _Py_hashtable_compare_func compare_func,
              _Py_hashtable_destroy_func key_destroy_func,
              _Py_hashtable_destroy_func value_destroy_func)
{
    _Py_hashtable_allocator_t hashtable_alloc = {malloc, free};
    return _Py_hashtable_new_full(hash_func, compare_func,
                                  key_destroy_func, value_destroy_func,
                                  &hashtable_alloc);
}


static void*
raw_malloc(size_t size)
{
    return allocators.raw.malloc(allocators.raw.ctx, size);
}

static void
raw_free(void *ptr)
{
    allocators.raw.free(allocators.raw.ctx, ptr);
}


/* Encode a str object to a NUL terminated UTF-8 (surrogatepass) string,
   without using the Python C API. Return NULL on allocation failure. */
static char *
tracemalloc_encode_filename(PyObject *obj)
{
    int kind = PyUnicode_KIND(obj);
    const void *data = PyUnicode_DATA(obj);
    Py_ssize_t length = PyUnicode_GET_LENGTH(obj);

    // worst case: 4 UTF-8 bytes per code point, plus the NUL terminator
    if ((size_t)length > (SIZE_MAX - 1) / 4) {
        return NULL;
    }
    char *buffer = raw_malloc((size_t)length * 4 + 1);
    if (buffer == NULL) {
        return NULL;
    }

    char *p = buffer;
    for (Py_ssize_t i = 0; i < length; i++) {
        Py_UCS4 ch = PyUnicode_READ(kind, data, i);
        if (ch < 0x80) {
            *p++ = (char)ch;
        }
        else if (ch < 0x800) {
            *p++ = (char)(0xc0 | (ch >> 6));
            *p++ = (char)(0x80 | (ch & 0x3f));
        }
        else if (ch < 0x10000) {
            *p++ = (char)(0xe0 | (ch >> 12));
            *p++ = (char)(0x80 | ((ch >> 6) & 0x3f));
            *p++ = (char)(0x80 | (ch & 0x3f));
        }
        else {
            *p++ = (char)(0xf0 | (ch >> 18));
            *p++ = (char)(0x80 | ((ch >> 12) & 0x3f));
            *p++ = (char)(0x80 | ((ch >> 6) & 0x3f));
            *p++ = (char)(0x80 | (ch & 0x3f));
        }
    }
    *p = '\0';
    return buffer;
}


/* Intern a str object in the tracemalloc_filenames hash table as a NUL
   terminated UTF-8 string. Return NULL on allocation failure.
   The caller must hold the TABLES_LOCK(). */
static const char *
tracemalloc_intern_filename(PyObject *obj)
{
    assert(PyUnicode_Check(obj));

    const char *utf8;
    char *encoded = NULL;
    if (PyUnicode_IS_COMPACT_ASCII(obj)) {
        // ASCII string data is valid UTF-8 and is NUL terminated
        utf8 = (const char *)PyUnicode_DATA(obj);
    }
    else {
        encoded = tracemalloc_encode_filename(obj);
        if (encoded == NULL) {
            return NULL;
        }
        utf8 = encoded;
    }

    const char *result;
    _Py_hashtable_entry_t *entry;
    entry = _Py_hashtable_get_entry(tracemalloc_filenames, utf8);
    if (entry != NULL) {
        result = (const char *)entry->key;
    }
    else {
        size_t size = strlen(utf8) + 1;
        char *filename = raw_malloc(size);
        if (filename == NULL) {
            raw_free(encoded);
            return NULL;
        }
        memcpy(filename, utf8, size);

        if (_Py_hashtable_set(tracemalloc_filenames, filename, NULL) < 0) {
            raw_free(filename);
            raw_free(encoded);
            return NULL;
        }
        result = filename;
    }
    raw_free(encoded);
    return result;
}


static Py_uhash_t
hashtable_hash_traceback(const void *key)
{
    const traceback_t *traceback = (const traceback_t *)key;
    return traceback->hash;
}


static int
hashtable_compare_traceback(const void *key1, const void *key2)
{
    const traceback_t *traceback1 = (const traceback_t *)key1;
    const traceback_t *traceback2 = (const traceback_t *)key2;

    if (traceback1->nframe != traceback2->nframe) {
        return 0;
    }
    if (traceback1->total_nframe != traceback2->total_nframe) {
        return 0;
    }

    for (int i=0; i < traceback1->nframe; i++) {
        const frame_t *frame1 = &traceback1->frames[i];
        const frame_t *frame2 = &traceback2->frames[i];

        if (frame1->lineno != frame2->lineno) {
            return 0;
        }
        // Filenames are interned: compare by pointer
        if (frame1->filename != frame2->filename) {
            return 0;
        }
    }
    return 1;
}


static void
tracemalloc_get_frame(_PyInterpreterFrame *pyframe, frame_t *frame)
{
    assert(PyStackRef_CodeCheck(pyframe->f_executable));
    frame->filename = UNKNOWN_FILENAME;

    int lineno = -1;
    PyCodeObject *code = _PyFrame_GetCode(pyframe);
    // PyUnstable_InterpreterFrame_GetLine() cannot but used, since it uses
    // a critical section which can trigger a deadlock.
    int lasti = _PyFrame_SafeGetLasti(pyframe);
    if (lasti >= 0) {
        lineno = _PyCode_SafeAddr2Line(code, lasti);
    }
    if (lineno < 0) {
        lineno = 0;
    }
    frame->lineno = (unsigned int)lineno;

    PyObject *filename = code->co_filename;
    if (filename == NULL) {
#ifdef TRACE_DEBUG
        tracemalloc_error("failed to get the filename of the code object");
#endif
        return;
    }

    if (!PyUnicode_Check(filename)) {
#ifdef TRACE_DEBUG
        tracemalloc_error("filename is not a unicode string");
#endif
        return;
    }

    /* intern the filename */
    const char *filename_copy = tracemalloc_intern_filename(filename);
    if (filename_copy == NULL) {
#ifdef TRACE_DEBUG
        tracemalloc_error("failed to intern the filename");
#endif
        return;
    }

    frame->filename = filename_copy;
}


static Py_uhash_t
traceback_hash(traceback_t *traceback)
{
    /* code based on tuple_hash() of Objects/tupleobject.c */
    Py_uhash_t x, y;  /* Unsigned for defined overflow behavior. */
    int len = traceback->nframe;
    Py_uhash_t mult = PyHASH_MULTIPLIER;
    frame_t *frame;

    x = 0x345678UL;
    frame = traceback->frames;
    while (--len >= 0) {
        // Filenames are interned: hash the pointer
        y = (Py_uhash_t)Py_HashPointer(frame->filename);
        y ^= (Py_uhash_t)frame->lineno;
        frame++;

        x = (x ^ y) * mult;
        /* the cast might truncate len; that doesn't change hash stability */
        mult += (Py_uhash_t)(82520UL + len + len);
    }
    x ^= traceback->total_nframe;
    x += 97531UL;
    return x;
}


static void
traceback_get_frames(traceback_t *traceback, PyThreadState *tstate)
{
    _PyInterpreterFrame *pyframe = _PyThreadState_GetFrame(tstate);
    while (pyframe) {
        if (traceback->nframe < tracemalloc_config.max_nframe) {
            tracemalloc_get_frame(pyframe, &traceback->frames[traceback->nframe]);
            assert(traceback->frames[traceback->nframe].filename != NULL);
            traceback->nframe++;
        }
        if (traceback->total_nframe < UINT16_MAX) {
            traceback->total_nframe++;
        }
        pyframe = _PyFrame_GetFirstComplete(pyframe->previous);
    }
}


static traceback_t *
traceback_new(void)
{
    traceback_t *traceback;
    _Py_hashtable_entry_t *entry;

    // Capturing a traceback needs a thread state to walk the frame stack,
    // but the thread state doesn't need to be attached: only the thread
    // itself pushes and pops its own frames, and no Python object is used
    // or modified. If not attached (e.g. the GIL was released), fall back
    // to the thread state most recently bound to the thread, if any.
    int detached = 0;
    PyInterpreterGuard guard = {NULL};
    PyThreadState *tstate = _PyThreadState_GET();
    if (tstate == NULL) {
        if (_PyInterpreterGuard_TryAcquire(_PyInterpreterState_Main(),
                                           &guard) < 0) {
            return tracemalloc_empty_traceback;
        }
        detached = 1;
        tstate = PyGILState_GetThisThreadState();
        if (tstate == NULL) {
            // the thread never had a thread state: no frames to capture
            _PyInterpreterGuard_Release(&guard);
            return tracemalloc_empty_traceback;
        }
    }

    /* get frames */
    traceback = tracemalloc_traceback;
    traceback->nframe = 0;
    traceback->total_nframe = 0;
    traceback_get_frames(traceback, tstate);
    if (detached) {
        _PyInterpreterGuard_Release(&guard);
    }
    if (traceback->nframe == 0) {
        return tracemalloc_empty_traceback;
    }
    traceback->hash = traceback_hash(traceback);

    /* intern the traceback */
    entry = _Py_hashtable_get_entry(tracemalloc_tracebacks, traceback);
    if (entry != NULL) {
        traceback = (traceback_t *)entry->key;
    }
    else {
        traceback_t *copy;
        size_t traceback_size;

        traceback_size = TRACEBACK_SIZE(traceback->nframe);

        copy = raw_malloc(traceback_size);
        if (copy == NULL) {
#ifdef TRACE_DEBUG
            tracemalloc_error("failed to intern the traceback: malloc failed");
#endif
            return NULL;
        }
        memcpy(copy, traceback, traceback_size);

        if (_Py_hashtable_set(tracemalloc_tracebacks, copy, NULL) < 0) {
            raw_free(copy);
#ifdef TRACE_DEBUG
            tracemalloc_error("failed to intern the traceback: putdata failed");
#endif
            return NULL;
        }
        traceback = copy;
    }
    return traceback;
}


static _Py_hashtable_t*
tracemalloc_create_traces_table(void)
{
    return hashtable_new(_Py_hashtable_hash_ptr,
                         _Py_hashtable_compare_direct,
                         NULL, raw_free);
}


/* The default domain packs trace records in blocks. Rehashing only allocates
   a new array of bucket pointers. All access is under tables_lock except
   initialization and finalization. */
typedef struct address_entry {
    uintptr_t address;
    trace_t trace;
    struct address_entry *next;
    struct address_entry **previous_link;
} address_entry_t;

typedef struct address_block {
    struct address_block *previous;
    size_t capacity;
    size_t used;
    address_entry_t entries[];
} address_block_t;

typedef struct tracemalloc_address_table {
    address_block_t *last;
    address_block_t *spare;
    address_entry_t **buckets;
    size_t bucket_count;
    size_t used;
    size_t entry_bytes;
} address_table_t;

enum {
    ADDRESS_BUCKET_MIN_SIZE = 16,
    ADDRESS_ENTRY_START_SIZE = 4,
    ADDRESS_ENTRY_MAX_SIZE = 128,
};

static size_t
address_hash(uintptr_t address)
{
    // Aligned addresses still need nonzero low bits for bucket selection.
    uintptr_t hash = address ^ (address >> 4);
    hash ^= hash >> 10;
    return (size_t)(hash ^ (hash >> 21));
}

static address_entry_t **
address_bucket_at(const address_table_t *table, uintptr_t address)
{
    size_t index = address_hash(address) & (table->bucket_count - 1);
    return &table->buckets[index];
}

static void
address_entry_link(address_entry_t **link, address_entry_t *entry)
{
    entry->next = *link;
    entry->previous_link = link;
    if (entry->next != NULL) {
        entry->next->previous_link = &entry->next;
    }
    *link = entry;
}

static void
address_entry_unlink(address_entry_t *entry)
{
    *entry->previous_link = entry->next;
    if (entry->next != NULL) {
        entry->next->previous_link = entry->previous_link;
    }
}

static int
address_table_resize(address_table_t *table, size_t bucket_count)
{
    if (bucket_count > SIZE_MAX / sizeof(*table->buckets)) {
        return -1;
    }
    address_entry_t **buckets = calloc(bucket_count, sizeof(*buckets));
    if (buckets == NULL) {
        return -1;
    }
    size_t mask = bucket_count - 1;
    for (address_block_t *block = table->last; block != NULL;
         block = block->previous)
    {
        for (size_t i = 0; i < block->used; i++) {
            address_entry_t *entry = &block->entries[i];
            size_t index = address_hash(entry->address) & mask;
            address_entry_link(&buckets[index], entry);
        }
    }
    free(table->buckets);
    table->buckets = buckets;
    table->bucket_count = bucket_count;
    return 0;
}

static size_t
address_block_size(size_t capacity)
{
    return sizeof(address_block_t) + capacity * sizeof(address_entry_t);
}

static address_entry_t *
address_table_append(address_table_t *table)
{
    address_block_t *block = table->last;
    if (block == NULL || block->used == block->capacity) {
        size_t capacity = ADDRESS_ENTRY_START_SIZE;
        if (block != NULL) {
            capacity = Py_MIN(2 * block->capacity,
                              (size_t)ADDRESS_ENTRY_MAX_SIZE);
        }
        if (table->spare != NULL && table->spare->capacity == capacity) {
            block = table->spare;
            table->spare = NULL;
        }
        else {
            size_t bytes = address_block_size(capacity);
            block = malloc(bytes);
            if (block == NULL) {
                return NULL;
            }
            table->entry_bytes += bytes;
            block->capacity = capacity;
        }
        block->previous = table->last;
        block->used = 0;
        table->last = block;
    }
    table->used++;
    return &block->entries[block->used++];
}

static address_entry_t *
address_find_entry(address_entry_t *entry, uintptr_t address)
{
    while (entry != NULL && entry->address != address) {
        entry = entry->next;
    }
    return entry;
}

static trace_t *
address_table_get(const address_table_t *table, uintptr_t address)
{
    if (table->bucket_count == 0) {
        return NULL;
    }
    address_entry_t *entry = *address_bucket_at(table, address);
    entry = address_find_entry(entry, address);
    return entry != NULL ? &entry->trace : NULL;
}

static trace_t *
address_table_get_or_insert(address_table_t *table, uintptr_t address)
{
    if (table->bucket_count == 0 &&
        address_table_resize(table, ADDRESS_BUCKET_MIN_SIZE) < 0)
    {
        return NULL;
    }
    address_entry_t **bucket = address_bucket_at(table, address);
    address_entry_t *entry = address_find_entry(*bucket, address);
    if (entry != NULL) {
        return &entry->trace;
    }

    // Grow at a load of 1.5 entries per bucket. The records stay in place
    // while their bucket links are rebuilt.
    if (table->used >= table->bucket_count + table->bucket_count / 2) {
        if (address_table_resize(table, table->bucket_count * 2) < 0) {
            return NULL;
        }
        bucket = address_bucket_at(table, address);
    }
    entry = address_table_append(table);
    if (entry == NULL) {
        return NULL;
    }
    entry->address = address;
    entry->trace.size = 0;
    address_entry_link(bucket, entry);
    return &entry->trace;
}

static size_t
address_table_remove(address_table_t *table, uintptr_t address)
{
    if (table->bucket_count == 0) {
        return 0;
    }
    address_entry_t *entry = *address_bucket_at(table, address);
    entry = address_find_entry(entry, address);
    if (entry == NULL) {
        return 0;
    }
    size_t size = entry->trace.size;
    address_entry_unlink(entry);

    // Fill the hole from the last record and repair its chain links. Keeping
    // records packed releases full blocks regardless of deletion order.
    address_block_t *block = table->last;
    address_entry_t *last = &block->entries[--block->used];
    if (entry != last) {
        *entry = *last;
        *entry->previous_link = entry;
        if (entry->next != NULL) {
            entry->next->previous_link = &entry->next;
        }
    }
    table->used--;
    if (block->used == 0) {
        table->last = block->previous;
        if (table->spare != NULL) {
            table->entry_bytes -= address_block_size(table->spare->capacity);
            free(table->spare);
        }
        table->spare = block;
    }

    // The record blocks shrink independently. Keep bucket resizing infrequent
    // when the workload alternates between allocating and freeing records.
    if (table->bucket_count > ADDRESS_BUCKET_MIN_SIZE &&
        table->used <= table->bucket_count / 8)
    {
        (void)address_table_resize(table, table->bucket_count / 2);
    }
    return size;
}

static void
address_table_clear(address_table_t *table)
{
    address_block_t *block = table->last;
    while (block != NULL) {
        address_block_t *previous = block->previous;
        free(block);
        block = previous;
    }
    free(table->spare);
    free(table->buckets);
    *table = (address_table_t){0};
}

static size_t
address_table_size(const address_table_t *table)
{
    return sizeof(*table) + table->entry_bytes +
           table->bucket_count * sizeof(*table->buckets);
}


static void
tracemalloc_destroy_domain(void *value)
{
    _Py_hashtable_t *ht = (_Py_hashtable_t*)value;
    _Py_hashtable_destroy(ht);
}


static _Py_hashtable_t*
tracemalloc_create_domains_table(void)
{
    return hashtable_new(hashtable_hash_uint,
                         _Py_hashtable_compare_direct,
                         NULL,
                         tracemalloc_destroy_domain);
}


static void
tracemalloc_remove_trace_unlocked(unsigned int domain, uintptr_t ptr)
{
    assert(tracemalloc_config.tracing);

    size_t size;
    if (domain == DEFAULT_DOMAIN) {
        size = address_table_remove(tracemalloc_traces, ptr);
    }
    else {
        _Py_hashtable_t *traces = _Py_hashtable_get(tracemalloc_domains,
                                                   TO_PTR(domain));
        if (traces == NULL) {
            return;
        }
        trace_t *trace = _Py_hashtable_steal(traces, TO_PTR(ptr));
        if (trace == NULL) {
            return;
        }
        size = trace->size;
        raw_free(trace);
    }
    assert(tracemalloc_traced_memory >= size);
    tracemalloc_traced_memory -= size;
}

#define REMOVE_TRACE(ptr) \
    tracemalloc_remove_trace_unlocked(DEFAULT_DOMAIN, (uintptr_t)(ptr))


static trace_t *
tracemalloc_get_or_insert_domain_trace(unsigned int domain, uintptr_t ptr)
{
    _Py_hashtable_t *traces = _Py_hashtable_get(tracemalloc_domains,
                                               TO_PTR(domain));
    if (traces == NULL) {
        traces = tracemalloc_create_traces_table();
        if (traces == NULL) {
            return NULL;
        }

        if (_Py_hashtable_set(tracemalloc_domains, TO_PTR(domain), traces) < 0) {
            _Py_hashtable_destroy(traces);
            return NULL;
        }
    }

    trace_t *trace = _Py_hashtable_get(traces, TO_PTR(ptr));
    if (trace == NULL) {
        trace = raw_malloc(sizeof(trace_t));
        if (trace == NULL) {
            return NULL;
        }
        trace->size = 0;
        if (_Py_hashtable_set(traces, TO_PTR(ptr), trace) < 0) {
            raw_free(trace);
            return NULL;
        }
    }
    return trace;
}

static int
tracemalloc_add_trace_unlocked(unsigned int domain, uintptr_t ptr,
                               size_t size)
{
    assert(tracemalloc_config.tracing);

    traceback_t *traceback = traceback_new();
    if (traceback == NULL) {
        return -1;
    }

    trace_t *trace = domain == DEFAULT_DOMAIN
        ? address_table_get_or_insert(tracemalloc_traces, ptr)
        : tracemalloc_get_or_insert_domain_trace(domain, ptr);
    if (trace == NULL) {
        return -1;
    }

    assert(tracemalloc_traced_memory >= trace->size);
    tracemalloc_traced_memory -= trace->size;
    trace->size = size;
    trace->traceback = traceback;

    assert(tracemalloc_traced_memory <= SIZE_MAX - size);
    tracemalloc_traced_memory += size;
    if (tracemalloc_traced_memory > tracemalloc_peak_traced_memory) {
        tracemalloc_peak_traced_memory = tracemalloc_traced_memory;
    }
    return 0;
}

#define ADD_TRACE(ptr, size) \
    tracemalloc_add_trace_unlocked(DEFAULT_DOMAIN, (uintptr_t)(ptr), size)


static void*
tracemalloc_alloc(int use_calloc, void *ctx, size_t nelem, size_t elsize)
{
    assert(elsize == 0 || nelem <= SIZE_MAX / elsize);

    int reentrant = get_reentrant();

    // Ignore reentrant call.
    //
    // For example, PyObject_Malloc() calls
    // PyMem_Malloc() for allocations larger than 512 bytes: don't trace the
    // same memory allocation twice.
    if (!reentrant) {
        set_reentrant(1);
    }

    PyMemAllocatorEx *alloc = (PyMemAllocatorEx *)ctx;
    void *ptr;
    if (use_calloc) {
        ptr = alloc->calloc(alloc->ctx, nelem, elsize);
    }
    else {
        ptr = alloc->malloc(alloc->ctx, nelem * elsize);
    }

    if (ptr == NULL) {
        goto done;
    }
    if (reentrant) {
        goto done;
    }

    TABLES_LOCK();

    if (tracemalloc_config.tracing) {
        if (ADD_TRACE(ptr, nelem * elsize) < 0) {
            // Failed to allocate a trace for the new memory block
            alloc->free(alloc->ctx, ptr);
            ptr = NULL;
        }
    }
    // else: gh-128679: tracemalloc.stop() was called by another thread

    TABLES_UNLOCK();

done:
    if (!reentrant) {
        set_reentrant(0);
    }
    return ptr;
}


static void*
tracemalloc_realloc(void *ctx, void *ptr, size_t new_size)
{
    int reentrant = get_reentrant();

    // Ignore reentrant call. PyObjet_Realloc() calls PyMem_Realloc() for
    // allocations larger than 512 bytes: don't trace the same memory block
    // twice.
    if (!reentrant) {
        set_reentrant(1);
    }

    PyMemAllocatorEx *alloc = (PyMemAllocatorEx *)ctx;
    void *ptr2 = alloc->realloc(alloc->ctx, ptr, new_size);

    if (ptr2 == NULL) {
        goto done;
    }
    if (reentrant) {
        goto done;
    }

    TABLES_LOCK();

    if (!tracemalloc_config.tracing) {
        // gh-128679: tracemalloc.stop() was called by another thread
        goto unlock;
    }

    if (ptr != NULL) {
        // An existing memory block has been resized

        // tracemalloc_add_trace_unlocked() updates the trace if there is
        // already a trace at address ptr2.
        if (ptr2 != ptr) {
            REMOVE_TRACE(ptr);
        }

        if (ADD_TRACE(ptr2, new_size) < 0) {
            // Memory allocation failed. The error cannot be reported to the
            // caller, because realloc() already have shrunk the memory block
            // and so removed bytes.
            //
            // This case is very unlikely: a hash entry has just been released,
            // so the hash table should have at least one free entry.
            //
            // The table lock ensures that no other thread touched the trace
            // tables in the meantime.
            Py_FatalError("tracemalloc_realloc() failed to allocate a trace");
        }
    }
    else {
        // New allocation

        if (ADD_TRACE(ptr2, new_size) < 0) {
            // Failed to allocate a trace for the new memory block
            alloc->free(alloc->ctx, ptr2);
            ptr2 = NULL;
        }
    }

unlock:
    TABLES_UNLOCK();

done:
    if (!reentrant) {
        set_reentrant(0);
    }
    return ptr2;
}


static void
tracemalloc_free(void *ctx, void *ptr)
{
    if (ptr == NULL) {
        return;
    }

    PyMemAllocatorEx *alloc = (PyMemAllocatorEx *)ctx;
    alloc->free(alloc->ctx, ptr);

    if (get_reentrant()) {
        return;
    }

    TABLES_LOCK();

    if (tracemalloc_config.tracing) {
        REMOVE_TRACE(ptr);
    }
    // else: gh-128679: tracemalloc.stop() was called by another thread

    TABLES_UNLOCK();
}


static void*
tracemalloc_malloc(void *ctx, size_t size)
{
    return tracemalloc_alloc(0, ctx, 1, size);
}


static void*
tracemalloc_calloc(void *ctx, size_t nelem, size_t elsize)
{
    return tracemalloc_alloc(1, ctx, nelem, elsize);
}


static void
tracemalloc_clear_traces_unlocked(void)
{
    set_reentrant(1);

    address_table_clear(tracemalloc_traces);
    _Py_hashtable_clear(tracemalloc_domains);
    _Py_hashtable_clear(tracemalloc_tracebacks);
    _Py_hashtable_clear(tracemalloc_filenames);

    tracemalloc_traced_memory = 0;
    tracemalloc_peak_traced_memory = 0;

    set_reentrant(0);
}


PyStatus
_PyTraceMalloc_Init(void)
{
    assert(tracemalloc_config.initialized == TRACEMALLOC_NOT_INITIALIZED);

    PyMem_GetAllocator(PYMEM_DOMAIN_RAW, &allocators.raw);

    if (PyThread_tss_create(&tracemalloc_reentrant_key) != 0) {
        return _PyStatus_NO_MEMORY();
    }

    tracemalloc_filenames = hashtable_new(hashtable_hash_filename,
                                          hashtable_compare_filename,
                                          raw_free, NULL);

    tracemalloc_tracebacks = hashtable_new(hashtable_hash_traceback,
                                           hashtable_compare_traceback,
                                           raw_free, NULL);

    tracemalloc_traces = calloc(1, sizeof(*tracemalloc_traces));
    tracemalloc_domains = tracemalloc_create_domains_table();

    if (tracemalloc_filenames == NULL || tracemalloc_tracebacks == NULL
       || tracemalloc_traces == NULL || tracemalloc_domains == NULL)
    {
        return _PyStatus_NO_MEMORY();
    }

    assert(tracemalloc_empty_traceback == NULL);
    tracemalloc_empty_traceback = raw_malloc(TRACEBACK_SIZE(1));
    if (tracemalloc_empty_traceback  == NULL) {
        return _PyStatus_NO_MEMORY();
    }

    tracemalloc_empty_traceback->nframe = 1;
    tracemalloc_empty_traceback->total_nframe = 1;
    tracemalloc_empty_traceback->frames[0].filename = UNKNOWN_FILENAME;
    tracemalloc_empty_traceback->frames[0].lineno = 0;
    tracemalloc_empty_traceback->hash = traceback_hash(tracemalloc_empty_traceback);

    tracemalloc_config.initialized = TRACEMALLOC_INITIALIZED;
    return _PyStatus_OK();
}


static void
tracemalloc_deinit(void)
{
    if (tracemalloc_config.initialized != TRACEMALLOC_INITIALIZED)
        return;
    tracemalloc_config.initialized = TRACEMALLOC_FINALIZED;

    _PyTraceMalloc_Stop();

    /* destroy hash tables */
    _Py_hashtable_destroy(tracemalloc_domains);
    address_table_clear(tracemalloc_traces);
    free(tracemalloc_traces);
    _Py_hashtable_destroy(tracemalloc_tracebacks);
    _Py_hashtable_destroy(tracemalloc_filenames);

    PyThread_tss_delete(&tracemalloc_reentrant_key);

    raw_free(tracemalloc_empty_traceback);
    tracemalloc_empty_traceback = NULL;
}


int
_PyTraceMalloc_Start(int max_nframe)
{
    if (max_nframe < 1 || max_nframe > MAX_NFRAME) {
        PyErr_Format(PyExc_ValueError,
                     "the number of frames must be in range [1; %i]",
                     MAX_NFRAME);
        return -1;
    }

    if (_PyTraceMalloc_IsTracing()) {
        /* hooks already installed: do nothing */
        return 0;
    }

    tracemalloc_config.max_nframe = max_nframe;

    /* allocate a buffer to store a new traceback */
    size_t size = TRACEBACK_SIZE(max_nframe);
    assert(tracemalloc_traceback == NULL);
    tracemalloc_traceback = raw_malloc(size);
    if (tracemalloc_traceback == NULL) {
        PyErr_NoMemory();
        return -1;
    }

    PyMemAllocatorEx alloc;
    alloc.malloc = tracemalloc_malloc;
    alloc.calloc = tracemalloc_calloc;
    alloc.realloc = tracemalloc_realloc;
    alloc.free = tracemalloc_free;

    alloc.ctx = &allocators.raw;
    PyMem_GetAllocator(PYMEM_DOMAIN_RAW, &allocators.raw);
    PyMem_SetAllocator(PYMEM_DOMAIN_RAW, &alloc);

    alloc.ctx = &allocators.mem;
    PyMem_GetAllocator(PYMEM_DOMAIN_MEM, &allocators.mem);
    PyMem_SetAllocator(PYMEM_DOMAIN_MEM, &alloc);

    alloc.ctx = &allocators.obj;
    PyMem_GetAllocator(PYMEM_DOMAIN_OBJ, &allocators.obj);
    PyMem_SetAllocator(PYMEM_DOMAIN_OBJ, &alloc);

    if (PyRefTracer_SetTracer(_PyTraceMalloc_TraceRef, NULL) < 0) {
        return -1;
    }

    /* everything is ready: start tracing Python memory allocations */
    TABLES_LOCK();
    _Py_atomic_store_int_relaxed(&tracemalloc_config.tracing, 1);
    TABLES_UNLOCK();

    return 0;
}


void
_PyTraceMalloc_Stop(void)
{
    TABLES_LOCK();

    if (!tracemalloc_config.tracing) {
        TABLES_UNLOCK();
        return;
    }

    /* stop tracing Python memory allocations */
    _Py_atomic_store_int_relaxed(&tracemalloc_config.tracing, 0);

    /* unregister the hook on memory allocators */
    PyMem_SetAllocator(PYMEM_DOMAIN_RAW, &allocators.raw);
    PyMem_SetAllocator(PYMEM_DOMAIN_MEM, &allocators.mem);
    PyMem_SetAllocator(PYMEM_DOMAIN_OBJ, &allocators.obj);

    tracemalloc_clear_traces_unlocked();

    /* release memory */
    raw_free(tracemalloc_traceback);
    tracemalloc_traceback = NULL;

    TABLES_UNLOCK();

    // Call it after TABLES_UNLOCK() since it calls _PyEval_StopTheWorldAll()
    // which would lead to a deadlock with TABLES_LOCK() which doesn't detach
    // the thread state.
    (void)PyRefTracer_SetTracer(NULL, NULL);
}



/* Convert an interned filename to a str object. intern_filenames
   (const char* => str object, can be NULL) shares the str objects. */
static PyObject*
filename_to_pyobject(const char *filename, _Py_hashtable_t *intern_filenames)
{
    PyObject *filename_obj;
    if (intern_filenames != NULL) {
        filename_obj = _Py_hashtable_get(intern_filenames, filename);
        if (filename_obj != NULL) {
            return Py_NewRef(filename_obj);
        }
    }

    if (filename == UNKNOWN_FILENAME) {
        filename_obj = Py_NewRef(&_Py_STR(anon_unknown));
    }
    else {
        filename_obj = PyUnicode_DecodeUTF8(filename,
                                            (Py_ssize_t)strlen(filename),
                                            "surrogatepass");
        if (filename_obj == NULL) {
            return NULL;
        }
    }

    if (intern_filenames != NULL) {
        if (_Py_hashtable_set(intern_filenames, filename, filename_obj) < 0) {
            Py_DECREF(filename_obj);
            PyErr_NoMemory();
            return NULL;
        }
        /* intern_filenames keeps a new reference to filename_obj */
        Py_INCREF(filename_obj);
    }
    return filename_obj;
}


static PyObject*
frame_to_pyobject(frame_t *frame, _Py_hashtable_t *intern_filenames)
{
    assert(get_reentrant());

    PyObject *filename_obj = filename_to_pyobject(frame->filename,
                                                  intern_filenames);
    if (filename_obj == NULL) {
        return NULL;
    }

    PyObject *frame_obj = PyTuple_New(2);
    if (frame_obj == NULL) {
        Py_DECREF(filename_obj);
        return NULL;
    }

    PyTuple_SET_ITEM(frame_obj, 0, filename_obj);

    PyObject *lineno_obj = PyLong_FromUnsignedLong(frame->lineno);
    if (lineno_obj == NULL) {
        Py_DECREF(frame_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(frame_obj, 1, lineno_obj);

    return frame_obj;
}


static PyObject*
traceback_to_pyobject(traceback_t *traceback, _Py_hashtable_t *intern_table,
                      _Py_hashtable_t *intern_filenames)
{
    PyObject *frames;
    if (intern_table != NULL) {
        frames = _Py_hashtable_get(intern_table, (const void *)traceback);
        if (frames) {
            return Py_NewRef(frames);
        }
    }

    frames = PyTuple_New(traceback->nframe);
    if (frames == NULL) {
        return NULL;
    }

    for (int i=0; i < traceback->nframe; i++) {
        PyObject *frame = frame_to_pyobject(&traceback->frames[i],
                                            intern_filenames);
        if (frame == NULL) {
            Py_DECREF(frames);
            return NULL;
        }
        PyTuple_SET_ITEM(frames, i, frame);
    }

    if (intern_table != NULL) {
        if (_Py_hashtable_set(intern_table, traceback, frames) < 0) {
            Py_DECREF(frames);
            PyErr_NoMemory();
            return NULL;
        }
        /* intern_table keeps a new reference to frames */
        Py_INCREF(frames);
    }
    return frames;
}


static PyObject*
trace_to_pyobject(unsigned int domain, const trace_t *trace,
                  _Py_hashtable_t *intern_tracebacks,
                  _Py_hashtable_t *intern_filenames)
{
    assert(get_reentrant());

    PyObject *trace_obj = PyTuple_New(4);
    if (trace_obj == NULL) {
        return NULL;
    }

    PyObject *obj = PyLong_FromSize_t(domain);
    if (obj == NULL) {
        Py_DECREF(trace_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(trace_obj, 0, obj);

    obj = PyLong_FromSize_t(trace->size);
    if (obj == NULL) {
        Py_DECREF(trace_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(trace_obj, 1, obj);

    obj = traceback_to_pyobject(trace->traceback, intern_tracebacks,
                                intern_filenames);
    if (obj == NULL) {
        Py_DECREF(trace_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(trace_obj, 2, obj);

    obj = PyLong_FromUnsignedLong(trace->traceback->total_nframe);
    if (obj == NULL) {
        Py_DECREF(trace_obj);
        return NULL;
    }
    PyTuple_SET_ITEM(trace_obj, 3, obj);

    return trace_obj;
}


typedef struct {
    trace_t *traces;
    size_t traces_len;
    _Py_hashtable_t *domains;
    _Py_hashtable_t *tracebacks;
    _Py_hashtable_t *filenames;
    PyObject *list;
    unsigned int domain;
} get_traces_t;


static int
tracemalloc_copy_trace(_Py_hashtable_t *traces,
                       const void *key, const void *value,
                       void *user_data)
{
    _Py_hashtable_t *traces2 = (_Py_hashtable_t *)user_data;
    trace_t *trace = (trace_t *)value;

    trace_t *trace2 = raw_malloc(sizeof(trace_t));
    if (trace2 == NULL) {
        return -1;
    }
    *trace2 = *trace;
    if (_Py_hashtable_set(traces2, key, trace2) < 0) {
        raw_free(trace2);
        return -1;
    }
    return 0;
}


static _Py_hashtable_t*
tracemalloc_copy_traces(_Py_hashtable_t *traces)
{
    _Py_hashtable_t *traces2 = tracemalloc_create_traces_table();
    if (traces2 == NULL) {
        return NULL;
    }

    int err = _Py_hashtable_foreach(traces,
                                    tracemalloc_copy_trace,
                                    traces2);
    if (err) {
        _Py_hashtable_destroy(traces2);
        return NULL;
    }
    return traces2;
}


static int
tracemalloc_copy_default_traces(const address_table_t *table,
                                get_traces_t *get_traces)
{
    if (table->used == 0) {
        return 0;
    }
    // Snapshot entries only need the size and traceback. A packed copy also
    // lets Python object creation proceed without traversing the live table.
    trace_t *copy = raw_malloc(table->used * sizeof(*copy));
    if (copy == NULL) {
        return -1;
    }
    size_t used = 0;
    for (const address_block_t *block = table->last; block != NULL;
         block = block->previous)
    {
        for (size_t i = 0; i < block->used; i++) {
            copy[used++] = block->entries[i].trace;
        }
    }
    assert(used == table->used);
    get_traces->traces = copy;
    get_traces->traces_len = used;
    return 0;
}


static int
tracemalloc_copy_domain(_Py_hashtable_t *domains,
                        const void *key, const void *value,
                        void *user_data)
{
    _Py_hashtable_t *domains2 = (_Py_hashtable_t *)user_data;
    unsigned int domain = (unsigned int)FROM_PTR(key);
    _Py_hashtable_t *traces = (_Py_hashtable_t *)value;

    _Py_hashtable_t *traces2 = tracemalloc_copy_traces(traces);
    if (traces2 == NULL) {
        return -1;
    }
    if (_Py_hashtable_set(domains2, TO_PTR(domain), traces2) < 0) {
        _Py_hashtable_destroy(traces2);
        return -1;
    }
    return 0;
}


static _Py_hashtable_t*
tracemalloc_copy_domains(_Py_hashtable_t *domains)
{
    _Py_hashtable_t *domains2 = tracemalloc_create_domains_table();
    if (domains2 == NULL) {
        return NULL;
    }

    int err = _Py_hashtable_foreach(domains,
                                    tracemalloc_copy_domain,
                                    domains2);
    if (err) {
        _Py_hashtable_destroy(domains2);
        return NULL;
    }
    return domains2;
}


static int
tracemalloc_append_trace(get_traces_t *get_traces, const trace_t *trace)
{
    PyObject *tuple = trace_to_pyobject(get_traces->domain, trace,
                                        get_traces->tracebacks,
                                        get_traces->filenames);
    if (tuple == NULL) {
        return 1;
    }

    int res = PyList_Append(get_traces->list, tuple);
    Py_DECREF(tuple);
    if (res < 0) {
        return 1;
    }
    return 0;
}


static int
tracemalloc_get_traces_fill(_Py_hashtable_t *traces,
                            const void *key, const void *value,
                            void *user_data)
{
    return tracemalloc_append_trace(user_data, value);
}


static int
tracemalloc_get_traces_domain(_Py_hashtable_t *domains,
                              const void *key, const void *value,
                              void *user_data)
{
    get_traces_t *get_traces = user_data;
    unsigned int domain = (unsigned int)FROM_PTR(key);
    _Py_hashtable_t *traces = (_Py_hashtable_t *)value;

    get_traces->domain = domain;
    return _Py_hashtable_foreach(traces,
                                 tracemalloc_get_traces_fill,
                                 get_traces);
}


static void
tracemalloc_pyobject_decref(void *value)
{
    PyObject *obj = (PyObject *)value;
    Py_DECREF(obj);
}


static traceback_t*
tracemalloc_get_traceback_unlocked(unsigned int domain, uintptr_t ptr)
{
    if (!tracemalloc_config.tracing) {
        return NULL;
    }

    trace_t *trace;
    if (domain == DEFAULT_DOMAIN) {
        trace = address_table_get(tracemalloc_traces, ptr);
    }
    else {
        _Py_hashtable_t *traces = _Py_hashtable_get(tracemalloc_domains,
                                                   TO_PTR(domain));
        if (traces == NULL) {
            return NULL;
        }
        trace = _Py_hashtable_get(traces, TO_PTR(ptr));
    }
    if (!trace) {
        return NULL;
    }
    return trace->traceback;
}


#define PUTS(fd, str) (void)_Py_write_noraise(fd, str, (int)strlen(str))

/* Dump an interned filename: write printable ASCII characters as-is,
   escape the other bytes. The function is signal-safe. */
static void
_PyMem_DumpFilename(int fd, const char *filename)
{
    const size_t max_length = 500;
    size_t length = strlen(filename);
    int truncated = 0;
    if (length > max_length) {
        length = max_length;
        truncated = 1;
    }

    for (size_t i = 0; i < length; i++) {
        unsigned char ch = (unsigned char)filename[i];
        if (' ' <= ch && ch <= 126) {
            /* printable ASCII character */
            char c = (char)ch;
            (void)_Py_write_noraise(fd, &c, 1);
        }
        else {
            PUTS(fd, "\\x");
            _Py_DumpHexadecimal(fd, ch, 2);
        }
    }
    if (truncated) {
        PUTS(fd, "...");
    }
}

static void
_PyMem_DumpFrame(int fd, frame_t * frame)
{
    PUTS(fd, "  File \"");
    _PyMem_DumpFilename(fd, frame->filename);
    PUTS(fd, "\", line ");
    _Py_DumpDecimal(fd, frame->lineno);
    PUTS(fd, "\n");
}

/* Dump the traceback where a memory block was allocated into file descriptor
   fd. The function may block on TABLES_LOCK() but it is unlikely. */
void
_PyMem_DumpTraceback(int fd, const void *ptr)
{
    TABLES_LOCK();
    if (!tracemalloc_config.tracing) {
        PUTS(fd, "Enable tracemalloc to get the memory block "
                 "allocation traceback\n\n");
        goto done;
    }

    traceback_t *traceback;
    traceback = tracemalloc_get_traceback_unlocked(DEFAULT_DOMAIN,
                                                   (uintptr_t)ptr);
    if (traceback == NULL) {
        goto done;
    }

    PUTS(fd, "Memory block allocated at (most recent call first):\n");
    for (int i=0; i < traceback->nframe; i++) {
        _PyMem_DumpFrame(fd, &traceback->frames[i]);
    }
    PUTS(fd, "\n");

done:
    TABLES_UNLOCK();
}

#undef PUTS


static int
tracemalloc_get_tracemalloc_memory_cb(_Py_hashtable_t *domains,
                                      const void *key, const void *value,
                                      void *user_data)
{
    const _Py_hashtable_t *traces = value;
    size_t *size = (size_t*)user_data;
    *size += _Py_hashtable_size(traces);
    return 0;
}

int
PyTraceMalloc_Track(unsigned int domain, uintptr_t ptr,
                    size_t size)
{
    if (_Py_atomic_load_int_relaxed(&tracemalloc_config.tracing) == 0) {
        /* tracemalloc is not tracing: do nothing */
        return -2;
    }
    TABLES_LOCK();

    int result;
    if (tracemalloc_config.tracing) {
        result = tracemalloc_add_trace_unlocked(domain, ptr, size);
    }
    else {
        /* tracemalloc is not tracing: do nothing */
        result = -2;
    }

    TABLES_UNLOCK();
    return result;
}


int
PyTraceMalloc_Untrack(unsigned int domain, uintptr_t ptr)
{
    if (_Py_atomic_load_int_relaxed(&tracemalloc_config.tracing) == 0) {
        /* tracemalloc is not tracing: do nothing */
        return -2;
    }

    TABLES_LOCK();

    int result;
    if (tracemalloc_config.tracing) {
        tracemalloc_remove_trace_unlocked(domain, ptr);
        result = 0;
    }
    else {
        /* tracemalloc is not tracing: do nothing */
        result = -2;
    }

    TABLES_UNLOCK();
    return result;
}


void
_PyTraceMalloc_Fini(void)
{
    _Py_AssertHoldsTstate();
    tracemalloc_deinit();
}


/* If the object memory block is already traced, update its trace
   with the current Python traceback.

   Do nothing if tracemalloc is not tracing memory allocations
   or if the object memory block is not already traced. */
static int
_PyTraceMalloc_TraceRef(PyObject *op, PyRefTracerEvent event,
                        void* Py_UNUSED(ignore))
{
    if (event != PyRefTracer_CREATE) {
        return 0;
    }
    if (get_reentrant()) {
        return 0;
    }

    _Py_AssertHoldsTstate();
    TABLES_LOCK();

    if (!tracemalloc_config.tracing) {
        goto done;
    }

    PyTypeObject *type = Py_TYPE(op);
    const size_t presize = _PyType_PreHeaderSize(type);
    uintptr_t ptr = (uintptr_t)((char *)op - presize);

    trace_t *trace = address_table_get(tracemalloc_traces, ptr);
    if (trace != NULL) {
        /* update the traceback of the memory block */
        traceback_t *traceback = traceback_new();
        if (traceback != NULL) {
            trace->traceback = traceback;
        }
    }
    /* else: cannot track the object, its memory block size is unknown */

done:
    TABLES_UNLOCK();
    return 0;
}


PyObject*
_PyTraceMalloc_GetTraceback(unsigned int domain, uintptr_t ptr)
{
    TABLES_LOCK();

    traceback_t *traceback = tracemalloc_get_traceback_unlocked(domain, ptr);
    PyObject *result;
    if (traceback) {
        set_reentrant(1);
        result = traceback_to_pyobject(traceback, NULL, NULL);
        set_reentrant(0);
    }
    else {
        result = Py_NewRef(Py_None);
    }

    TABLES_UNLOCK();
    return result;
}

int
_PyTraceMalloc_IsTracing(void)
{
    TABLES_LOCK();
    int tracing = tracemalloc_config.tracing;
    TABLES_UNLOCK();
    return tracing;
}

void
_PyTraceMalloc_ClearTraces(void)
{
    TABLES_LOCK();
    if (tracemalloc_config.tracing) {
        tracemalloc_clear_traces_unlocked();
    }
    TABLES_UNLOCK();
}

PyObject *
_PyTraceMalloc_GetTraces(void)
{
    TABLES_LOCK();
    set_reentrant(1);

    get_traces_t get_traces;
    get_traces.domain = DEFAULT_DOMAIN;
    get_traces.traces = NULL;
    get_traces.traces_len = 0;
    get_traces.domains = NULL;
    get_traces.tracebacks = NULL;
    get_traces.filenames = NULL;
    get_traces.list = PyList_New(0);
    if (get_traces.list == NULL) {
        goto finally;
    }

    if (!tracemalloc_config.tracing) {
        goto finally;
    }

    /* the traceback hash table is used temporarily to intern traceback tuple
       of (filename, lineno) tuples */
    get_traces.tracebacks = hashtable_new(_Py_hashtable_hash_ptr,
                                          _Py_hashtable_compare_direct,
                                          NULL, tracemalloc_pyobject_decref);
    if (get_traces.tracebacks == NULL) {
        goto no_memory;
    }

    /* the filename hash table is used temporarily to share filename
       str objects between tracebacks */
    get_traces.filenames = hashtable_new(_Py_hashtable_hash_ptr,
                                         _Py_hashtable_compare_direct,
                                         NULL, tracemalloc_pyobject_decref);
    if (get_traces.filenames == NULL) {
        goto no_memory;
    }

    // Preserve the captured entries while creating Python snapshot objects.
    // Leave tracing enabled for other threads.
    if (tracemalloc_copy_default_traces(tracemalloc_traces, &get_traces) < 0) {
        goto no_memory;
    }

    get_traces.domains = tracemalloc_copy_domains(tracemalloc_domains);
    if (get_traces.domains == NULL) {
        goto no_memory;
    }

    // Convert traces to a list of tuples
    for (size_t i = 0; i < get_traces.traces_len; i++) {
        if (tracemalloc_append_trace(&get_traces, &get_traces.traces[i])) {
            Py_CLEAR(get_traces.list);
            goto finally;
        }
    }
    if (_Py_hashtable_foreach(get_traces.domains,
                             tracemalloc_get_traces_domain, &get_traces))
    {
        Py_CLEAR(get_traces.list);
    }
    goto finally;

no_memory:
    PyErr_NoMemory();
    Py_CLEAR(get_traces.list);
    goto finally;

finally:
    set_reentrant(0);
    TABLES_UNLOCK();

    if (get_traces.tracebacks != NULL) {
        _Py_hashtable_destroy(get_traces.tracebacks);
    }
    if (get_traces.filenames != NULL) {
        _Py_hashtable_destroy(get_traces.filenames);
    }
    if (get_traces.traces != NULL) {
        raw_free(get_traces.traces);
    }
    if (get_traces.domains != NULL) {
        _Py_hashtable_destroy(get_traces.domains);
    }

    return get_traces.list;
}

PyObject *
_PyTraceMalloc_GetObjectTraceback(PyObject *obj)
/*[clinic end generated code: output=41ee0553a658b0aa input=29495f1b21c53212]*/
{
    PyTypeObject *type = Py_TYPE(obj);
    const size_t presize = _PyType_PreHeaderSize(type);
    uintptr_t ptr = (uintptr_t)((char *)obj - presize);
    return _PyTraceMalloc_GetTraceback(DEFAULT_DOMAIN, ptr);
}

int _PyTraceMalloc_GetTracebackLimit(void)
{
    return tracemalloc_config.max_nframe;
}

size_t
_PyTraceMalloc_GetMemory(void)
{
    TABLES_LOCK();
    size_t size;
    if (tracemalloc_config.tracing) {
        size = _Py_hashtable_size(tracemalloc_tracebacks);
        size += _Py_hashtable_size(tracemalloc_filenames);

        size += address_table_size(tracemalloc_traces);
        _Py_hashtable_foreach(tracemalloc_domains,
                              tracemalloc_get_tracemalloc_memory_cb, &size);
    }
    else {
        size = 0;
    }
    TABLES_UNLOCK();
    return size;
}


PyObject *
_PyTraceMalloc_GetTracedMemory(void)
{
    TABLES_LOCK();
    Py_ssize_t traced, peak;
    if (tracemalloc_config.tracing) {
        traced = tracemalloc_traced_memory;
        peak = tracemalloc_peak_traced_memory;
    }
    else {
        traced = 0;
        peak = 0;
    }
    TABLES_UNLOCK();

    return Py_BuildValue("nn", traced, peak);
}

void
_PyTraceMalloc_ResetPeak(void)
{
    TABLES_LOCK();
    if (tracemalloc_config.tracing) {
        tracemalloc_peak_traced_memory = tracemalloc_traced_memory;
    }
    TABLES_UNLOCK();
}
