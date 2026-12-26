"""Tests for shared codec aliases and their mutable fallback."""

import _codecs
import os
from textwrap import dedent
import unittest

from test import support
from test.support import threading_helper
from test.support.script_helper import assert_python_ok


@unittest.skipUnless(hasattr(_codecs, '_lookup_static_alias'), 'requires shared codec aliases')
class SharedCodecAliasesTests(unittest.TestCase):
    def check_child(self, code):
        assert_python_ok('-S', '-c', dedent(code), PYTHONPATH=os.environ.get('PYTHONPATH', ''))

    @support.requires_subprocess()
    def test_shared_lookup(self):
        self.check_child("""
            import codecs
            import encodings
            import locale
            import sys
            assert 'encodings.aliases' not in sys.modules
            assert 'aliases' in dir(encodings) and '_aliases' in dir(encodings)
            assert codecs.lookup('ISO 8859-2').name == 'iso8859-2'
            assert codecs.lookup('ansi-x3.4-1968').name == 'ascii'
            assert codecs.lookup('windows.1252').name == 'cp1252'
            assert 'encodings.aliases' not in sys.modules
        """)

    @support.requires_subprocess()
    def test_table_and_explicit_import(self):
        self.check_child("""
            import _codecs
            import encodings
            from encodings import aliases, _aliases
            from encodings.aliases import aliases as table
            namespace = {}
            exec('from encodings import *', namespace)
            assert namespace['aliases'] is aliases
            assert aliases.aliases is _aliases is table is encodings._aliases
            assert all(_codecs._lookup_static_alias(k) == v for k, v in table.items())
            for missing in ('', 'ÿ', 'utf8\\0tail', 'unknown_codec'):
                assert _codecs._lookup_static_alias(missing) is None
        """)

    @support.requires_subprocess()
    def test_reload_and_mutation(self):
        self.check_child("""
            import codecs
            import encodings
            import importlib
            import sys
            importlib.reload(encodings)
            assert 'encodings.aliases' not in sys.modules
            import encodings.aliases
            old = encodings.aliases.aliases
            assert old is encodings._aliases
            old['windows_1252'] = 'latin_1'
            assert codecs.lookup('windows_1252').name == 'iso8859-1'
            del old['cskoi8r']
            assert encodings.search_function('cskoi8r') is None
            importlib.reload(encodings.aliases)
            assert encodings._aliases is old
            importlib.reload(encodings)
            assert encodings._aliases is encodings.aliases.aliases
            assert encodings._aliases is not old
        """)

    @support.requires_subprocess()
    def test_codec_registration(self):
        self.check_child("""
            import encodings
            import encodings.ascii
            import sys
            import types
            assert 'encodings.aliases' not in sys.modules
            module = types.ModuleType('encodings.testingnewcodec')
            module.getregentry = encodings.ascii.getregentry
            module.getaliases = lambda: ('testingregisteredalias', 'utf8')
            sys.modules[module.__name__] = module
            assert encodings.search_function('testingnewcodec').name == 'ascii'
            assert encodings._aliases['testingregisteredalias'] == 'testingnewcodec'
            assert encodings._aliases['utf8'] == 'utf_8'
        """)

    @support.requires_subprocess()
    @threading_helper.requires_working_threading()
    def test_concurrent_first_access(self):
        self.check_child("""
            import codecs
            import encodings
            import importlib
            from concurrent.futures import ThreadPoolExecutor
            from threading import Barrier

            gate = Barrier(8)
            def worker(index):
                gate.wait(timeout=10)
                if index % 3 == 0:
                    assert codecs.lookup('windows_1252').name == 'cp1252'
                if index % 3 == 1:
                    return encodings._aliases
                return importlib.import_module('encodings.aliases').aliases

            with ThreadPoolExecutor(max_workers=8) as executor:
                mappings = list(executor.map(worker, range(8)))
            assert all(mapping is encodings._aliases for mapping in mappings)
        """)


if __name__ == '__main__':
    unittest.main()
