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


if __name__ == "__main__":
    unittest.main()
