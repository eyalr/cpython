# Optional compact HTML5 entities experiment

The HTML package defers its public HTML5 entity dictionary until code requests
`html.entities`. Without the optional extension, named references first load
the Python literal. The extension uses a read-only table for named references
and leaves the dictionary unallocated until requested. Numeric references and
escaping do not load the extension. `html.parser` uses an exact-name check for
attribute references, and explicit access to `html.parser.html5_entities`
loads the public table. Once loaded, in-place mutations to that table are
visible to both modules.

The fallback literal in `Lib/html/_html5_data.py` is authoritative. Regenerate
the C table with `make regen-html-entities` or run
`python3 Tools/build/generate_html_entities.py`. Add `--check` to that command
to check reproducibility. The ordinary build does not build the extension.
An in-tree POSIX build can enable it after compiling the interpreter:

```sh
./python Tools/build/build_html_entities.py
./python -m test test_html test_html_entities test_htmlparser test_codeccallbacks
```

The script compiles and links the module against that interpreter and
places it in the interpreter's platform build directory. The prototype uses
the private bulk dictionary constructor and targets the same CPython build.
It is not a stable ABI extension.

To test an overlay with an already built interpreter, put the modified
`Lib/html` package in an overlay directory and use
`python3 Tools/build/build_html_entities.py --build /path/to/cpython --output-dir /path/to/overlay`.
Prepend that directory to `PYTHONPATH`. The normal path neither imports the large
Python literal nor reads a generated sidecar.

Warm semicolon and non-semicolon matches for a handful of common entities use
direct comparisons before the larger table search. Each returning C
dictionary is freshly allocated, mutable and follows the original literal
insertion order. Exact-match and longest-prefix lookup share read-only
records. Other differences include later appearance of `html.entities` in
`sys.modules` and the package namespace. Access through
`html.entities` still works. The full regression suite and non-POSIX
builds remain unverified.
