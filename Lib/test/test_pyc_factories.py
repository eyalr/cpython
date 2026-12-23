import dataclasses
import importlib.util
import marshal
import py_compile
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from test import support


@support.cpython_only
class PreparedFactories(unittest.TestCase):
    def prepare(self, source):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "shapes.py"
            path.write_text(source, encoding="utf8")
            with patch.dict(sys._xoptions, pyc_factories=True, pyc_regex=True):
                cached = py_compile.compile(str(path), doraise=True)
            return marshal.loads(Path(cached).read_bytes()[16:])

    def test_methods_and_defaults(self):
        import _imp
        code = self.prepare("""
from dataclasses import dataclass, field
from collections import namedtuple
import re
data = re.compile('x+')
T = namedtuple("T", "a b", defaults=(value,))
@dataclass(frozen=True, slots=True)
class D:
    x: int
    y: int = value
    z: list = field(default_factory=list)
""")
        seen = []
        orig = _imp._prepared_factory

        def check(source):
            result = orig(source)
            seen.append(result)
            return result

        instances = []
        for value in [1, 2]:
            ns = {'__name__': __name__, 'value': value}
            with patch.object(_imp, '_prepared_factory', check):
                exec(code, ns)
            self.assertTrue(ns['data'].fullmatch('xxx'))
            self.assertEqual(ns['T'](0).b, value)
            D = ns['D']
            obj = D(5)
            self.assertEqual(obj.y, value)
            self.assertIsNot(obj.z, D(5).z)
            with self.assertRaises(dataclasses.FrozenInstanceError):
                obj.y = 10
            instances.append(obj)
        self.assertIsNot(type(instances[0]), type(instances[1]))
        self.assertEqual(sum(item is not None for item in seen), 4)

    def test_never_evaluate_input(self):
        code = self.prepare("""
from dataclasses import dataclass
@dataclass
class Model:
    x: int = explode()
""")
        with self.assertRaises(NameError):
            exec(code, {'__name__': __name__})

    def test_dynamic_decorator(self):
        code = self.prepare("""
from dataclasses import dataclass
@dataclass(**options)
class Item:
    a: int
""")
        ns = {'__name__': __name__, 'options': {'eq': False, 'repr': False}}
        exec(code, ns)
        self.assertNotIn('__eq__', ns['Item'].__dict__)
        self.assertNotIn('__repr__', ns['Item'].__dict__)

    def test_forward_ref(self):
        code = self.prepare("""
from __future__ import annotations
from typing import NamedTuple
class Item(NamedTuple):
    data: list[int] | None
""")
        ns = {'__name__': __name__}
        exec(code, ns)
        import typing
        self.assertEqual(typing.get_type_hints(ns['Item']), {'data': list[int] | None})

    def test_rebound_name(self):
        code = self.prepare("""
namedtuple = lambda *args: 42
T = namedtuple("T", "a b")
""")
        ns = {}
        exec(code, ns)
        self.assertEqual(ns['T'], 42)
