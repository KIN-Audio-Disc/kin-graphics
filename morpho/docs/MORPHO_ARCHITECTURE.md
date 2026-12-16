# Morpho architecture — the effects tier

**Status:** decided (owner direction), 2026-10-25.
**Charter:** an effect that expands to gyrfalcon primitive ops.

This document is the tier's contract. It says what an effect *is*, what it may
own, what it must never own, and what a new effect has to prove before it is
admitted. The CD face driver is member zero; it is described separately in
[`CD_EFFECT.md`](CD_EFFECT.md) because its parameter table is a contract in its
own right.

## 1. Why this tier exists

`docs/OS_MODEL.md` §2 assigns "effects expressed as ops" to a `vfx` tier. That
tier existed with exactly one member — the CD face driver — inside a consumer
(`leafos/src/vfx/cd_effect.c`), which is the wrong home for it on two counts:

1. It is not OS state. It is arithmetic over a renderer's primitives, with
   presets and a phase model that any consumer of gyrfalcon would want.
2. Being local to one consumer made its published contract unreachable from any
   other. The pin manifest that publishes `step_bam` values is a
   `kin-engines`-shaped artefact, not a leafos one.

So the tier is promoted, whole: `vfx` becomes **morpho**, one genus in the
per-engine naming convention (`gyrfalcon`, `noctilio`, `nautilus`, `arachnid`,
`luscinia`, `sepia`). The name is the iridescent butterfly — structural colour,
light from geometry rather than pigment, which is precisely the physics the first
member renders.

The promotion is a **port, not a rewrite**: the per-frame arithmetic moved
verbatim, including the integer chain that committed goldens downstream pin.

## 2. The split: effect vs primitive

An effect and a primitive differ in what a pixel is to them.

| Layer | Unit of work | Owns | Example |
|---|---|---|---|
| **morpho** (effect) | a frame | per-frame state, preset tuples, phase advance, capture arithmetic, *which* primitive and *with what arguments* | `mg_cd_draw`: one `c_cd_disc` |
| **gyrfalcon** (primitive) | a pixel | rasterisation, clipping, aperture, dirty lines, compositing, the fixed-point maths of the look | `c_cd_disc`: Stam orders, Bruton bands, dome Fresnel |
| **consumer** (host) | a frame of a product | panel size, layer order, wash, blends, quantise/flush policy, arena | leafos |

The rule that keeps the split honest:

> **morpho emits; it never plots.** If an effect needs a pixel loop, the pixel
> loop belongs to a new gyrfalcon primitive. If gyrfalcon cannot express the
> look, the answer is a primitive (with its own goldens), not a private loop
> inside a driver.

Corollaries, each of which has already been a defect somewhere:

- **No wire op is invented here.** The op table is gyrfalcon's; an effect that
  needs an opcode change is asking for a wire-version bump in the wrong repo
  layer.
- **No second declaration of a pixel path.** `mg_cd_effect.h` includes
  `gyrfalcon_color.h` and calls `c_cd_disc`. A driver that re-declared it, or
  that recomputed the lock and the pixels, would be the "one contract, several
  implementations" defect the CD ADR names.
- **No panel knowledge.** Not a width, not a height, not a 120,120,119. See §4.

## 3. State model

An effect's state is a **plain struct the caller owns**, passed by pointer:

- no heap, no allocation, no opaque handle — the struct is in the public header
  so a host can place it in its arena, `memcpy` it for a snapshot, or run two of
  them in one process;
- no pointer *inside* the struct — a canvas is a draw argument, so a state can
  be copied or serialised without fixing up references;
- no file-scope mutable state — nothing to reset between tests, nothing that
  makes two states interfere;
- an explicit `mg_<effect>_init` that zeroes it, because "zeroed" must be a
  documented, legal, inert state rather than whatever the arena held.

The state holds only what the *effect* needs between ticks. Nothing the consumer
already knows is copied in: no canvas, no palette, no clip stack, no geometry.

## 4. Geometry is an argument, never state

`c_cd_disc` takes `cx, cy, r`. leafos hardcoded `120, 120, 119` because that is
its panel's full-aperture data side. morpho cannot: gyrfalcon's own gates draw
the face at r = 60, 108 and 128, and any future consumer may want a small face or
a face off-centre. So the driver carries no geometry at all:

```c
void mg_cd_draw(const mg_cd_state *s, lk_ccanvas *cv, int cx, int cy, int r);
```

The alternative — geometry fields in the state — was rejected because it makes a
second, roundabout way to set a value the caller already has in its layout code,
and because it invites a library constant to become load-bearing again. It also
keeps the state free of anything the effect does not need between ticks.

What morpho must *not* do either is re-implement the primitive's own validity
rules. `c_cd_disc` documents "radii below 8 or above 128 no-op"; morpho passes
`r` through untouched and lets that rule live in one place. `MG_CD_R_MIN` /
`MG_CD_R_MAX` exist as documentation for the host, not as a clamp.

## 5. Determinism

The tier sits under `AGENTS.md` §2 (integer math, no heap, no RNG in core paths):

- **The tick index is the only clock.** No `time()`, no `clock()`, no frame-rate
  assumption. `(config, tick count)` uniquely determines a frame.
- **Integer arithmetic only.** BAM16 phase/angle (`LK_TURN = 65536`), u8 gain
  (128 = 1.0), Q16 ratios. No `float`/`double` and no libm — enforced at build
  time by `-ffreestanding -fno-builtin -Werror=float-conversion` and at run time
  by the contract suite rather than by review.
- **Wrapping is defined.** A 16-bit quantity that must wrap is accumulated in an
  unsigned 32-bit field and masked at the boundary that consumes it, so a host
  left running for days cannot hit signed-overflow UB.
- **Bit-exact where it is pinned.** The k-capture chain in `mg_cd_lock_step` is
  a published value (`65536` / `65667` / `64487` for the three motion presets).
  It is ported verbatim and asserted by the suite; refactoring the shifts, the
  order of operations, or adding a clamp that was not there is a contract break,
  not a cleanup.

## 6. Admission rules for a new effect

An effect may be added to morpho when **all** of these hold:

1. **It expands to existing primitives.** Name them. If the list is empty, this
   is a primitive, not an effect — take it to gyrfalcon.
2. **It owns arithmetic, not pixels.** Preset coupling, phase, capture, easing,
   scheduling: yes. A per-pixel loop: no.
3. **It is state-in / pointers-out.** Caller-owned struct, explicit init, no
   heap, no globals, copyable.
4. **It knows no panel and no OS.** No geometry constants, no layer order, no
   font, no theme, no event.
5. **It is deterministic in the tick index** and integer-only (§5).
6. **It ships with a contract gate and an allocation gate.** The contract gate
   measures every documented claim — including, where an effect emits exactly
   one primitive call, a comparison against that primitive called directly with
   the arguments the effect claims to pass. A remembered hash is not evidence
   that a driver adds nothing; a direct-call comparison is.
7. **It has an effect contract document** in `docs/` with its parameter table,
   fixed-point formats, ranges, defaults, preset values and status of every
   designed-but-unimplemented feature.

An effect that fails (1) or (2) is not welcome here no matter how small it is.
The tier's value is that its members are cheap to trust.

## 7. Package and dependency shape

- morpho depends on **gyrfalcon** publicly: its header includes
  `gyrfalcon_color.h`. Resolved either from a sibling checkout
  (`MORPHO_GYRFALCON_DIR`, `add_subdirectory`) or from an installed package
  (`-DMORPHO_GYRFALCON_DIR=`, `find_package`). `docs/PACKAGING.md` has the
  table row.
- Exported target `morpho::morpho`, version from
  `include/morpho/morpho_version.h`, `COMPATIBILITY SameMajorVersion`.
- morpho never depends on a consumer, and never names one. The ported driver
  carried `leafos_core.h` and a `lk_core *`; both are gone — the leafos-side
  adapter is the consumer's to write, and it is four calls (`mg_cd_init`,
  `mg_cd_preset_apply`, `mg_cd_tick`, `mg_cd_draw`).

## 8. Open items the tier owes

- **LOD 3 "driver frame-cache"** (skip wash + layers + quantise when the face is
  frozen and the tick row is static) is designed and **not implemented**. It is
  a morpho-side predicate, so it is recorded as open in
  [`CD_EFFECT.md`](CD_EFFECT.md) §5 rather than quietly claimed as done.
- **A fixed-function port** of the CD face would consume the same parameter
  contract; admission needs a golden fixture proving byte-identical output
  (ADR consequence 5). Not started.
- **A second member.** The tier is demonstrated by one effect and will only be
  proven by a second; the admission rules above exist so that the second is
  cheap to review.
