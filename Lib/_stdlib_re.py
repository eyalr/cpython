"""Precompiled regular expressions for internal standard library use."""

import _sre
import sys

if 're' in sys.modules:
    # Avoid retaining generated data if the full engine is already in use.
    from re import ASCII, DOTALL, IGNORECASE, MULTILINE, VERBOSE, compile, escape
else:
    import copyreg
    ASCII = 256
    DOTALL = 16
    IGNORECASE = 2
    MULTILINE = 8
    VERBOSE = 64
    _escapes = {i: '\\' + chr(i) for i in b'()[]{}?*+-|^$\\.&~# \t\n\r\v\f'}

    def _pickle(pattern):
        import re
        return re._compile, (pattern.pattern, pattern.flags)


    def compile(pattern, flags=0):
        # Editing a pattern or upgrading the engine must never use stale code.
        obj = _sre._find_program(pattern, flags)
        if obj is None:
            import re
            return re.compile(pattern, flags)

        # re registers its own reducer when imported. Preserve existing reducers.
        copyreg.dispatch_table.setdefault(type(obj), _pickle)
        return obj


    def escape(text):
        return text.translate(_escapes)
