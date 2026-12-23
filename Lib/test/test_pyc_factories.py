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

    def test_plan_skips_source_and_binds_live_values(self):
        code = self.prepare("""
from dataclasses import dataclass, field
@dataclass(frozen=True, order=True, slots=True)
class Item:
    a: int
    b: str = value
    c: list = field(default_factory=make, kw_only=True, compare=False)
""")
        for value in ('first', 'second'):
            ns = dict(__name__=__name__, value=value, make=lambda: [value])
            with patch.object(dataclasses._FuncBuilder, '_source',
                              side_effect=AssertionError):
                exec(code, ns)
            item = ns['Item']
            self.assertEqual(item.__slots__, ('a', 'b', 'c'))
            self.assertEqual(item.__match_args__, ('a', 'b'))
            self.assertEqual(item.__init__.__annotations__['b'], str)
            self.assertLess(item(1), item(2))
            self.assertEqual(item(1).c, [value])
            self.assertIsNot(item(1).c, item(1).c)
            self.assertEqual(hash(item(1)), hash((1, value)))

    def test_live_field_validation(self):
        code = self.prepare("""
from dataclasses import dataclass
@dataclass
class Item:
    x: int = value
""")
        ns = dict(__name__=__name__, value=dataclasses.field(default_factory=list))
        exec(code, ns)
        item = ns['Item']
        self.assertIsNot(item().x, item().x)
        with self.assertRaisesRegex(ValueError, 'mutable default'):
            exec(code, dict(__name__=__name__, value=[]))

    def test_inherited_post_init(self):
        class Base:
            def __post_init__(self):
                self.x += 1
        code = self.prepare("""
from dataclasses import dataclass
@dataclass
class Item(Base):
    x: int
""")
        ns = dict(__name__=__name__, Base=Base)
        exec(code, ns)
        self.assertEqual(ns['Item'](1).x, 2)

    def test_shared_plan_distinct_classes(self):
        code = self.prepare("""
from dataclasses import dataclass
@dataclass(frozen=True)
class A:
    x: int = 1
@dataclass(frozen=True)
class B:
    x: int = 2
""")
        entries = iter(code.co_consts[-1])
        plans = dict(zip(entries, entries))
        self.assertIs(plans['\0dc:A'], plans['\0dc:B'])
        ns = dict(__name__=__name__)
        exec(code, ns)
        A, B = ns['A'], ns['B']
        self.assertIsNot(A.__init__, B.__init__)
        self.assertEqual(A().x, 1)
        self.assertEqual(B().x, 2)
        self.assertNotEqual(A(), B(1))
        for cls in A, B:
            with self.assertRaises(dataclasses.FrozenInstanceError):
                cls().x = 0

    def test_concrete_protocol_subclass(self):
        from typing import Protocol

        class Base(Protocol):
            def size(self) -> int: ...

        code = self.prepare("""
from dataclasses import dataclass
@dataclass(slots=True, frozen=True)
class Item(Base):
    n: int
    def size(self):
        return self.n
""")
        ns = dict(__name__=__name__, Base=Base)
        with patch.object(dataclasses._FuncBuilder, '_source',
                          side_effect=AssertionError):
            exec(code, ns)
        self.assertEqual(ns['Item'](2).size(), 2)

    def test_enum_member_plan(self):
        code = self.prepare("""
from enum import Enum, auto
class Mode(Enum):
    _ignore_ = 'ignored'
    ignored = 100
    red = 1
    crimson = 1
    blue = 3
    green = auto()
""")
        entries = iter(code.co_consts[-1])
        plan = dict(zip(entries, entries))['\0enum:Mode']
        self.assertEqual(plan.co_consts[-1],
                         {'ignored', 'red', 'crimson', 'blue'})
        ns = dict(__name__=__name__)
        exec(code, ns)
        mode = ns['Mode']
        self.assertIs(mode.red, mode.crimson)
        self.assertEqual(mode.green.value, 4)
        self.assertNotIn('ignored', mode.__members__)

    def test_typed_dict_plan_rechecks_annotations(self):
        import typing
        code = self.prepare("""
from typing import TypedDict
class Row(TypedDict):
    x: T
    y: int
    z: bytes
""")
        entries = iter(code.co_consts[-1])
        plan = dict(zip(entries, entries))['\0td:Row']
        ns = dict(__name__=__name__, T=str)
        exec(code, ns)
        self.assertIs(ns['Row'].__required_keys__, plan.co_consts[-1][1])
        ns['T'] = typing.NotRequired[str]
        exec(code, ns)
        self.assertEqual(ns['Row'].__optional_keys__, {'x'})
        self.assertEqual(ns['Row'].__required_keys__, {'y', 'z'})

    def test_skip_qualified_typed_dict_plan(self):
        code = self.prepare("""
from typing import TypedDict, NotRequired
class Info(TypedDict):
    x: int
    y: int
    z: NotRequired[str]
""")
        self.assertFalse(code.co_flags & 0x20000000)
