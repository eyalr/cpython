"""Tests for the optional HTML5 entity table accelerator."""

from pathlib import Path
import textwrap
import unittest

import html
from html._html5_data import _create_html5 as create_fallback
from test import support
from test.support import import_helper, script_helper


@support.requires_subprocess()
def run_fresh(source, *, accelerator=None):
    paths = [str(Path(html.__file__).resolve().parents[1])]
    extension = getattr(accelerator, "__file__", None)
    if extension is not None:
        paths.insert(0, str(Path(extension).resolve().parent))
    script = f"import sys; sys.path[:0] = {paths!r}\n"
    script += textwrap.dedent(source)
    script_helper.assert_python_ok("-S", "-c", script)


class HtmlEntityTests(unittest.TestCase):
    def test_escape_and_numeric_only(self):
        run_fresh("""
            import html
            assert html.escape('<"&') == '&lt;&quot;&amp;'
            assert html.unescape('&#x26; &#97;') == '& a'
            assert 'html.entities' not in sys.modules
            assert 'html._html5_data' not in sys.modules
            assert '_htmlentities' not in sys.modules
        """)

    def test_native_lookup_is_lazy(self):
        accelerator = import_helper.import_module("_htmlentities")
        run_fresh(r"""
            import html
            assert html.unescape('&copy; &NotEqualTilde; &Zopf; &copyabc\ud800') == (
                '\u00a9 \u2242\u0338 \u2124 \u00a9abc\ud800'
            )
            assert '_htmlentities' in sys.modules
            assert 'html.entities' not in sys.modules
            assert 'html._html5_data' not in sys.modules

            entities = html.entities
            assert entities is sys.modules['html.entities']
            assert type(entities.html5) is dict
            assert 'html._html5_data' not in sys.modules
            entities.html5['copy;'] = 'changed'
            entities.html5['NotEqualTilde;'] = 'cached value replaced'
            assert html.unescape('&copy;') == 'changed'
            assert html.unescape('&NotEqualTilde;') == 'cached value replaced'
            del entities.html5['copy']
            del entities.html5['copy;']
            assert html.unescape('&copy;') == '&copy;'
        """, accelerator=accelerator)

    def test_parser_keeps_exact_entity_rule(self):
        accelerator = import_helper.import_module("_htmlentities")
        run_fresh(r"""
            import html.parser
            decode = html.parser._unescape_attrvalue
            assert 'html.entities' not in sys.modules
            assert '_htmlentities' not in sys.modules
            assert decode('&copy; &copy &copycat &copy= &#97;') == (
                '\u00a9 \u00a9 &copycat &copy= a'
            )
            assert '_htmlentities' in sys.modules
            assert 'html.entities' not in sys.modules
            table = html.parser.html5_entities
            assert table is html.entities.html5
            table['copy;'] = 'changed'
            table['copycat'] = 'cat'
            assert decode('&copy; &copycat &copy=') == 'changed cat &copy='
        """, accelerator=accelerator)

    def test_python_fallback(self):
        run_fresh("""
            import html
            sys.modules['_htmlentities'] = None
            assert html.unescape('&copy;') == chr(169)
            assert 'html.entities' in sys.modules
            assert 'html._html5_data' in sys.modules
            from html import entities
            entities.html5['exampleEntity;'] = 'changed'
            assert html.unescape('&exampleEntity;') == 'changed'
        """)

    def test_public_contents(self):
        from html import entities
        self.assertIs(type(entities.html5), dict)
        self.assertEqual(list(entities.html5.items()),
                         list(create_fallback().items()))

    def test_instances_are_independent(self):
        accelerator = import_helper.import_module("_htmlentities")
        first = accelerator._create_html5()
        second = accelerator._create_html5()
        self.assertIs(type(first), dict)
        self.assertIsNot(first, second)
        self.assertEqual(list(first.items()), list(second.items()))
        self.assertIs(first["NotEqualTilde;"], first["nesim;"])
        first["copy;"] = "modified"
        del first["gt;"]
        self.assertEqual(second["copy;"], "\u00a9")
        self.assertEqual(second["gt;"], ">")

    def test_native_matches_fallback(self):
        accelerator = import_helper.import_module("_htmlentities")
        table = create_fallback()

        def replace(name):
            if name in table:
                return table[name]
            for size in range(len(name) - 1, 1, -1):
                if name[:size] in table:
                    return table[name[:size]] + name[size:]
            return '&' + name

        for key in table:
            for suffix in ("", ";", "-not-an-entity", "\ud800\U0001f600"):
                name = key + suffix
                self.assertEqual(accelerator._replace_named(name), replace(name), name)
                self.assertEqual(accelerator._has_named(name), name in table, name)


if __name__ == "__main__":
    unittest.main()
