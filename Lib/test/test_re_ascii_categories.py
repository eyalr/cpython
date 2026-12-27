import re
import unittest


class UnicodeCategoryTests(unittest.TestCase):
    def test_categories_and_boundaries(self):
        # Pair every ASCII character with word and nonword characters
        # on either side of the ASCII boundary in each string width.
        ascii_text = ''.join(map(chr, range(128)))
        for extra in ('_', 'é', '١', '𝟘', '🐍'):
            text = extra + extra.join(ascii_text) + extra
            word = [ch.isalnum() or ch == '_' for ch in text]
            decimal = [ch.isdecimal() for ch in text]
            for pat, expected in ((r'\w', word), (r'\d', decimal)):
                self.assertEqual(re.findall(pat, text),
                                 [c for c, ok in zip(text, expected) if ok])
                self.assertEqual(re.findall(pat.upper(), text),
                                 [c for c, ok in zip(text, expected) if not ok])
            edges = [False, *word, False]
            self.assertEqual([m.start() for m in re.finditer(r'\b', text)],
                             [i for i in range(len(text) + 1)
                              if edges[i] != edges[i+1]])
            self.assertEqual([m.start() for m in re.finditer(r'\B', text)],
                             [i for i in range(len(text) + 1)
                              if edges[i] == edges[i+1]])


if __name__ == '__main__':
    unittest.main()
