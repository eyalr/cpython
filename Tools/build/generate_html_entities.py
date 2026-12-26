#!/usr/bin/env python3
"""Generate compact C tables from the checked-in HTML5 entity literal."""

import argparse
import ast
from pathlib import Path
import re


def read_entities(path):
    tree = ast.parse(path.read_text(encoding="utf-8"), filename=str(path))
    factory, = (
        node for node in tree.body
        if isinstance(node, ast.FunctionDef) and node.name == "_create_html5"
    )
    body, = factory.body
    if not isinstance(body, ast.Return) or not isinstance(body.value, ast.Dict):
        raise ValueError("expected a dictionary literal")
    items = ast.literal_eval(body.value)
    if len(items) != len(body.value.keys):
        raise ValueError("duplicate HTML5 entity name")
    return items


def generate(entities):
    ends = []
    names = bytearray()
    values = {}
    second_chars = [0]
    packed_values = []
    for name, value in entities.items():
        if len(name) < 2 or not re.fullmatch(r"[A-Za-z0-9]+;?", name):
            raise ValueError(f"unsupported entity name {name!r}")
        names.extend(name.encode("ascii"))
        if value not in values:
            values[value] = len(values)
            if len(value) not in (1, 2) or any(
                ord(c) == 0 or 0xD800 <= ord(c) <= 0xDFFF for c in value
            ):
                raise ValueError(f"unsupported entity value {value!r}")
            second = ord(value[1]) if len(value) == 2 else 0
            if second not in second_chars:
                second_chars.append(second)
            packed_values.append(ord(value[0]) | (second_chars.index(second) << 21))
        ends.append((len(names), values[value]))
    if len(names) > 65535 or len(values) > 65536 or len(second_chars) > 2048:
        raise ValueError("HTML5 entity table exceeds the C representation")

    yield "/* Generated from Lib/html/_html5_data.py by"
    yield "   Tools/build/generate_html_entities.py. Do not edit. */"
    yield ""
    yield "static const unsigned char entity_names[] = {"
    for start in range(0, len(names), 16):
        yield "    " + ", ".join(f"0x{byte:02x}" for byte in names[start:start + 16]) + ","
    yield "};"
    yield ""
    yield "static const struct {"
    yield "    uint16_t name_end;"
    yield "    uint16_t value_index;"
    yield "} entity_records[] = {"
    for i in range(0, len(ends), 5):
        yield "    " + ", ".join(
            f"{{{end}, {value}}}" for end, value in ends[i:i + 5]
        ) + ","
    yield "};"
    yield ""
    yield "/* Low 21 bits are the first code point. Upper bits index the second. */"
    yield "static const uint32_t entity_values[] = {"
    for i in range(0, len(packed_values), 8):
        yield "    " + ", ".join(
            f"0x{value:08x}" for value in packed_values[i:i + 8]
        ) + ","
    yield "};"
    yield ""
    yield "static const uint32_t entity_second_chars[] = {"
    yield "    " + ", ".join(f"0x{character:x}" for character in second_chars) + ","
    yield "};"
    yield ""
    yield f"#define HTML5_MAX_NAME_LENGTH {max(map(len, entities))}"
    names_to_records = {name: i for i, name in enumerate(entities)}
    sorted_names = sorted(entities)
    names_to_indices = {name: i for i, name in enumerate(sorted_names)}
    yield "static const struct {"
    yield "    uint16_t record;"
    yield "    uint16_t parent;"
    yield "} sorted_entities[] = {"
    for i in range(0, len(sorted_names), 5):
        entries = []
        for name in sorted_names[i:i + 5]:
            parent = next((names_to_indices[name[:n]]
                           for n in range(len(name) - 1, 1, -1)
                           if name[:n] in names_to_indices), 65535)
            entries.append(f"{{{names_to_records[name]}, {parent}}}")
        yield "    " + ", ".join(entries) + ","
    yield "};"
    yield ""
    # Open-addressed exact lookup avoids ordered search on recognized names.
    hash_size = 1 << (len(entities) * 3 // 2).bit_length()
    exact = [0] * hash_size
    for index, name in enumerate(entities, 1):
        hash_value = 2166136261
        for byte in name.encode("ascii"):
            hash_value = ((hash_value ^ byte) * 16777619) & 0xffffffff
        slot = hash_value & (hash_size - 1)
        while exact[slot] != 0:
            slot = (slot + 1) & (hash_size - 1)
        exact[slot] = index
    yield "static const uint16_t exact_entities[] = {"
    for i in range(0, len(exact), 16):
        yield "    " + ", ".join(str(value) for value in exact[i:i + 16]) + ","
    yield "};"
    yield ""
    yield "/* Fast paths for common markup characters. */"
    yield "static uint16_t"
    yield "common_entity(const unsigned char *query, Py_ssize_t len)"
    yield "{"
    yield "    if (len < 2 || len > 5) {"
    yield "        return UINT16_MAX;"
    yield "    }"
    yield "    switch (len * 256 + query[0]) {"
    common = (
        "amp", "amp;", "lt", "lt;", "gt", "gt;",
        "quot", "quot;", "apos;", "nbsp", "nbsp;",
    )
    for name in common:
        if name not in names_to_records:
            continue
        yield f"    case {len(name)} * 256 + {ord(name[0])}:"
        yield f'        if (memcmp(query, "{name}", {len(name)}) == 0) {{'
        yield f"            return {names_to_records[name]};"
        yield "        }"
        yield "        break;"
    yield "    }"
    yield "    return UINT16_MAX;"
    yield "}"


def main():
    root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=root / "Lib/html/_html5_data.py")
    parser.add_argument("--output", type=Path, default=root / "Modules/_htmlentities_data.h")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    content = "\n".join(generate(read_entities(args.source))) + "\n"
    if args.check:
        if args.output.read_text(encoding="ascii") != content:
            parser.error(f"{args.output} is out of date")
    else:
        args.output.write_text(content, encoding="ascii", newline="\n")


if __name__ == "__main__":
    main()
