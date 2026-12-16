# CD effect — parameter contract

**Effect:** CD data-side face, emitted as gyrfalcon's `c_cd_disc`.
**Header:** [`../include/morpho/mg_cd_effect.h`](../include/morpho/mg_cd_effect.h)
**Status:** accepted effect contract. Ported from the consumer's
`docs/effects/cd-effect.json` (leafos), generalised: the tuple values, the
fixed-point formats, the presets and the LOD table are unchanged; the panel
geometry and the `lk_core` binding are the consumer's again, not the library's.

Everything below is the *effect* half. The pixel half — Stam diffraction orders,
Bruton wavelength→RGB, per-order tent envelope, radial-dome Fresnel coat, groove
hash, zone fill — is gyrfalcon's `c_cd_disc` (`gyrfalcon/src/prims_disc.c`) and
is documented once, there. This file does not restate it; a second copy of the
pixel contract would be exactly the drift this split exists to prevent.

## 1. Parameters

| Parameter | Where it lives | Format | Range | Default | Note |
|---|---|---|---|---|---|
| `cx` | `mg_cd_draw(cx)` | int px | any (clipped) | — | face centre x, supplied by the host |
| `cy` | `mg_cd_draw(cy)` | int px | any (clipped) | — | face centre y |
| `r` | `mg_cd_draw(r)` | int px | 8..128, else no-op | — | face radius; a full-aperture data side is the panel's own line (leafos: 119) |
| `phase_bam` | `mg_cd_state.phase_bam` | BAM16, masked to 16 bits at draw | 0..65535 | 0 | grating rotation; advanced per tick by the phase lock |
| `step_bam` | `mg_cd_state.step_bam` | int32 BAM16 | any (signed advance) | 0 | per-tick advance; comes from `mg_cd_lock_step` |
| `light_bam` | `mg_cd_state.light_bam` | BAM16 azimuth, masked | 0..65535 (0 = +x, 16384 = +y, y-down) | 8192 | one key light (see the rig verdict) |
| `gain` | `mg_cd_state.gain` | u8, 128 = 1.0 | 0..255 clamped | 128 | spectral gain, applied post-order-sum with headroom shift |
| `flags` | `mg_cd_state.flags` | u8 bitfield | masked to 8 bits | `0x17` | `order[1:0]`=1..3 (0 decodes 1), `wear[3:2]`=0..3, `groove[4]`, `lod[6:5]`=0..3, bit 7 reserved |
| `seed` | `mg_cd_state.seed` | u8 | masked to 8 bits | 42 | per-disc wear seed (release id mod 97 in practice); same seed = same wear |

`0x17 = order3 | wear1 | groove | LOD0`.

The driver does not clamp `r` (the primitive owns that rule, and morpho passing
it through is tested); it does clamp the four scalar knobs exactly as the table
says, and the contract gate proves the clamped value is the value that reaches
`c_cd_disc`.

## 2. Fixed geometry (pressing geometry, not parameters)

Zone boundaries are fractions of the radius, so they hold at every `r`:

| Zone | Rule |
|---|---|
| hub | `r_px/r < 0.15`  (`rr*400 < r2*9`) |
| mirror | `r_px/r < 0.32` (`rr*625 < r2*64`) |
| data | `r_px/r <= 0.97` (`rr*100 <= r2*94`) |
| lip | remainder |
| groove pitch | 1600 nm |
| groove rings | 360 |
| tangential skew | Q14 2458 (~0.15, fixed magnitude) |
| Fresnel F0 | Q8 10 (= 10/256) |

## 3. Motion presets

`mg_cd_preset(id)` returns the tuple by id — the host never recomputes a step,
because that would be a second implementation of the phase lock.
`mg_cd_preset_apply(&s, m, gain, flags, seed)` arms it: gain/flags/seed are the
caller's (a preset is motion, not look; wear seed and LOD are per-disc
decisions), the key light is `MG_CD_LIGHT_DEFAULT` (8192).

| Id | Name | `rpm` | `eye_hz` | `detune_q16` | `step_bam` | Note |
|---|---|---|---|---|---|---|
| 0 | `MG_CD_HOVER` | 3600 | 60 | 0 | **65536** | k=1 capture: exactly one rev/tick, displayed disc frozen |
| 1 | `MG_CD_DRIFT` | 3600 | 60 | 13107 | **65667** | slow forward creep (+131 BAM16/tick) |
| 2 | `MG_CD_REVERSE` | 3600 | 60 | -26214 | **64487** | backward time-lapse |
| 3 | `MG_CD_SHOWCASE` | 0 | 60 | 0 | 0 | strobe off, face parked: **draw emits nothing at all** (not even a draw call) |

The three non-zero `step_bam` values are published in the shipped pin manifest
and are asserted by `morpho-cd-effect-contract`. They are contract, not
preference.

### Phase lock

```
rev_q16 = rpm * 65536 / (60 * eye_hz)            rpm clamped to MG_CD_RPM_MAX (28800)
k       = (rev_q16 + 32768) >> 16                 nearest whole rev/tick, k >= 1 only
capture iff |rev_q16 - k*65536| * 100 <= 3 * (k*65536)      +/-3%, inclusive
  step  = k*65536 + cubic_detune                    detune clamped to +/-65536 Q16
else
  step  = rev_q16                                   raw advance passes through
```

- **Cubic detune:** `d3 = ((d*d)>>16 * d)>>16`, then `(d3 * 16384) >> 16` scaled
  onto the step. Full deflection is ±0.25 rev/tick (±16384 BAM16): dense steps
  near hover, wild at the ends.
- **Why capture at all:** a disc that only *nearly* matches the eye beats; a disc
  whose step is an exact whole turn is the identity rotation, so HOVER renders
  byte-identical to a parked disc (the hover theorem, asserted).
- **Dead rig:** `rpm <= 0` or `eye_hz <= 0` returns 0 and never captures.
  `mg_cd_preset_apply` turns `rpm <= 0` into the parked state instead of a
  zero-step spin.
- **The +/-3% boundary is inclusive** (`<=`). At k=1 the window is 1966.08 BAM16
  wide and a `diff` is an integer, so exact equality is unreachable: the nearest
  representable accept is 1966 (`rpm` 3708) and the first reject is 1984
  (`rpm` 3709). The gate asserts both and sweeps rpm 3000..4500 against the
  predicate, so the comparison can neither be off by one nor flip `<` for `<=`.

## 4. Pipeline (pointer only)

The ten pixel-path stages and their per-pixel cost model — bbox+clip, radius
walk, zones, dome+Fresnel, tangent/rotate/project, orders, groove, wear grading,
coat, assemble — live with the implementation in gyrfalcon and in that engine's
own documentation. They are not duplicated here; morpho's contribution to a
frame is the §3 matrix and one call.

Budget context (unchanged from the source contract, and the reason LOD 0..2
exist): data-zone full orders is ~170 integer ops/px with 0 divisions, 0 sqrt and
0 FP; the panel floor is 30.3 ms and the 60 Hz tick budget is 16.6 ms
(4 M cycles @ 240 MHz), with a measured `cd_spin` frame at `touched 44469`,
`dirty_lines 240`, `panel_bytes 57360`.

## 5. LOD table

| Level | `flags` | Effect | Use |
|---|---|---|---|
| 0 | `lod=0` | orders as set (≤3), groove on | stills / showcase captures (30 Hz cadence) |
| 1 | `lod=1` | orders ≤2 (~-12% ALU) | default motion |
| 2 | `lod=2` | order 1, groove off (~-30% ALU) | low power / fast spin |
| 3 | `lod=3` | **driver frame-cache**: skip wash + layers + quantise while the CD is frozen and the tick row is static | HOVER (zero per-frame cost) — **OPEN: designed, not implemented** |

**OPEN — LOD 3.** The predicate is designed but nothing implements it. It is a
morpho-side decision (the effect knows whether its phase moved and whether a
preset is a whole-turn capture), which is why it is listed here and *not* claimed
as shipped. It interacts with two host facts that morpho does not own — a
compositor that always redraws the wash, and a mono status row that always
dirties lines — so implementing it requires skipped-frame statistics as pins
before it can be admitted. The driver therefore emits its primitive every tick
while enabled; a host that wants zero-cost hover today must skip the whole draw
itself.

## 6. Determinism and the negative control

- Same `(config, tick count)` → byte-identical work buffer, on any host, twice in
  a row (asserted).
- No float, no heap, no RNG, no clock anywhere in the effect path (asserted by
  the contract suite and by the counting-allocator gate).
- gyrfalcon's `c_cd_perturb_set` (Bruton input +1 nm) remains the pipeline's
  negative control; it is the primitive's hook, not morpho's, and morpho never
  sets it.
- No committed CD hashes: parity (native vs wasm), determinism, the direct-call
  equivalence in the morpho gate, and the negative control are the gates.

## 7. Open items for this effect

- **LOD 3 driver frame-cache** — designed, not implemented (§5). Kept open and
  labelled.
- **Fixed-function port** — the parameter table above *is* the porting contract;
  admission needs a golden fixture proving byte-identical output.
- **Frame-cache statistics** — a skipped-frame counter would have to be a host
  statistic (`lk_frame_stats`-shaped) or an `arachnid` record; morpho owns no
  counters by charter.
