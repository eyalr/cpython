"""Check the standard library's precompiled regular expressions."""

import os
import textwrap
import unittest

from test import support
from test.support.script_helper import assert_python_ok


@support.cpython_only
class StdlibPatternTests(unittest.TestCase):
    def run_script(self, code):
        assert_python_ok('-I', '-S', '-c', textwrap.dedent(code))

    def test_generated(self):
        from test.test_tools import skip_if_missing, toolsdir
        skip_if_missing('build')
        generator = os.path.join(toolsdir, 'build', 'gen_stdlib_re.py')
        assert_python_ok('-I', '-S', generator, '--check')

    def test_patterns(self):
        self.run_script("""
            import sys
            import _stdlib_re as helper
            import _stdlib_re_data as data
            patterns = [(p, f, helper.compile(p, f)) for p, f in data._programs]
            assert 're' not in sys.modules
            import re
            for source, flags, actual in patterns:
                expected = re.compile(source, flags)
                assert actual == expected, source
                assert actual.groups == expected.groups
                assert actual.groupindex == expected.groupindex
                assert actual.flags == expected.flags
                assert actual.pattern == expected.pattern
        """)

    def test_fallback(self):
        self.run_script("""
            import _stdlib_re as helper
            assert helper.compile('new expression').match('new expression')
            helper._magic = -1
            import re
            for source, flags in helper._programs:
                assert helper.compile(source, flags) is re.compile(source, flags)
        """)

    def test_early_re(self):
        self.run_script("""
            import sys, re, json, tokenize, textwrap, fractions, logging
            assert '_stdlib_re_data' not in sys.modules
            assert json.decoder.WHITESPACE is re.compile(
                json.decoder.WHITESPACE.pattern, json.decoder.FLAGS)
        """)

    def test_lazy_imports(self):
        for pure in (False, True):
            with self.subTest(pure=pure):
                self.run_script(f"""
                    import sys
                    if {pure}:
                        sys.modules['_json'] = None
                    import json, textwrap, tokenize, fractions, io
                    assert json.loads(json.dumps([1.5, 'ü'])) == [1.5, 'ü']
                    assert textwrap.fill('a b', width=1) == 'a\\nb'
                    assert tokenize.detect_encoding(io.BytesIO(b'').readline)[0] == 'utf-8'
                    assert format(fractions.Fraction('1.5'), '.1f') == '1.5'
                    assert 're' not in sys.modules
                    import re
                    assert isinstance(json.decoder.FLAGS, re.RegexFlag)
                    assert isinstance(json.scanner.NUMBER_RE, re.Pattern)
                """)

    def test_reducer(self):
        self.run_script("""
            import sys, copyreg, json
            p = json.scanner.NUMBER_RE
            assert 're' not in sys.modules
            rebuild, args = copyreg.dispatch_table[type(p)](p)
            assert rebuild(*args) == p
            import pickle
            assert pickle.loads(pickle.dumps(p)) == p
        """)
