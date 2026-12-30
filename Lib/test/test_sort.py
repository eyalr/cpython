from test import support
import random
import sys
import unittest
from functools import cmp_to_key

verbose = support.verbose
nerrors = 0


def check(tag, expected, raw, compare=None):
    global nerrors

    if verbose:
        print("    checking", tag)

    orig = raw[:]   # save input in case of error
    if compare:
        raw.sort(key=cmp_to_key(compare))
    else:
        raw.sort()

    if len(expected) != len(raw):
        print("error in", tag)
        print("length mismatch;", len(expected), len(raw))
        print(expected)
        print(orig)
        print(raw)
        nerrors += 1
        return

    for i, good in enumerate(expected):
        maybe = raw[i]
        if good is not maybe:
            print("error in", tag)
            print("out of order at index", i, good, maybe)
            print(expected)
            print(orig)
            print(raw)
            nerrors += 1
            return

class TestBase(unittest.TestCase):
    def testStressfully(self):
        # Try a variety of sizes at and around powers of 2, and at powers of 10.
        sizes = [0]
        for power in range(1, 10):
            n = 2 ** power
            sizes.extend(range(n-1, n+2))
        sizes.extend([10, 100, 1000])

        class Complains(object):
            maybe_complain = True

            def __init__(self, i):
                self.i = i

            def __lt__(self, other):
                if Complains.maybe_complain and random.random() < 0.001:
                    if verbose:
                        print("        complaining at", self, other)
                    raise RuntimeError
                return self.i < other.i

            def __repr__(self):
                return "Complains(%d)" % self.i

        class Stable(object):
            def __init__(self, key, i):
                self.key = key
                self.index = i

            def __lt__(self, other):
                return self.key < other.key

            def __repr__(self):
                return "Stable(%d, %d)" % (self.key, self.index)

        for n in sizes:
            x = list(range(n))
            if verbose:
                print("Testing size", n)

            s = x[:]
            check("identity", x, s)

            s = x[:]
            s.reverse()
            check("reversed", x, s)

            s = x[:]
            random.shuffle(s)
            check("random permutation", x, s)

            y = x[:]
            y.reverse()
            s = x[:]
            check("reversed via function", y, s, lambda a, b: (b>a)-(b<a))

            if verbose:
                print("    Checking against an insane comparison function.")
                print("        If the implementation isn't careful, this may segfault.")
            s = x[:]
            s.sort(key=cmp_to_key(lambda a, b:  int(random.random() * 3) - 1))
            check("an insane function left some permutation", x, s)

            if len(x) >= 2:
                def bad_key(x):
                    raise RuntimeError
                s = x[:]
                self.assertRaises(RuntimeError, s.sort, key=bad_key)

            x = [Complains(i) for i in x]
            s = x[:]
            random.shuffle(s)
            Complains.maybe_complain = True
            it_complained = False
            try:
                s.sort()
            except RuntimeError:
                it_complained = True
            if it_complained:
                Complains.maybe_complain = False
                check("exception during sort left some permutation", x, s)

            s = [Stable(random.randrange(10), i) for i in range(n)]
            augmented = [(e, e.index) for e in s]
            augmented.sort()    # forced stable because ties broken by index
            x = [e for e, i in augmented] # a stable sort of s
            check("stability", x, s)

    def test_small_stability(self):
        from itertools import product
        from operator import itemgetter

        # Exhaustively test stability across all lists of small lengths
        # and only a few distinct elements.
        # This can provoke edge cases that randomization is unlikely to find.
        # But it can grow very expensive quickly, so don't overdo it.
        NELTS = 3
        MAXSIZE = 9

        pick0 = itemgetter(0)
        for length in range(MAXSIZE + 1):
            # There are NELTS ** length distinct lists.
            for t in product(range(NELTS), repeat=length):
                xs = list(zip(t, range(length)))
                # Stability forced by index in each element.
                forced = sorted(xs)
                # Use key= to hide the index from compares.
                native = sorted(xs, key=pick0)
                self.assertEqual(forced, native)
#==============================================================================


class TestCompactIntSort(unittest.TestCase):
    def test_compact_int_short_runs(self):
        # Equal keys can be distinct objects. Check both signs of the
        # largest compact value, minrun boundaries and short final runs.
        limit = (1 << sys.int_info.bits_per_digit) - 1
        pattern = (limit, 400, -limit, 400, 0, -400, 400, -limit, 700)
        for n in (2, 3, 7, 8, 15, 16, 31, 32, 33, 63, 64, 65, 127, 129,
                  257, 511, 1023):
            keys = [int(str(pattern[i % len(pattern)])) for i in range(n)]
            for reverse in (False, True):
                with self.subTest(n=n, reverse=reverse):
                    order = sorted(range(n), key=lambda i: (keys[i],),
                                   reverse=reverse)
                    actual = sorted(keys, reverse=reverse)
                    self.assertEqual(list(map(id, actual)),
                                     [id(keys[i]) for i in order])
                    indices = list(range(n))
                    indices.sort(key=keys.__getitem__, reverse=reverse)
                    self.assertEqual(indices, order)

    def test_compact_int_order_and_identity(self):
        rng = random.Random(918)
        for size in (1023, 1024, 1025, 4093, 8192, 8193):
            samples = [int(str(rng.randrange(-1024, 1025)))
                       for _ in range(size)]
            samples[0] = -(1 << 30) + 1
            samples[-1] = (1 << 30) - 1
            for reverse in (False, True):
                with self.subTest(size=size, reverse=reverse):
                    expected = sorted(
                        range(size),
                        key=lambda i: (
                            -samples[i] if reverse else samples[i], i
                        ),
                    )
                    result = sorted(samples, reverse=reverse)
                    self.assertEqual(list(map(id, result)),
                                     [id(samples[i]) for i in expected])

    def test_compact_int_key_stability(self):
        rng = random.Random(711)
        data = [(rng.randrange(-128, 128), i) for i in range(8193)]
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                seen = []

                def key(item):
                    seen.append(item[1])
                    return item[0]

                result = data.copy()
                result.sort(key=key, reverse=reverse)
                self.assertEqual(seen, list(range(len(data))))
                self.assertEqual(
                    result,
                    sorted(data, key=lambda item: (
                        -item[0] if reverse else item[0], item[1]
                    )),
                )

    def test_compact_int_single_run(self):
        for reverse in (False, True):
            for repeats in (1, 2):
                for direction in (1, -1):
                    data = [int(str(300 + i // repeats)) for i in range(4097)]
                    data = data[::direction]
                    expected = sorted(data, key=lambda x: (x,), reverse=reverse)
                    for key in (None, lambda x: x + 7):
                        actual = sorted(data, key=key, reverse=reverse)
                        self.assertEqual(list(map(id, actual)),
                                         list(map(id, expected)))

    def test_compact_int_repeated_references(self):
        data = []
        for i in range(64):
            # Make the sampled neighbors likely to share a pointer, with
            # an equal but distinct object inside each repeated group.
            key = str(1000 + (i * 5) % 7)
            item = int(key)
            data.extend([item] * 31 + [int(key)] + [item] * 32)

        keys = [i % 31 for i in range(len(data))]
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                expected = sorted(data, key=lambda x: (x,), reverse=reverse)
                self.assertEqual(list(map(id, sorted(data, reverse=reverse))),
                                 list(map(id, expected)))

                # Equal value pointers can have different keys.
                next_key = iter(keys).__next__
                actual = sorted(data, key=lambda _: next_key(), reverse=reverse)
                order = sorted(range(len(data)), key=lambda i: (keys[i],),
                               reverse=reverse)
                self.assertEqual(list(map(id, actual)),
                                 [id(data[i]) for i in order])

    def test_compact_int_arbitrary_values(self):
        # The packed pointer belongs to the value, even if the key is
        # a temporary int and the same object occurs more than once.
        values = [None, object(), [], {}, 1 << 90, "text"] * 1024
        values[103] = values
        indices = list(range(len(values)))
        random.Random(123).shuffle(indices)
        for reverse in (False, True):
            keys = iter(indices)
            actual = sorted(values, key=lambda _: next(keys) % 513,
                            reverse=reverse)
            order = sorted(range(len(values)),
                           key=lambda i: (indices[i] % 513,), reverse=reverse)
            self.assertEqual(list(map(id, actual)),
                             [id(values[i]) for i in order])

    def test_compact_int_tuple_keys(self):
        # A compact first field does not make the entire key an int.
        pairs = [(i % 23, -i) for i in range(2048)]
        expected = [(key, -i) for key in range(23)
                    for i in reversed(range(key, len(pairs), 23))]
        for reverse in (False, True):
            result = expected[::-1] if reverse else expected
            self.assertEqual(sorted(pairs, reverse=reverse), result)
            self.assertEqual(sorted(pairs, key=lambda pair: pair,
                                    reverse=reverse), result)

    def test_compact_int_large_overlaps(self):
        rng = random.Random(605)
        # Invert the two halves to force more than a quarter of the
        # records to cross the boundary. Include ties at both cuts.
        keys = [rng.randrange(800, 1700) for _ in range(4301)]
        keys.extend(rng.randrange(300, 900) for _ in range(4000))
        items = list(enumerate(keys))
        for reverse in (False, True):
            expected = sorted(items, key=lambda pair: (pair[1],),
                              reverse=reverse)
            result = sorted(items, key=lambda pair: pair[1], reverse=reverse)
            self.assertEqual(result, expected)
            self.assertEqual(list(map(id, sorted(keys, reverse=reverse))),
                             [id(value) for _, value in expected])

    def test_compact_int_key_mutation(self):
        values = list(range(8192, 0, -1))
        random.Random(951).shuffle(values)
        original = sorted(values)

        def key(item):
            if not values:
                values.append(None)
            return item

        with self.assertRaisesRegex(ValueError, "list modified during sort"):
            values.sort(key=key)
        self.assertEqual(values, original)


class TestLargeKeySort(unittest.TestCase):
    def check_key_order(self, keys):
        indices = range(len(keys))
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                # Wrap the keys to use the general comparison sort.
                order = sorted(indices, key=lambda i: (keys[i],),
                               reverse=reverse)
                actual = sorted(keys, reverse=reverse)
                self.assertEqual(list(map(id, actual)),
                                 [id(keys[i]) for i in order])
                self.assertEqual(sorted(indices, key=keys.__getitem__,
                                        reverse=reverse), order)

    def test_float_keys(self):
        rng = random.Random(342)
        keys = [rng.uniform(-1e200, 1e200) for _ in range(4097)]
        keys[32:40] = [float("-inf"), float("inf"), -5e-324, 5e-324,
                       0.0, -0.0, float("0.0"), float("-0.0")]
        self.check_key_order(keys)

    def test_float_nan_keys(self):
        rng = random.Random(354)
        keys = [rng.uniform(-1e200, 1e200) for _ in range(4097)]
        keys[-2] = float("nan")
        keys[-1] = -float("nan")
        self.check_key_order(keys)

    def test_latin1_keys(self):
        rng = random.Random(365)
        keys = [rng.randbytes(8) for _ in range(4097)]
        # Include zero-padded prefix collisions, unequal long suffixes,
        # and equal strings that are separate objects.
        keys[32:48] = [b"", b"\x00", b"\xff", b"\x80a", b"\xffa",
                       b"abc", b"abc\x00", b"abc\x00\x00",
                       b"abcdefgh", b"abcdefgh\x00", b"abcdefgh\xff",
                       b"abcdefgh", b"abc\x00", b"abcdefgh\xff",
                       b"a\x00b", b"a\x00b\x00"]
        self.check_key_order([key.decode("latin-1") for key in keys])

    def test_tuple_keys(self):
        rng = random.Random(376)
        limit = (1 << sys.int_info.bits_per_digit) - 1
        keys = [(rng.randrange(-limit, limit + 1), rng.randrange(-10, 11))
                for _ in range(4097)]
        keys[16:18] = [(-limit, -limit), (limit, limit)]
        keys[32:48] = [(400, second)
                       for second in (0, limit, 1, -1, 1, 0, -limit, 0) * 2]
        self.check_key_order(keys)

        # A late key with different length still uses tuple ordering.
        keys[-1] = (400,)
        self.check_key_order(keys)

    def test_identifier_prefix_outliers(self):
        rng = random.Random(401)
        keys = [f"{rng.getrandbits(64):016x}" for _ in range(8193)]
        # Unsampled keys can be short, wider, or outside the packed range.
        for i in range(5):
            for j, ch in enumerate(("", "\0", "'", "(", "{", "|", "é", "🌍")):
                keys[1 + 8*i + j] = "a"*i + ch + ("xyz" if ch else "")
        self.check_key_order(keys)

    def test_common_unicode_prefix(self):
        rng = random.Random(396)
        prefix = "目录/🌍/" + "p" * 32
        keys = [prefix + rng.choice("αβγδ") + str(rng.randrange(400))
                for _ in range(8193)]
        self.check_key_order(keys)
        # Disagree at an unsampled position after other values were packed.
        keys[-6] = "different"
        self.check_key_order(keys)

    def test_shared_directory_names(self):
        rng = random.Random(398)
        # Long independent roots require fresh prefixes within a tie.
        keys = [f"/data/{i % 8:04}/地名/{rng.randrange(300):04}"
                for i in range(8193)]
        rng.shuffle(keys)
        self.check_key_order(keys)
        self.check_key_order([(x, i % 4) for i, x in enumerate(keys)])

    def test_mixed_catalog_records(self):
        rng = random.Random(397)
        keys = [(str(rng.randrange(500)), i % 3, "Été", i % 4 / 2, i % 7)
                for i in range(8193)]
        self.check_key_order(keys)
        self.check_key_order([(2**30 + rng.randrange(2000), key[0])
                              for key in keys])

    def test_mixed_width_unicode_keys(self):
        rng = random.Random(391)
        suffixes = ("", "\x00", "\xff", "\u0100", "\uffff", "\U00010000")
        keys = [f"{rng.getrandbits(64):016x}" + rng.choice(suffixes)
                for _ in range(4097)]
        # Compare prefixes, embedded NULs, and code points on either
        # side of each storage-width boundary.
        keys[32:48] = [
            "", "\x00", "\xff", "\u0100", "\uffff", "\U00010000",
            "abcdef", "abcdef\x00", "abcdef\x00\x00", "abcdef\x00a",
            "abcdef\x00\xff", "abcdef\x00\u0100", "abcdef\x00\uffff",
            "abcdef\x00\U00010000", "abcdef\ud800", "abcdef\U0010ffff",
        ]
        keys[-4:] = [key.encode("utf-8").decode("utf-8") for key in (
            "abcdef\x00\xff", "abcdef\x00\u0100",
            "abcdef\x00\uffff", "abcdef\x00\U00010000",
        )]
        self.check_key_order(keys)

    def test_mixed_tuple_fields(self):
        rng = random.Random(392)
        strings = ("a\x00", "a\xff", "a\u0100", "a\U00010000")
        integers = (-2, 0, 1, 512)
        floats = (-0.0, 0.0, -1.5, 1.5)
        cases = ((str, strings, integers), (int, integers, floats),
                 (float, floats, strings))
        for make_first, seconds, thirds in cases:
            with self.subTest(first_type=make_first):
                keys = [
                    (make_first(rng.randrange(1024)), rng.choice(seconds),
                     rng.choice(thirds))
                    for _ in range(4097)
                ]
                self.check_key_order(keys)
                self.check_key_order([key[:2] for key in keys])

    def test_mixed_tuple_nan_fallback(self):
        rng = random.Random(394)
        keys = [(rng.randrange(1024), "a\x00", rng.random())
                for _ in range(4097)]
        # A late NaN in a tied group must preserve the general
        # comparison sort's behavior.
        nan = float("nan")
        keys[-5:] = [
            (1024, "a\x00", 0.0),
            (1024, "a\x00", nan),
            (1024, "a\x00", nan),
            (1024, "a\x00", float("nan")),
            (1024, "a\x00", -0.0),
        ]
        self.check_key_order(keys)

    def test_late_mixed_tuple_suffix_error_keyed(self):
        class Fails(str):
            def __lt__(self, other):
                raise TypeError("suffix comparison")

        rng = random.Random(393)
        keys = [(float(i), "a\u0100", 0) for i in range(4095)]
        rng.shuffle(keys)
        keys.extend([(4095.0, Fails("a"), 0), (4095.0, Fails("b"), 0)])
        items = [object() for _ in keys]
        key_by_item = dict(zip(items, keys))
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                actual = items.copy()
                with self.assertRaisesRegex(TypeError, "suffix comparison"):
                    actual.sort(key=key_by_item.__getitem__, reverse=reverse)
                self.assertCountEqual(map(id, actual), map(id, items))

    def test_large_prefix_bucket(self):
        # A large group must retain its order on suffix ties.
        rng = random.Random(388)
        keys = [f"{rng.getrandbits(64):016x}" for _ in range(4097)]
        keys[101:166] = [f"abcd{i % 7}" for i in range(65)]
        self.check_key_order(keys)

    def test_small_integer_fields(self):
        rng = random.Random(389)
        keys = [(rng.randrange(-32, 32), rng.randrange(-64, 64),
                 rng.randrange(-2**20, 2**20)) for _ in range(4097)]
        self.check_key_order(keys)
        self.check_key_order([key[:2] for key in keys])

    def test_tuple_suffix_comparison_error(self):
        class Fails:
            def __lt__(self, other):
                raise TypeError("suffix comparison")

        rng = random.Random(387)
        keys = [(i, 0) for i in rng.sample(range(4095), 4095)]
        keys.extend([(4095, Fails()), (4095, Fails())])
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                actual = keys.copy()
                with self.assertRaisesRegex(TypeError, "suffix comparison"):
                    actual.sort(reverse=reverse)
                self.assertCountEqual(map(id, actual), map(id, keys))


class TestBugs(unittest.TestCase):

    def test_bug453523(self):
        # bug 453523 -- list.sort() crasher.
        # If this fails, the most likely outcome is a core dump.
        # Mutations during a list sort should raise a ValueError.

        class C:
            def __lt__(self, other):
                if L and random.random() < 0.75:
                    L.pop()
                else:
                    L.append(3)
                return random.random() < 0.5

        L = [C() for i in range(50)]
        self.assertRaises(ValueError, L.sort)

    def test_undetected_mutation(self):
        # Python 2.4a1 did not always detect mutation
        memorywaster = []
        for i in range(20):
            def mutating_cmp(x, y):
                L.append(3)
                L.pop()
                return (x > y) - (x < y)
            L = [1,2]
            self.assertRaises(ValueError, L.sort, key=cmp_to_key(mutating_cmp))
            def mutating_cmp(x, y):
                L.append(3)
                del L[:]
                return (x > y) - (x < y)
            self.assertRaises(ValueError, L.sort, key=cmp_to_key(mutating_cmp))
            memorywaster = [memorywaster]

#==============================================================================

class TestDecorateSortUndecorate(unittest.TestCase):

    def test_decorated(self):
        data = 'The quick Brown fox Jumped over The lazy Dog'.split()
        copy = data[:]
        random.shuffle(data)
        data.sort(key=str.lower)
        def my_cmp(x, y):
            xlower, ylower = x.lower(), y.lower()
            return (xlower > ylower) - (xlower < ylower)
        copy.sort(key=cmp_to_key(my_cmp))

    def test_baddecorator(self):
        data = 'The quick Brown fox Jumped over The lazy Dog'.split()
        self.assertRaises(TypeError, data.sort, key=lambda x,y: 0)

    def test_stability(self):
        data = [(random.randrange(100), i) for i in range(200)]
        copy = data[:]
        data.sort(key=lambda t: t[0])   # sort on the random first field
        copy.sort()                     # sort using both fields
        self.assertEqual(data, copy)    # should get the same result

    def test_key_with_exception(self):
        # Verify that the wrapper has been removed
        data = list(range(-2, 2))
        dup = data[:]
        self.assertRaises(ZeroDivisionError, data.sort, key=lambda x: 1/x)
        self.assertEqual(data, dup)

    def test_key_with_mutation(self):
        data = list(range(10))
        def k(x):
            del data[:]
            data[:] = range(20)
            return x
        self.assertRaises(ValueError, data.sort, key=k)

    def test_key_with_mutating_del(self):
        data = list(range(10))
        class SortKiller(object):
            def __init__(self, x):
                pass
            def __del__(self):
                del data[:]
                data[:] = range(20)
            def __lt__(self, other):
                return id(self) < id(other)
        self.assertRaises(ValueError, data.sort, key=SortKiller)

    def test_key_with_mutating_del_and_exception(self):
        data = list(range(10))
        ## dup = data[:]
        class SortKiller(object):
            def __init__(self, x):
                if x > 2:
                    raise RuntimeError
            def __del__(self):
                del data[:]
                data[:] = list(range(20))
        self.assertRaises(RuntimeError, data.sort, key=SortKiller)
        ## major honking subtlety: we *can't* do:
        ##
        ## self.assertEqual(data, dup)
        ##
        ## because there is a reference to a SortKiller in the
        ## traceback and by the time it dies we're outside the call to
        ## .sort() and so the list protection gimmicks are out of
        ## date (this cost some brain cells to figure out...).

    def test_reverse(self):
        data = list(range(100))
        random.shuffle(data)
        data.sort(reverse=True)
        self.assertEqual(data, list(range(99,-1,-1)))

    def test_reverse_stability(self):
        data = [(random.randrange(100), i) for i in range(200)]
        copy1 = data[:]
        copy2 = data[:]
        def my_cmp(x, y):
            x0, y0 = x[0], y[0]
            return (x0 > y0) - (x0 < y0)
        def my_cmp_reversed(x, y):
            x0, y0 = x[0], y[0]
            return (y0 > x0) - (y0 < x0)
        data.sort(key=cmp_to_key(my_cmp), reverse=True)
        copy1.sort(key=cmp_to_key(my_cmp_reversed))
        self.assertEqual(data, copy1)
        copy2.sort(key=lambda x: x[0], reverse=True)
        self.assertEqual(data, copy2)

#==============================================================================
def check_against_PyObject_RichCompareBool(self, L):
    ## The idea here is to exploit the fact that unsafe_tuple_compare uses
    ## PyObject_RichCompareBool for the second elements of tuples. So we have,
    ## for (most) L, sorted(L) == [y[1] for y in sorted([(0,x) for x in L])]
    ## This will work as long as __eq__ => not __lt__ for all the objects in L,
    ## which holds for all the types used below.
    ##
    ## Testing this way ensures that the optimized implementation remains consistent
    ## with the naive implementation, even if changes are made to any of the
    ## richcompares.
    ##
    ## This function tests sorting for three lists (it randomly shuffles each one):
    ##                        1. L
    ##                        2. [(x,) for x in L]
    ##                        3. [((x,),) for x in L]

    random.seed(0)
    random.shuffle(L)
    L_1 = L[:]
    L_2 = [(x,) for x in L]
    L_3 = [((x,),) for x in L]
    for L in [L_1, L_2, L_3]:
        optimized = sorted(L)
        reference = [y[1] for y in sorted([(0,x) for x in L])]
        for (opt, ref) in zip(optimized, reference):
            self.assertIs(opt, ref)
            #note: not assertEqual! We want to ensure *identical* behavior.

class TestOptimizedCompares(unittest.TestCase):
    def test_safe_object_compare(self):
        heterogeneous_lists = [[0, 'foo'],
                               [0.0, 'foo'],
                               [('foo',), 'foo']]
        for L in heterogeneous_lists:
            self.assertRaises(TypeError, L.sort)
            self.assertRaises(TypeError, [(x,) for x in L].sort)
            self.assertRaises(TypeError, [((x,),) for x in L].sort)

        float_int_lists = [[1,1.1],
                           [1<<70,1.1],
                           [1.1,1],
                           [1.1,1<<70]]
        for L in float_int_lists:
            check_against_PyObject_RichCompareBool(self, L)

    def test_unsafe_object_compare(self):

        # This test is by ppperry. It ensures that unsafe_object_compare is
        # verifying ms->key_richcompare == tp->richcompare before comparing.

        class WackyComparator(int):
            def __lt__(self, other):
                elem.__class__ = WackyList2
                return int.__lt__(self, other)

        class WackyList1(list):
            pass

        class WackyList2(list):
            def __lt__(self, other):
                raise ValueError

        L = [WackyList1([WackyComparator(i), i]) for i in range(10)]
        elem = L[-1]
        with self.assertRaises(ValueError):
            L.sort()

        L = [WackyList1([WackyComparator(i), i]) for i in range(10)]
        elem = L[-1]
        with self.assertRaises(ValueError):
            [(x,) for x in L].sort()

        # The following test is also by ppperry. It ensures that
        # unsafe_object_compare handles Py_NotImplemented appropriately.
        class PointlessComparator:
            def __lt__(self, other):
                return NotImplemented
        L = [PointlessComparator(), PointlessComparator()]
        self.assertRaises(TypeError, L.sort)
        self.assertRaises(TypeError, [(x,) for x in L].sort)

        # The following tests go through various types that would trigger
        # ms->key_compare = unsafe_object_compare
        lists = [list(range(100)) + [(1<<70)],
                 [str(x) for x in range(100)] + ['\uffff'],
                 [bytes(x) for x in range(100)],
                 [cmp_to_key(lambda x,y: x<y)(x) for x in range(100)]]
        for L in lists:
            check_against_PyObject_RichCompareBool(self, L)

    def test_unsafe_latin_compare(self):
        check_against_PyObject_RichCompareBool(self, [str(x) for
                                                      x in range(100)])

    def test_latin_compare_word_prefix(self):
        prefix = b"abcdefgh"
        encoded = [
            b"", b"\x00", b"\xff", prefix[:-1], prefix,
            prefix + b"\x00", prefix + b"\xff", prefix[:-1] + b"\xff",
            b"\x80" + prefix, b"\xff" + prefix, b"\x7f" + prefix,
            prefix * 4, prefix * 4 + b"\x00", prefix * 4 + b"\xff",
        ]
        for repeats, different_samples in ((2, False), (8, False), (8, True)):
            data = encoded * repeats
            random.Random(533).shuffle(data)
            if repeats == 8:
                # Exercise both comparator choices on a long list that
                # includes short keys and ties within an eight-byte prefix.
                data[0] = prefix
                data[len(data) // 2] = (
                    b"\xff" + prefix if different_samples else prefix + b"\x00"
                )
            strings = [key.decode("latin-1") for key in data]
            indices = list(range(len(strings)))
            for reverse in (False, True):
                with self.subTest(size=len(data), different_samples=different_samples,
                                  reverse=reverse):
                    expected = sorted(indices, key=data.__getitem__, reverse=reverse)
                    actual = sorted(strings, reverse=reverse)
                    self.assertEqual(list(map(id, actual)),
                                     [id(strings[i]) for i in expected])
                    self.assertEqual(
                        sorted(indices, key=strings.__getitem__, reverse=reverse),
                        expected,
                    )

    def test_wide_long_compare(self):
        bound = 1 << sys.int_info.bits_per_digit
        large = bound ** 4
        numbers = [
            -large - 1, -large, -bound, 1 - bound, -1, 0, 1, bound - 1,
            bound, bound + 1, large, large + 1,
        ]
        values = [int(str(n)) for n in numbers * 2] + [large, large]
        random.Random(711).shuffle(values)
        indices = list(range(len(values)))

        def compare(i, j):
            a, b = values[i], values[j]
            return (a > b) - (a < b)

        for reverse in (False, True):
            expected = sorted(indices, key=cmp_to_key(compare), reverse=reverse)
            actual = sorted(values, reverse=reverse)
            self.assertEqual(list(map(id, actual)),
                             [id(values[i]) for i in expected])
            self.assertEqual(
                sorted(indices, key=values.__getitem__, reverse=reverse),
                expected,
            )

        class IntSubclass(int):
            def __lt__(self, other):
                raise ValueError("int subclass comparison")

        with self.assertRaisesRegex(ValueError, "int subclass comparison"):
            sorted([large, IntSubclass(large)])

    def test_unsafe_long_compare(self):
        check_against_PyObject_RichCompareBool(self, [x for
                                                      x in range(100)])

    def test_unsafe_float_compare(self):
        check_against_PyObject_RichCompareBool(self, [float(x) for
                                                      x in range(100)])

    def test_mixed_compact_int_float_compare(self):
        limit = (1 << sys.int_info.bits_per_digit) - 1
        nan = float('nan')
        numbers = [
            0, -0.0, float(limit), limit, limit - 0.5, -limit,
            float(-limit), -limit + 0.5, 0.0, -0.5, 0.5, 1, 1.0,
            (1 << 53) + 1, float(1 << 53), -(1 << 1200),
            float('inf'), float('-inf'),
        ]
        for extra in ([], [nan, -1, float('nan'), 4.5, nan]):
            for prefix in (numbers[:2], numbers[1::-1]):
                data = prefix + numbers[2:] + extra
                for reverse in (False, True):
                    with self.subTest(prefix=prefix, extra=extra, reverse=reverse):
                        indices = list(range(len(data)))
                        expected = sorted(indices, key=lambda i: (data[i],),
                                          reverse=reverse)
                        actual = sorted(data, reverse=reverse)
                        self.assertEqual(list(map(id, actual)),
                                         [id(data[i]) for i in expected])
                        self.assertEqual(
                            sorted(indices, key=data.__getitem__, reverse=reverse),
                            expected,
                        )

    def test_mixed_compact_int_float_fallback(self):
        class IntSubclass(int):
            def __lt__(self, other):
                raise ValueError("int subclass comparison")

        class FloatSubclass(float):
            def __lt__(self, other):
                raise ValueError("float subclass comparison")

        class Other:
            def __lt__(self, other):
                raise ValueError("other comparison")

        for item, message in (
            (IntSubclass(2), "int subclass comparison"),
            (FloatSubclass(2), "float subclass comparison"),
            (Other(), "other comparison"),
        ):
            with self.subTest(item=item):
                with self.assertRaisesRegex(ValueError, message):
                    sorted([0, 1.0, item])

        # Checking tuple heads still uses the ordinary tuple comparator.
        tuples = [(0, 1), (0.0, 0), (1, 2), (-1.5, 3), (1.0,), (0, 1)]
        for reverse in (False, True):
            expected = sorted(tuples, key=lambda x: (x,), reverse=reverse)
            actual = sorted(tuples, reverse=reverse)
            self.assertEqual(list(map(id, actual)), list(map(id, expected)))

    def test_unsafe_tuple_compare(self):
        # This test was suggested by Tim Peters. It verifies that the tuple
        # comparison respects the current tuple compare semantics, which do not
        # guarantee that x < x <=> (x,) < (x,)
        #
        # Note that we don't have to put anything in tuples here, because
        # the check function does a tuple test automatically.

        check_against_PyObject_RichCompareBool(self, [float('nan')]*100)
        check_against_PyObject_RichCompareBool(self, [float('nan') for
                                                      _ in range(100)])

    def test_unsafe_tuple_compare_compact_int_first(self):
        limit = (1 << sys.int_info.bits_per_digit) - 1
        items = [
            (int(str(first)),) + tail
            for first in (1024, -1024, limit, -limit)
            for tail in ((1, 2), (), (1,), (2,), (1, 2))
        ]
        random.Random(511).shuffle(items)
        records = list(enumerate(items))
        for reverse in (False, True):
            with self.subTest(reverse=reverse):
                expected = sorted(items, key=lambda item: (item,),
                                  reverse=reverse)
                actual = sorted(items, reverse=reverse)
                self.assertEqual(list(map(id, actual)),
                                 list(map(id, expected)))
                expected = sorted(records, key=lambda pair: (pair[1],),
                                  reverse=reverse)
                actual = sorted(records, key=lambda pair: pair[1],
                                reverse=reverse)
                self.assertEqual(list(map(id, actual)),
                                 list(map(id, expected)))

    def test_not_all_tuples(self):
        self.assertRaises(TypeError, [(1.0, 1.0), (False, "A"), 6].sort)
        self.assertRaises(TypeError, [('a', 1), (1, 'a')].sort)
        self.assertRaises(TypeError, [(1, 'a'), ('a', 1)].sort)

    def test_none_in_tuples(self):
        expected = [(None, 1), (None, 2)]
        actual = sorted([(None, 2), (None, 1)])
        self.assertEqual(actual, expected)

#==============================================================================

if __name__ == "__main__":
    unittest.main()
