import unittest


class LargeStringIndexTests(unittest.TestCase):
    """Exercise large combined Unicode tables and changes of layout."""

    @classmethod
    def setUpClass(cls):
        cls.keys = [f"key_{i}" for i in range(44000)]

    def test_delete_copy_and_grow(self):
        keys = self.keys
        d = dict.fromkeys(keys[:40000], 1)
        for key in keys[:40000:4]:
            del d[key]
        copy = d.copy()
        self.assertEqual(copy.popitem(), (keys[39999], 1))
        self.assertIn(keys[39999], d)
        copy[keys[2]] = 3
        self.assertEqual(d[keys[2]], 1)
        copy.update(dict.fromkeys(keys[40000:], 2))
        copy |= dict.fromkeys(keys[:40000:4], 4)
        order = [k for i, k in enumerate(keys[:39999]) if i % 4]
        order.extend(keys[40000:])
        order.extend(keys[:40000:4])
        self.assertEqual(list(copy), order)
        self.assertEqual(list(reversed(copy)), order[::-1])
        self.assertEqual([copy[k] for k in keys[40000:]], [2] * 4000)
        self.assertEqual([copy[k] for k in keys[:40000:4]], [4] * 10000)
        self.assertEqual(copy[keys[2]], 3)
        self.assertNotIn(keys[39999], copy)

    def test_foreign_key_and_holes(self):
        class String(str):
            pass

        d = dict.fromkeys(self.keys[:30000], 42)
        for k in self.keys[:30000:3]:
            d.pop(k)
        saved = list(d)
        self.assertEqual(d[String(self.keys[1])], 42)
        self.assertEqual(list(d), saved)
        self.assertTrue(all(k in d for k in saved))
        self.assertTrue(all(k not in d for k in self.keys[:30000:3]))
        self.assertEqual(d.popitem(), (saved[-1], 42))
        d[None] = 5
        self.assertEqual(list(d), saved[:-1] + [None])
        self.assertEqual(d[None], 5)

    def test_mutation_during_equality(self):
        key = self.keys[18000]
        d = dict.fromkeys(self.keys[:30000], 1)

        class MutatingKey:
            def __hash__(self):
                return hash(key)

            def __eq__(self, other):
                if len(d) != 1:
                    d.clear()
                    d[key] = 2
                return key == other

        self.assertEqual(d[MutatingKey()], 2)
        self.assertEqual(d, {key: 2})

    def test_error_during_equality(self):
        class BadKey(str):
            __hash__ = str.__hash__

            def __eq__(self, other):
                raise ValueError("comparison")

        d = dict.fromkeys(self.keys[:30000], 1)
        with self.assertRaisesRegex(ValueError, "comparison"):
            d.get(BadKey(self.keys[12345]))
        self.assertEqual(d[self.keys[12345]], 1)
        self.assertEqual(list(d), self.keys[:30000])

    def test_comparison_mutates_other_entries(self):
        d = dict.fromkeys(self.keys[:35000], 0)
        key = self.keys[1]
        calls = []

        class Probe:
            def __hash__(self):
                return hash(key)

            def __eq__(self, other):
                calls.append(other)
                if len(calls) != 1:
                    raise AssertionError("compared the surviving key twice")
                del d[self_key]
                d["added"] = 3
                return False

        self_key = self.keys[2]
        self.assertNotIn(Probe(), d)
        self.assertEqual(calls, [key])
        self.assertEqual(d.popitem(), ("added", 3))
        self.assertNotIn(self_key, d)
        self.assertEqual(d[key], 0)

    def test_comparison_changes_layout(self):
        d = dict.fromkeys(self.keys[:30000], 0)
        key = self.keys[100]

        class Probe:
            def __hash__(self):
                return hash(key)

            def __eq__(self, other):
                if None not in d:
                    d[None] = 1
                    d[key] = 42
                return other == key

        self.assertEqual(d[Probe()], 42)
        self.assertEqual(d[None], 1)
        self.assertEqual(list(d), self.keys[:30000] + [None])

    def test_comparison_grows_table(self):
        d = dict.fromkeys(self.keys[:43000], 1)
        key = self.keys[3]
        extra = self.keys[43000:]

        class Probe:
            def __hash__(self):
                return hash(key)

            def __eq__(self, other):
                if len(d) == 43000:
                    d.update(dict.fromkeys(extra, 2))
                    d[key] = 7
                return key == other

        self.assertEqual(d[Probe()], 7)
        self.assertEqual(list(d), self.keys)
        self.assertTrue(all(d[k] == 2 for k in extra))

    def test_nested_comparison(self):
        class String(str):
            pass

        d = dict.fromkeys(self.keys[:30000], 1)
        key = self.keys[50]

        class Probe:
            def __hash__(self):
                return hash(key)

            def __eq__(self, other):
                d[key] = d[String(key)] + 1
                return key == other

        self.assertEqual(d[Probe()], 2)
        self.assertEqual(d.pop(String(key)), 2)
        self.assertNotIn(key, d)
        self.assertEqual(d.popitem(), (self.keys[29999], 1))

    def test_frozen_and_mixed(self):
        d = dict.fromkeys(self.keys[:30000], 1)
        frozen = frozendict(d)
        before = hash(frozen)
        d[1] = 2
        d[self.keys[41]] = 3
        self.assertEqual(frozen[self.keys[41]], 1)
        self.assertEqual(hash(frozen), before)
        self.assertEqual(list(frozen), self.keys[:30000])
        self.assertEqual(list(d), self.keys[:30000] + [1])
        self.assertEqual(d.popitem(), (1, 2))

    def test_cached_global(self):
        class String(str):
            pass

        d = dict.fromkeys(self.keys[:30000], 0)
        exec("def read(): return key_456", d)
        read = d["read"]
        for _ in range(100):
            self.assertEqual(read(), 0)
        self.assertEqual(d[String("key_456")], 0)
        d["key_456"] = 17
        self.assertEqual(read(), 17)
        del d["key_456"]
        with self.assertRaises(NameError):
            read()
        d["key_456"] = 19
        self.assertEqual(read(), 19)

    def test_equal_strings_and_dummy_slots(self):
        # Grow across both the 16-bit/32-bit boundary and the next resize.
        # Recreate each lookup string to avoid the identity shortcut.
        d = {}
        for i, key in enumerate(self.keys):
            d[key] = i
        for key in self.keys[::5]:
            del d[key]
        clone = d.copy()
        for i, key in enumerate(self.keys):
            other = key.encode().decode()
            self.assertIsNot(other, key)
            if i % 5 == 0:
                self.assertNotIn(other, clone)
                clone[other] = i
            else:
                self.assertEqual(clone[other], i)
        self.assertEqual(list(clone), list(d) + self.keys[::5])
        self.assertEqual([clone[k] for k in self.keys], list(range(len(self.keys))))


if __name__ == "__main__":
    unittest.main()
