# Sepia — the font engine

> **Status: live.** Sepia is two halves with one boundary: a host-side font
> compiler, [`tools/fontbake/`](tools/fontbake/README.md), that takes a TTF/OTF
> face and a codepoint set and emits `sepia_metrics.h` (sorted C tables in font
> units), an MSDF `atlas.png` + `atlas.json`, a licence-gated `subset.otf` and a
> `manifest.json`; and an integer MSDF runtime that owns the metric ABI, atlas
> validation, glyph lookup, sampling, coverage rows and glyph/shadow passes.
> See [`docs/FONT_ARTEFACT.md`](docs/FONT_ARTEFACT.md) for the artefact contract,
> [`docs/SEPIA_RUNTIME.md`](docs/SEPIA_RUNTIME.md) for the runtime boundary and
> [`tools/fontbake/README.md`](tools/fontbake/README.md) for the baker toolchain:
>
> ```
> python3 sepia/tools/fontbake/fontbake.py --font <face.otf> --out <dir> \
>   --codepoints "ascii-printable,U+00B7,U+2014,U+2019,U+00A9" \
>   --licence-id <id> --attribution "<notice>"      # + --licence-embedded for subset
> python3 sepia/tools/fontbake/selftest.py --font <face.otf> --licence-id <id> --attribution "<notice>"
> ```
>
> The runtime is `include/sepia/*.h` + `src/*.c` with its own CMake target and
> ten host CTest rows. leafOS is its consumer: it compiles those same two
> freestanding TUs into its core and supplies only core state, palette
> resolution, the coverage sink and the KDP wire intent. The device never
> parses a font; the baker produces data and the runtime produces 8-bit ink.

Sepia is the cuttlefish genus, and sepia is the ink those animals make — the ink
writing was made of. Ink → text, which is what this engine is about. The convention
is one taxonomic name per engine and one domain metaphor each (`gyrfalcon`,
`noctilio`, `nautilus`, `arachnid`, `luscinia`); a cephalopod with ink is a new
family. The name is an owner decision — see §18.1 of the architecture document.

## What it is

**A host-side font baker.** It reads a TrueType or OpenType file, extracts glyph
outlines, flattens the quadratic and cubic curves, rasterises into anti-aliased
coverage, reads the font's own metrics and kerning, and emits a **compile-time
artefact** — a generated C header of `const` tables — that a 240×240 RGB222
rasteriser blits as ordinary pixels.

The device never parses a font. That sentence is the whole design; the
host/runtime split below is the other half.

```
   TTF/OTF ──► parse ──► outlines ──► flatten ──► rasterise ──► pack
   (host, once)          (quad/cubic)  (float,      (integer)     │
                                        capped)                   ▼
                                             generated C header (const)
                                                          │
                                                          ▼
                                     sepia_draw_run -> coverage rows
                                     -> the consumer's sink/blit
```

## Why it exists at all

The colour engine's entire text capability today is one fixed bitmap:

```c
extern const uint8_t font_6x8[96][6];   /* ASCII 32..127, column-major */
typedef enum { LK_FONT_6X8 = 0 } lk_font_id;
void c_text(lk_ccanvas *c, int x, int y, lk_font_id f, const char *s,
            lk_rgba fg, lk_rgba bg, int opaque);
```

Ninety-six cells, one enumerator, one drawer, a fixed 6-pixel advance, one bit
per pixel. Anything that looks like a typeface is unreachable from here:

| wanted | possible today |
|---|---|
| a second typeface | no — one table, one enumerator, and `c_text` returns early for any other `lk_font_id` |
| a second size | no — the cell is 6×8, always; scaling would be nearest-neighbour, which is the same bitmap four times as large |
| proportional spacing | no — every glyph advances 6 px, so `i` is as wide as `M` |
| kerning | no — no pair data anywhere in the engine |
| Unicode | no — a byte outside 32..127 is replaced with `?` |
| smooth edges | no — 1 bit per pixel, which is exactly why the text reads like a spreadsheet |

What that buys is a font whose provenance is unusually clean: the current table is
an original work dedicated to the public domain (see the header of
`gyrfalcon/src/font_6x8.c`). What it costs is the ability to have a *look*. The
monochrome handheld LCD idiom — tall condensed letters, tight stems, generous round
forms — is a typeface, not a bitmap font, and no arrangement of 96 hand-placed 5×7
cells approximates it. The full account, including the licensing problem this
engine exists to confront, is in [`docs/SEPIA_ARCHITECTURE.md`](docs/SEPIA_ARCHITECTURE.md).

## Scope

| Surface | Status |
|---|---|
| Font parsing (TrueType/OpenType), outline extraction, curve flattening | **implemented on the host** (`tools/fontbake/`, using msdf-atlas-gen) |
| Deterministic MSDF atlas rasterisation | **implemented on the host** by the baker; byte-for-byte proven by its own selftest |
| Advance widths, side bearings, kerning from the font's pair table | **emitted on the host** (`sepia_metrics.h`); layout in the consumer reads the sorted tables |
| Baking to an atlas plus descriptor tables, emitted as a C header | **implemented on the host** (`sepia/tools/fontbake/`, emits `sepia_metrics.h`, `atlas.png`, `atlas.json` and a manifest) |
| Canonical metric ABI (`sepia_metrics.h`) | **implemented**; leafOS forwards to it, old generated headers coexist via `SEPIA_METRICS_NO_TYPES` |
| MSDF runtime: slot lookup, atlas validation, box/rotation/sample math | **implemented** (`src/`, integer-only, host-gated) |
| Coverage rows, glyph pass, one-tap drop-shadow pass | **implemented** through a caller-supplied row sink |
| Text shaping (ligatures, contextual forms, GSUB/GPOS substitution) | **not in scope** — see §3 of the architecture |
| Bidirectional text, complex scripts | **not in scope** — permanently |
| Runtime font parsing on the device | **not in scope** — that is the point of baking |
| Any curve primitive or path model in `gyrfalcon` | **not in scope** — explicit non-goal, so nobody re-litigates it |
| File I/O, storage, network, allocation of any kind | **not in scope in the runtime** — the host baker does file I/O; the runtime is a pure function over caller-owned data |

## Non-negotiables (inherited, and earned)

- **The baker's output is a function of its input bytes only.** Two hosts, two
  compilers, two Python patch levels, one artefact, byte for byte. Proved by
  regeneration, not by inspection.
- **Float lives in exactly one stage** — curve flattening — and every value that tells
  it when to stop is an integer. Everything downstream is integer on quantised
  coordinates.
- **No on-device parser, no on-device float, no on-device libm.** The artefact is
  `const` bytes and plain structs; a text draw costs a palette build and a blit.
- **Every gate must be able to fail.** A gate whose assertion is compiled out, or
  whose reference is regenerated from the thing under test, is not a gate.
- **A licence is a gate, not a footnote.** No font file and no baked artefact is
  committed until its redistribution terms are recorded in the tree.

## The gate

The runtime and the baker each prove themselves on the host:

```
cd sepia && cmake --preset host-debug && cmake --build --preset host-debug \
  && ctest --preset host-debug
python3 sepia/tools/fontbake/fontbake.py --font F --out DIR --licence-id ID --attribution TEXT
python3 sepia/tools/fontbake/fontbake.py --font F --out DIR --licence-id ID --attribution TEXT --check
python3 sepia/tools/fontbake/selftest.py --font <face.otf> --licence-id <id> --attribution "<notice>"
```

The ten CTest rows are one per claim (ABI, glyph lookup refusal, atlas extent
refusal, exact synthetic coverage, rotation, sub-pixel pen, zero-field shadow
equivalence, stroke band, pinned frame bytes and a link-level purity check), so
a failure names the property rather than a hash. The gate set in §16 of the architecture
document remains the specification those rows implement.

## Read next

- [`docs/SEPIA_ARCHITECTURE.md`](docs/SEPIA_ARCHITECTURE.md) — the specification: the
  output format, the determinism and anti-aliasing contracts, the licensing decision,
  the inherited engine knowledge, the gate plan, and the twelve open decisions.
- [`docs/SEPIA_RUNTIME.md`](docs/SEPIA_RUNTIME.md) — the shipped runtime's API,
  arithmetic and ownership boundary, and what leafOS does instead.
