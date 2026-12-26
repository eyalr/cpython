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

    def test_multiple_windows(self):
        # Earlier occurrences either have no valid prefix or fail later.
        for marker in ('x', '中', '🐍'):
            for gap in (0, 63, 64, 65, 256, 800):
                with self.subTest(marker=marker, gap=gap):
                    first = marker + '.read(BAD)' + '!' * gap
                    last = 'alpha.read(ok) beta.read(ok)'
                    text = first + '.read(ok)' + '!' * 500 + last + '!' * 300
                    p = re.compile(r'([a-z_][a-z_0-9]*)\.read\((ok)\)')
                    start = len(first) + len('.read(ok)') + 500
                    found = list(p.finditer(text))
                    self.assertEqual([m.groups() for m in found],
                                     [('alpha', 'ok'), ('beta', 'ok')])
                    self.assertEqual(found[0].span(), (start, start + 14))
                    self.assertIsNone(p.search(text, 0, start + 13))
                    self.assertEqual(p.search(text, start + 1).group(1), 'lpha')
                    self.assertEqual(p.subn(r'<\1>', text)[1], 2)

    def test_wide_literal_and_repeated_atom(self):
        for word in ('éko', '中x文', '🙂go', 'a中🙂', '\x00bc'):
            for suffix in ('', '?', '+'):
                with self.subTest(word=word, suffix=suffix):
                    head = '!' * 301 + word + '?' + '!' * 650
                    text = head + 'aaaa' + word + '!' + '!' * 300
                    p = re.compile(r'([a-z]*' + suffix + ')'
                                   + re.escape(word) + '!')
                    m = p.search(text)
                    if suffix == '+' and word.startswith('a'):
                        self.assertIsNone(m)
                    else:
                        self.assertEqual(m.span(1), (len(head), len(head) + 4))
                        self.assertEqual(m.lastindex, 1)

    def test_unbounded_prefix_boundaries(self):
        # A later match can cross a rejected occurrence of the same literal.
        text = '!' * 512 + 'aaabc' + 'a' * 500 + 'abc!' + '!' * 300
        for prefix in ('[a-z]*', '[a-z]*?', '[a-z]{1,65534}',
                       '[a-z]{1,65535}', '[a-z]{1,65536}', '[a-z]*[abc]*'):
            with self.subTest(prefix=prefix):
                m = re.search('(' + prefix + ')abc!', text)
                self.assertEqual(m.span(1), (512, 1017))
        text = b'X' + b'!' * 300 + b'a' * 512 + b'token' + b'!' * 260 + b'Y'
        p = re.compile(rb'(a*)token')
        for data in (memoryview(text)[1:-1], bytearray(text[1:-1])):
            self.assertEqual(p.search(data).span(1), (300, 812))
            self.assertEqual(p.search(data, 400).span(1), (400, 812))
            self.assertIsNone(p.search(data, 0, 816))

    def test_dense_literal_misses(self):
        for c in ('a', '中', '🐍'):
            s = c * 1000 + 'b' + c * 1000 + 'b'
            p = re.compile('([xy' + c + '])' + c * 2 + 'b')
            self.assertEqual([m.span() for m in p.finditer(s)],
                             [(997, 1001), (1998, 2002)])
            self.assertIsNone(p.search(s, 0, 1000))
            self.assertEqual(p.search(s, 998).span(), (1998, 2002))
            alt = (c + 'b') * 512
            self.assertIsNone(p.search(alt))
            self.assertEqual(p.search(alt + 'x' + c * 2 + 'b').span(),
                             (1024, 1028))
        data = b'a' * 1024 + b'aba' + b'a' * 500
        self.assertEqual(re.search(rb'[ab]aaba', data).span(), (1022, 1027))

    def test_leading_repeat_start(self):
        for data in ('abc', '中', '🐍'):
            p = re.compile('[' + data + ']{2,4}(x)?')
            s = '!' * 1024 + data[0] * 4 + 'x'
            self.assertEqual(p.search(s).span(), (1024, 1029))
            self.assertEqual(p.search(s, 1026).groups(), ('x',))
            self.assertIsNone(p.search(s, 0, 1025))
        self.assertEqual(re.search(r'[ab]*c', 'xc').span(), (1, 2))
        self.assertEqual(re.search(rb'[ab]+', b'!ab').span(), (1, 3))
        self.assertEqual(re.search(r'[^x]+', 'xxxabc').span(), (3, 6))
        self.assertEqual(re.search(r'[ab]+?c', 'xxabc').span(), (2, 5))


if __name__ == "__main__":
    unittest.main()
