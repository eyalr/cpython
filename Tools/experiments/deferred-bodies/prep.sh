set -e
stock/python -X frozen_modules=on -m compileall -f -q -j1 -x '^lazy/Lib/test/' lazy/Lib lazybench/third >/dev/null
stock/python -X frozen_modules=on lazybench/pack.py "$@" lazy/Lib lazybench/third
