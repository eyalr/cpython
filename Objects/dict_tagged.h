/* Two-choice index for large combined exact-string dictionaries. Included
   only from dictobject.c. Key and value storage and order are unchanged.

   At table sizes 2**16 through 2**24 the ordinary index allocates
   four bytes per slot and entry numbers fit in 24 bits. Use a 64-byte
   bucket of 16 tags and 16 little-endian three-byte entry numbers.
   A zero tag means empty. Both buckets are always eligible, so erasing
   an item needs no dummy. No entry moves and no Python code runs during
   placement. On failure rebuild the ordinary index in the same space. */
#include <emmintrin.h>

#define TAG_BUCKET_SIZE 16

typedef struct {
    uint8_t *data;
    uint32_t mask;
} TagIndex;

static inline TagIndex
tag_index(PyDictKeysObject *dk)
{
    assert(DK_LOG_SIZE(dk) >= 16 && DK_LOG_SIZE(dk) <= 24);
    uint32_t count = (uint32_t)DK_SIZE(dk) / TAG_BUCKET_SIZE;
    return (TagIndex){(uint8_t *)dk->dk_indices, count - 1};
}

static inline uint8_t *
tag_bucket(TagIndex tab, uint32_t bucket)
{
    return tab.data + 64 * bucket;
}

static inline uint8_t
tag_byte(Py_hash_t hash)
{
    uint8_t tag = (uint64_t)hash >> 56;
    return tag == 0 ? 1 : tag;
}

static inline uint32_t
tag_home(TagIndex tab, Py_hash_t hash)
{
    return (uint32_t)hash & tab.mask;
}

/* A nonzero XOR offset is its own inverse. Displacement needs only
   the resident tag and its current bucket. */
static inline uint32_t
tag_other(TagIndex tab, uint32_t bucket, uint8_t tag)
{
    return bucket ^ (((tag * 0x9e3779b1U) & tab.mask) | 1U);
}

static inline uint32_t
tag_mask(TagIndex tab, uint32_t bucket, uint8_t tag)
{
    const uint8_t *p = tag_bucket(tab, bucket);
    __m128i tags = _mm_loadu_si128((const __m128i *)p);
    return _mm_movemask_epi8(_mm_cmpeq_epi8(tags, _mm_set1_epi8((char)tag)));
}

static inline uint8_t *
tag_at(TagIndex tab, uint32_t pos)
{
    return tag_bucket(tab, pos / TAG_BUCKET_SIZE) + pos % TAG_BUCKET_SIZE;
}

static inline uint8_t *
tag_number(TagIndex tab, uint32_t pos)
{
    return tag_bucket(tab, pos / TAG_BUCKET_SIZE) + TAG_BUCKET_SIZE
           + 3 * (pos % TAG_BUCKET_SIZE);
}

static inline uint32_t
tag_id(TagIndex tab, uint32_t pos)
{
    /* Include the preceding byte and discard it. Even for entry 0,
       the whole unaligned load is inside this bucket. */
    uint32_t packed;
    memcpy(&packed, tag_number(tab, pos) - 1, sizeof(packed));
    return packed >> 8;
}

static inline void
tag_write(TagIndex tab, uint32_t pos, uint8_t tag, uint32_t ix)
{
    assert(ix < (1U << 24));
    memcpy(tag_number(tab, pos), &ix, 3);
    *tag_at(tab, pos) = tag;
}

/* A bucket uses at most the low 20 hash bits. Use four independent
   bits for a preferred position within the bucket. This lets a common
   hit load the entry number without waiting for a SIMD comparison. */
static inline uint32_t
tag_preferred(Py_hash_t hash)
{
    return ((uint32_t)hash >> 20) & (TAG_BUCKET_SIZE - 1);
}

/* A callback can move IDs or delete entries. Numbering is stable while
   the keys and current entry survive, including across a displacement.
   At most two buckets need inspecting for each full-hash candidate. */
static Py_ssize_t
tag_next(PyDictKeysObject *dk, Py_hash_t hash, Py_ssize_t last)
{
    TagIndex tab = tag_index(dk);
    uint8_t tag = tag_byte(hash);
    uint32_t home = tag_home(tab, hash);
    PyDictUnicodeEntry *entries = DK_UNICODE_ENTRIES(dk);
    Py_ssize_t next = dk->dk_nentries;
    for (int probe = 0; probe < 2; probe++) {
        uint32_t b = probe ? tag_other(tab, home, tag) : home;
        uint32_t mask = tag_mask(tab, b, tag);
        while (mask) {
            uint32_t pos = b * TAG_BUCKET_SIZE + __builtin_ctz(mask);
            Py_ssize_t ix = tag_id(tab, pos);
            if (ix > last && ix < next &&
                unicode_get_hash(entries[ix].me_key) == hash) {
                next = ix;
            }
            mask &= mask - 1;
        }
    }
    return next == dk->dk_nentries ? DKIX_EMPTY : next;
}

static inline bool
tag_matches(PyObject *stored, PyObject *key, Py_hash_t hash)
{
    assert(stored != NULL && PyUnicode_CheckExact(stored));
    return stored == key ||
           (unicode_get_hash(stored) == hash && unicode_eq(stored, key));
}

typedef struct {
    Py_ssize_t entry;
    uint32_t vacancies;
} TagLookup;

/* Share the same probe sequence between membership tests and stores.
   A nonzero vacancy mask means the key is absent and the home bucket
   can accept a new entry without searching a second time. */
static Py_NO_INLINE TagLookup
tag_search(PyDictKeysObject *dk, PyObject *key, Py_hash_t hash)
{
    TagIndex tab = tag_index(dk);
    uint8_t tag = tag_byte(hash);
    uint32_t home = tag_home(tab, hash);
    PyDictUnicodeEntry *entries = DK_UNICODE_ENTRIES(dk);
    uint32_t first = home * TAG_BUCKET_SIZE + tag_preferred(hash);
    if (*tag_at(tab, first) == tag) {
        uint32_t ix = tag_id(tab, first);
        if (tag_matches(entries[ix].me_key, key, hash)) {
            return (TagLookup){ix, 0};
        }
    }
    for (int probe = 0; probe < 2; probe++) {
        uint32_t b = probe ? tag_other(tab, home, tag) : home;
        uint32_t mask = tag_mask(tab, b, tag);
        while (mask) {
            uint32_t pos = b * TAG_BUCKET_SIZE + __builtin_ctz(mask);
            uint32_t ix = tag_id(tab, pos);
            if (tag_matches(entries[ix].me_key, key, hash)) {
                return (TagLookup){ix, 0};
            }
            mask &= mask - 1;
        }
        /* Before any hole is opened, an entry may occupy its alternate
           bucket only if its home bucket has filled. Displacing an entry
           replaces it in the same slot, so a full bucket stays full. */
        if (probe == 0 && dk->dk_tagged == 1) {
            uint32_t vacancies = tag_mask(tab, home, 0);
            if (vacancies) {
                return (TagLookup){DKIX_EMPTY, vacancies};
            }
        }
    }
    return (TagLookup){DKIX_EMPTY, 0};
}

static inline Py_ssize_t
tag_lookup(PyDictKeysObject *dk, PyObject *key, Py_hash_t hash)
{
    return tag_search(dk, key, hash).entry;
}

/* Search at most two buckets for a single displacement. Modify nothing
   until the replacement slot is known to be empty. */
static Py_NO_INLINE bool
tag_displace(TagIndex tab, uint32_t home, uint32_t other,
             uint8_t tag, uint32_t ix)
{
    for (int probe = 0; probe < 2; probe++) {
        uint32_t b = probe ? other : home;
        for (uint32_t j = 0; j < TAG_BUCKET_SIZE; j++) {
            uint32_t pos = b * TAG_BUCKET_SIZE + j;
            uint8_t old = *tag_at(tab, pos);
            assert(old != 0);
            uint32_t dest = tag_other(tab, b, old);
            uint32_t free = tag_mask(tab, dest, 0);
            if (free) {
                uint32_t to = dest * TAG_BUCKET_SIZE + __builtin_ctz(free);
                tag_write(tab, to, old, tag_id(tab, pos));
                tag_write(tab, pos, tag, ix);
                return true;
            }
        }
    }
    return false;
}

static inline bool
tag_insert(TagIndex tab, Py_hash_t hash, uint32_t ix)
{
    uint32_t home = tag_home(tab, hash);
    uint8_t tag = tag_byte(hash);
    uint32_t free = tag_mask(tab, home, 0);
    uint32_t b = home;
    if (free == 0) {
        b = tag_other(tab, home, tag);
        free = tag_mask(tab, b, 0);
        if (free == 0) {
            return tag_displace(tab, home, b, tag, ix);
        }
    }
    uint32_t lane = tag_preferred(hash);
    if (!(free & (1U << lane))) {
        lane = __builtin_ctz(free);
    }
    tag_write(tab, b * TAG_BUCKET_SIZE + lane, tag, ix);
    return true;
}

static void
tag_remove(PyDictKeysObject *dk, Py_hash_t hash, Py_ssize_t ix)
{
    TagIndex tab = tag_index(dk);
    uint32_t home = tag_home(tab, hash);
    uint8_t tag = tag_byte(hash);
    for (int probe = 0; probe < 2; probe++) {
        uint32_t b = probe ? tag_other(tab, home, tag) : home;
        uint32_t mask = tag_mask(tab, b, tag);
        while (mask) {
            uint32_t pos = b * TAG_BUCKET_SIZE + __builtin_ctz(mask);
            if (tag_id(tab, pos) == ix) {
                /* Any removal, including popitem, disables early exit
                   until the next full index rebuild. */
                dk->dk_tagged = 2;
                *tag_at(tab, pos) = 0;
                return;
            }
            mask &= mask - 1;
        }
    }
    Py_UNREACHABLE();
}

static void
tag_revert(PyDictKeysObject *dk)
{
    /* No allocation, decrefs or callbacks. Entry numbers, including gaps
       from deletions, do not change. Keep cached entry versions valid. */
    assert(dk->dk_kind == DICT_KEYS_UNICODE);
    uint32_t version = dk->dk_version;
    dk->dk_version = 0;
    dk->dk_tagged = 0;
    memset(dk->dk_indices, 0xff, (size_t)1 << dk->dk_log2_index_bytes);
    PyDictUnicodeEntry *entries = DK_UNICODE_ENTRIES(dk);
    for (Py_ssize_t i = 0; i < dk->dk_nentries; i++) {
        PyObject *key = entries[i].me_key;
        if (key != NULL) {
            Py_ssize_t slot = find_empty_slot(dk, unicode_get_hash(key));
            dictkeys_set_index(dk, slot, i);
        }
    }
    dk->dk_version = version;
}

static bool
tag_consistent(PyDictKeysObject *dk, Py_ssize_t used)
{
    if (dk->dk_kind != DICT_KEYS_UNICODE) {
        return false;
    }
    TagIndex tab = tag_index(dk);
    PyDictUnicodeEntry *entries = DK_UNICODE_ENTRIES(dk);
    Py_ssize_t live = 0;
    for (uint32_t i = 0; i < (tab.mask + 1) * TAG_BUCKET_SIZE; i++) {
        if (*tag_at(tab, i) != 0) {
            uint32_t ix = tag_id(tab, i);
            if (ix >= dk->dk_nentries || entries[ix].me_key == NULL) {
                return false;
            }
            live++;
        }
    }
    if (live != used) {
        return false;
    }
    for (Py_ssize_t i = 0; i < dk->dk_nentries; i++) {
        PyObject *key = entries[i].me_key;
        if (key && tag_lookup(dk, key, unicode_get_hash(key)) != i) {
            return false;
        }
    }
    return true;
}
