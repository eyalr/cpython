"""Lower the built-in frozen module headers into a postorder object graph.

Only used by the experimental frozen_image make target. Offsets are relative
to an immutable byte pool. Edges are 16-bit indexes within a single module.
Unsupported input falls back to the ordinary marshal reader for that module.
"""
import marshal
from pathlib import Path
import re
import sys
import types


class Image:
    def __init__(self):
        strings = Path("Include/internal/pycore_global_strings.h").read_text()
        self.ids = set(re.findall(r"^        STRUCT_FOR_ID\((\w+)\)", strings, re.M))
        self.used = {}
        self.pool = bytearray()
        self.offsets = {}

    def literal(self, tag, data):
        if tag in "AZ":
            name = data.decode("ascii")
            if name in self.ids:
                return [ord("I"), self.used.setdefault(name, len(self.used))]
        if data not in self.offsets:
            self.offsets[data] = len(self.pool)
            self.pool.extend(data)
        offset = self.offsets[data]
        return [ord(tag), offset & 65535, offset >> 16, len(data)]


class Module:
    def __init__(self, image, data):
        self.image = image
        self.data = data
        self.pos = 0
        self.count = 0
        self.refs = []
        self.words = []

    def take(self, size):
        start = self.pos
        self.pos += size
        if self.pos > len(self.data):
            raise ValueError("short record")
        return self.data[start:self.pos]

    def read(self, size=4):
        return int.from_bytes(self.take(size), "little")

    def object(self):
        tag = self.read(1)
        kind = chr(tag & 127)
        if kind == "r":
            index = self.refs[self.read()]
            if index is None:
                raise ValueError("cyclic constant")
            return index
        if tag & 128:
            slot = len(self.refs)
            self.refs.append(None)
        if kind in "sazAZut":
            length = self.read(1 if kind in "Zz" else 4)
            row = self.image.literal(kind, self.take(length))
        elif kind in "N.TF":
            row = [ord(kind)]
        elif kind == "l":
            digits = int.from_bytes(self.take(4), "little", signed=True)
            if abs(digits) > 5:
                raise ValueError("large integer")
            value = sum(self.read(2) << (15*i) for i in range(abs(digits)))
            if digits < 0:
                value = -value
            if not -(2**63) <= value < 2**63:
                raise ValueError("large integer")
            row = [ord("l")] + [(value >> (16*i)) & 65535 for i in range(4)]
        elif kind == "i":
            row = [ord("i"), self.read(2), self.read(2)]
        elif kind in "()>":
            n = self.read(1 if kind == ")" else 4)
            row = [ord(">" if kind == ">" else "("), n]
            row.extend(self.object() for _ in range(n))
        elif kind == ":":
            row = [ord(":")] + [self.object() for _ in range(3)]
        elif kind == "c":
            args = [self.read() for _ in range(4)]
            flags = self.read()
            fields = [self.object() for _ in range(8)]
            line = self.read()
            row = [ord("c"), *args, flags & 65535, flags >> 16, line,
                   *fields, self.object(), self.object()]
        else:
            raise ValueError(f"unsupported marshal type {kind!r}")
        if self.count >= 65535 or any(not 0 <= x < 65536 for x in row):
            raise ValueError("record exceeds 16-bit limit")
        if tag & 128:
            self.refs[slot] = self.count
        self.words.extend(row)
        self.count += 1
        return self.count - 1

    def build(self):
        if not isinstance(marshal.loads(self.data), types.CodeType):
            raise ValueError("expected code")
        self.object()
        if self.pos != len(self.data):
            raise ValueError("trailing data")
        return [self.count, *self.words]


def array(out, ctype, name, values):
    print(f"static const {ctype} {name}[] = {{", file=out)
    for i in range(0, len(values), 16):
        print("    " + ",".join(map(str, values[i:i+16])) + ",", file=out)
    print("};", file=out)


def generate(out):
    image = Image()
    sources = []
    source = Path("Python/frozen.c").read_text()
    # Only cover the bootstrap and stdlib tables, excluding test modules.
    tables = source.split("static const struct _frozen test_modules")[0]
    symbols = set(re.findall(r'\{"[^"]+", (_Py_M__\w+),', tables))
    for filename in re.findall(r'#include "(frozen_modules/[^"]+)"', source):
        text = (Path("Python") / filename).read_text()
        key = re.search(r"char (\w+)\[", text)[1]
        if key not in symbols:
            continue
        data = bytes(map(int, re.findall(r"\d+", text.split("{")[1].split("}")[0])))
        try:
            words = Module(image, data).build()
        except (IndexError, ValueError) as error:
            print(f"Skipping {key}: {error}", file=sys.stderr)
            continue
        print(f"extern const unsigned char {key}[];", file=out)
        array(out, "uint16_t", "ix" + key, words)
        sources.append((key, len(data)))
    if not sources:
        raise RuntimeError("no frozen headers recognized")
    array(out, "unsigned char", "pool", image.pool)
    print("static PyObject *const ids[] = {", file=out)
    for name in image.used:
        print(f"    &_Py_ID({name}),", file=out)
    print("};", file=out)
    print("static const uint16_t *index_for(const char *data, Py_ssize_t size) {", file=out)
    for key, size in sources:
        print(f"    if (data == (const char *){key} && size == {size}) return ix{key};", file=out)
    print("    return NULL;\n}", file=out)
    print(f"Generated {len(sources)} frozen graphs", file=sys.stderr)


if __name__ == "__main__":
    generate(sys.stdout)
