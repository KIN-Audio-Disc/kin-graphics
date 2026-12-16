#!/usr/bin/env python3
"""selftest — the gates of sepia/docs/FONT_ARTEFACT.md §5, run on real artefacts.

Seven gates, one line each, named after the claim they prove:

  sepia-metrics-sorted            no codepoint twice, and none out of order
  sepia-kern-sorted               pair keys strictly ascending
  sepia-em-sane                   units_per_em nonzero, ascent > descent
  sepia-atlas-covers-glyphs       every atlas_index resolves to its codepoint
  sepia-pxrange-in-descriptor     header pxrange == atlas.json distanceRange
  sepia-reproducible              two bakes differ by nothing
  sepia-licence-recorded          licence id and attribution are in the artefact

Two supplementary gates follow them (not in the contract): the header compiles
as C11 and reads back sorted in a C consumer, and the atlas PNG is 8-bit RGB
with no alpha.

Usage — bake twice and check:

  python3 sepia/tools/fontbake/selftest.py \\
      --font <face.otf> --licence-id <id> --attribution "<notice>"

Usage — check an artefact directory that already exists (how the mutation
proofs in sepia/tools/fontbake/README.md are run):

  python3 sepia/tools/fontbake/selftest.py --font <face.otf> --gates-only out/book

A gate that cannot fail is not a gate. Every one of these reads the emitted
bytes; none of them asks the compiler what it meant.
"""

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import fontbake  # noqa: E402

HEADER = fontbake.HEADER_NAME
ATLAS_JSON = fontbake.ATLAS_JSON
ATLAS_PNG = fontbake.ATLAS_PNG
ATLAS_RGB = fontbake.ATLAS_RGB
MANIFEST = fontbake.MANIFEST

#  { 0x0021,   208,    62,  -715, 223,   1,   7,  28,   1, 0x01, 0 }, /* exclam */
#  cp        adv   bearx   beary  ax    ay    w   h  atlas flags rsv
GLYPH_ROW = re.compile(
    r"^  \{ 0x([0-9A-F]{4}), *(-?\d+), *(-?\d+), *(-?\d+),"
    r" *(\d+), *(\d+), *(\d+), *(\d+), *(\d+), *0x([0-9A-F]{2}), *0 \},"
    r" /\* (.*) \*/$"
)
KERN_ROW = re.compile(r"^  \{ 0x([0-9A-F]{4}), 0x([0-9A-F]{4}), *(-?\d+) \},$")


class GateError(Exception):
    pass


def read_text(path):
    with open(path, "rb") as handle:
        return handle.read().decode("utf-8")


def parse_face_block(text):
    """The sepia_font_t initialiser: numbers only, pointer lines ignored.

    Both pointer members are bare identifiers and the reserved tail is a
    braced triple of zeros, so the numeric fields are read line by line with
    the comments stripped — a comment that mentions a number (`pxrange * 256`)
    must not become a field.
    """
    match = re.search(
        r"const sepia_font_t sepia_font_\w+ = \{\n(.*?)\n\};", text, re.S
    )
    if not match:
        raise GateError("no sepia_font_t initialiser in %s" % HEADER)
    body = re.sub(r"/\*.*?\*/", "", match.group(1), flags=re.S)
    values = []
    for line in body.splitlines():
        line = line.strip()
        if not line or "_" in line:
            continue  # a pointer member names an array; not a number
        values.extend(int(value) for value in re.findall(r"-?\d+", line))
    # glyph_count, kern_count, upm, asc, desc, linegap, pxrange_q8, bake_px,
    # then the three reserved bytes.
    if len(values) != 11:
        raise GateError("sepia_font_t has %d numbers, expected 11" % len(values))
    if values[0] != values[0] or values[8] != 0 or values[9] != 0 or values[10] != 0:
        raise GateError("sepia_font_t reserved bytes are not zero")
    if values[6] % 256 != 0:
        raise GateError("pxrange_q8 %d is not a whole pixel" % values[6])
    return {
        "nglyphs": values[0],
        "nkern": values[1],
        "units_per_em": values[2],
        "ascender_fu": values[3],
        "descender_fu": values[4],
        "linegap_fu": values[5],
        "pxrange_q8": values[6],
        "pxrange": values[6] // 256,
        "bake_px": values[7],
    }


def parse_metrics(path):
    text = read_text(path)
    face = parse_face_block(text)

    glyphs = []
    for line in text.splitlines():
        row = GLYPH_ROW.match(line)
        if row:
            glyphs.append(
                {
                    "cp": int(row.group(1), 16),
                    "adv_fu": int(row.group(2)),
                    "bear_x_fu": int(row.group(3)),
                    "bear_y_fu": int(row.group(4)),
                    "atlas_x": int(row.group(5)),
                    "atlas_y": int(row.group(6)),
                    "w_px": int(row.group(7)),
                    "h_px": int(row.group(8)),
                    "atlas_index": int(row.group(9)),
                    "flags": int(row.group(10), 16),
                    "name": row.group(11),
                }
            )
    kern = []
    for line in text.splitlines():
        row = KERN_ROW.match(line)
        if row:
            kern.append(
                {
                    "left_cp": int(row.group(1), 16),
                    "right_cp": int(row.group(2), 16),
                    "kern_fu": int(row.group(3)),
                }
            )
    face["glyphs"] = glyphs
    face["kern"] = kern
    face["text"] = text
    return face


def load_dir(directory):
    missing = [
        name for name in (HEADER, ATLAS_JSON, ATLAS_RGB, MANIFEST)
        if not os.path.isfile(os.path.join(directory, name))
    ]
    if missing:
        raise GateError(
            "%s is missing %s" % (directory, ", ".join(missing))
        )
    with open(os.path.join(directory, ATLAS_JSON), "r", encoding="utf-8") as handle:
        atlas = json.load(handle)
    with open(os.path.join(directory, MANIFEST), "r", encoding="utf-8") as handle:
        manifest = json.load(handle)
    metrics = parse_metrics(os.path.join(directory, HEADER))
    return {"dir": directory, "metrics": metrics, "atlas": atlas, "manifest": manifest}


# --------------------------------------------------------------------------
# the seven gates
# --------------------------------------------------------------------------

def gate_metrics_sorted(art):
    glyphs = art["metrics"]["glyphs"]
    if not glyphs:
        raise GateError("no glyph rows in the header")
    if art["metrics"]["nglyphs"] != len(glyphs):
        raise GateError(
            "descriptor says nglyphs=%d, the table has %d rows"
            % (art["metrics"]["nglyphs"], len(glyphs))
        )
    for index in range(1, len(glyphs)):
        if glyphs[index]["cp"] == glyphs[index - 1]["cp"]:
            raise GateError("duplicate codepoint U+%04X" % glyphs[index]["cp"])
        if glyphs[index]["cp"] < glyphs[index - 1]["cp"]:
            raise GateError(
                "U+%04X appears after U+%04X"
                % (glyphs[index]["cp"], glyphs[index - 1]["cp"])
            )
    return "%d glyphs, U+%04X..U+%04X, strictly ascending" % (
        len(glyphs), glyphs[0]["cp"], glyphs[-1]["cp"]
    )


def gate_kern_sorted(art):
    kern = art["metrics"]["kern"]
    if art["metrics"]["nkern"] != len(kern):
        raise GateError(
            "descriptor says nkern=%d, the table has %d rows"
            % (art["metrics"]["nkern"], len(kern))
        )
    for index in range(1, len(kern)):
        previous = (kern[index - 1]["left_cp"], kern[index - 1]["right_cp"])
        current = (kern[index]["left_cp"], kern[index]["right_cp"])
        if current <= previous:
            raise GateError(
                "pair key (%04X,%04X) follows (%04X,%04X)"
                % (current + previous)
            )
    return "%d pairs, strictly ascending by (left,right)" % len(kern)


def gate_em_sane(art):
    face = art["metrics"]
    if face["units_per_em"] == 0:
        raise GateError("units_per_em is 0")
    if face["ascender_fu"] <= face["descender_fu"]:
        raise GateError(
            "ascender %d <= descender %d"
            % (face["ascender_fu"], face["descender_fu"])
        )
    return "units_per_em %d, ascender %d > descender %d" % (
        face["units_per_em"], face["ascender_fu"], face["descender_fu"]
    )


def gate_atlas_covers(art):
    glyphs = art["metrics"]["glyphs"]
    descriptor = art["atlas"].get("glyphs", [])
    for row in glyphs:
        if not 0 <= row["atlas_index"] < len(descriptor):
            raise GateError(
                "U+%04X atlas_index %d is outside the descriptor (%d glyphs)"
                % (row["cp"], row["atlas_index"], len(descriptor))
            )
        if descriptor[row["atlas_index"]].get("unicode") != row["cp"]:
            raise GateError(
                "U+%04X points at descriptor slot %d, which is U+%04X"
                % (
                    row["cp"],
                    row["atlas_index"],
                    descriptor[row["atlas_index"]].get("unicode", -1),
                )
            )
        has_bounds = "atlasBounds" in descriptor[row["atlas_index"]]
        if bool(row["flags"] & 1) != has_bounds:
            raise GateError(
                "U+%04X has_ink=%d but atlasBounds present=%s"
                % (row["cp"], row["flags"] & 1, has_bounds)
            )
        if not has_bounds and (row["w_px"] or row["h_px"]):
            raise GateError(
                "U+%04X has no atlas cell but claims %dx%d px"
                % (row["cp"], row["w_px"], row["h_px"])
            )
        if has_bounds:
            # The record carries the cell's ORIGIN too now, so the gate can
            # check the whole rect against the descriptor instead of only its
            # size. A cell corner is rounded half up (the packer emits
            # half-pixel edges); anything further off is a real disagreement.
            bounds = descriptor[row["atlas_index"]]["atlasBounds"]
            ax = math.floor(bounds["left"] + 0.5)
            ay = math.floor(bounds["top"] + 0.5)
            if (ax, ay) != (row["atlas_x"], row["atlas_y"]):
                raise GateError(
                    "U+%04X cell origin (%d,%d) disagrees with the descriptor "
                    "(%r,%r)" % (row["cp"], row["atlas_x"], row["atlas_y"],
                                 bounds["left"], bounds["top"])
                )
            if row["atlas_x"] + row["w_px"] > 255 or row["atlas_y"] + row["h_px"] > 255:
                raise GateError(
                    "U+%04X cell ends past 255 in one byte (a wrap waiting to "
                    "happen)" % row["cp"]
                )
            atlas_w = art["atlas"]["atlas"]["width"]
            atlas_h = art["atlas"]["atlas"]["height"]
            if row["atlas_x"] + row["w_px"] > atlas_w or row["atlas_y"] + row["h_px"] > atlas_h:
                raise GateError(
                    "U+%04X cell runs outside the %dx%d atlas"
                    % (row["cp"], atlas_w, atlas_h)
                )
    if len(descriptor) != len(glyphs):
        raise GateError(
            "descriptor has %d glyphs, the header has %d" % (len(descriptor), len(glyphs))
        )
    return "%d glyphs resolve to their descriptor slot" % len(glyphs)


def gate_pxrange(art):
    face = art["metrics"]
    atlas = art["atlas"]["atlas"]
    if face["pxrange"] != atlas["distanceRange"]:
        raise GateError(
            "header pxrange %d != descriptor distanceRange %r"
            % (face["pxrange"], atlas["distanceRange"])
        )
    if face["bake_px"] != atlas["size"]:
        raise GateError(
            "header bake_px %d != descriptor size %r" % (face["bake_px"], atlas["size"])
        )
    return "pxrange %d and bake %d px agree between header and descriptor" % (
        face["pxrange"], face["bake_px"]
    )


def gate_licence(art):
    licence = art["manifest"].get("licence", {})
    identifier = (licence.get("id") or "").strip()
    attribution = (licence.get("attribution") or "").strip()
    if not identifier:
        raise GateError("manifest.json has no licence.id")
    if not attribution:
        raise GateError("manifest.json has no licence.attribution")
    text = art["metrics"]["text"]
    if identifier not in text:
        raise GateError("sepia_metrics.h does not record the licence id")
    if attribution not in text:
        raise GateError("sepia_metrics.h does not record the attribution")
    if licence.get("subset_emitted") and not licence.get("embedded_grant_acknowledged"):
        raise GateError("a subset was emitted without an embedded-grant acknowledgement")
    subset = ""
    if licence.get("subset_emitted"):
        subset = ", subset emitted with --licence-embedded"
    return "id %r + attribution recorded%s" % (identifier, subset)


def gate_reproducible(first, second):
    names = sorted(
        set(os.listdir(first)) | set(os.listdir(second))
    )
    names = [name for name in names if os.path.isfile(os.path.join(first, name))
             or os.path.isfile(os.path.join(second, name))]
    if not names:
        raise GateError("no artefacts to compare")
    differ = []
    for name in names:
        left = os.path.join(first, name)
        right = os.path.join(second, name)
        if not (os.path.isfile(left) and os.path.isfile(right)):
            differ.append("%s (present in one bake only)" % name)
            continue
        with open(left, "rb") as handle:
            a = handle.read()
        with open(right, "rb") as handle:
            b = handle.read()
        if a != b:
            offset = next(
                (i for i in range(min(len(a), len(b))) if a[i] != b[i]), min(len(a), len(b))
            )
            differ.append(
                "%s (%d vs %d bytes, first difference at %d)"
                % (name, len(a), len(b), offset)
            )
    if differ:
        raise GateError("two bakes differ: " + "; ".join(differ))
    return "%d artefacts identical across two bakes" % len(names)


# --------------------------------------------------------------------------
# supplementary gates
# --------------------------------------------------------------------------

C_PROGRAM = r"""
#define SEPIA_METRICS_IMPLEMENT 1
#include "sepia_metrics.h"
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

int main(void) {
  const sepia_font_t *f = &sepia_font_##IDENT##;
  if (f->glyph_count != SEPIA_FONT_##UPPER##_NGLYPHS) return 1;
  if (f->kern_count != SEPIA_FONT_##UPPER##_NKERN) return 2;
  if (f->upm == 0) return 3;
  if (f->ascender_fu <= f->descender_fu) return 4;
  if (f->bake_px == 0) return 7;
  for (uint32_t i = 1; i < f->glyph_count; ++i)
    if (f->glyphs[i].codepoint <= f->glyphs[i - 1].codepoint) return 5;
  for (uint32_t i = 1; i < f->kern_count; ++i) {
    uint32_t a = ((uint32_t) f->kerns[i - 1].left_cp << 16) | f->kerns[i - 1].right_cp;
    uint32_t b = ((uint32_t) f->kerns[i].left_cp << 16) | f->kerns[i].right_cp;
    if (b <= a) return 6;
  }
  /* Layout's conversion, once: truncating integer division, no float. */
  int64_t px_q16 = (int64_t) f->glyphs[f->glyph_count - 1].adv_fu *
                   ((int64_t) 16 << 16) / (int64_t) f->upm;
  printf("ok upm=%d glyphs=%u kern=%u szglyph=%zu szkern=%zu szface=%zu "
         "ax_off=%zu w_off=%zu lastadv_q16=%lld\n",
         (int) f->upm, (unsigned) f->glyph_count, (unsigned) f->kern_count,
         sizeof(sepia_glyph_t), sizeof(sepia_kern_t), sizeof(sepia_font_t),
         offsetof(sepia_glyph_t, atlas_x), offsetof(sepia_glyph_t, w_px),
         (long long) px_q16);
  if (sizeof(sepia_glyph_t) != 16) return 8;
  if (offsetof(sepia_glyph_t, atlas_x) != 8) return 9;
  if (sizeof(sepia_kern_t) != 6) return 10;
  return 0;
}
"""


def gate_header_compiles(art):
    compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not compiler:
        raise GateError("no C compiler on PATH (cc/clang/gcc)")
    ident = re.search(r"sepia_font_(\w+) = \{", art["metrics"]["text"]).group(1)
    source = (
        C_PROGRAM.replace("##IDENT##", ident).replace("##UPPER##", ident.upper())
    )
    work = tempfile.mkdtemp(prefix="sepia-selftest-")
    try:
        path = os.path.join(work, "consumer.c")
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(source)
        binary = os.path.join(work, "consumer")
        build = subprocess.run(
            [compiler, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1",
             "-I", art["dir"], path, "-o", binary],
            capture_output=True, text=True,
        )
        if build.returncode != 0:
            raise GateError("header does not compile as C11:\n%s" % (build.stderr or build.stdout))
        run = subprocess.run([binary], capture_output=True, text=True)
        if run.returncode != 0:
            raise GateError("C consumer rejected the table (exit %d)" % run.returncode)
        return "compiled with %s and read back: %s" % (
            os.path.basename(compiler), run.stdout.strip()
        )
    finally:
        shutil.rmtree(work, ignore_errors=True)


def gate_png_rgb8(art):
    path = os.path.join(art["dir"], ATLAS_PNG)
    if not os.path.isfile(path):
        raise GateError("atlas.png is missing")
    with open(path, "rb") as handle:
        head = handle.read(33)
    if head[:8] != b"\x89PNG\r\n\x1a\n":
        raise GateError("atlas.png is not a PNG")
    width = int.from_bytes(head[16:20], "big")
    height = int.from_bytes(head[20:24], "big")
    depth, colour = head[24], head[25]
    if (depth, colour) != (8, 2):
        raise GateError("PNG is %d-bit colour type %d, expected 8-bit RGB" % (depth, colour))
    descriptor = art["atlas"]["atlas"]
    if (width, height) != (descriptor["width"], descriptor["height"]):
        raise GateError(
            "PNG is %dx%d, descriptor says %dx%d"
            % (width, height, descriptor["width"], descriptor["height"])
        )
    try:
        from PIL import Image

        with Image.open(path) as image:
            if image.mode != "RGB":
                raise GateError("decoded PNG mode is %r, expected RGB" % image.mode)
            detail = "%dx%d, 8-bit RGB, no alpha (decoded mode %s)" % (
                width, height, image.mode
            )
    except ImportError:
        detail = "%dx%d, 8-bit RGB, no alpha (IHDR only; Pillow absent)" % (width, height)
    return detail


def gate_atlas_rgb(art):
    """The raw byte plane: right length, right hash, and the SAME pixels as the PNG.

    The renderer reads `atlas.rgb` (no zlib, no PNG decoder), the web backend
    reads `atlas.png`. If the two ever disagree, one of them draws the wrong
    glyph — so this gate decodes the PNG independently (Pillow) and compares
    every byte. Without Pillow it still checks the length, the manifest hash
    and the 16-byte anchor, and says so.
    """
    path = os.path.join(art["dir"], ATLAS_RGB)
    if not os.path.isfile(path):
        raise GateError("atlas.rgb is missing")
    with open(path, "rb") as handle:
        data = handle.read()
    descriptor = art["atlas"]["atlas"]
    want = descriptor["width"] * descriptor["height"] * 3
    if len(data) != want:
        raise GateError("atlas.rgb is %d bytes, expected %d" % (len(data), want))
    raw = art["manifest"]["bake"]["atlas"].get("raw", {})
    if raw.get("bytes") != len(data):
        raise GateError("manifest says %r bytes, file is %d" % (raw.get("bytes"), len(data)))
    if raw.get("sha256") != fontbake.sha256_bytes(data):
        raise GateError("manifest sha256 disagrees with atlas.rgb")
    if raw.get("first16_hex") != data[:16].hex():
        raise GateError("manifest first16_hex disagrees with atlas.rgb")
    detail = "%dx%d, %d B, sha %s" % (
        descriptor["width"], descriptor["height"], len(data), raw["sha256"][:16])
    try:
        from PIL import Image

        with Image.open(os.path.join(art["dir"], ATLAS_PNG)) as image:
            png = image.tobytes()
        if png != data:
            first = next((i for i in range(min(len(png), len(data))) if png[i] != data[i]), -1)
            raise GateError(
                "atlas.rgb differs from the decoded PNG at byte %d" % first
            )
        detail += " (byte-identical to a Pillow decode of atlas.png)"
    except ImportError:
        detail += " (Pillow absent: PNG cross-check SKIPPED)"
    return detail


# --------------------------------------------------------------------------
# driver
# --------------------------------------------------------------------------

GATES = (
    ("sepia-metrics-sorted", gate_metrics_sorted),
    ("sepia-kern-sorted", gate_kern_sorted),
    ("sepia-em-sane", gate_em_sane),
    ("sepia-atlas-covers-glyphs", gate_atlas_covers),
    ("sepia-pxrange-in-descriptor", gate_pxrange),
    ("sepia-reproducible", None),  # needs two directories
    ("sepia-licence-recorded", gate_licence),
)

SUPPLEMENTARY = (
    ("sepia-header-compiles-c11", gate_header_compiles),
    ("sepia-atlas-png-rgb8", gate_png_rgb8),
    ("sepia-atlas-rgb-plane", gate_atlas_rgb),
)


def run_gates(first, second):
    art = load_dir(first)
    passed = 0
    failed = []
    for name, gate in GATES:
        try:
            if name == "sepia-reproducible":
                detail = gate_reproducible(first, second)
            else:
                detail = gate(art)
            print("%-30s PASS   %s" % (name, detail))
            passed += 1
        except GateError as error:
            print("%-30s FAIL   %s" % (name, error))
            failed.append(name)
    print("-" * 78)
    for name, gate in SUPPLEMENTARY:
        try:
            detail = gate(art)
            print("%-30s PASS   %s" % (name, detail))
        except GateError as error:
            print("%-30s FAIL   %s" % (name, error))
            failed.append(name)
    print("-" * 78)
    print("%d/%d contract gates passed" % (passed, len(GATES)))
    if failed:
        print("FAILED: %s" % ", ".join(failed))
        return 1
    return 0


def bake_options(args, out_dir):
    return argparse.Namespace(
        font=args.font,
        out=out_dir,
        codepoints=args.codepoints,
        licence_id=args.licence_id,
        attribution=args.attribution,
        licence_embedded=args.licence_embedded,
        size=args.size,
        pxrange=args.pxrange,
        kern_source="auto",
        msdf_atlas_gen=args.msdf_atlas_gen,
        no_atlas=False,
        check=False,
    )


def main(argv=None):
    parser = argparse.ArgumentParser(
        prog="selftest",
        description="Run the FONT_ARTEFACT.md §5 gates against baked artefacts.",
    )
    parser.add_argument("--font", required=True, metavar="PATH", help="input face")
    parser.add_argument("--gates-only", metavar="DIR",
                        help="check an existing artefact directory (mutation testing)")
    parser.add_argument("--codepoints", default=fontbake.DEFAULT_CODEPOINTS)
    parser.add_argument("--size", type=int, default=fontbake.DEFAULT_BAKE_PX)
    parser.add_argument("--pxrange", type=int, default=fontbake.DEFAULT_PXRANGE)
    parser.add_argument("--licence-id", default=None)
    parser.add_argument("--attribution", default=None)
    parser.add_argument("--licence-embedded", action="store_true")
    parser.add_argument("--msdf-atlas-gen", default=None)
    args = parser.parse_args(argv)

    if args.gates_only:
        art = load_dir(args.gates_only)
        manifest = art["manifest"]
        licence = manifest["licence"]
        bake = manifest["bake"]
        codepoints = args.codepoints if args.codepoints != fontbake.DEFAULT_CODEPOINTS \
            else bake["codepoints_spec"]
        licence_id = args.licence_id if args.licence_id is not None else licence["id"]
        attribution = args.attribution if args.attribution is not None else licence["attribution"]
        embedded = args.licence_embedded or bool(licence.get("embedded_grant_acknowledged"))
        namespace = argparse.Namespace(
            font=args.font,
            codepoints=codepoints,
            licence_id=licence_id,
            attribution=attribution,
            licence_embedded=embedded,
            size=bake["atlas"]["size_px"] if bake["atlas"] != "none" else args.size,
            pxrange=bake["atlas"]["pxrange"] if bake["atlas"] != "none" else args.pxrange,
            msdf_atlas_gen=args.msdf_atlas_gen,
        )
    else:
        namespace = argparse.Namespace(
            font=args.font,
            codepoints=args.codepoints,
            licence_id=args.licence_id,
            attribution=args.attribution,
            licence_embedded=args.licence_embedded,
            size=args.size,
            pxrange=args.pxrange,
            msdf_atlas_gen=args.msdf_atlas_gen,
        )

    work = tempfile.mkdtemp(prefix="sepia-selftest-")
    try:
        first = os.path.join(work, "bake-a")
        second = os.path.join(work, "bake-b")
        print("selftest: baking twice into %s" % work)
        for target in (first, second):
            try:
                fontbake.bake(bake_options(namespace, target), target)
            except fontbake.Refusal as refusal:
                print("selftest: bake REFUSED — %s" % refusal)
                return 2
        if args.gates_only:
            # Compare the delivered directory against a fresh bake.
            return run_gates(args.gates_only, second)
        return run_gates(first, second)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
