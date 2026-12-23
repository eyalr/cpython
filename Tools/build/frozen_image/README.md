# Experimental frozen module image

Build the regular native interpreter first. From the root of a non-shared
in-tree Unix build, run

```sh
make -f Makefile -f Tools/build/frozen_image/Makefile python-graph
./python-graph -X frozen_modules=on Tools/build/frozen_image/check.py
./python-graph -X frozen_modules=on -X no_debug_ranges Tools/build/frozen_image/check.py
./python-graph -X frozen_modules=on -m test test_frozen test_marshal test_importlib
```

The extra target builds a separate executable. Ordinary builds leave the
feature disabled. Build products include Python/frozen_image_data.h,
Python/import_image.o and python-graph. The generated header must match the
frozen module headers used by this build.

The generator turns built-in marshal streams into postorder records with
16-bit indexes, pools identical payloads and selects existing static
identifiers. Python/import.c dispatches by the exact compiled array address
and size. The original arrays still supply audit events and raw frozen data.
Other inputs use the regular marshal reader.

The loader walks each module's records once and calls the normal code
constructor. Each load gets independent code objects and adaptive bytecode.
Only generated records are trusted. Never use a runtime-provided index.
The original arrays increase the executable footprint alongside the image.
This experiment does not change the pyc format or install an interpreter.
Cross builds, shared libraries and free-threaded builds are untested.
