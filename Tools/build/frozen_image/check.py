"""Compare generated graphs with independent loads from copied buffers."""
import _imp
import marshal
import sys
import types
import unittest


class FrozenImageTests(unittest.TestCase):
    def compare_code(self, left, right):
        self.assertIsInstance(left, types.CodeType)
        self.assertIsNot(left, right)
        self.assertEqual(left, right)
        self.assertEqual(hash(left), hash(right))
        for attr in (
            "co_argcount", "co_kwonlyargcount", "co_posonlyargcount",
            "co_stacksize", "co_flags", "co_code", "co_names", "co_varnames",
            "co_cellvars", "co_freevars", "co_filename", "co_name",
            "co_qualname", "co_firstlineno", "co_linetable", "co_exceptiontable",
            "_co_code_adaptive",
        ):
            self.assertEqual(getattr(left, attr), getattr(right, attr), attr)
        for a, b in zip(left.co_consts, right.co_consts, strict=True):
            if isinstance(a, types.CodeType):
                self.compare_code(a, b)
        self.count += 1

    def test_graphs(self):
        events = []

        def record(event, args):
            if event == "marshal.loads":
                events.append(args[0])

        sys.addaudithook(record)
        self.count = 0
        names = _imp._frozen_module_names()
        self.assertIn("os", names, "use -X frozen_modules=on")
        modules = 0
        for name in names:
            if name.startswith("__hello__"):
                break
            with self.subTest(module=name):
                data = bytes(_imp.find_frozen(name, withdata=True)[0])
                events.clear()
                graph = _imp.get_frozen_object(name)
                self.assertEqual(events, [data])
                original = _imp.get_frozen_object(name, data)
                self.compare_code(graph, original)
                self.assertEqual(marshal.dumps(graph), marshal.dumps(original))
                modules += 1
        print(f"Compared {self.count} code objects across {modules} modules")

    def test_user_buffer(self):
        other = compile("value = 42", "custom.py", "exec")
        supplied = _imp.get_frozen_object("os", marshal.dumps(other))
        self.assertEqual(supplied, other)


if __name__ == "__main__":
    unittest.main()
