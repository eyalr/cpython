"""Precompiled regular expressions for internal standard library use."""

import _sre
import sys

if 're' in sys.modules:
    # Avoid retaining generated data if the full engine is already in use.
    from re import ASCII, DOTALL, IGNORECASE, MULTILINE, VERBOSE, compile, escape
else:
    import copyreg
    from _stdlib_re_data import (
        ASCII, DOTALL, IGNORECASE, MULTILINE, VERBOSE, _escapes, _magic, _programs,
    )

    def _pickle(pattern):
        import re
        return re._compile, (pattern.pattern, pattern.flags)


    def compile(pattern, flags=0):
        # Editing a pattern or upgrading the engine must never use stale code.
        entry = _programs.get((pattern, flags))
        if entry is None or _sre.MAGIC != _magic:
            import re
            return re.compile(pattern, flags)

        effective_flags, groups, names, program = entry
        if names:
            index = [None] * (groups + 1)
            for name, number in names:
                index[number] = name
            index = tuple(index)
        else:
            index = (None,) * (groups + 1)
        obj = _sre.compile(pattern, effective_flags, list(program),
                           groups, dict(names), index)
        # re registers its own reducer when imported. Preserve existing reducers.
        copyreg.dispatch_table.setdefault(type(obj), _pickle)
        return obj


    def escape(text):
        return text.translate(_escapes)
