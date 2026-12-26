import re
import unittest


class SearchWindowTests(unittest.TestCase):
    def test_bitmap_boundaries(self):
        for n in range(81):
            data = b't' * n + b'\xff' + b'x' * 22
            for kind in (bytes, bytearray):
                s = kind(data)
                matches = re.findall(rb'[A-Za-z0-9_]+', s)
                self.assertEqual(matches, ([b't' * n] if n else []) + [b'x' * 22])
                m = re.match(rb'([A-Za-z0-9_]{0,41}+)', s)
                self.assertEqual(m.end(), min(n, 41))
                self.assertEqual(re.match(rb'[A-Za-z0-9_]*', s).end(), n)
                rx = re.compile(rb'[A-Za-z0-9_]*')
                self.assertEqual(rx.match(s, 0, 17).end(), min(n, 17))

    def test_bitmap_backtracking(self):
        s = 'a' * 512 + 'end!'
        self.assertEqual(re.fullmatch(r'([A-Za-z0-9_]+)end!', s)[1], 'a' * 512)
        self.assertIsNone(re.fullmatch(r'([A-Za-z0-9_]++)end!', s))
        self.assertEqual(re.findall(r'[^A-Za-z0-9_]+', s), ['!'])
        self.assertEqual(re.findall(r'[A-Za-z0-9_]+', '😀' + s), [s[:-1]])


if __name__ == "__main__":
    unittest.main()
