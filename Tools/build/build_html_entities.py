#!/usr/bin/env python3
"""Build the optional extension against an in-tree CPython executable."""

import argparse
import json
from pathlib import Path
import shlex
import subprocess
import sys


def main():
    here = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=here)
    parser.add_argument("--output-dir", type=Path)
    args = parser.parse_args()
    base = args.build.resolve()
    config = json.loads(subprocess.check_output(
        [str(base / "python"), "-IS", "-c",
         "import json, sysconfig; print(json.dumps(sysconfig.get_config_vars()))"],
        cwd=base,
        text=True,
    ))
    subprocess.run([sys.executable, str(here / "Tools/build/generate_html_entities.py")],
                   check=True)
    output_dir = args.output_dir
    if output_dir is None:
        output_dir = base / (base / "pybuilddir.txt").read_text().strip()
    output_dir.mkdir(parents=True, exist_ok=True)
    output = output_dir / ("_htmlentities" + config["EXT_SUFFIX"])
    obj = output_dir / "_htmlentities.o"
    include = [f"-I{base}", f"-I{base / 'Include'}",
               f"-I{base / 'Include/internal'}"]
    subprocess.run(
        [*shlex.split(config["CC"]), *shlex.split(config["CFLAGS"]),
         *shlex.split(config["CCSHARED"]), "-std=c11",
         "-DPy_BUILD_CORE_MODULE", *include,
         "-c", str(here / "Modules/_htmlentities.c"), "-o", str(obj)],
        check=True,
    )
    subprocess.run(
        [*shlex.split(config["LDSHARED"]), str(obj), "-o", str(output)],
        check=True,
    )
    print(output)


if __name__ == "__main__":
    main()
