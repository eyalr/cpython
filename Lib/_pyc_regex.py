"""Optional install-time cache for module-level re.compile calls."""

import _sre
import ast
import re
import warnings


_ALLOWED = int(re.A | re.I | re.U | re.M | re.S | re.X)


def _value(node, env):
    match node:
        case ast.Constant(value=x) if type(x) in (int, str, bytes):
            if type(x) is int or len(x) <= 4096:
                return x
        case ast.Name(id=name):
            return env[name]
        case ast.Attribute(value=ast.Name(id=('re' | '_rx' | '_re')), attr=name):
            return int(re.RegexFlag[name])
        case ast.BinOp(left=a, op=ast.BitOr(), right=b):
            return _value(a, env) | _value(b, env)
        case ast.BinOp(left=a, op=ast.Add(), right=b):
            x, y = _value(a, env), _value(b, env)
            if type(x) in (str, bytes) and len(x) + len(y) <= 4096:
                return x + y
        case ast.Call(func=ast.Attribute(value=ast.Name(id='_rx'), attr='escape'),
                      args=[arg], keywords=[]):
            x = _value(arg, env)
            if type(x) is str and len(x) <= 2048:
                return re.escape(x)
        case ast.Subscript(value=a, slice=ast.Slice(lower=ast.Constant(value=1),
                                                  upper=None, step=None)):
            return _value(a, env)[1:]
        case ast.BinOp(left=a, op=ast.Mod(), right=b):
            # Accept only simple string slots, never arbitrary format widths.
            fmt = _value(a, env)
            if type(fmt) is not str or fmt.count('%') > 32:
                raise ValueError
            if isinstance(b, ast.Dict):
                if None in b.keys:
                    raise ValueError
                values = {_value(k, env): _value(v, env)
                          for k, v in zip(b.keys, b.values)}
                if any(type(v) is not str for v in values.values()):
                    raise ValueError
                result = re.sub(r'%\((\w+)\)s', lambda m: values[m[1]], fmt)
            else:
                result = fmt.replace('%s', _value(b, env))
            if len(result) <= 4096:
                return result
    raise ValueError


def _program(pattern, flags):
    if type(pattern) not in (str, bytes) or type(flags) is not int or flags & ~_ALLOWED:
        raise ValueError
    parsed = re._parser.parse(pattern, flags)
    state = parsed.state
    if state.flags & re.LOCALE:
        raise ValueError
    code = re._compiler._code(parsed, flags)
    # BIGCHARSET embeds a native-endian block map.
    if len(code) > 4096 or any(op is re._constants.BIGCHARSET for op in code):
        raise ValueError
    names = tuple(state.groupdict.items())
    index = [None] * state.groups
    for name, number in names:
        index[number] = name
    program = b''.join(int(op).to_bytes(4, 'little') for op in code)
    data = (state.flags | flags, program, state.groups - 1,
            names, tuple(index))
    return pattern, flags, _sre.MAGIC, data


def prepare(code, source, filename):
    entries = {}
    work = 0

    def scan(body, env):
        nonlocal work
        for node in body:
            if isinstance(node, ast.ClassDef):
                scan(node.body, env.copy())
                continue
            if not isinstance(node, (ast.Assign, ast.AnnAssign, ast.Expr)):
                continue
            value = node.value
            if isinstance(node, ast.Assign):
                for target in node.targets:
                    if isinstance(target, ast.Name):
                        try:
                            env[target.id] = _value(value, env)
                        except (KeyError, TypeError, ValueError):
                            env.pop(target.id, None)
            for call in ast.walk(node):
                if work >= 128:
                    return
                if not (isinstance(call, ast.Call)
                        and isinstance(call.func, ast.Attribute)
                        and call.func.attr == 'compile'
                        and isinstance(call.func.value, ast.Name)
                        and call.func.value.id in ('re', '_re', '_rx')
                        and len(call.args) in (1, 2)):
                    continue
                work += 1
                try:
                    pattern = _value(call.args[0], env)
                    if call.keywords:
                        if (len(call.args) != 1 or len(call.keywords) != 1
                                or call.keywords[0].arg != 'flags'):
                            continue
                        flags = _value(call.keywords[0].value, env)
                    else:
                        flags = _value(call.args[1], env) if len(call.args) == 2 else 0
                    entries[pattern, flags] = _program(pattern, flags)
                except (KeyError, TypeError, ValueError, OverflowError,
                        RecursionError, re.PatternError, Warning):
                    # Keep errors and warnings at the original call site.
                    continue

    with warnings.catch_warnings():
        warnings.simplefilter('error')
        try:
            scan(ast.parse(source, filename).body, {})
        except (SyntaxError, Warning, RecursionError):
            return code
    if not entries:
        return code
    return code.replace(co_flags=code.co_flags | 0x10000000,
                        co_consts=code.co_consts + (tuple(entries.values()),))
