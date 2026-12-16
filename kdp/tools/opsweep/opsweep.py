#!/usr/bin/env python3
"""opsweep — deterministic byte golden for every KDP opcode in both dialects.

This tool does NOT own an opcode table. It reads the generated, pinned view of
`ops/ops.json`:

  ops/generated/ops_table.inc   op rows, field schema, record schema
  ops/generated/ops_layout.inc  blob kind / fixed size / length offset per op
  ops/generated/ops_wire.h      wire version, flags, blob kind constants

`tests/fixtures/op-sweep.golden.txt` is a generated capture: one row per
GFX_OP_ROW, with the payload used to drive that op and the exact frame bytes the
flag-clear and flag-set writers must emit. Nothing in the row is hand-written;
the payload is a deterministic function of the generated field schema.

    python3 tools/opsweep/opsweep.py --emit    # regenerate the golden
    python3 tools/opsweep/opsweep.py --check   # fail if the golden drifted

The CTest gate `op-sweep-byte-identity` enumerates the SAME generated table,
feeds the golden payloads through `kdp_frame_append` in both dialects and
decodes the frames back, comparing every byte. `op-sweep-golden-check` runs
`--check`, so a generated-table change without a golden refresh is also red.

No third-party imports. Python 3.8+, stdlib only.
"""

import argparse
import os
import re
import struct
import sys
from collections import OrderedDict

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
GEN = os.path.join(ROOT, "ops", "generated")
GOLDEN = os.path.join(ROOT, "tests", "fixtures", "op-sweep.golden.txt")

TABLE = os.path.join(GEN, "ops_table.inc")
LAYOUT = os.path.join(GEN, "ops_layout.inc")
WIRE_H = os.path.join(GEN, "ops_wire.h")

SEQ = 0x5A  # the sweep's fixed frame_seq, not a table value
FORMAT = 1

# The generated table's no-wire sentinel (log_i32, a wasm import). It is read
# from ops_table.inc; SENTINEL is only checked against it, never used to invent
# an opcode.
SENTINEL = 0xFF


def number(token):
    """'0xC0U' / '4U' / '15' -> int, with no hand-maintained constant copy."""
    return int(token.strip().rstrip("Uu"), 0)


def macro_args(line, macro):
    text = line.strip()
    prefix = macro + "("
    if not text.startswith(prefix) or not text.endswith(")"):
        return None
    args = [piece.strip() for piece in text[len(prefix):-1].split(",")]
    return args


def unquote(token):
    if len(token) >= 2 and token[0] == '"' and token[-1] == '"':
        return token[1:-1]
    return token


def load_defs():
    defs = {}
    with open(WIRE_H, "r", encoding="utf-8") as handle:
        for line in handle:
            match = re.match(r"^\s*#define\s+(\w+)\s+(\S+)", line)
            if match is None:
                continue
            try:
                # The header also defines string kinds and function-like
                # macros; only numeric constants are table-derived wire facts.
                defs[match.group(1)] = number(match.group(2))
            except ValueError:
                continue
    want = [
        "GFX_WIRE_VERSION", "GFX_WIRE_HEADER_BYTES", "GFX_KDP_EXT_FLAG",
        "GFX_KDP_EXT_MIN_OPCODE", "GFX_OP_END_FRAME", "GFX_BLOB_NONE",
        "GFX_BLOB_LEN8", "GFX_BLOB_LEN16", "GFX_BLOB_CONST", "GFX_BLOB_TLV",
    ]
    missing = [name for name in want if name not in defs]
    if missing:
        raise SystemExit("opsweep: ops_wire.h is missing %s" % ", ".join(missing))
    return defs


def load_table():
    ops = []
    fields = OrderedDict()
    records = OrderedDict()
    with open(TABLE, "r", encoding="utf-8") as handle:
        for line in handle:
            args = macro_args(line, "GFX_OP_ROW")
            if args is not None:
                if len(args) != 7:
                    raise SystemExit("opsweep: bad GFX_OP_ROW: %s" % line.strip())
                name = args[0]
                ops.append({
                    "name": name,
                    "opcode": number(args[2]),
                    "kind": unquote(args[3]),
                })
                continue
            args = macro_args(line, "GFX_FIELD_ROW")
            if args is not None:
                if len(args) != 5:
                    raise SystemExit("opsweep: bad GFX_FIELD_ROW: %s" % line.strip())
                fields.setdefault(args[0], []).append({
                    "type": args[1],
                    "name": args[2],
                    "bytes": number(args[3]),
                    "signed": number(args[4]) != 0,
                })
                continue
            args = macro_args(line, "GFX_RECORD_ROW")
            if args is not None:
                if len(args) != 6:
                    raise SystemExit("opsweep: bad GFX_RECORD_ROW: %s" % line.strip())
                records.setdefault(args[0], []).append({
                    "id": number(args[1]),
                    "name": unquote(args[2]),
                    "type": args[3],
                    "bytes": number(args[4]),
                    "self_describing": number(args[5]) != 0,
                })
    if not ops or len(set(op["name"] for op in ops)) != len(ops):
        raise SystemExit("opsweep: ops_table.inc has no rows or a duplicate name")
    return ops, fields, records


def load_layout():
    layouts = OrderedDict()
    with open(LAYOUT, "r", encoding="utf-8") as handle:
        for line in handle:
            args = macro_args(line, "GFX_WIRE_ROW")
            if args is None:
                continue
            if len(args) != 7:
                raise SystemExit("opsweep: bad GFX_WIRE_ROW: %s" % line.strip())
            layouts[unquote(args[6])] = {
                "opcode": number(args[1]),
                "fixed": number(args[2]),
                "blob": number(args[3]),
                "unit": number(args[4]),
                "len_off": number(args[5]),
            }
    if not layouts:
        raise SystemExit("opsweep: ops_layout.inc has no GFX_WIRE_ROW rows")
    return layouts


def scalar_bytes(field_type, index):
    """One deterministic, asymmetric scalar value for a field.

    Signed fields are negative so a future decoder that reads them unsigned
    cannot agree with the golden; unsigned fields are non-zero patterns so a
    writer that forgets a field cannot agree either. This is a POLICY, not a
    per-op vector: it reads nothing but the field's generated type.
    """
    if field_type == "u8":
        return bytes([(0x40 + 0x17 * index) & 0xFF])
    if field_type == "i16":
        return struct.pack("<h", -(0x1000 + 0x11 * index))
    if field_type == "u16":
        return struct.pack("<H", (0xA500 + 0x111 * index) & 0xFFFF)
    if field_type == "u32":
        return struct.pack("<I", (0xA5A50000 + 0x01010101 * index) & 0xFFFFFFFF)
    if field_type == "i32":
        return struct.pack("<i", -(0x1234567 + index))
    raise SystemExit("opsweep: unknown generated scalar type %r" % field_type)


def blob_bytes(opname, count):
    seed = sum(bytearray(opname.encode("ascii")))
    return bytes(((seed + 0x31 * i) & 0xFF) for i in range(count))


def constant_blob(layout):
    """The fixed blob's bytes. A 36-byte matrix blob is the 16.16 identity:
    a codec sweep should emit state a rasteriser can legally accept."""
    unit = layout["unit"]
    if unit == 36:
        words = [0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x00010000]
        return b"".join(struct.pack("<I", word) for word in words)
    return blob_bytes("const-blob", unit)


def record_bytes(name, rows):
    out = bytearray()
    for row in rows:
        out.append(row["id"])
        field_type = row["type"]
        if field_type == "str8":
            value = row["name"].encode("utf-8")
            out.append(len(value))
            out.extend(value)
            continue
        width = row["bytes"]
        if width <= 0 or width > 255:
            raise SystemExit("opsweep: record field %s.%s has no fixed width"
                             % (name, row["name"]))
        out.append(width)
        seed = row["id"]
        if field_type == "u8":
            out.append((seed * 0x11 + 3) & 0xFF)
        elif field_type in ("u16", "i16"):
            out.extend(struct.pack("<H", (0x1200 + seed * 0x0101) & 0xFFFF))
        elif field_type in ("u32", "i32"):
            out.extend(struct.pack("<I", (0xA5A50000 +
                                          seed * 0x01010101) & 0xFFFFFFFF))
        else:
            raise SystemExit("opsweep: unknown record type %r" % field_type)
    return bytes(out)


def payload_for(name, fields, layout, records, defs):
    if name in records:
        # The generated field table gives record ops one `none` placeholder;
        # only a real scalar or blob field would be a second payload authority.
        real_fields = [f for f in fields.get(name, []) if f["type"] != "none"]
        if layout["blob"] != defs["GFX_BLOB_TLV"] or real_fields:
            raise SystemExit("opsweep: %s mixes a record with fields" % name)
        return record_bytes(name, records[name])

    out = bytearray()
    cursor = 0
    length_field = None
    for index, field in enumerate(fields.get(name, [])):
        field_type = field["type"]
        if field_type in ("blob", "none") or field["bytes"] == 0:
            continue
        width = field["bytes"]
        if width not in (1, 2, 4):
            raise SystemExit("opsweep: %s.%s has unsupported width %d"
                             % (name, field["name"], width))
        if cursor == layout["len_off"]:
            length_field = field
        out.extend(scalar_bytes(field_type, index))
        cursor += width
    if cursor != layout["fixed"]:
        raise SystemExit("opsweep: %s fixed fields are %d bytes, layout says %d"
                         % (name, cursor, layout["fixed"]))

    blob = layout["blob"]
    if blob == defs["GFX_BLOB_NONE"]:
        return bytes(out)
    if blob in (defs["GFX_BLOB_LEN8"], defs["GFX_BLOB_LEN16"]) and \
            length_field is None:
        raise SystemExit("opsweep: %s declares a length blob but no field" % name)
    if blob in (defs["GFX_BLOB_LEN8"], defs["GFX_BLOB_LEN16"]):
        unit = layout["unit"]
        if unit == 0:
            raise SystemExit("opsweep: %s has a zero blob unit" % name)
        count = (2 if unit > 1 else 3) if blob == defs["GFX_BLOB_LEN8"] else 3
        size = count * unit
        start = layout["len_off"]
        width = 1 if blob == defs["GFX_BLOB_LEN8"] else 2
        if length_field["bytes"] != width or length_field["type"] not in (
                "u8", "u16"):
            raise SystemExit("opsweep: %s length field type does not match blob"
                             % name)
        out[start:start + width] = (bytes([count]) if width == 1
                                    else struct.pack("<H", count))
        return bytes(out) + blob_bytes(name, size)
    if blob == defs["GFX_BLOB_CONST"]:
        return bytes(out) + constant_blob(layout)
    if blob == defs["GFX_BLOB_TLV"]:
        raise SystemExit("opsweep: %s has a TLV blob but no record schema" % name)
    raise SystemExit("opsweep: %s uses unknown blob kind %d" % (name, blob))


def crc16(data):
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else \
                (crc << 1) & 0xFFFF
    return crc


def frame(opcode, payload, flags, defs):
    header = bytes([
        defs["GFX_WIRE_VERSION"], SEQ, 0, 1, flags, 0,
    ])
    if opcode == defs["GFX_OP_END_FRAME"]:
        body = b""
    elif flags & defs["GFX_KDP_EXT_FLAG"] and \
            opcode >= defs["GFX_KDP_EXT_MIN_OPCODE"]:
        body = bytes([opcode, len(payload)]) + payload
    else:
        body = bytes([opcode]) + payload
    if len(payload) > 255 and flags & defs["GFX_KDP_EXT_FLAG"] and \
            opcode >= defs["GFX_KDP_EXT_MIN_OPCODE"]:
        raise SystemExit("opsweep: an extension payload does not fit the u8")
    # A flagged frame authenticates its header; a flag-clear frame keeps the
    # historical payload-only range. Both ranges are the codec's, not ours.
    start = 0 if flags & defs["GFX_KDP_EXT_FLAG"] else \
        defs["GFX_WIRE_HEADER_BYTES"]
    checksum = crc16((header + body)[start:])
    return header + body + bytes([defs["GFX_OP_END_FRAME"]]) + \
        struct.pack("<H", checksum)


def expectation(opcode, layout, defs):
    if layout is None:
        return "no-wire"
    if opcode == defs["GFX_OP_END_FRAME"]:
        return "framing"
    if layout["blob"] == defs["GFX_BLOB_TLV"]:
        return "flagged-only"
    if opcode >= defs["GFX_KDP_EXT_MIN_OPCODE"]:
        return "ext-length"
    return "fixed-dialects"


def hexfield(data):
    return data.hex() if data else "-"


def render():
    defs = load_defs()
    ops, fields, records = load_table()
    layouts = load_layout()

    wire_ops = {op["name"]: op for op in ops if op["name"] in layouts}
    no_wire = [op for op in ops if op["name"] not in layouts]
    if len(wire_ops) != len(layouts):
        raise SystemExit("opsweep: ops_table.inc and ops_layout.inc disagree")
    for op in no_wire:
        if op["opcode"] != SENTINEL:
            raise SystemExit("opsweep: %s has no wire row but opcode %02X"
                             % (op["name"], op["opcode"]))

    lines = [
        "# kdp opcode sweep golden - GENERATED by tools/opsweep/opsweep.py. DO NOT EDIT.",
        "# source: ops/generated/ops_table.inc, ops/generated/ops_layout.inc,",
        "#          ops/generated/ops_wire.h (all generated from ops/ops.json).",
        "# columns: name opcode expect payload_hex core_frame_hex ext_frame_hex",
        "format %d" % FORMAT,
        "wire %d" % defs["GFX_WIRE_VERSION"],
        "header %d" % defs["GFX_WIRE_HEADER_BYTES"],
        "seq %02x" % SEQ,
        "count %d" % len(ops),
    ]

    for op in ops:
        name = op["name"]
        layout = layouts.get(name)
        want = expectation(op["opcode"], layout, defs)
        if want == "no-wire":
            lines.append("%s - %s - - -" % (name, want))
            continue

        payload = b"" if want == "framing" else \
            payload_for(name, fields, layout, records, defs)
        if len(payload) > 255:
            raise SystemExit("opsweep: %s payload is %d bytes"
                             % (name, len(payload)))
        core = b"" if want == "flagged-only" else \
            frame(op["opcode"], payload, 0, defs)
        ext = frame(op["opcode"], payload, defs["GFX_KDP_EXT_FLAG"], defs)

        # The two dialects are asserted, not merely recorded: core opcodes are
        # byte-identical after the header; extension opcodes differ by exactly
        # their generated u8 length; the two TLV rows are the named exception.
        if want in ("framing", "fixed-dialects"):
            if core[6:-3] != ext[6:-3]:
                raise SystemExit("opsweep: %s differs between dialects" % name)
        elif want == "ext-length":
            if ext[6] != op["opcode"] or ext[7] != len(payload) or \
                    ext[8:-3] != core[7:-3]:
                raise SystemExit("opsweep: %s length byte is not the only "
                                 "dialect difference" % name)
        lines.append("%s %02x %s %s %s %s" % (
            name, op["opcode"], want, hexfield(payload),
            hexfield(core), hexfield(ext)))
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--emit", action="store_true",
                      help="rewrite the golden fixture from the generated table")
    mode.add_argument("--check", action="store_true",
                      help="fail unless the committed golden is byte-exact")
    args = parser.parse_args()

    text = render()
    if args.emit:
        os.makedirs(os.path.dirname(GOLDEN), exist_ok=True)
        with open(GOLDEN, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
        rows = sum(1 for line in text.splitlines()
                   if line and not line.startswith("#") and
                   not line.split(" ", 1)[0] in
                   ("format", "wire", "header", "seq", "count"))
        print("opsweep: emitted %d opcode row(s) to %s"
              % (rows, os.path.relpath(GOLDEN, ROOT)))
        return 0

    try:
        with open(GOLDEN, "r", encoding="utf-8", newline="") as handle:
            committed = handle.read()
    except OSError as exc:
        print("opsweep: cannot read golden: %s" % exc, file=sys.stderr)
        return 1
    if committed != text:
        expected = text.splitlines()
        actual = committed.splitlines()
        for index in range(max(len(expected), len(actual))):
            want = expected[index] if index < len(expected) else "<missing>"
            got = actual[index] if index < len(actual) else "<missing>"
            if want != got:
                print("opsweep: golden drift at line %d\n  want %s\n  got  %s"
                      % (index + 1, want, got), file=sys.stderr)
                break
        return 1
    rows = sum(1 for line in text.splitlines()
               if line and not line.startswith("#") and
               not line.split(" ", 1)[0] in
               ("format", "wire", "header", "seq", "count"))
    print("opsweep: %d opcode row(s) match the generated table"
          % rows)
    return 0


if __name__ == "__main__":
    sys.exit(main())
