import re
import unittest


class LiteralPrefixScanTests(unittest.TestCase):
    def test_overlaps_and_bounds(self):
        for code in ('ababa', 'abab', 'aab', 'éé', '\0b'):
            for distance in (0, 1, 3, 4, 5, 15, 16, 17, 48):
                text = 'x' * distance + code[:-1] + code + '!' + code + '!'
                for as_bytes in (False, True):
                    pattern = re.escape(code) + '(!)'
                    subject = text
                    if as_bytes:
                        pattern = pattern.encode('latin1')
                        subject = bytearray(text, 'latin1')
                    regex = re.compile(pattern)
                    # The assertion forces a search without prefix information.
                    assertion = b'(?=)' if as_bytes else '(?=)'
                    slow = re.compile(assertion + pattern)
                    for start, stop in ((0, len(text)), (0, len(text) - 1),
                                        (1, len(text)), (0, distance)):
                        with self.subTest(code=code, distance=distance,
                                          as_bytes=as_bytes,
                                          bounds=(start, stop)):
                            args = subject, start, stop
                            self.assertEqual(
                                [m.regs for m in regex.finditer(*args)],
                                [m.regs for m in slow.finditer(*args)])

    def test_close_candidates(self):
        for s in ('adex' * 50, '...deQ' * 50, 'z' * 50):
            p = re.compile('def (.*)')
            self.assertIsNone(p.search(s))
            self.assertEqual(p.search(s + 'def name').span(),
                             (len(s), len(s) + 8))


if __name__ == '__main__':
    unittest.main()
