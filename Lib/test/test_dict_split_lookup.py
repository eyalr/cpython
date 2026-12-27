import unittest


class SplitLookupTests(unittest.TestCase):
    def test_shared_keys_and_transition(self):
        class Holder:
            pass

        class Text(str):
            pass

        keys = [f'field_{i}' for i in range(80)]
        left = Holder()
        right = Holder()
        for i, key in enumerate(keys[:20]):
            setattr(left, key, i)
        for i, key in reversed(list(enumerate(keys[:20]))):
            setattr(right, key, i + 100)
        a, b = left.__dict__, right.__dict__
        self.assertEqual(list(a), keys[:20])
        self.assertEqual(list(b), keys[19::-1])
        for i, key in enumerate(keys[:20]):
            same = (' ' + key)[1:]
            self.assertIsNot(key, same)
            self.assertEqual(a[same], i)
            self.assertEqual(b[Text(key)], i + 100)
        for key in keys[:20:2]:
            del a[key]
            self.assertNotIn(key, a)
            self.assertIn(key, b)
        for key in keys[:20:2]:
            a[key] = -1
        self.assertEqual(list(a), keys[1:20:2] + keys[:20:2])
        saved = list(b.items())
        for i, key in enumerate(keys[20:], 20):
            a[key] = i
        self.assertEqual(list(a), keys[1:20:2] + keys[:20:2] + keys[20:])
        self.assertEqual(list(b.items()), saved)
        self.assertEqual(list(b.copy().items()), saved)
        self.assertIsNone(b.get(keys[70]))
        a[42] = 'mixed'
        self.assertEqual(a.popitem(), (42, 'mixed'))
        self.assertEqual(left.field_25, 25)

    def test_same_key_different_instances(self):
        class Holder:
            pass

        first, other = Holder(), Holder()
        first.field = 17
        self.assertIn('field', first.__dict__)
        self.assertNotIn('field', other.__dict__)
        self.assertEqual(other.__dict__.setdefault('field', 3), 3)
        self.assertEqual(first.field, 17)
        del first.field
        self.assertEqual(other.field, 3)
        first.__dict__['field'] = 45
        self.assertEqual(first.field, 45)


if __name__ == '__main__':
    unittest.main()
