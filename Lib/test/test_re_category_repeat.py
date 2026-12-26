import re
import unittest


class CategoryRepeatTests(unittest.TestCase):
    def check(self, atom, text, flags=0):
        # A trailing empty assertion forces the general search path.
        p = re.compile(atom, flags)
        q = re.compile(atom + (r'(?=)' if isinstance(atom, str) else rb'(?=)'),
                       flags)
        repl = '-' if isinstance(atom, str) else b'-'
        for start, end in ((0, len(text)), (1, len(text) - 1), (0, 0),
                           (len(text), len(text)), (2, 1)):
            def matches(regex):
                return [(m.regs, m.groups(), m.pos, m.endpos, m.lastindex)
                        for m in regex.finditer(text, start, end)]

            self.assertEqual(matches(p), matches(q))
            self.assertEqual(p.findall(text, start, end),
                             q.findall(text, start, end))
        self.assertEqual(p.split(text), q.split(text))
        self.assertEqual(p.subn(repl, text), q.subn(repl, text))

    def test_strings(self):
        for atom in (r'\w+', r'\W+', r'\d+', r'\D+', r'\s+', r'\S+'):
            for text in ('', '!', '003', '   a_1 b22!', 'éø²\x85!', 'α١\u3000',
                         '𝟚🙂_\t\n𝒂\ud800'):
                for flags in (0, re.ASCII):
                    with self.subTest(atom=atom, text=text, flags=flags):
                        self.check(atom, text, flags)

    def test_binary(self):
        for source in (bytes, bytearray, memoryview):
            text = source(b'\x00 abc12!\xff _ \r\t4')
            for atom in (rb'\w+', rb'\d+', rb'\S+', rb'\W+'):
                self.check(atom, text)
                self.check(atom, text, re.LOCALE)

    def test_other_repeats(self):
        for pat in (r'\w*', r'\w+?', r'\w{2,4}', r'\w+X', r'(\w+)',
                    r'\w+(?=X)', r'\w+\b', r'\w++', r'[\w!]+'):
            self.check(pat, ' aX αβX !! X\n 12345')


if __name__ == '__main__':
    unittest.main()
