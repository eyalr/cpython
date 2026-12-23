"""Opt-in preparation of generated code and binding plans for class factories."""

import ast
import keyword
import warnings


def _name(expr):
    if isinstance(expr, ast.Attribute):
        return expr.attr
    if isinstance(expr, ast.Name):
        return expr.id


def _constructor(names):
    if len(names) > 64:
        return None
    for name in names:
        if (not isinstance(name, str) or not name.isidentifier()
                or name.startswith('_') or keyword.iskeyword(name)):
            return None
    args = ', '.join(names)
    if len(names) == 1:
        args += ','
    return f'lambda _cls, {args}: _tuple_new(_cls, ({args}))'


def _dataclass(fields, decorator, names):
    # Only pass builtin placeholders to the real generator. Neither
    # annotations nor default expressions from the input are evaluated.
    import dataclasses
    options = dict(init=True, repr=True, eq=True, order=False,
                   unsafe_hash=False, frozen=False, match_args=True,
                   kw_only=False, slots=False, weakref_slot=False)
    if isinstance(decorator, ast.Call):
        if decorator.args:
            return None
        for kw in decorator.keywords:
            if kw.arg is None:
                # Check the effective options when applying the plan.
                continue
            if (kw.arg not in options or not isinstance(kw.value, ast.Constant)
                    or type(kw.value.value) is not bool):
                return None
            options[kw.arg] = kw.value.value
    attrs = {'__module__': __name__, '__annotations__': {}}
    if '__hash__' in names:
        attrs['__hash__'] = None
    if '__post_init__' in names:
        attrs['__post_init__'] = None
    for name, field in fields.items():
        if name.startswith('__') or not name.isidentifier():
            return None
        attrs['__annotations__'][name] = int
        value = field.value
        if isinstance(value, ast.Call) and _name(value.func) == 'field':
            kwds = {}
            for kw in value.keywords:
                if kw.arg == 'default_factory':
                    kwds[kw.arg] = int
                elif kw.arg == 'default':
                    kwds[kw.arg] = 0
                elif (kw.arg in ('repr', 'init', 'compare', 'kw_only', 'hash')
                      and isinstance(kw.value, ast.Constant)
                      and type(kw.value.value) is bool):
                    kwds[kw.arg] = kw.value.value
            attrs[name] = dataclasses.field(**kwds)
        elif value is not None:
            attrs[name] = 0
    shape = type('_Shape', (), attrs)
    return dataclasses._process_class(shape, **options, _source_only=True)


def _sources(tree, code):
    classes = {obj.co_name: obj for obj in code.co_consts
               if isinstance(obj, type(code))}
    known = {}
    for stmt in tree.body:
        if isinstance(stmt, ast.ClassDef):
            if len(stmt.bases) == 1:
                base = _name(stmt.bases[0])
                if base in ('Enum', 'IntEnum', 'StrEnum', 'Flag', 'IntFlag'):
                    names = frozenset(
                        s.targets[0].id for s in stmt.body
                        if isinstance(s, ast.Assign) and len(s.targets) == 1
                        and isinstance(s.targets[0], ast.Name)
                        and not s.targets[0].id.startswith('_')
                        and isinstance(s.value, ast.Constant)
                        and type(s.value.value) in (int, str))
                    if 4 <= len(names) <= 512:
                        yield names, '\0enum:' + stmt.name
                elif base == 'TypedDict':
                    # Subscripted qualifiers need the general runtime path.
                    # Do not retain a key set that is unlikely to be used.
                    fields = [s for s in stmt.body if isinstance(s, ast.AnnAssign)]
                    if (3 <= len(fields) <= 256 and
                            all(isinstance(s.target, ast.Name) and
                                isinstance(s.annotation, ast.Name) for s in fields)):
                        keys = tuple(s.target.id for s in fields)
                        yield (keys, frozenset(keys)), '\0td:' + stmt.name
            fields = {f.target.id: f for f in stmt.body
                      if isinstance(f, ast.AnnAssign)
                      and isinstance(f.target, ast.Name)}
            if len(fields) > 64:
                continue
            bases = {_name(base) for base in stmt.bases}
            if 'NamedTuple' in bases:
                yield _constructor(fields), 'eval'
            if bases & {'NamedTuple', 'TypedDict'} and code.co_flags & 0x1000000:
                for field in fields.values():
                    if not isinstance(field.annotation, ast.Name):
                        try:
                            yield ast.unparse(field.annotation), 'eval'
                        except (ValueError, RecursionError, Warning):
                            continue
            class_code = classes.get(stmt.name)
            if class_code is not None:
                yield from _sources(stmt, class_code)
                for dec in stmt.decorator_list:
                    if _name(dec.func if isinstance(dec, ast.Call) else dec) == 'dataclass':
                        try:
                            merged = {}
                            for base in reversed(stmt.bases):
                                merged.update(known.get(_name(base), {}))
                            merged.update(fields)
                            if len(merged) <= 64:
                                known[stmt.name] = merged
                                shape = _dataclass(merged, dec, class_code.co_names)
                                if shape:
                                    yield shape, '\0dc:' + stmt.name
                        except (ValueError, TypeError, SyntaxError, Warning):
                            pass
            exprs = stmt.bases
        elif isinstance(stmt, (ast.Assign, ast.AnnAssign)):
            exprs = (stmt.value,)
        else:
            continue
        for call in exprs:
            if not isinstance(call, ast.Call) or _name(call.func) != 'namedtuple':
                continue
            if len(call.args) < 2:
                continue
            fields = call.args[1]
            if isinstance(fields, ast.Constant) and isinstance(fields.value, str):
                if len(fields.value) <= 4096:
                    yield _constructor(fields.value.replace(',', ' ').split()), 'eval'
            elif isinstance(fields, (ast.Tuple, ast.List)):
                if all(isinstance(x, ast.Constant) for x in fields.elts):
                    yield _constructor([x.value for x in fields.elts]), 'eval'


def prepare(code, tree, optimize):
    entries = {}
    shared = {}
    with warnings.catch_warnings():
        warnings.simplefilter('error')
        for source, mode in _sources(tree, code):
            if mode.startswith(('\0enum:', '\0td:')):
                if len(entries) >= 128:
                    break
                template = compile('', '<class plan>', 'exec')
                entries[mode] = template.replace(co_consts=(None, source))
                continue
            plan = None
            key = source
            if mode.startswith('\0dc:'):
                key = mode
                source, plan = source
                mode = 'exec'
            if not source or len(source) > 16384 or key in entries:
                continue
            if len(entries) >= 128:
                break
            if plan is not None and (source, plan) in shared:
                entries[key] = shared[source, plan]
                continue
            try:
                factory = compile(source, '<string>', mode,
                                  dont_inherit=True, optimize=optimize)
                if plan is not None:
                    factory = factory.replace(co_consts=factory.co_consts + (plan,))
                    shared[source, plan] = factory
                entries[key] = factory
            except (SyntaxError, Warning, ValueError, RecursionError):
                continue
    if not entries:
        return code
    table = tuple(item for pair in entries.items() for item in pair)
    return code.replace(co_flags=code.co_flags | 0x20000000,
                        co_consts=code.co_consts + (table,))
