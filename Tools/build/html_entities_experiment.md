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

The cached lookup version adds an 8 KiB read-only exact-name index. Its
64-slot cache holds exact immutable Unicode objects and uses 640 bytes of
module state on the tested 64-bit build. It caches only non-Latin1 values
because the runtime already caches Latin-1 characters. Each interpreter
owns its cache. A module critical section protects reference publication
in free-threaded builds, and string allocation runs outside the lock.

Across eight paired blocks of repeated operations, the prototype saved
5.7% CPU for common named references, 52.3% for unknown or prefix-only
references, 3.1% for common parser attributes and 2.8% after materializing
the public table. A repeated uncommon Unicode reference case remained
4.4% slower at the paired median. These figures describe the measured
workloads and host. Additional memory from the cache and the uncommon
reference slowdown remain provisional costs. The cache does not change
when a caller mutates the public dictionary, because use of that dictionary
bypasses the compact path.

On the tested Linux builds, seven focused tests passed with both the GIL
and the GIL disabled, 114 existing tests passed on the GIL build, and six
free-threaded workers exercised the compact cache while garbage collection
ran. A subinterpreter changed its own public dictionary without affecting
the parent interpreter.
