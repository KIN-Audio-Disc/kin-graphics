# fontbake — the sepia font compiler

`fontbake.py` compiles one TTF/OTF face into the artefact that
[`../../docs/FONT_ARTEFACT.md`](../../docs/FONT_ARTEFACT.md) specifies. It runs on
a developer machine and never on device. It is the **only** place in this
repository that parses a font file.

```
TTF/OTF + codepoint set
        │
        ├─ fontTools ─────────► sepia_metrics.h   (sorted C tables, font units)
        │  head/hhea/hmtx/cmap/glyf|CFF
        │  GPOS (or kern) pair positioning
        │
        ├─ msdf-atlas-gen ────► atlas.png + atlas.json  (MSDF, 8-bit RGB)
        │
        ├─ fontTools.subset ──► subset.otf / subset.ttf  (licence-gated)
        │
        └─────────────────────► manifest.json  (input hash, params, licence, hashes)
```

## Run it

```
# one-time toolchain, outside the repository (see "Toolchain" below)
python3 -m venv ~/.cache/sepia-fontbake/venv
~/.cache/sepia-fontbake/venv/bin/pip install fonttools==4.67.0 pillow==13.0.0

# bake
cd <repo root>
V=~/.cache/sepia-fontbake/venv/bin/python
F=~/Library/Mobile\ Documents/com~apple~CloudDocs/fonts/NeueMontreal/PPNeueMontreal-Book.otf
$V sepia/tools/fontbake/fontbake.py \
    --font "$F" \
    --out sepia/tools/fontbake/out/book \
    --codepoints "ascii-printable,U+00B7,U+2014,U+2019,U+00A9" \
    --licence-id PangramPangram-PPNeueMontreal-commercial \
    --attribution "PP Neue Montreal (c) Pangram Pangram Foundry Ltd. https://pangrampangram.com/"

# gates (bakes twice, then checks the seven claims of §5)
$V sepia/tools/fontbake/selftest.py --font "$F" \
    --licence-id PangramPangram-PPNeueMontreal-commercial \
    --attribution "PP Neue Montreal (c) Pangram Pangram Foundry Ltd. https://pangrampangram.com/"

# is a directory on disk still what the compiler emits? (write nothing)
$V sepia/tools/fontbake/fontbake.py --font "$F" --out sepia/tools/fontbake/out/book \
    --licence-id ... --attribution ... --check
```

Any other face in that directory works unchanged — point `--font` at it:

```
$V sepia/tools/fontbake/fontbake.py --font .../PPNeueMontreal-Thin.otf \
    --out sepia/tools/fontbake/out/thin --codepoints ascii-printable --licence-id ... --attribution ...
```

### Flags

| flag | meaning |
|---|---|
| `--font PATH` | the input face, TTF (glyf) or OTF (CFF) |
| `--out DIR` | artefact directory; created if absent |
| `--codepoints SPEC` | the set. Tokens: `0x20-0x7E`, `U+0020-U+007E`, `[0x20,0x7E]`, `U+00B7`, `0xB7`, and the keywords `ascii`, `ascii-printable`, `latin-1`. Comma or whitespace separated. Default is the contract set: `ascii-printable,U+00B7,U+2014,U+2019,U+00A9` |
| `--licence-id ID` | **required.** Recorded in the manifest and the header banner |
| `--attribution TEXT` | **required.** Same |
| `--licence-embedded` | **required for `subset.*`.** The caller's acknowledgement that the licence permits embedded redistribution |
| `--size PX` | MSDF em size, default 32 |
| `--pxrange PX` | MSDF distance range, default 4 |
| `--kern-source auto\|kern\|gpos\|none` | default `auto`: the `kern` table if it yields pairs, else the GPOS `kern` feature |
| `--msdf-atlas-gen PATH` | the executable; otherwise `PATH`, then `~/.cache/sepia-fontbake/...` |
| `--no-atlas` | metrics + manifest only, no atlas. The atlas is never faked |
| `--check` | bake into a temp dir and fail if `--out` differs by a byte |

Refusals are exit code 2 and name the reason: no licence id, a codepoint the
face does not cover, a `unitsPerEm` outside 16..16384, `hhea` ascent <= descent,
a metric that does not fit its emitted `int16`, an atlas whose `distanceRange`
disagrees with the request.

## Artefacts, per contract

| file | contract | notes |
|---|---|---|
| `sepia_metrics.h` | §2.1 | structs verbatim from the contract; glyphs sorted by `cp`, kern by `(left,right)`; integers in font units; no float anywhere; `extern const` declarations plus definitions behind `SEPIA_METRICS_IMPLEMENT` (define it in exactly one TU) |
| `atlas.png` | §2.2 | msdf-atlas-gen output untouched: 8-bit RGB, no alpha, rows top-down |
| `atlas.json` | §2.2 | msdf-atlas-gen's layout data, verified, canonically re-serialised, plus `"generator"` (§4) |
| `subset.otf` / `subset.ttf` | §2.3 | only with `--licence-embedded`; the extension follows the outline flavour |
| `manifest.json` | §2.2/§7 | generator + versions, input sha256, bake params, licence, per-artefact bytes + sha256 |

### Sizes for PP Neue Montreal Book, 99 codepoints

| artefact | bytes |
|---|---|
| `sepia_metrics.h` | 87,929 (99 glyphs, 2,691 kern pairs) |
| `atlas.png` | 55,680 (232×232 MSDF) |
| `atlas.json` | 32,857 |
| `manifest.json` | 1,786 |
| `subset.otf` (with `--licence-embedded`) | 18,336 |

## Decisions, and why

**Kerning comes from GPOS on this face.** PP Neue Montreal Book has **no `kern`
table**; its kerning lives in the GPOS `kern` feature (lookups 1 and 2, PairPos
formats 1 and 2 behind `Extension` wrappers). `--kern-source auto` therefore
picks GPOS and the manifest records `kerning_source: "GPOS"`,
`has_kern_table: false`, `has_gpos_kern: true`. Independent confirmation:
FreeType's `FT_Get_Kerning` — which reads only the legacy `kern` table — returns
0 for `A`,`V` on both the source and the subset, while this compiler emits −65.

Two GPOS details that change the numbers and are easy to get wrong:

* **A lookup's subtables are tried in order and the first that applies wins.**
  Summing them double-applies. On this face that turns `(',' '*')` from −89
  into −180 across 15 pairs. `extract_kern_gpos` implements first-match.
* **The four `kern` FeatureRecords (`DFLT`, `latn` + two `langsys`) all name
  lookup list `[1, 2]`.** The lookups are applied once, not once per feature
  record — again a factor-of-two bug.

**`subset.ttf` is `subset.otf` here, on purpose.** §2.3 names a `.ttf`. This face
is CFF (cubic Type 2 charstrings); it has no `glyf` table and nothing that
consumes it can read one out of it. A CFF→TrueType conversion (cu2qu
approximation plus a rebuilt `glyf`/`loca`) is a second geometry approximation
that this toolchain does not measure, so doing it silently behind a `.ttf` name
would ship a face whose outlines nobody gated. The extension therefore follows
the flavour: `subset.otf` for a CFF face, `subset.ttf` for a TrueType one. The
manifest records `subset.format`. If the hardware VG engine really needs `glyf`,
that conversion is a separate, gated step — see "What FONT_ARTEFACT.md got
wrong" below.

**A legacy `kern` table is rebuilt in the subset, not passed through.**
`fontTools.subset` **drops** a `kern` table: the table has no `subset_glyphs`
hook and the subsetter's `passthrough_tables` default is `False`, so an
un-subsettable table is deleted — the first TrueType test face (Trebuchet MS,
110 horizontal pairs in a `kern` table) came out of the subset with **zero**
kerning. `--passthrough-tables` is not the fix: it would keep pairs whose glyphs
no longer exist. So `rebuild_legacy_kern` writes a fresh format-0 horizontal
`kern` table into the subset from the *same rows that go into `sepia_metrics.h`*,
and the subset's kerning is then re-extracted and compared to the header's
pair-by-pair; a mismatch is a refusal. Cross-check with a third parser:
FreeType's `FT_Get_Kerning('A','V')` is −180 on both the source Trebuchet MS and
the rebuilt subset. GPOS kerning (this font) survives subsetting on its own —
2,691 pairs before and after.

**Two faces were baked end to end, because one face only exercises one branch.**
PP Neue Montreal Book is CFF + GPOS-only kerning. Trebuchet MS
(`/System/Library/Fonts/Supplemental`, used as a test input only, never
committed) is TrueType + a legacy `kern` table, and it is what found both the
inverted `kern` coverage test (the coverage bit means "horizontal", and the
first implementation skipped exactly those subtables) and the dropped-`kern`
subset. With it, the CFF/TrueType and GPOS/`kern` quadrants are all exercised and
pass the same seven gates (`units_per_em 2048, ascent 1923 > descent -455`,
95 glyphs, 110 kern pairs, `subset.ttf` 11,884 B).

**`bear_x_fu` is the outline's ink `xMin`, `bear_y_fu` is `-yMax`.** Both are
measured from the outline (exact `BoundsPen` bounds), not copied from `hmtx`'s
`lsb`, because the `hmtx` lsb is a hinting/synthesis field that can disagree with
the geometry. Both are rounded half-away-from-zero, one rule for advances,
bearings and kerning alike.

**`atlas_index` indexes `atlas.json`'s `glyphs` array**, which this tool sorts by
`unicode` before emitting, so the mapping does not depend on msdf-atlas-gen's
packing order. A glyph with no ink (space) still has a descriptor slot and gets
`w_px = h_px = 0`, ink flag clear.

**msdf-atlas-gen is pinned three ways**: version (`"generator"` in the
descriptor), `-seed 0` (the edge-colouring heuristic's seed), `-threads 1` (a
thread schedule is not an input), and `-yorigin top`. A version change is a
rebake, not a silent drift.

**`atlas.json` keeps msdf-atlas-gen's y-down metric signs.** With
`-yorigin top`, its `metrics.ascender` is `-0.958` and `descender` `0.242`; that
is self-consistent with the y-down `planeBounds` in the same file. The §2.2
example shows `ascender: 0.75, descender: -0.25`, which is the y-up convention —
see the last section.

**Nothing ambient reaches an artefact.** No clock, no seed, no locale, no
environment, no path, no filesystem order. The manifest records the input's
basename and sha256, never its path, so two checkouts at different paths produce
identical bytes. This was not free: `sepia-reproducible` caught the bake
directory name leaking into the header banner during development (transcript
below).

## Toolchain actually used

Nothing was installed on this machine beforehand: no fontTools, no
msdf-atlas-gen, no FreeType Python bindings, no fontforge.

| piece | version | how it was obtained |
|---|---|---|
| macOS | 15.7 (24G222) | — |
| Python | 3.14.7 (Homebrew `python3`) | present; Homebrew's Python is PEP 668 externally-managed, so a **venv** is required (`pip3 install` fails with `externally-managed-environment`) |
| fontTools | 4.67.0 | `python3 -m venv ~/.cache/sepia-fontbake/venv && venv/bin/pip install fonttools==4.67.0` |
| Pillow | 13.0.0 | same venv — used only by one gate to decode the PNG; not needed to bake |
| FreeType | 2.14.3 | already present via Homebrew (`brew install freetype` if not) |
| libpng | 1.6.58 | already present via Homebrew |
| CMake / Ninja | 4.3.1 / 1.13.2 | present |
| Apple clang | 17.0.0 (clang-1700.6.4.2) | present; Xcode CLT |
| **msdf-atlas-gen** | **1.4.0** (commit `6148900`, MSDFgen 1.13.0 commit `84f183a`) | **built from source**, see below |

### Building msdf-atlas-gen

```
mkdir -p ~/.cache/sepia-fontbake && cd ~/.cache/sepia-fontbake
git clone --recursive --depth 1 https://github.com/Chlumsky/msdf-atlas-gen
cd msdf-atlas-gen
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DMSDF_ATLAS_USE_VCPKG=OFF -DMSDF_ATLAS_USE_SKIA=OFF \
      -DMSDF_ATLAS_INSTALL=OFF -DCMAKE_PREFIX_PATH=/opt/homebrew
cmake --build build
# binary: build/bin/msdf-atlas-gen
```

The build reported exactly what it found, and needed no patching:

```
-- Found Freetype: /opt/homebrew/lib/libfreetype.dylib (found version "2.14.3")
-- Found ZLIB: .../libz.tbd (found version "1.12.2")
-- Found PNG: /opt/homebrew/lib/libpng.dylib (found version "1.6.58")
[52/52] Linking CXX executable bin/msdf-atlas-gen
```

`fontbake.py` finds it at `~/.cache/sepia-fontbake/msdf-atlas-gen/build/bin/msdf-atlas-gen`
(the first of its search candidates), or via `PATH`, or `--msdf-atlas-gen`.

## Gates

`selftest.py` bakes twice into temp dirs and runs the seven §5 gates against the
first bake, plus two supplementary gates. It prints one line per claim:

```
selftest: baking twice into /var/folders/.../sepia-selftest-2xbd5ssg
sepia-metrics-sorted           PASS   99 glyphs, U+0020..U+2019, strictly ascending
sepia-kern-sorted              PASS   2691 pairs, strictly ascending by (left,right)
sepia-em-sane                  PASS   units_per_em 1000, ascent 958 > descent -242
sepia-atlas-covers-glyphs      PASS   99 glyphs resolve to their descriptor slot
sepia-pxrange-in-descriptor    PASS   pxrange 4 and bake 32 px agree between header and descriptor
sepia-reproducible             PASS   5 artefacts identical across two bakes
sepia-licence-recorded         PASS   id '...' + attribution recorded, subset emitted with --licence-embedded
------------------------------------------------------------------------------
sepia-header-compiles-c11      PASS   compiled with cc and read back: ok mu=1000 glyphs=99 kern=2691 szglyph=14 szkern=6 szface=32 lastadv_q16=178257
sepia-atlas-png-rgb8           PASS   232x232, 8-bit RGB, no alpha (decoded mode RGB)
------------------------------------------------------------------------------
7/7 contract gates passed
```

The supplementary pair is not in the contract but is cheap and catches real
classes of damage: **`sepia-header-compiles-c11`** compiles the header as C11
with `-Wall -Wextra -Werror` and re-checks sortedness, the descriptor counts and
the §3 conversion inside C (`szglyph=14 szkern=6 szface=32` are this ABI's
sizes); **`sepia-atlas-png-rgb8`** checks the PNG's IHDR *and* decodes it.

### Proof the gates can fail

`--gates-only DIR` runs the gates against an existing artefact directory, which
is how these were produced (mutate → run → restore). Every gate has been shown
red at least once.

**1. `sepia-reproducible` — an ambient input in the compiler.** Writing the bake
directory's name into the header banner (the bug this gate actually caught
during development). Transcripts are excerpts: the arithmetic lines are shown,
the whole run is seven contract gates plus two supplementary ones.

```
$ $V selftest.py --font ... --licence-id ... --attribution ...
sepia-metrics-sorted           PASS   99 glyphs, U+0020..U+2019, strictly ascending
sepia-kern-sorted              PASS   2691 pairs, strictly ascending by (left,right)
sepia-em-sane                  PASS   units_per_em 1000, ascent 958 > descent -242
sepia-atlas-covers-glyphs      PASS   99 glyphs resolve to their descriptor slot
sepia-pxrange-in-descriptor    PASS   pxrange 4 and bake 32 px agree between header and descriptor
sepia-reproducible             FAIL   two bakes differ: manifest.json (1786 vs 1786 bytes, first difference at 1445); sepia_metrics.h (87949 vs 87949 bytes, first difference at 764)
sepia-licence-recorded         PASS   id '...' + attribution recorded
6/7 contract gates passed
FAILED: sepia-reproducible
```

**2. `sepia-pxrange-in-descriptor` — the header's `pxrange` bumped by one, the
atlas left alone** (`face["pxrange"] + 1` in `emit_header`), exactly one gate
red:

```
sepia-pxrange-in-descriptor    FAIL   header pxrange 5 != descriptor distanceRange 4
...
6/7 contract gates passed
FAILED: sepia-pxrange-in-descriptor
```

(`...` = lines that stayed PASS.)

**3. `sepia-metrics-sorted` — glyph rows sorted by glyph name instead of
codepoint** (`rows.sort(key=lambda row: row["glyph"])`):

```
sepia-metrics-sorted           FAIL   U+0026 appears after U+0061
...
sepia-header-compiles-c11      FAIL   C consumer rejected the table (exit 5)
...
6/7 contract gates passed
FAILED: sepia-metrics-sorted
```

The supplementary C-consumer gate agrees because it re-checks sortedness in C —
that redundancy is deliberate.

**4. An artefact mutation, through the harness** — two adjacent glyph rows
swapped in a copy of `out/book` (`--gates-only`): `sepia-metrics-sorted FAIL
U+0042 appears after U+0043`. Note that `sepia-reproducible` also goes red
there, correctly: a directory that no longer matches a fresh bake is exactly
what that gate claims about.

**5. The remaining gates, each on its own copy of the artefact** (single gate
invoked, to keep the output about one claim):

| mutation | gate output |
|---|---|
| swap two adjacent `sepia_kern_t` rows | `sepia-kern-sorted FAIL   pair key (0020,0022) follows (0020,0027)` |
| `units_per_em` 1000 → 0 | `sepia-em-sane FAIL   units_per_em is 0` |
| `U+0041` `atlas_index` 33 → 0 | `sepia-atlas-covers-glyphs FAIL   U+0041 points at descriptor slot 0, which is U+0020` |
| `manifest.json` `licence.attribution` → `""` | `sepia-licence-recorded FAIL   manifest.json has no licence.attribution` |

## Licence handling

PP Neue Montreal is commercial (Pangram Pangram Foundry). The compiler does not
pretend otherwise:

* `--licence-id` and `--attribution` are **required**; a bake without them is
  refused, so no artefact can exist with an unrecorded licence.
* `subset.*` is emitted **only** with `--licence-embedded`, the caller's
  acknowledgement that the licence permits embedding in a firmware image. The
  default bake writes metrics + atlas + manifest and no font bytes.
* The manifest records `licence.id`, `licence.attribution`,
  `licence.embedded_grant_acknowledged` and `licence.subset_emitted`.
* `sepia-licence-recorded` fails if the id or attribution is missing from either
  the manifest or the header, or if a subset exists without the acknowledgement.
* The subset keeps the face's name records (`--name-IDs=* --name-languages=*`) —
  copyright, licence and licence-URL text survive subsetting, which is the part
  of a redistribution obligation that a subsetter can silently drop.

**The licence question is not settled by this tool.** It records what the caller
asserts and refuses to emit redistributable bytes without an explicit
assertion; the assertion itself is an owner decision.

## What FONT_ARTEFACT.md got wrong, ambiguous, or impossible

1. **§2.2's metrics example contradicts its own `yOrigin: "top"`.**
   `{"emSize":1,"lineHeight":1.2,"ascender":0.75,"descender":-0.25}` is y-up,
   but the same object says `yOrigin: "top"` and its own `planeBounds` example
   (`left/bottom/right/top` on a top-left origin) is y-down. Taken literally the
   descriptor would need the ascender flipped relative to the bounds. **Chosen:**
   keep msdf-atlas-gen's self-consistent y-down numbers (`ascender: -0.958` for
   this face) and treat `yOrigin` as the authority for every y in the file. The
   contract should either say "all values share `yOrigin`'s orientation" or the
   example should read `ascender: -0.75, descender: 0.25`.
2. **§2.2's `atlasBounds` example has `top` > `bottom`,** i.e. y-up ordering,
   while `yOrigin` says top. msdf-atlas-gen with `-yorigin top` emits
   `top < bottom`. Rect ordering in a JSON object is not something a consumer
   should be guessing about; say `min/max` or state the orientation once.
3. **§2.3 says `subset.ttf` for a face that is not a TrueType face.** The input
   section (§1) explicitly allows OTF/CFF, and every PP Neue Montreal cut is CFF
   — a CFF file named `.ttf` is a lie to every downstream parser. Delivered as
   `subset.otf` (flavour-derived extension); §2.3 should say `subset.<ext>` and
   name the flavour in the manifest.
4. **§2.3 says "kern table retained",** but this face has no `kern` table — its
   kerning is GPOS-only. Read literally, the requirement is unsatisfiable and
   FreeType's `FT_Get_Kerning` returns 0 for `A`,`V` on both source and subset.
   Delivered as "kerning retained": 2,691 GPOS pairs before and after, and the
   manifest records the source. The contract should say "kerning retained,
   from whichever table the face uses".
5. **§2.1 gives `sepia_glyph_t.bear_y_fu` as "top bearing (y down)" without
   saying what it is measured from.** Chosen: ink `yMax` relative to the
   baseline, so it is negative above the baseline; documented in the header
   banner. It also does not say whether `bear_x_fu` is `hmtx`'s `lsb` (the
   font's own field) or the outline's `xMin` (the geometry). They differ on
   some glyphs; chosen: the outline, consistently.
6. **§2.1 does not define `atlas_index`'s namespace.** Chosen: an index into
   `atlas.json`'s `glyphs` array, sorted by `unicode`; a no-ink glyph keeps a
   slot and gets `w_px = h_px = 0`.
7. **§2.1 does not say what `flags` bit 0 means for a glyph that has a
   descriptor slot but no cell** (space). Consistent reading: `has ink` is false,
   cell is 0×0, `atlas_index` still valid. §5's coverage gate then holds for
   every glyph.
8. **§2.1 does not say whether the header declares or defines its tables.** A
   header with definitions duplicates flash per translation unit; a header with
   only declarations needs a `.c`. Delivered as one header with `extern`
   declarations and definitions behind `SEPIA_METRICS_IMPLEMENT` (the `stb`
   shape) — §2.1 should pick one.
9. **§2.2 does not say where `generator` lives**, only that §4 requires it "in
   the descriptor". Placed at the top level of `atlas.json` as a string.
10. **§5's `sepia-atlas-covers-glyphs` cannot fail for a missing codepoint** —
    it only catches a dangling `atlas_index`. A codepoint the atlas never
    covered is instead caught by the compiler refusing and by `sepia-metrics-sorted`
    vs the request. §5 should add "the header's codepoint set equals the
    requested set" as its own claim; `--codepoints` currently has no gate that
    compares the emitted set to the request.
11. **§4 says "the atlas bin-packing is msdf-atlas-gen's",** but the packer's
    output also depends on its **thread count** and the edge-colouring **seed**,
    which are not recorded anywhere. Both are pinned here (`-threads 1 -seed 0`)
    and both belong in the descriptor next to `generator`.
12. **§3's conversion `px_q16 = fu * (em_px << 16) / units_per_em`** overflows
    `int32` at ordinary sizes: this face's em dash is `adv_fu = 1081`, and
    `1081 * 32 * 65536 = 2.27e9` already exceeds `INT32_MAX` (2.15e9).
    `fu` up to 16384 × `em_px` 64 × 65536 is 2^36. The contract should say the
    intermediate is 64-bit (or `int32_t` only where the product is bounded).
