#!/usr/bin/env python3
"""fontbake — compile a font file into the sepia text artefact.

sepia is the only place a font file is ever parsed. This program is that place.
It reads one TTF/OTF face plus a codepoint set and emits, per
`sepia/docs/FONT_ARTEFACT.md`:

  sepia_metrics.h   generated C: sorted glyph + kern tables, a face descriptor
  atlas.png         MSDF atlas, 8-bit RGB, no alpha, origin top-left
  atlas.rgb         the same atlas as raw 8-bit RGB, row-major, top-down, no
                    header, exactly w*h*3 bytes (no PNG decoder on the device
                    or in wasm — the sampler reads these bytes directly)
  atlas.json        the authoritative atlas descriptor (msdf-atlas-gen layout)
  subset.<ext>      subsetted face, kern retained — only with --licence-embedded
  manifest.json     generator, input hash, bake params, licence, artefact hashes

Nothing here runs on device. The output is a build product, not a library.

Regenerate everything:
  python3 sepia/tools/fontbake/fontbake.py \\
      --font <face.otf> --out sepia/tools/fontbake/out/book \\
      --codepoints ascii-printable,U+00B7,U+2014,U+2019,U+00A9 \\
      --licence-id <id> --attribution "<notice>"

Verify a committed/adl artefact dir still matches a fresh bake:
  python3 sepia/tools/fontbake/fontbake.py ... --check

Gates (seven, named after the claim they prove) live in selftest.py.

Determinism rules honoured here:
  * every emitted table is explicitly sorted, never dict iteration order;
  * no clock, no seed, no locale, no environment, no filesystem order;
  * the manifest records the input's sha256, never a path or a timestamp;
  * msdf-atlas-gen runs with -seed 0 -threads 1 so its packing is pinned.

Exit codes: 0 ok, 1 gate/verification failure, 2 usage or refusal.
"""

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

TOOL_DIR = os.path.dirname(os.path.abspath(__file__))
# 1.1.0: the glyph record became 16 B with an atlas rect (atlas_x/atlas_y)
# and the face record gained bake_px/linegap_fu — a format change, not a
# compatible extension, so the version moves with it.
TOOL_VERSION = "1.1.0"

# The contract's codepoint set: printable ASCII plus a middle dot, an em dash,
# a right single quote and a copyright sign. A default, not a hardcode — the
# CLI argument overrides it.
DEFAULT_CODEPOINTS = "ascii-printable,U+00B7,U+2014,U+2019,U+00A9"

DEFAULT_BAKE_PX = 32
DEFAULT_PXRANGE = 4

MSDF_CANDIDATES = (
    os.path.expanduser("~/.cache/sepia-fontbake/msdf-atlas-gen/build/bin/msdf-atlas-gen"),
    "/opt/homebrew/bin/msdf-atlas-gen",
    "/usr/local/bin/msdf-atlas-gen",
)

HEADER_NAME = "sepia_metrics.h"
ATLAS_PNG = "atlas.png"
ATLAS_RGB = "atlas.rgb"
ATLAS_JSON = "atlas.json"
MANIFEST = "manifest.json"


class Refusal(Exception):
    """A bake that must not happen. Exit 2, with the reason named."""


# --------------------------------------------------------------------------
# small deterministic helpers
# --------------------------------------------------------------------------

def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(65536), b""):
            digest.update(chunk)
    return digest.hexdigest()


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def round_fu(value):
    """Round half away from zero, in one place, for every metric.

    Font units are integers; CFF charstring coordinates are fixed point and
    TrueType ones are already integral, so this only ever moves a value by
    less than one unit. One rule for advances, bearings and kerning, because
    §9's line-width gate is a sum: a per-glyph bias accumulates.
    """
    if value >= 0:
        return int(value + 0.5)
    return -int(-value + 0.5)


def c_identifier(text):
    """PostScript name -> a stable C identifier fragment."""
    ident = re.sub(r"[^A-Za-z0-9]+", "_", text).strip("_").lower()
    return ident or "face"


# --------------------------------------------------------------------------
# codepoint set
# --------------------------------------------------------------------------

_KEYWORDS = {
    "ascii": (0x00, 0x7F),
    "ascii-printable": (0x20, 0x7E),
    "latin-1": (0x20, 0xFF),
}


def parse_codepoints(spec):
    """Parse a codepoint set.

    Accepted tokens, separated by commas or whitespace:
      0x20-0x7E   U+0020-U+007E   [0x20,0x7E]   (ranges)
      U+00B7      0xB7                            (single codepoints)
      ascii-printable                             (named runs, see _KEYWORDS)
    """
    cps = set()
    tokens = [t for t in re.split(r"[,\s]+", spec.strip()) if t]
    if not tokens:
        raise Refusal("empty codepoint set")

    def one(text):
        text = text.strip()
        match = re.fullmatch(r"(?:0[xX]([0-9a-fA-F]+)|[Uu]\+([0-9a-fA-F]+))", text)
        if not match:
            raise Refusal("unparsable codepoint %r in --codepoints" % text)
        return int(match.group(1) or match.group(2), 16)

    for token in tokens:
        key = token.lower()
        if key in _KEYWORDS:
            first, last = _KEYWORDS[key]
            cps.update(range(first, last + 1))
            continue
        bracket = re.fullmatch(r"\[(.+?)\]", token)
        if bracket:
            halves = [h for h in re.split(r"[,.\-]", bracket.group(1)) if h]
            if len(halves) != 2:
                raise Refusal("unparsable range %r in --codepoints" % token)
            first, last = one(halves[0]), one(halves[1])
        else:
            halves = re.split(r"(?<=[0-9a-fA-F])-(?=(?:0[xX]|[Uu]\+))", token)
            if len(halves) == 2:
                first, last = one(halves[0]), one(halves[1])
            else:
                cps.add(one(token))
                continue
        if last < first:
            raise Refusal("descending range %r in --codepoints" % token)
        cps.update(range(first, last + 1))

    if not cps:
        raise Refusal("codepoint set is empty")
    for cp in cps:
        if not 0 <= cp <= 0x10FFFF:
            raise Refusal("codepoint U+%04X is outside Unicode" % cp)
    return sorted(cps)


def charset_text(cps):
    """The same set in msdf-atlas-gen's charset syntax, canonically grouped."""
    parts = []
    index = 0
    while index < len(cps):
        start = cps[index]
        end = start
        while index + 1 < len(cps) and cps[index + 1] == end + 1:
            index += 1
            end = cps[index]
        if end == start:
            parts.append("0x%X" % start)
        else:
            parts.append("[0x%X,0x%X]" % (start, end))
        index += 1
    return ", ".join(parts) + "\n"


def pyftsubset_unicodes(cps):
    """The same set in fontTools' --unicodes syntax."""
    ranges = []
    index = 0
    while index < len(cps):
        start = cps[index]
        end = start
        while index + 1 < len(cps) and cps[index + 1] == end + 1:
            index += 1
            end = cps[index]
        if end == start:
            ranges.append("U+%04X" % start)
        else:
            ranges.append("U+%04X-%04X" % (start, end))
        index += 1
    return ",".join(ranges)


# --------------------------------------------------------------------------
# font reading: metrics + kerning
# --------------------------------------------------------------------------

def open_font(path):
    try:
        from fontTools.ttLib import TTFont
    except ImportError:
        raise Refusal(
            "fontTools is not importable by %s — install it (see "
            "sepia/tools/fontbake/README.md)" % sys.executable
        )
    font = TTFont(path, lazy=False, recalcBBoxes=False, recalcTimestamp=False)
    if "head" not in font or "maxp" not in font:
        raise Refusal("%s has no head/maxp table — not a font file" % path)
    for required in ("cmap", "hhea", "hmtx"):
        if required not in font:
            raise Refusal("%s has no %r table" % (os.path.basename(path), required))
    return font


def font_flavour(font):
    if "CFF " in font:
        return "CFF"
    if "CFF2" in font:
        return "CFF2"
    if "glyf" in font:
        return "TrueType"
    raise Refusal("face has neither CFF nor glyf outlines")


def extract_metrics(font, cps):
    """One row per codepoint: advance, bearings, ink presence. Font units."""
    from fontTools.pens.boundsPen import BoundsPen

    upem = font["head"].unitsPerEm
    if not 16 <= upem <= 16384:
        raise Refusal("unitsPerEm %d is outside 16..16384" % upem)
    hhea = font["hhea"]
    if hhea.ascent <= hhea.descent:
        raise Refusal(
            "hhea ascent (%d) <= descent (%d): the face's vertical metrics are "
            "not sane" % (hhea.ascent, hhea.descent)
        )

    cmap = font.getBestCmap() or {}
    glyphset = font.getGlyphSet()
    hmtx = font["hmtx"]

    missing = [cp for cp in cps if cp not in cmap]
    if missing:
        raise Refusal(
            "face has no glyph for %s — bake a set the face covers, or add a "
            "fallback face" % ", ".join("U+%04X" % cp for cp in missing)
        )

    rows = []
    for cp in cps:
        name = cmap[cp]
        try:
            advance = hmtx[name][0]
        except KeyError:
            raise Refusal("glyph %r (U+%04X) has no hmtx entry" % (name, cp))
        pen = BoundsPen(glyphset)
        try:
            glyphset[name].draw(pen)
        except Exception as error:  # noqa: BLE001 - report, never repair
            raise Refusal("cannot outline glyph %r (U+%04X): %s" % (name, cp, error))
        xmin = ymax = 0
        has_ink = 1 if pen.bounds is not None else 0
        if has_ink:
            xmin, _, _, ymax = pen.bounds
            if pen.bounds[2] - pen.bounds[0] <= 0 or pen.bounds[3] - pen.bounds[1] <= 0:
                has_ink = 0
        row = {
            "cp": cp,
            "glyph": name,
            "adv_fu": int(advance),
            "bear_x_fu": round_fu(xmin) if has_ink else 0,
            # y-down: the top of the ink relative to the baseline is negative
            # for a glyph above it.
            "bear_y_fu": -round_fu(ymax) if has_ink else 0,
            "flags": has_ink,
        }
        for field in ("adv_fu", "bear_x_fu", "bear_y_fu"):
            if not -32768 <= row[field] <= 32767:
                raise Refusal(
                    "U+%04X %s=%d does not fit an int16 font unit"
                    % (cp, field, row[field])
                )
        rows.append(row)

    rows.sort(key=lambda row: row["cp"])
    return {
        "units_per_em": upem,
        "ascent_fu": hhea.ascent,
        "descent_fu": hhea.descent,
        "linegap_fu": hhea.lineGap,
        "glyphs": rows,
    }


def _pair_value(subtable, left_glyph, right_glyph):
    """XAdvance for a pair in one PairPos subtable, or None if it does not apply."""
    if left_glyph not in subtable.Coverage.glyphs:
        return None
    if subtable.Format == 1:
        index = subtable.Coverage.glyphs.index(left_glyph)
        for record in subtable.PairSet[index].PairValueRecord:
            if record.SecondGlyph == right_glyph:
                value = getattr(record, "Value1", None)
                return (value.XAdvance if value is not None else 0) or 0
        return None
    class1 = subtable.ClassDef1.classDefs.get(left_glyph, 0)
    class2 = subtable.ClassDef2.classDefs.get(right_glyph, 0)
    record = subtable.Class1Record[class1].Class2Record[class2]
    value = getattr(record, "Value1", None)
    return (value.XAdvance if value is not None else 0) or 0


def _gpos_kern_lookups(font):
    """Lookup indices a shaper would apply for the `kern` feature, in order."""
    if "GPOS" not in font:
        return []
    gpos = font["GPOS"].table
    if gpos.FeatureList is None or gpos.LookupList is None:
        return []
    indices = []
    for record in gpos.FeatureList.FeatureRecord:
        if record.FeatureTag != "kern":
            continue
        for lookup_index in record.Feature.LookupListIndex:
            # Four ScriptRecords all naming lookup list [1, 2] must apply the
            # lookup once, not four times.
            if lookup_index not in indices:
                indices.append(lookup_index)
    return indices


def extract_kern_gpos(font, glyph_to_cp, wanted_glyphs):
    gpos = font["GPOS"].table
    total = {}
    for lookup_index in _gpos_kern_lookups(font):
        lookup = gpos.LookupList.Lookup[lookup_index]
        raw = [lookup.SubTable[i] for i in range(len(lookup.SubTable))]
        if lookup.LookupType == 9:  # Extension: the payload hides one level down
            raw = [sub.ExtSubTable for sub in raw]
        pairs = []
        for subtable in raw:
            if type(subtable).__name__ != "PairPos":
                continue
            pairs.append((subtable, set(subtable.Coverage.glyphs)))
        for left in wanted_glyphs:
            applicable = [(s, c) for s, c in pairs if left in c]
            if not applicable:
                continue
            for right in wanted_glyphs:
                # OpenType: a lookup's subtables are tried in order and the
                # first that applies wins. Summing them double-applies — on
                # PP Neue Montreal that turns (',' '*') from -89 into -180.
                delta = None
                for subtable, _coverage in applicable:
                    delta = _pair_value(subtable, left, right)
                    if delta:
                        break
                if delta:
                    key = (glyph_to_cp[left], glyph_to_cp[right])
                    total[key] = total.get(key, 0) + delta
    return total


def extract_kern_legacy(font, glyph_to_cp, wanted_glyphs):
    if "kern" not in font:
        return {}
    wanted = set(wanted_glyphs)
    total = {}
    apple = getattr(font["kern"], "version", 0) == 1
    for subtable in font["kern"].kernTables:
        if getattr(subtable, "format", 0) != 0 or not hasattr(subtable, "kernTable"):
            continue
        # Coverage flags differ between Microsoft (version 0) and Apple
        # (version 1) kern tables. Only horizontal, non-minimum subtables carry
        # kerning: MS bit0 = horizontal, bit1 = minimum; Apple bit15 = vertical,
        # bit14 = cross-stream.
        coverage = getattr(subtable, "coverage", 0)
        if apple:
            if coverage & 0x8000 or coverage & 0x4000:
                continue
        elif not coverage & 1 or coverage & 2:
            continue
        for (left, right), delta in subtable.kernTable.items():
            if not delta or left not in wanted or right not in wanted:
                continue
            key = (glyph_to_cp[left], glyph_to_cp[right])
            if key in total and total[key] != delta:
                raise Refusal(
                    "duplicate kern pair U+%04X U+%04X with %d and %d"
                    % (key[0], key[1], total[key], delta)
                )
            total[key] = delta
    return total


def extract_kern(font, cps, source):
    """Pairs restricted to the baked codepoints, zero deltas dropped, sorted."""
    cmap = font.getBestCmap() or {}
    glyph_to_cp = {cmap[cp]: cp for cp in cps}
    wanted = sorted(glyph_to_cp)
    has_legacy = "kern" in font
    has_gpos = bool(_gpos_kern_lookups(font))

    if source == "auto":
        if has_legacy:
            pairs = extract_kern_legacy(font, glyph_to_cp, wanted)
            used = "kern"
            if not pairs and has_gpos:
                pairs = extract_kern_gpos(font, glyph_to_cp, wanted)
                used = "GPOS"
        elif has_gpos:
            pairs = extract_kern_gpos(font, glyph_to_cp, wanted)
            used = "GPOS"
        else:
            pairs, used = {}, "none"
    elif source == "kern":
        if not has_legacy:
            raise Refusal("--kern-source kern: the face has no kern table")
        pairs, used = extract_kern_legacy(font, glyph_to_cp, wanted), "kern"
    elif source == "gpos":
        if not has_gpos:
            raise Refusal("--kern-source gpos: the face has no GPOS kern feature")
        pairs, used = extract_kern_gpos(font, glyph_to_cp, wanted), "GPOS"
    else:
        pairs, used = {}, "none"

    rows = []
    for (left, right), delta in pairs.items():
        if delta == 0:
            continue
        if not -32768 <= delta <= 32767:
            raise Refusal(
                "kern U+%04X U+%04X delta %d does not fit an int16"
                % (left, right, delta)
            )
        rows.append({"left_cp": left, "right_cp": right, "kern_fu": delta})
    rows.sort(key=lambda row: (row["left_cp"], row["right_cp"]))
    for previous, current in zip(rows, rows[1:]):
        if (previous["left_cp"], previous["right_cp"]) >= (
            current["left_cp"],
            current["right_cp"],
        ):
            raise Refusal("kern pairs did not sort strictly — extraction bug")
    return {
        "rows": rows,
        "source": used,
        "has_kern_table": has_legacy,
        "has_gpos_kern": has_gpos,
    }


# --------------------------------------------------------------------------
# atlas
# --------------------------------------------------------------------------

def find_msdf_atlas_gen(explicit):
    if explicit:
        if not os.path.isfile(explicit) or not os.access(explicit, os.X_OK):
            raise Refusal("--msdf-atlas-gen %s is not an executable file" % explicit)
        return explicit
    on_path = shutil.which("msdf-atlas-gen")
    if on_path:
        return on_path
    for candidate in MSDF_CANDIDATES:
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    raise Refusal(
        "msdf-atlas-gen not found. Build it (see sepia/tools/fontbake/README.md) "
        "or pass --msdf-atlas-gen <path>. Without it, bake with --no-atlas to get "
        "sepia_metrics.h + manifest.json only — the atlas is never faked."
    )


def msdf_version(tool):
    output = subprocess.run(
        [tool, "-help"], capture_output=True, text=True
    )
    text = (output.stdout or "") + (output.stderr or "")
    match = re.search(r"v([0-9][^\s]*) \(with MSDFgen v([0-9][^\s]*)\)", text)
    if not match:
        return {"atlas_gen": "unknown", "msdfgen": "unknown"}
    return {"atlas_gen": match.group(1), "msdfgen": match.group(2)}


def run_atlas(tool, font_path, cps, work_dir, bake_px, pxrange):
    """Run msdf-atlas-gen, then verify and canonicalise its descriptor."""
    charset_path = os.path.join(work_dir, "charset.txt")
    with open(charset_path, "w", encoding="ascii", newline="\n") as handle:
        handle.write(charset_text(cps))
    png_path = os.path.join(work_dir, ATLAS_PNG)
    json_path = os.path.join(work_dir, ATLAS_JSON)
    command = [
        tool,
        "-font", font_path,
        "-charset", charset_path,
        "-type", "msdf",
        "-size", str(bake_px),
        "-pxrange", str(pxrange),
        "-format", "png",
        "-imageout", png_path,
        "-json", json_path,
        "-yorigin", "top",
        # Pinned so the edge-colouring heuristic and the packer cannot drift:
        # §4 says a version change is a rebake, and a seed change is a rebake
        # too. Single-threaded because a schedule is not an input.
        "-seed", "0",
        "-threads", "1",
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0 or not os.path.isfile(json_path):
        raise Refusal(
            "msdf-atlas-gen failed (exit %d):\n%s%s"
            % (result.returncode, result.stdout, result.stderr)
        )
    with open(json_path, "r", encoding="utf-8") as handle:
        descriptor = json.load(handle)

    atlas = descriptor.get("atlas", {})
    if atlas.get("type") != "msdf":
        raise Refusal("atlas type is %r, expected msdf" % atlas.get("type"))
    if atlas.get("size") != bake_px:
        raise Refusal("atlas size %r != requested %d" % (atlas.get("size"), bake_px))
    if atlas.get("distanceRange") != pxrange:
        raise Refusal(
            "atlas distanceRange %r != requested pxrange %d"
            % (atlas.get("distanceRange"), pxrange)
        )
    if atlas.get("yOrigin") != "top":
        raise Refusal("atlas yOrigin is %r, expected top" % atlas.get("yOrigin"))

    glyphs = descriptor.get("glyphs", [])
    unicodes = [glyph.get("unicode") for glyph in glyphs]
    if unicodes != sorted(unicodes):
        descriptor["glyphs"] = sorted(glyphs, key=lambda glyph: glyph["unicode"])
        unicodes = [glyph.get("unicode") for glyph in descriptor["glyphs"]]
    if len(unicodes) != len(set(unicodes)):
        raise Refusal("msdf-atlas-gen emitted a duplicated unicode")
    absent = [cp for cp in cps if cp not in set(unicodes)]
    if absent:
        raise Refusal(
            "atlas is missing %s — the face has no outline for them"
            % ", ".join("U+%04X" % cp for cp in absent)
        )

    verify_png(png_path)

    version = msdf_version(tool)
    # §4: the descriptor records its generator, so a version change is a rebake
    # and not a silent drift.
    descriptor["generator"] = "msdf-atlas-gen %s (MSDFgen %s)" % (
        version["atlas_gen"],
        version["msdfgen"],
    )
    canonical = write_json(json_path, descriptor)
    return {"descriptor": descriptor, "png": png_path, "json_bytes": canonical, "version": version}


def verify_png(path):
    with open(path, "rb") as handle:
        head = handle.read(33)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        raise Refusal("%s is not a PNG" % os.path.basename(path))
    width, height = struct.unpack(">II", head[16:24])
    depth, colour = head[24], head[25]
    if depth != 8 or colour != 2:
        raise Refusal(
            "atlas PNG is %d-bit colour type %d; the contract wants 8-bit RGB "
            "with no alpha" % (depth, colour)
        )
    return width, height


# PNG row filters, in the order the spec numbers them.
def _unfilter_png(raw, width, height, stride):
    out = bytearray(height * stride)
    prev = bytearray(stride)
    for y in range(height):
        base = y * (stride + 1)
        ftype = raw[base]
        line = bytearray(raw[base + 1:base + 1 + stride])
        if ftype == 0:
            pass
        elif ftype == 1:  # Sub
            for i in range(stride):
                line[i] = (line[i] + (line[i - 3] if i >= 3 else 0)) & 0xFF
        elif ftype == 2:  # Up
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif ftype == 3:  # Average
            for i in range(stride):
                left = line[i - 3] if i >= 3 else 0
                line[i] = (line[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ftype == 4:  # Paeth
            for i in range(stride):
                left = line[i - 3] if i >= 3 else 0
                up = prev[i]
                upleft = prev[i - 3] if i >= 3 else 0
                p = left + up - upleft
                pa = abs(p - left)
                pb = abs(p - up)
                pc = abs(p - upleft)
                pred = left if (pa <= pb and pa <= pc) else (up if pb <= pc else upleft)
                line[i] = (line[i] + pred) & 0xFF
        else:
            raise Refusal("atlas PNG row %d uses filter type %d" % (y, ftype))
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return bytes(out)


def png_to_rgb8(path):
    """Decode the atlas PNG into raw 8-bit RGB: row-major, top-down, no header.

    Why this exists at all: the renderer has no PNG decoder and must not grow
    one (neither the device nor the wasm module has zlib), so the artefact the
    sampler reads is the plain byte plane. It is DERIVED from the same PNG the
    web backend loads, in this program, once — so the two cannot disagree.

    The decoder is stdlib-only (zlib + the five row filters) and REFUSES any
    PNG shape msdf-atlas-gen does not write (palette, alpha, 16-bit,
    interlaced) instead of guessing. CRC is checked per chunk: a corrupt
    intermediate must not become a silently wrong glyph.
    """
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise Refusal("%s is not a PNG" % os.path.basename(path))
    pos = 8
    width = height = None
    interlace = 0
    idat = []
    while pos + 8 <= len(data):
        (length,) = struct.unpack(">I", data[pos:pos + 4])
        ctype = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        crc = struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])[0]
        if zlib.crc32(ctype + body) & 0xFFFFFFFF != crc:
            raise Refusal("atlas PNG chunk %r fails its CRC" % ctype)
        if ctype == b"IHDR":
            width, height, depth, colour, comp, filt, interlace = struct.unpack(
                ">IIBBBBB", body
            )
            if (depth, colour, comp, filt) != (8, 2, 0, 0):
                raise Refusal(
                    "atlas PNG is %d-bit colour type %d (compression %d, filter "
                    "%d); the contract wants 8-bit RGB, no alpha"
                    % (depth, colour, comp, filt)
                )
            if interlace != 0:
                raise Refusal("atlas PNG is interlaced; the raw plane is not")
        elif ctype == b"IDAT":
            idat.append(body)
        elif ctype == b"IEND":
            break
        pos += 12 + length
    if width is None or not idat:
        raise Refusal("atlas PNG has no IHDR or no IDAT")
    raw = zlib.decompress(b"".join(idat))
    stride = width * 3
    if len(raw) != height * (stride + 1):
        raise Refusal(
            "atlas PNG inflates to %d bytes, expected %d for %dx%d"
            % (len(raw), height * (stride + 1), width, height)
        )
    return width, height, _unfilter_png(raw, width, height, stride)


def write_json(path, document):
    """One canonical JSON spelling, so two runs are byte-identical."""
    text = json.dumps(document, indent=2, ensure_ascii=True, sort_keys=False) + "\n"
    data = text.encode("utf-8")
    with open(path, "wb") as handle:
        handle.write(data)
    return data


# --------------------------------------------------------------------------
# emission
# --------------------------------------------------------------------------

def emit_header(face, meta):
    """The C table layout of FONT_ARTEFACT.md §2.1, and nothing else."""
    ident = meta["ident"]
    glyphs = face["glyphs"]
    kern = meta["kern"]
    lines = []
    add = lines.append

    add("/* GENERATED by sepia/tools/fontbake/fontbake.py %s - DO NOT EDIT." % TOOL_VERSION)
    add(" * Regenerate: python3 sepia/tools/fontbake/fontbake.py --font %s \\" % meta["font_name"])
    add(" *   --out <dir> --codepoints %s \\" % meta["codepoints_spec"])
    add(" *   --licence-id %r --attribution %r" % (meta["licence_id"], meta["attribution"]))
    add(" *")
    add(" * Input:    %s  sha256 %s" % (meta["font_name"], meta["font_sha256"]))
    add(" * Licence:  %s" % meta["licence_id"])
    add(" * Notice:   %s" % meta["attribution"])
    add(" * Bake:     %s; type msdf; size %d px; pxrange %d; yOrigin top"
        % (meta["generator"], face["bake_px"], face["pxrange"]))
    add(" * Set:      %s (%d codepoints)" % (meta["codepoints_spec"], len(glyphs)))
    add(" * Kerning:  %s, %d pairs, font units, zero deltas dropped"
        % (meta["kern_source"], len(kern)))
    add(" *")
    add(" * Every value below is an integer in font units unless named _px.")
    add(" * Layout converts once, truncating toward zero:")
    add(" *   px_q16 = fu * (em_px << 16) / units_per_em")
    add(" * bear_y_fu is +down: the top of the ink relative to the baseline, so a")
    add(" * glyph above the baseline has a NEGATIVE bear_y_fu.")
    add(" * atlas_x/atlas_y are the top-left corner of this glyph's cell in the")
    add(" * MSDF atlas, in baked pixels, y down (the atlas' own yOrigin). The cell")
    add(" * is w_px x h_px, so the sampler reads")
    add(" *   atlas[atlas_y + v][atlas_x + u]   for u in [0,w_px), v in [0,h_px)")
    add(" * glyphs are sorted by cp, kern by (left_cp, right_cp): binary search,")
    add(" * a miss means zero. atlas_index indexes atlas.json's `glyphs` array.")
    add(" *")
    add(" * THE RECORD IS AN ABI (docs/FONT_ARTEFACT.md \u00a72.1): 16 B, alignment 2,")
    add(" * no padding, no pointer. The canonical declarations live in")
    add(" * sepia/include/sepia/sepia_metrics.h. A consumer can include that header")
    add(" * first (SEPIA_METRICS_ABI_H then suppresses these typedefs), or define")
    add(" * the legacy SEPIA_METRICS_NO_TYPES. Either way the data below compiles")
    add(" * against ONE definition, and the asserts check the literal offsets.")
    add(" *")
    add(" * Define SEPIA_METRICS_IMPLEMENT in exactly one translation unit.")
    add(" */")
    add("#ifndef SEPIA_METRICS_H")
    add("#define SEPIA_METRICS_H")
    add("")
    add("#include <stddef.h>")
    add("#include <stdint.h>")
    add("")
    add("#if !defined(SEPIA_METRICS_NO_TYPES) && !defined(SEPIA_METRICS_ABI_H)")
    add("/* One entry per baked codepoint, sorted ascending by `codepoint`. */")
    add("typedef struct {")
    add("  uint16_t codepoint;   /* Unicode scalar                     */")
    add("  int16_t  adv_fu;      /* advance width, font units          */")
    add("  int16_t  bear_x_fu;   /* ink left edge from the pen, y-down X */")
    add("  int16_t  bear_y_fu;   /* ink TOP edge, font units DOWN from")
    add("                           the baseline (negative = ascender)   */")
    add("  uint8_t  atlas_x;     /* MSDF cell top-left column, bake px  */")
    add("  uint8_t  atlas_y;     /* MSDF cell top-left row, bake px     */")
    add("  uint8_t  w_px;        /* cell width, bake px                 */")
    add("  uint8_t  h_px;        /* cell height, bake px                */")
    add("  uint16_t atlas_index; /* slot in the atlas' glyph array      */")
    add("  uint8_t  flags;       /* bit0: has ink (skip when clear)     */")
    add("  uint8_t  reserved;    /* must be 0; keeps the record 16 B    */")
    add("} sepia_glyph_t;")
    add("")
    add("typedef struct {")
    add("  uint16_t left_cp, right_cp; /* sorted by (left_cp, right_cp) */")
    add("  int16_t  kern_fu;           /* SIGNED advance adjustment     */")
    add("} sepia_kern_t;")
    add("")
    add("/* The face record. Pointers first (an 8-byte-aligned array on the host, 4")
    add(" * on wasm32 — the record never crosses the wasm ABI: the bridge assembles")
    add(" * it from scalars), then 32-bit metrics so no consumer widens a field.")
    add(" * bake_px and pxrange_q8 are the atlas' authoring numbers the sampler needs:")
    add(" * scale_q16 = (em_px << 16) / bake_px, and")
    add(" * screen_px_range_q8 = pxrange_q8 * em_px / bake_px. */")
    add("typedef struct {")
    add("  const sepia_glyph_t *glyphs;")
    add("  const sepia_kern_t  *kerns;")
    add("  uint32_t glyph_count;")
    add("  uint32_t kern_count;")
    add("  int32_t  upm;          /* units per em (e.g. 1000, 2048)     */")
    add("  int32_t  ascender_fu;  /* above the baseline, positive       */")
    add("  int32_t  descender_fu; /* below the baseline, negative       */")
    add("  int32_t  linegap_fu;")
    add("  int32_t  pxrange_q8;   /* MSDF distance range, pixels x 256  */")
    add("  uint8_t  bake_px;      /* MSDF em size in the atlas, pixels  */")
    add("  uint8_t  reserved[3];  /* must be 0                          */")
    add("} sepia_font_t;")
    add("#endif /* canonical ABI already declared */")
    add("")
    add("/* The ABI, as literals. Both sides of the interface (this emitter and the")
    add(" * consumer's mirror) assert the SAME numbers, so a drift on either side is")
    add(" * a compile error rather than a silently misread table: the fields are all")
    add(" * 2-byte-aligned integers, so a reordered record still compiles. */")
    add("_Static_assert(sizeof(sepia_glyph_t) == 16, \"glyph record is 16 B\");")
    add("_Static_assert(offsetof(sepia_glyph_t, codepoint) == 0, \"glyph.codepoint\");")
    add("_Static_assert(offsetof(sepia_glyph_t, adv_fu) == 2, \"glyph.adv_fu\");")
    add("_Static_assert(offsetof(sepia_glyph_t, bear_x_fu) == 4, \"glyph.bear_x_fu\");")
    add("_Static_assert(offsetof(sepia_glyph_t, bear_y_fu) == 6, \"glyph.bear_y_fu\");")
    add("_Static_assert(offsetof(sepia_glyph_t, atlas_x) == 8, \"glyph.atlas_x\");")
    add("_Static_assert(offsetof(sepia_glyph_t, atlas_y) == 9, \"glyph.atlas_y\");")
    add("_Static_assert(offsetof(sepia_glyph_t, w_px) == 10, \"glyph.w_px\");")
    add("_Static_assert(offsetof(sepia_glyph_t, h_px) == 11, \"glyph.h_px\");")
    add("_Static_assert(offsetof(sepia_glyph_t, atlas_index) == 12, \"glyph.atlas_index\");")
    add("_Static_assert(offsetof(sepia_glyph_t, flags) == 14, \"glyph.flags\");")
    add("_Static_assert(offsetof(sepia_glyph_t, reserved) == 15, \"glyph.reserved\");")
    add("_Static_assert(sizeof(sepia_kern_t) == 6, \"kern record is 6 B\");")
    add("_Static_assert(offsetof(sepia_kern_t, left_cp) == 0, \"kern.left_cp\");")
    add("_Static_assert(offsetof(sepia_kern_t, right_cp) == 2, \"kern.right_cp\");")
    add("_Static_assert(offsetof(sepia_kern_t, kern_fu) == 4, \"kern.kern_fu\");")
    add("_Static_assert(offsetof(sepia_font_t, glyphs) == 0, \"face.glyphs\");")
    add("_Static_assert(offsetof(sepia_font_t, glyph_count) == (2 * sizeof(void *)),")
    add("               \"face.glyph_count follows the two pointer members\");")
    add("_Static_assert(offsetof(sepia_font_t, upm) == (2 * sizeof(void *) + 8),")
    add("               \"face.upm\");")
    add("")
    add("#define SEPIA_FONT_%s_NGLYPHS %du" % (ident.upper(), len(glyphs)))
    add("#define SEPIA_FONT_%s_NKERN %du" % (ident.upper(), len(kern)))
    add("")
    add("extern const sepia_glyph_t sepia_glyphs_%s[%d];" % (ident, max(len(glyphs), 1)))
    add("extern const sepia_kern_t sepia_kern_%s[%d];" % (ident, max(len(kern), 1)))
    add("extern const sepia_font_t sepia_font_%s;" % ident)
    add("")
    add("#ifdef SEPIA_METRICS_IMPLEMENT")
    add("")
    add("const sepia_glyph_t sepia_glyphs_%s[%d] = {" % (ident, max(len(glyphs), 1)))
    for row in glyphs:
        name = re.sub(r"[^A-Za-z0-9._-]", "_", row["glyph"]).replace("*/", "_")
        add(
            "  { 0x%04X, %5d, %5d, %5d, %3d, %3d, %3d, %3d, %3d, 0x%02X, 0 },"
            " /* %s */"
            % (
                row["cp"],
                row["adv_fu"],
                row["bear_x_fu"],
                row["bear_y_fu"],
                row["atlas_x"],
                row["atlas_y"],
                row["w_px"],
                row["h_px"],
                row["atlas_index"],
                row["flags"],
                name,
            )
        )
    if not glyphs:
        add("  { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }")
    add("};")
    add("")
    add("const sepia_kern_t sepia_kern_%s[%d] = {" % (ident, max(len(kern), 1)))
    for row in kern:
        add("  { 0x%04X, 0x%04X, %5d }," % (row["left_cp"], row["right_cp"], row["kern_fu"]))
    if not kern:
        add("  { 0, 0, 0 } /* nkern == 0: no kern data for this set */")
    add("};")
    add("")
    add("const sepia_font_t sepia_font_%s = {" % ident)
    add("  sepia_glyphs_%s," % ident)
    add("  sepia_kern_%s," % ident)
    add("  %d, %d,      /* glyph_count, kern_count */" % (len(glyphs), len(kern)))
    add("  %d,          /* upm */" % face["units_per_em"])
    add("  %d, %d, %d, /* ascender_fu, descender_fu, linegap_fu */"
        % (face["ascent_fu"], face["descent_fu"], face["linegap_fu"]))
    add("  %d,          /* pxrange_q8 = pxrange * 256 */" % (face["pxrange"] * 256))
    add("  %d,          /* bake_px */" % face["bake_px"])
    add("  { 0, 0, 0 }  /* reserved */")
    add("};")
    add("")
    add("#endif /* SEPIA_METRICS_IMPLEMENT */")
    add("#endif /* SEPIA_METRICS_H */")
    add("")
    return "\n".join(lines).encode("utf-8")


# --------------------------------------------------------------------------
# subsetting
# --------------------------------------------------------------------------

def rebuild_legacy_kern(subset, subset_cmap, rows):
    """Re-create a `kern` table for a subset from the pairs the header carries.

    fontTools drops a legacy `kern` table on subsetting: it has no
    subset_glyphs hook, and `--passthrough-tables` would keep the original
    table with pairs whose glyphs are gone (an invalid font, or a silent wrong
    kern). So the table is rebuilt from the same rows that went into
    sepia_metrics.h — the subset and the header cannot disagree.
    """
    from fontTools.ttLib import newTable
    from fontTools.ttLib.tables._k_e_r_n import KernTable_format_0

    table = newTable("kern")
    table.version = 0
    subtable = KernTable_format_0()
    subtable.version = subtable.format = 0
    subtable.coverage = 1  # bit0: horizontal
    pairs = {}
    for row in rows:
        left = subset_cmap.get(row["left_cp"])
        right = subset_cmap.get(row["right_cp"])
        if left is None or right is None:
            raise Refusal(
                "subset lost a glyph the kern table needs: U+%04X U+%04X"
                % (row["left_cp"], row["right_cp"])
            )
        pairs[(left, right)] = row["kern_fu"]
    subtable.kernTable = pairs
    table.kernTables = [subtable]
    return table


def subset_font(font_path, flavour, cps, kern, work_dir):
    """Subset the face, keep GPOS/kern, keep the licence name records."""
    extension = ".ttf" if flavour == "TrueType" else ".otf"
    name = "subset" + extension
    out_path = os.path.join(work_dir, name)
    command = [
        sys.executable, "-m", "fontTools.subset", font_path,
        "--output-file=%s" % out_path,
        "--unicodes=%s" % pyftsubset_unicodes(cps),
        # kern is the point; ccmp/mark/mkmk come along so a consumer that
        # shapes with HarfBuzz later still has the face's own substitution and
        # mark attachment. Nothing else is retained deliberately.
        "--layout-features=kern,ccmp,mark,mkmk",
        # A subset must keep the copyright/licence/URL name records: that is
        # the attribution half of the licence obligation.
        "--name-IDs=*",
        "--name-languages=*",
        "--glyph-names",
        "--no-hinting",
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0 or not os.path.isfile(out_path):
        raise Refusal(
            "fontTools.subset failed (exit %d):\n%s%s"
            % (result.returncode, result.stdout, result.stderr)
        )

    # Verify the subset is a font, and that its kerning survived: a subset
    # without kern pairs would satisfy the codepoint set and break the layout.
    from fontTools.ttLib import TTFont

    subset = TTFont(out_path, lazy=False, recalcBBoxes=False, recalcTimestamp=False)
    subset_cmap = subset.getBestCmap() or {}
    lost = [cp for cp in cps if cp not in subset_cmap]
    if lost:
        raise Refusal(
            "subset lost %s" % ", ".join("U+%04X" % cp for cp in lost)
        )
    rebuilt = False
    if kern["source"] == "kern" and kern["rows"]:
        subset["kern"] = rebuild_legacy_kern(subset, subset_cmap, kern["rows"])
        subset.recalcTimestamp = False
        subset.save(out_path)
        subset.close()
        subset = TTFont(out_path, lazy=False, recalcBBoxes=False, recalcTimestamp=False)
        subset_cmap = subset.getBestCmap() or {}
        rebuilt = True

    subset_pairs = extract_kern(subset, cps, "auto")
    subset.close()
    # The subset's kerning must be exactly the header's kerning, or the two
    # derivations of the same face have diverged.
    expected = [(r["left_cp"], r["right_cp"], r["kern_fu"]) for r in kern["rows"]]
    actual = [(r["left_cp"], r["right_cp"], r["kern_fu"]) for r in subset_pairs["rows"]]
    if expected != actual:
        raise Refusal(
            "subset kerning (%d pairs from %s) disagrees with the header's (%d "
            "pairs from %s)" % (len(actual), subset_pairs["source"], len(expected),
                                 kern["source"])
        )
    return {
        "path": out_path,
        "name": name,
        "format": flavour,
        "bytes": os.path.getsize(out_path),
        "sha256": sha256_file(out_path),
        "glyphs": len(subset_cmap),
        "kern_pairs": len(subset_pairs["rows"]),
        "kern_source": subset_pairs["source"],
        "kern_rebuilt": rebuilt,
    }


# --------------------------------------------------------------------------
# the bake
# --------------------------------------------------------------------------

def bake(options, out_dir):
    font_path = options.font
    if not os.path.isfile(font_path):
        raise Refusal("--font %s does not exist" % font_path)
    if not options.licence_id or not options.attribution:
        raise Refusal(
            "a bake without a licence id and an attribution string is not an "
            "artefact (FONT_ARTEFACT.md §7) — pass --licence-id and --attribution"
        )

    cps = parse_codepoints(options.codepoints)
    font = open_font(font_path)
    flavour = font_flavour(font)
    font_name = os.path.basename(font_path)
    font_sha = sha256_file(font_path)

    face = extract_metrics(font, cps)
    kern = extract_kern(font, cps, options.kern_source)
    num_glyphs = font["maxp"].numGlyphs

    postscript = None
    if "name" in font:
        for record in font["name"].names:
            if record.nameID == 6:
                postscript = record.toUnicode()
                break
    ident = c_identifier(postscript or os.path.splitext(font_name)[0])

    bake_px = options.size
    pxrange = options.pxrange
    if not 1 <= bake_px <= 255:
        raise Refusal("--size %d does not fit a uint8_t bake_px" % bake_px)
    if not 1 <= pxrange <= 255:
        raise Refusal("--pxrange %d does not fit a uint8_t pxrange" % pxrange)

    os.makedirs(out_dir, exist_ok=True)
    work_dir = tempfile.mkdtemp(prefix="fontbake-")
    try:
        atlas = None
        raw_atlas = None
        if not options.no_atlas:
            tool = find_msdf_atlas_gen(options.msdf_atlas_gen)
            atlas = run_atlas(tool, font_path, cps, work_dir, bake_px, pxrange)
            by_unicode = {
                glyph["unicode"]: (index, glyph)
                for index, glyph in enumerate(atlas["descriptor"]["glyphs"])
            }
            for row in face["glyphs"]:
                index, glyph = by_unicode[row["cp"]]
                row["atlas_index"] = index
                bounds = glyph.get("atlasBounds")
                if bounds is None:
                    row["atlas_x"] = 0
                    row["atlas_y"] = 0
                    row["w_px"] = 0
                    row["h_px"] = 0
                    row["flags"] = 0
                else:
                    width = bounds["right"] - bounds["left"]
                    height = bounds["bottom"] - bounds["top"]
                    for value, what in ((width, "width"), (height, "height")):
                        if abs(value - round(value)) > 1e-6:
                            raise Refusal(
                                "U+%04X atlas %s %r is not a whole pixel"
                                % (row["cp"], what, value)
                            )
                    # A cell corner is a whole pixel in the record (uint8).
                    # msdf-atlas-gen places cells on half-pixel edges for this
                    # packer, so the corner is ROUNDED HALF UP here, once, and
                    # the cell size stays exact — a cell whose ORIGIN cannot be
                    # carried is a refusal below, never a wrapped byte.
                    row["atlas_x"] = int(math.floor(bounds["left"] + 0.5))
                    row["atlas_y"] = int(math.floor(bounds["top"] + 0.5))
                    row["w_px"] = int(round(width))
                    row["h_px"] = int(round(height))
                    if not 0 <= row["w_px"] <= 255 or not 0 <= row["h_px"] <= 255:
                        raise Refusal(
                            "U+%04X cell %dx%d does not fit uint8_t"
                            % (row["cp"], row["w_px"], row["h_px"])
                        )
                    # TRUNCATION-FREE: atlas_x/atlas_y are uint8, so a cell
                    # that would end past column/row 255 cannot be described.
                    # A wider atlas needs a FORMAT CHANGE, not a silent wrap.
                    for origin, size, limit, axis in (
                        (row["atlas_x"], row["w_px"], 255, "x"),
                        (row["atlas_y"], row["h_px"], 255, "y"),
                    ):
                        if origin < 0 or origin + size > limit:
                            raise Refusal(
                                "U+%04X cell at atlas %s=%d size %d needs a "
                                "corner past 255: the glyph record carries "
                                "atlas_%s in one byte (a wider atlas is a "
                                "format change, not a silent wrap)"
                                % (row["cp"], axis, origin, size, axis)
                            )
            if descriptor_has_alpha(atlas["png"]):
                raise Refusal("atlas PNG carries an alpha channel")
            width, height = atlas["descriptor"]["atlas"]["width"], atlas["descriptor"]["atlas"]["height"]
            # §2: the byte plane the sampler reads. Derived from the same PNG
            # the web backend loads, checked against the descriptor, so there
            # is exactly one source of atlas pixels.
            rgb_w, rgb_h, rgb_bytes = png_to_rgb8(atlas["png"])
            if (rgb_w, rgb_h) != (int(width), int(height)):
                raise Refusal(
                    "atlas.rgb would be %dx%d, descriptor says %dx%d"
                    % (rgb_w, rgb_h, width, height)
                )
            if len(rgb_bytes) != rgb_w * rgb_h * 3:
                raise Refusal("atlas.rgb is not w*h*3 bytes")
            raw_atlas = {"width": rgb_w, "height": rgb_h, "bytes": rgb_bytes}
        else:
            for row in face["glyphs"]:
                row["atlas_index"] = 0
                row["atlas_x"] = 0
                row["atlas_y"] = 0
                row["w_px"] = 0
                row["h_px"] = 0
            width = height = 0

        face["bake_px"] = bake_px
        face["pxrange"] = pxrange

        header = emit_header(
            face,
            {
                "ident": ident,
                "font_name": font_name,
                "font_sha256": font_sha,
                "licence_id": options.licence_id,
                "attribution": options.attribution,
                "generator": atlas["descriptor"]["generator"] if atlas else "none (--no-atlas)",
                "codepoints_spec": options.codepoints,
                "kern": kern["rows"],
                "kern_source": kern["source"],
            },
        )

        subset = None
        if options.licence_embedded:
            subset = subset_font(font_path, flavour, cps, kern, work_dir)

        artefacts = {}

        def place(name, data):
            path = os.path.join(out_dir, name)
            with open(path, "wb") as handle:
                handle.write(data)
            artefacts[name] = {"bytes": len(data), "sha256": sha256_bytes(data)}

        place(HEADER_NAME, header)
        if atlas:
            with open(atlas["png"], "rb") as handle:
                place(ATLAS_PNG, handle.read())
            place(ATLAS_RGB, raw_atlas["bytes"])
            place(ATLAS_JSON, atlas["json_bytes"])
        if subset:
            with open(subset["path"], "rb") as handle:
                place(subset["name"], handle.read())

        from fontTools import version as fonttools_version

        manifest = {
            "generator": {
                "name": "sepia-fontbake",
                "version": TOOL_VERSION,
                "tool": "fontbake.py",
                "msdf_atlas_gen": atlas["version"]["atlas_gen"] if atlas else None,
                "msdfgen": atlas["version"]["msdfgen"] if atlas else None,
                "fonttools": fonttools_version,
            },
            # The input is its bytes, never its path: a bake is a function of
            # the file, so two checkouts at different paths agree.
            "input": {
                "file": font_name,
                "sha256": font_sha,
                "bytes": os.path.getsize(font_path),
                "outlines": flavour,
                "units_per_em": face["units_per_em"],
                "num_glyphs_in_face": num_glyphs,
                "postscript_name": postscript,
            },
            "bake": {
                "codepoints_spec": options.codepoints,
                "codepoint_count": len(cps),
                "kerning_source": kern["source"],
                "kerning_pairs": len(kern["rows"]),
                "has_kern_table": kern["has_kern_table"],
                "has_gpos_kern": kern["has_gpos_kern"],
                "atlas": "none" if options.no_atlas else {
                    "type": "msdf",
                    "size_px": bake_px,
                    "pxrange": pxrange,
                    "yOrigin": "top",
                    "width": width,
                    "height": height,
                    "colour": "8-bit RGB, no alpha",
                    # The raw plane is the artefact the ON-DEVICE/WASM sampler
                    # reads (no PNG decoder there). Size and hash are recorded
                    # twice on purpose: here as a bake fact and in `artefacts`
                    # as a file hash, so `--check` and a human agree.
                    "raw": {
                        "name": ATLAS_RGB,
                        "layout": "row-major, top-down, 8-bit RGB, no header",
                        "width": raw_atlas["width"],
                        "height": raw_atlas["height"],
                        "bytes": len(raw_atlas["bytes"]),
                        "bytes_expected": raw_atlas["width"] * raw_atlas["height"] * 3,
                        "sha256": sha256_bytes(raw_atlas["bytes"]),
                        "first16_hex": raw_atlas["bytes"][:16].hex(),
                    },
                },
            },
            "metrics": {
                "ascent_fu": face["ascent_fu"],
                "descent_fu": face["descent_fu"],
                "linegap_fu": face["linegap_fu"],
                "glyphs": len(face["glyphs"]),
                "kern_pairs": len(kern["rows"]),
            },
            "licence": {
                "id": options.licence_id,
                "attribution": options.attribution,
                "embedded_grant_acknowledged": bool(options.licence_embedded),
                "subset_emitted": bool(subset),
                "note": (
                    "subset emitted only because --licence-embedded was passed"
                    if subset
                    else "no subset: the redistribution question is not settled "
                         "(pass --licence-embedded once it is)"
                ),
            },
            "artefacts": artefacts,
        }
        # A manifest cannot hash itself inside itself without a fixed point, so
        # it records the other artefacts only; its own hash goes to the summary.
        manifest_bytes = write_json(os.path.join(out_dir, MANIFEST), manifest)
        artefacts[MANIFEST] = {"bytes": len(manifest_bytes), "sha256": sha256_bytes(manifest_bytes)}

        summary = {
            "out": out_dir,
            "font": font_name,
            "font_sha256": font_sha,
            "flavour": flavour,
            "ident": ident,
            "units_per_em": face["units_per_em"],
            "glyphs_in_face": num_glyphs,
            "glyphs": len(face["glyphs"]),
            "kerning_pairs": len(kern["rows"]),
            "kerning_source": kern["source"],
            "has_kern_table": kern["has_kern_table"],
            "has_gpos_kern": kern["has_gpos_kern"],
            "atlas": None if options.no_atlas else {
                "width": width,
                "height": height,
                "size_px": bake_px,
                "pxrange": pxrange,
                "generator": atlas["descriptor"]["generator"],
            },
            "subset": subset,
            "artefacts": {name: info for name, info in sorted(artefacts.items())},
            "manifest_sha256": artefacts[MANIFEST]["sha256"],
        }
        return summary
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)
        font.close()


def descriptor_has_alpha(png_path):
    """msdf-atlas-gen writes RGB for -format png, but check rather than assume."""
    with open(png_path, "rb") as handle:
        head = handle.read(26)
    return head[25] not in (0, 2)


def print_summary(summary):
    print("fontbake %s" % TOOL_VERSION)
    print("  input        %s (%s, %d glyphs in face, upem %d)"
          % (summary["font"], summary["flavour"], summary["glyphs_in_face"], summary["units_per_em"]))
    print("  sha256       %s" % summary["font_sha256"])
    print("  glyphs       %d baked" % summary["glyphs"])
    print("  kerning      %d pairs from %s (kern table: %s, GPOS kern: %s)"
          % (summary["kerning_pairs"], summary["kerning_source"],
             "yes" if summary["has_kern_table"] else "no",
             "yes" if summary["has_gpos_kern"] else "no"))
    if summary["atlas"]:
        print("  atlas        %dx%d px, msdf, size %d, pxrange %d  [%s]"
              % (summary["atlas"]["width"], summary["atlas"]["height"],
                 summary["atlas"]["size_px"], summary["atlas"]["pxrange"],
                 summary["atlas"]["generator"]))
    else:
        print("  atlas        none (--no-atlas)")
    if summary["subset"]:
        print("  subset       %s, %d bytes, %d pairs of kerning retained"
              % (summary["subset"]["name"], summary["subset"]["bytes"],
                 summary["subset"]["kern_pairs"]))
    else:
        print("  subset       not emitted (no --licence-embedded)")
    for name, info in summary["artefacts"].items():
        print("  artefact     %-16s %8d B  %s" % (name, info["bytes"], info["sha256"][:16]))
    print("  manifest     %s" % summary["manifest_sha256"])


def check_against(out_dir, summary):
    """--check: a fresh bake must equal what is on disk, byte for byte."""
    expected = sorted(summary["artefacts"])
    present = sorted(
        name for name in os.listdir(out_dir)
        if os.path.isfile(os.path.join(out_dir, name))
    )
    if expected != present:
        missing = [name for name in expected if name not in present]
        extra = [name for name in present if name not in expected]
        print("check: FAIL — artefact set differs (missing %s, unexpected %s)"
              % (missing or "none", extra or "none"))
        return 1
    bad = []
    for name in expected:
        data = open(os.path.join(out_dir, name), "rb").read()
        if sha256_bytes(data) != summary["artefacts"][name]["sha256"]:
            bad.append(name)
    if bad:
        print("check: FAIL — %s differ from a fresh bake" % ", ".join(bad))
        return 1
    print("check: OK — %d artefacts match a fresh bake byte for byte" % len(expected))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="fontbake",
        description="Compile a font into the sepia artefact (sepia/docs/FONT_ARTEFACT.md).",
    )
    parser.add_argument("--font", required=True, metavar="PATH", help="input TTF/OTF face")
    parser.add_argument("--out", required=True, metavar="DIR", help="artefact directory")
    parser.add_argument("--codepoints", default=DEFAULT_CODEPOINTS, metavar="SPEC",
                        help="codepoint set (default: %r)" % DEFAULT_CODEPOINTS)
    parser.add_argument("--licence-id", required=True, metavar="ID",
                        help="SPDX-or-local licence identifier recorded in the artefact")
    parser.add_argument("--attribution", required=True, metavar="TEXT",
                        help="attribution notice recorded in the artefact")
    parser.add_argument("--licence-embedded", action="store_true",
                        help="acknowledge that the licence permits embedding this face in a "
                             "firmware image; required to emit subset.<ext>")
    parser.add_argument("--size", type=int, default=DEFAULT_BAKE_PX, metavar="PX",
                        help="MSDF em size in pixels (default %d)" % DEFAULT_BAKE_PX)
    parser.add_argument("--pxrange", type=int, default=DEFAULT_PXRANGE, metavar="PX",
                        help="MSDF distance range in pixels (default %d)" % DEFAULT_PXRANGE)
    parser.add_argument("--kern-source", choices=("auto", "kern", "gpos", "none"), default="auto",
                        help="where kerning comes from (default: auto — kern table if it has "
                             "pairs, else the GPOS kern feature)")
    parser.add_argument("--msdf-atlas-gen", default=None, metavar="PATH",
                        help="msdf-atlas-gen executable (default: PATH, then ~/.cache/sepia-fontbake)")
    parser.add_argument("--no-atlas", action="store_true",
                        help="skip the atlas entirely and emit metrics + manifest only")
    parser.add_argument("--check", action="store_true",
                        help="do not write; bake in a temp dir and compare with --out")
    args = parser.parse_args(argv)

    if args.check:
        work = tempfile.mkdtemp(prefix="fontbake-check-")
        try:
            summary = bake(args, work)
            return check_against(args.out, summary)
        finally:
            shutil.rmtree(work, ignore_errors=True)

    try:
        summary = bake(args, args.out)
    except Refusal as refusal:
        print("fontbake: REFUSED — %s" % refusal, file=sys.stderr)
        return 2
    print_summary(summary)
    return 0


if __name__ == "__main__":
    sys.exit(main())
