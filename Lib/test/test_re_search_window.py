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

    def test_cached_literal_bounds(self):
        for unit in ('.', '[a-z]', '[A-Za-z0-9_]', 'x'):
            for suffix in ('', '?', '+'):
                rx = re.compile('(' + unit + '{1,43}' + suffix + ')!needle')
                s = '!' * 514 + 'x' * 46 + '!needle' + ' ' * 700
                m = rx.search(s)
                self.assertEqual(m.span(), (517, 567))
                self.assertEqual(m[1], 'x' * 43)
                self.assertIsNone(rx.search(s, 1, 566))
                if unit == '.' and suffix == '+':
                    self.assertIsNone(rx.search(s, 519))
                else:
                    self.assertEqual(rx.search(s, 519).span(), (519, 567))

        for limit in (65534, 65535, 65536, 90000):
            s = '!' + 'x' * 70000 + 'abc'
            m = re.search('x{1,%d}abc' % limit, s)
            self.assertEqual(m.span(), (70001 - min(limit, 70000), len(s)))

    def test_cached_literal_constraints(self):
        for pattern, text in (
            (r'(?m)^ *(>>> )', '  >>> 1'),
            (r'[^z\n]*token', 'aaatoken'),
            (r'[ab]+abcd', 'aabcd'),
            (r'[ab]+abcde|XYZ', 'XYZ'),
            (r'(?i)[a-z]+abcde', 'xABCDE'),
            (r'(?:[xz]*marker)?yy', 'yy'),
            (r'([xz]*)(?:marker|x)end', 'xxend'),
            (r'[ab]{1,8}abcdefghijklmnopqrst', 'ababcdefghijklmnopqrst'),
            (r'([ab]{1,5})xx\x00ab\1', 'abxx\x00abab'),
        ):
            data = '\n' * 500 + text + '\n' * 300
            p = re.compile(pattern)
            got = p.search(data)
            want = p.search(text)
            self.assertIsNotNone(want)
            self.assertEqual(got.span(), tuple(i + 500 for i in want.span()))
            self.assertEqual(got.groups(), want.groups())
        data = b'!' * 500 + b'xxabc' + b'!' * 300
        self.assertEqual(re.search(rb'[x]{2}abc', memoryview(data)).span(),
                         (500, 505))
        self.assertEqual(re.search(r'[x]{2}abc', '\u2000' + data.decode()).span(),
                         (501, 506))
        self.assertEqual(re.search(r'[x]{2}abc', '\U0001f600' + data.decode()).span(),
                         (501, 506))


if __name__ == "__main__":
    unittest.main()
