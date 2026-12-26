import re
import unittest


class SearchWindowTests(unittest.TestCase):
    def test_required_literal(self):
        for head in ('', '#', '#' * 511):
            for text in ('x', 'x' * 64, 'x' * 70):
                data = head + text + '.read(a) y.read(b)' + ' ' * 320
                pat = re.compile(r'([A-Za-z0-9_]{1,64})\.read\((.)\)')
                m = pat.search(data)
                self.assertEqual(m.groups(), (text[-64:], 'a'))
                self.assertEqual(m.start(), len(head) + max(len(text) - 64, 0))
                self.assertEqual((m.pos, m.endpos), (0, len(data)))
                self.assertIsNone(pat.search(data, 0, m.end() - 1))
                self.assertEqual(pat.search(data, m.end()).groups(), ('y', 'b'))

    def test_required_literal_alternatives(self):
        data = ' ' * 512 + 'b'
        for pat in (r'[0-9]+xyz|b', r'[a-z](?:abc)?', r'[a-z](?=x)?',
                    r'(?i)[a-z](?:ABC)?', r'(?<= )b', r'.{0,3}?b'):
            self.assertIsNotNone(re.search(pat, data))
        source = data + '\n   >>> print(42)\n'
        self.assertEqual(re.search(r'(?m)^( *)(>>> )', source).groups(),
                         ('   ', '>>> '))
        self.assertIsNone(re.search(r'.{1,5}中bc', data))
        rx = re.compile(rb'([a-z]{2,8})xyz\1')
        self.assertEqual(rx.sub(rb'<\1>', b'0' * 300 + b'abxyzab'),
                         b'0' * 300 + b'<ab>')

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
