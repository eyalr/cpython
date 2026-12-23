# Use after a normal in-tree native, non-shared build.
FROZEN_IMAGE_DIR = Tools/build/frozen_image
FROZEN_IMAGE_OBJS = $(subst Python/import.o,Python/import_image.o,$(LINK_PYTHON_OBJS))

Python/frozen_image_data.h: $(FROZEN_FILES_OUT) Python/frozen.c $(FROZEN_IMAGE_DIR)/generate.py Include/internal/pycore_global_strings.h python
	./python -S -B $(FROZEN_IMAGE_DIR)/generate.py > $@.tmp
	mv $@.tmp $@

Python/import_image.o: Python/import.c Python/frozen_image_data.h $(FROZEN_IMAGE_DIR)/loader.h $(PYTHON_HEADERS)
	$(CC) $(PY_CORE_CFLAGS) -IPython -I$(FROZEN_IMAGE_DIR) -DPy_EXPERIMENTAL_FROZEN_IMAGE -c $< -o $@

python-graph: $(FROZEN_IMAGE_OBJS) Programs/python.o pybuilddir.txt
	$(LINKCC) $(PY_CORE_EXE_LDFLAGS) $(LINKFORSHARED) -o $@ Programs/python.o $(PLATFORM_MAIN_OBJS) $(FROZEN_IMAGE_OBJS) $(LIBS) $(MODLIBS) $(SYSLIBS)
