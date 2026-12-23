# The KDP ↔ gyrfalcon backend seam, and the backend instruction set

Owner decision 2026-12-16, option A: **keep KDP as the byte authority, keep the
generated mirror, and put the backend seam inside gyrfalcon.** No consumer
cascade, no merge of the two engines, no second grammar.

## 1. The three layers

| Layer | File(s) | Owns | Does NOT own |
|---|---|---|---|
| Grammar / bytes | `kdp/ops/ops.json` | opcodes, payload layouts, domain, retired ids, wire version (8), emit bodies | pixels, backend names, candidate symbols |
| Compiled mirror | `gyrfalcon/ops/**` | byte-identical generated copy of the table (`ops.json` + `generated/*`) | hand edits, a second authority |
| Decoder / dispatch policy | `gyrfalcon/src/ops_exec.c` | two-walk validation, CRC, payload length, transform refusals, named skips, clip/state epilogue, frame statistics | a second op table, backend-specific pixel rules |
| Backend instruction set | `gyrfalcon/include/gfx_backend.h` | one per-op `draw_op` contract, opaque executor state, reference delegation | opcode numbers, payload fields, candidate mappings |
| Reference rasteriser | `gyrfalcon/src/c*.c`, `gyrfalcon/src/res_store.c` | the one software C pixel implementation (`c_*` verbs) | wire validation |
| Candidate map | `FIRMWARE/branchOS/config/nema_op_map.json` and `FIRMWARE/branchOS/docs/GPU_ENGINE.md` | nemaGFX symbol candidates, `golden-required` fidelity, reasons for engine/no-equivalent | admission, byte-exactness claims |

KDP produces **bytes, not pixels**: a frame is a transportable record of what a
device executed. `ops_exec.c` validates once (layout + CRC, no pixel touched)
and decodes once, then calls `backend->draw_op` once per active op with the
already-validated payload. One grammar → one decoder → one reference rasteriser
→ N backends, each of which may take only the ops it has been admitted to and
MUST delegate every other op to `gfx_backend_reference_draw_op`. This is the
wire-as-interface rule in `FIRMWARE/leafOS/docs/ADR/0001-the-wire-is-the-interface.md`
and the one guest/backend seam in `KIN-AGENTS/docs/ADR/0008-guest-backend-seam.md`.

## 2. The seam contract

`gfx_backend_t` (`gyrfalcon/include/gfx_backend.h`) has a diagnostic `name`, a
`kind` (`GFX_BACKEND_REFERENCE` or `GFX_BACKEND_GPU`), and one function:

```c
int (*draw_op)(gfx_backend_exec_t *state, uint8_t opcode,
               const uint8_t *payload, size_t payload_size,
               const char **why); /* 1 drawn / 0 skipped, with a named reason */
```

`gfx_backend_exec_t` is opaque: a backend receives no canvas, clip stack, or
state fields, only the decoded op. `gfx_exec_frame` and `gfx_exec_frame_res`
are the unchanged software-reference entries (`gfx_backend_software()`).
`gfx_exec_frame_backend` takes an explicit backend; `NULL` or a missing
`draw_op` is refused by name with `GFX_EXEC_BAD_BACKEND`, never silently
defaulted. A GPU backend that invents its own pixel rule for an unadmitted op
would be a second rasteriser, which ADR 0001 forbids.

`gyrfalcon/tests/test_backend.c` (CTest `backend-seam`, built by
`gyrfalcon/CMakeLists.txt`) gates the contract: a counting delegating backend
proves one call per drawn op and byte-identical work buffer against the default
entry; a declining backend proves the decoder did not bypass the seam; the
default entry points prove no implicit substitute; and NULL / no-`draw_op`
prove named refusal.

## 3. The mirror decision

**Keep `--check --mirror`.** `kdp/tools/genops/genops.py --check --mirror
gyrfalcon` regenerates `ops.json` and ten generated artefacts in memory and
compares bytes against both `kdp/ops/**` and `gyrfalcon/ops/**`, including a
stale-file check. `gyrfalcon/tools/genops/genops.py` only forwards to it.

The duplicate to remove is the *second copy to maintain*, not the generated
view. `gyrfalcon/ops/` is a compiled, byte-checked mirror — one authority
(`kdp/ops/ops.json`), one generator, one gate. Collapsing the mirror into a
single compiled copy would force every consumer of `gyrfalcon/ops/generated/*`
to reach into KDP's tree, and would break the compile-time layout macros that
`ops_exec.c` uses to avoid hand-written offsets. Keeping the mirror costs zero
hand-maintained duplication and fails the gate on any drift.

What is deliberately **not** collapsed:

- **Not the decoder into a backend.** Two backends decoding the same wire would
  be two implementations of the grammar, with two sets of refusals and two CRC
  passes. ADR 0001 and `docs/OPS_STREAM.md` §3 forbid that.
- **Not KDP into the rasteriser.** The website, branchOS and the read-only
  mirrors consume the wire without any pixels; coupling them to gyrfalcon would
  make the wire a library of one renderer.
- **Not the mirror by hand.** Generated views are re-derived, never edited.

## 4. Admission by differential golden

`FIRMWARE/branchOS/config/nema_op_map.json` is a **candidate map, not an
admission**. Counts: **35 active wire ops = 15 `nema` candidates + 19 `engine`
ops + 1 `no-equivalent` (`cd_disc`)**. All 15 candidates are
`golden-required`; none has `fidelity: exact`; **no op is admitted**.
`FIRMWARE/branchOS/tools/check_nema_mapping.py` refuses `exact` and proves only
that each claimed symbol is declared in its listed vendored NemaGFX header — a
callable name, not equal pixels.

Admission rule (unchanged from `FIRMWARE/branchOS/docs/GPU_ENGINE.md`):

1. A candidate takes an op **only** where a differential device golden proves
   byte-identical output against the software C reference on the same frame,
   same canvas state, same clip/transform/style/shadow/resource state, and same
   named refusals — across the op's full generated domain (extremes, degenerate
   values, dither, alpha, angle, clip and matrix edges).
2. The golden must be captured on **device** by an owner-performed flash and
   capture; `KIN-AGENTS/constraints.json#hardware.flash` keeps the probe with
   the owner. Host equivalence is a necessary sanity check, never an admission.
3. Until admitted, a GPU backend delegates the op through
   `gfx_backend_reference_draw_op`. `engine` ops stay in the executor;
   `no-equivalent` ops have no candidate symbol at all.
4. Admission is per op, not per backend: a `fidelity: exact` entry without its
   differential golden is a pin drift, not a re-pin.

Status today: **`PIXEL GOLDEN PENDING — mapping conformance only`**. No device
pixel golden exists, and this change makes no hardware claim.

## 5. Backend instruction set — all 35 active wire ops

`Software C reference` names the verb or executor path that owns the pixels /
state; `Candidate` names the vendored nemaGFX symbol(s) from
`FIRMWARE/branchOS/config/nema_op_map.json`; `Mode` is `nema` (candidate,
`golden-required`), `engine` (KDP-owned) or `no-equivalent`. Candidate header
names below are relative to the vendored SDK include directory
`FIRMWARE/branchOS/third_party/ThinkSi/NemaGFX_SDK/include/tsi/`. Every `nema`
row is currently **delegated** — admitted = none.

| Opcode | Op | KDP kind | Software C reference / executor path | nemaGFX candidate | Mode · fidelity | What stays in the executor |
|---|---|---|---|---|---|---|
| `0x00` | `end_frame` | control | frame epilogue, CRC-16/CCITT-FALSE close; no pixel | — | engine · n/a | CRC, clip/state unwind, `clip_unwound`, frame stats |
| `0x01` | `clear` | draw | `c_clear` | `nema_clear` (`nema_graphics.h`) | nema · golden-required | clip, RGB565 fill encoding |
| `0x09` | `gradient_linear` | draw | `c_gradient_linear` | `nema_set_gradient` (`nema_graphics.h`) | nema · golden-required | stops, fill-ink paint, zero-axis refusal, matrix |
| `0x0A` | `gradient_radial` | draw | `c_gradient_radial` | `nema_vg_paint_set_grad_linear`, `nema_vg_paint_set_grad_radial` (`nema_vg_paint.h`) | nema · golden-required | stops, squared-radius refusal, fill-ink paint, matrix |
| `0x0C` | `style` | state | `c_pen_set_style_v6` | — | engine · n/a | 18-byte pen/blend/ink state, reserved-bit and cap/join/blend refusals |
| `0x10` | `line` | draw | `c_shape_line` | `nema_draw_line` (`nema_graphics.h`) | nema · golden-required | stroke-bit requirement, 3×3 vertex map, singular-map refusal |
| `0x11` | `triangle` | draw | `c_shape_triangle` | `nema_fill_triangle` (`nema_graphics.h`) | nema · golden-required | vertex map, singular-map refusal, fill paint |
| `0x12` | `cd_disc` | draw | `c_cd_disc` | — | **no-equivalent** | integer Stam grating, radial Fresnel coat, fixed zone fill; no vendored Nema primitive |
| `0x13` | `rect` | draw | `c_shape_rect` | `nema_fill_rect` (`nema_graphics.h`) | nema · golden-required | extent semantics, radius, fill/stroke paint, non-identity matrix refusal |
| `0x40` | `clip` | state | `c_clip_push` | — | engine · n/a | frame-scoped clip rectangle, stack-capacity named refusal |
| `0x41` | `clip_reset` | state | `c_clip_pop` | — | engine · n/a | KDP clip stack; epilogue unwind at `END_FRAME` |
| `0x43` | `transform` | state | `c_xform_set` | — | engine · n/a | 3×3 16.16 affine canvas state, projective refusal, text-only similarity meaning |
| `0x44` | `transform_reset` | state | `c_xform_reset` | — | engine · n/a | identity canvas state |
| `0x45` | `push` | state | `c_state_push` | — | engine · n/a | state scope (pen, blend, clip, transform, shadow), `GFX_STATE_MAX` refusal |
| `0x46` | `pop` | state | `c_state_pop` | — | engine · n/a | exact restore of the last scope, underflow refusal |
| `0x4B` | `ring` | draw | `c_ring` | `nema_draw_circle` (`nema_graphics.h`) | nema · golden-required | stroke paint, pure-translation matrix only, scale/rotation named refusal |
| `0x4C` | `arc` | draw | `c_arc` | `nema_raster_stroked_arc_aa` (`nema_raster.h`) | nema · golden-required | stroke weight/domain, translation-only matrix, named refusal |
| `0x4D` | `ellipse` | draw | `c_shape_ellipse` | `nema_vg_draw_ellipse` (`nema_vg.h`) | nema · golden-required | extent semantics, non-identity matrix refusal |
| `0x4E` | `polygon` | draw | `c_shape_polygon` | `nema_fill_triangle_fan_f` (`nema_provisional.h`) | nema · golden-required | <3 vertex refusal, vertex map, fill paint |
| `0x4F` | `curve` | draw | `c_shape_curve` | `nema_vg_path_set_shape`, `nema_vg_draw_path` (`nema_vg_path.h`, `nema_vg.h`) | nema · golden-required | kind/closed/tolerance domain, vertex map, named refusal reason |
| `0x80` | `res_declare` | resource | `gfx_res_declare` | — | engine · n/a | caller-owned resource store, kind/LOD/fmt/size validation |
| `0x81` | `res_chunk` | resource | `gfx_res_chunk` | — | engine · n/a | offset/contiguity enforcement, bounded allocation-free payload copy |
| `0x82` | `res_commit` | resource | `gfx_res_commit` | — | engine · n/a | CRC-32 commit, highest committed LOD wins |
| `0x83` | `res_evict` | resource | `gfx_res_evict` | — | engine · n/a | resource lifetime |
| `0x84` | `font_face` | resource | `gfx_res_font_face` | — | engine · n/a | font-face metadata, MSDF/atlas/fallback binding |
| `0xC0` | `input_desc` | input (extension) | named unsupported ("input is the host's, and it does not affect pixels") | — | engine · n/a | host hardware description; counted skip, no pixel |
| `0xC1` | `input_state` | input (extension) | named unsupported ("input is the host's, and it does not affect pixels") | — | engine · n/a | host input state; counted skip, no pixel |
| `0xCB` | `state_host` | state (extension) | host TLV state record; no pixel | — | engine · n/a | shell-owned opaque words, honest readback |
| `0xCD` | `state_core` | state (extension) | core TLV state record; no pixel | — | engine · n/a | core-owned state record, honest readback |
| `0xCF` | `motion_state` | state (extension) | core motion/transition TLV record; no pixel | — | engine · n/a | Q16 readback |
| `0xD0` | `text` | draw (extension) | `c_text_msdf` | `nema_print` (`nema_font.h`) | nema · golden-required | 16-byte payload, em/angle/tracking, align/flags, bound MSDF face, pen/shadow/transform |
| `0xD2` | `point` | draw (extension) | `c_shape_point` | `nema_raster_pixel` (`nema_raster.h`) | nema · golden-required | stroke bit and weight > 0, vertex map |
| `0xD3` | `coverage_blit` | draw (extension) | `c_blit_a8` | `nema_bind_src_tex`, `nema_blit` (`nema_graphics.h`) | nema · golden-required | coverage blob length, ink selector, style ink bit, extent matrix refusal |
| `0xD4` | `image` | draw (extension) | `gfx_res_draw_image_scaled`, `gfx_res_draw_image`, `gfx_res_draw_sprite` | `nema_blit_rect_fit`, `nema_blit_rotate_pivot` (`nema_graphics.h`) | nema · golden-required | committed LOD, flags/dither/alpha domain, integer scaled/rotated sampler, extent matrix refusal |
| `0xD5` | `text_shadow` | state (extension) | `c_pen_set_text_shadow` | — | engine · n/a | pinned 12-byte Sepia shadow state; `text` draws carry no shadow field |

The generated catalogue (`kdp/ops/generated/OPS.md`, mirrored to
`gyrfalcon/ops/generated/OPS.md`) also contains `log_i32`: an ABI-only debug
op with no wire opcode, so it is not one of the 35 active wire ops above.
Retired ids in `ops.json` → `wire.retired` are named-refused in both walks
before any payload length is read and never appear in the backend instruction
set. `docs/OPS_STREAM.md` §5 and §5.2 own the live refusal rules; this table
does not restate them.

## 6. Gates and state

```
cd /Volumes/SanDisk/KIN/FIRMWARE/kin-graphics
python3 kdp/tools/genops/genops.py --check --mirror gyrfalcon
cmake --preset host-debug && cmake --build --preset host-debug
ctest --preset host-debug --output-on-failure
```

`genops --check --mirror` proves the compiled mirror is byte-identical to the
table; `backend-seam` proves the one-call per-op seam, delegation, default
reference entries and named NULL refusal; `ops-stream` and `opsweep` keep the
grammar and decoder honest. All 15 nemaGFX candidates remain conformance-only
until an owner flash captures the differential golden; no op is admitted by
this document.
