"""Check dict.get and assignment after changes to compact string tables."""
import unittest


class DictLookupTests(unittest.TestCase):
    @staticmethod
    def make_dict():
        return {f'item {i}': i for i in range(6200)}

    def test_same_key_in_two_different_orders(self):
        d = self.make_dict()
        e = dict(reversed(list(d.items())))
        for i in range(0, 6200, 7):
            name = f'item {i}'
            self.assertEqual(d.get(name), i)
            e[name] = -i
            self.assertEqual(e.get(name), -i)
            self.assertEqual(d.get(name), i)
        self.assertEqual(list(e), list(reversed(d)))
        self.assertEqual(d, self.make_dict())

    def test_removed_or_renumbered(self):
        d = self.make_dict()
        key = 'item 4151'
        marker = object()
        self.assertEqual(d.get(key), 4151)
        del d[key]
        self.assertIs(d.get(key, marker), marker)
        d[key] = 47
        self.assertEqual(d.get(key), 47)
        self.assertEqual(d.popitem(), (key, 47))
        d['replacement'] = None
        self.assertIs(d.get(key, marker), marker)
        d[key] = 4136
        self.assertIsNone(d['replacement'])
        self.assertEqual(d.get(key), 4136)
        for i in range(1900):
            del d[f'item {i}']
        d.update((f'extra {i}', i) for i in range(16000))
        self.assertEqual(d.get(key), 4136)
        d.clear()
        d.update((str(i), i) for i in range(6000))
        self.assertIs(d.get(key, marker), marker)

    def test_generic_keys_and_subclasses(self):
        class Name(str):
            pass

        d = self.make_dict()
        self.assertEqual(d.get('item 5000'), 5000)
        d[None] = 1
        d[Name('item 5000')] = 2
        self.assertEqual(d.get('item 5000'), 2)
        self.assertEqual(d.get(Name('item 5000')), 2)
        self.assertEqual(len(d), 6201)
        self.assertIs(type(list(d)[5000]), str)

    def test_reentrant_finalizer(self):
        d = self.make_dict()

        class Reenter:
            def __del__(self):
                d.clear()
                d['reentered'] = True

        d['item 4242'] = Reenter()
        self.assertIsInstance(d.get('item 4242'), Reenter)
        d['item 4242'] = 44
        self.assertEqual(d, {'reentered': True})

    def test_equal_distinct_unicode(self):
        d = self.make_dict()
        for label in ('Ω', '🎵', '漢字', 'a\0b', '\udfff'):
            key = label * 8
            other = ''.join([label] * 8)
            self.assertIsNot(key, other)
            d[key] = None
            self.assertIsNone(d.get(other, 4))
            d[other] = 3
            self.assertIs(next(reversed(d)), key)
            self.assertEqual(d.get(other), 3)


if __name__ == '__main__':
    unittest.main()
