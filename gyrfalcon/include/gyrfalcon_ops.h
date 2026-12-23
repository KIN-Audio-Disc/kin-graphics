/* gyrfalcon_ops.h — the KDP v8 op stream: write it here, execute it there.
 *
 * ops-out. A producer (the sketch guest, an app, a test) does not rasterise:
 * it appends drawing OPS to a byte arena with the emit functions below. A
 * consumer (the panel host, the browser mirror, a desktop viewer) hands those
 * same bytes to `gfx_exec_frame`, which decodes them and drives the ordinary
 * gyrfalcon colour API. The pixels are therefore produced by ONE rasteriser in
 * native integer C, and the op stream is simultaneously the mirror transport —
 * "KDP for free", because KDP v2 *is* this op stream plus a transport header.
 *
 * Why this exists (supersedes the 2026-10-21 note in README.md that deleted the
 * old codec): that codec serialised a model the renderer did not have — 15 of
 * its 16 declared engine symbols never existed, and nothing checked. The
 * difference here is mechanical, not rhetorical:
 *
 *   - every op's bytes are generated from ops/ops.json (tools/genops), so the
 *     emitter cannot drift from the wire, and tools/genops/genops.py --check
 *     regenerates and compares;
 *   - every op that names an `engine` symbol must resolve to a declaration in
 *     a public header, and the generator fails otherwise (the check that would
 *     have caught the phantom gfx_prim_* names);
 *   - every opcode is CLASSIFIED in this file's executor — supported or
 *     explicitly unsupported with a reason — and the `ops-stream` gate proves
 *     the classification covers the table exactly, in both directions.
 *
 * Wire summary (authority: ops/ops.json "wire", rendered to ops/generated/ops_wire.h):
 *
 *   frame := header(6) op* END_FRAME(u16 crc16)
 *   header := u8 version, u8 frame_seq, u8 chunk_index, u8 chunk_count,
 *             u8 flags, u8 reserved
 *   op     := u8 opcode, payload fields in table order, blob when declared
 *
 * THE STATE CHANNEL (wire v4, additive; wire v5 re-numbers one row): two
 * `kind: "state"` extension ops carry a TLV RECORD instead of fixed fields —
 * state_core (GFX_OP_STATE_CORE, emitted by the core) and state_host
 * (GFX_OP_STATE_HOST, emitted by the shell). The payload is
 * repeated `id u8, width u8, value[width]`, its extent is the extension
 * walk's u8 length byte, and there is NO global version byte: a reader skips
 * an id it does not know by that id's width. The field tables, the ids and the
 * encode/decode walk are generated into ops/generated/ops_wire.h
 * (gfx_record_begin_<op>, gfx_record_put_*, gfx_record_open/next/span), so no
 * consumer types an id and none can disagree with ops/ops.json about a width.
 *
 * Bit 0 of `flags` selects the extension walk: core opcodes 0x00-0xBF are
 * always fixed-walk; a flagged 0xC0+ opcode carries a generated u8 payload
 * length after its opcode. Known extension lengths are checked against the
 * table; unknown extensions are skipped and named. A flag-clear frame remains
 * CLOSED — an unknown core opcode cannot be skipped, because its length is not
 * self-describing. Other flag bits and a nonzero reserved byte are refused.
 *
 * All multi-byte fields are little-endian and are written/read byte by byte
 * (gfxi_put_* / gfxi_get_*), never by casting a struct at the buffer: the wire
 * is host-endianness and alignment independent, which is what lets the same
 * bytes be produced by a Cortex-M55 guest and consumed by a browser.
 *
 * WIRE v7 RESERVES 33 retired rows (v5, v6 and rect_v6 at 0x0D); their names, replacement
 * ops and numbers come from wire.retired in ops/ops.json through the generated
 * GFX_RETIRED_OPS rows. A v5 executor refuses them in BOTH dialect walks with
 * GFX_EXEC_RETIRED_OPCODE and the reason GFX_EXEC_RETIRED_REASON, never as an
 * unknown-extension skip and never as a fresh opcode. `state_core` moved from
 * sprite's retired number to GFX_OP_STATE_CORE; a v4 frame is refused by its
 * header version before any op is read.
 *
 * The CRC is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no
 * final xor) over the payload bytes — everything after the 6-byte header up to
 * and excluding the END_FRAME opcode. Known-answer 0x29B1 for "123456789".
 *
 * THE DIALECT FLAG IS INSIDE THE CRC. The flag picks the walk, and the two
 * walks disagree about where every extension field starts, so a flag outside
 * the CRC lets one flipped header bit re-parse a frame that already passed its
 * CRC into a different picture — same bytes, same CRC, different geometry. A
 * flagged frame's CRC therefore covers the 6-byte header as well
 * (GFX_CRC_OFFSET); a flag-clear frame keeps the payload-only range, which is
 * why no frame ever produced changes a byte.
 *
 * The flag-clear wire is CLOSED for decoders; the flagged extension walk is
 * self-describing for 0xC0+ ops. Adding a core op is a decoder-visible change,
 * paid at pin time (the guest module and its host are pinned to each other by
 * sha256), never discovered at run time as a desynchronised frame.
 *
 * Freestanding, integer-only, allocation-free, no clock: a frame is a pure
 * function of the ops appended to it (AGENTS.md §2).
 *
 * Validation order is part of the contract. `gfx_exec_frame` walks the op list
 * once to compute payload sizes and touch no pixel, verifies the CRC, and only
 * then draws. A truncated or corrupt frame therefore cannot paint a partial
 * scene — the canvas is byte-identical before and after a rejected frame.
 */
#ifndef GYRFALCON_OPS_H
#define GYRFALCON_OPS_H

#include <stddef.h>
#include <stdint.h>

#include "gfx_backend.h"
#include "gyrfalcon_color.h"
#include "gyrfalcon_res.h"
#include "ops_wire.h"

/* ---- Writer status codes -------------------------------------------------
 *
 * `gfx_emit_*` returns one of these. The invariant that matters: a failed emit
 * changes NOTHING. The writer's length is only moved by `gfx_op_reserve` on
 * success, so a frame can never end with half an op in it — the same "drop it
 * whole, never truncate" rule the KDP transport applies to a frame that
 * overflows its arena, applied one level down.
 */
enum {
  GFX_OP_OK = 0,      /* the op was appended */
  GFX_OP_FULL,        /* arena cannot hold it; nothing was written */
  GFX_OP_BAD_ARG,     /* a NULL blob with a nonzero length, or a NULL writer */
  GFX_OP_NOT_OPEN     /* BEGIN/END called out of order */
};

/* The frame arena. Caller-owned bytes; the writer owns no memory and never
 * allocates. One writer = one frame; `gfx_op_begin` starts a frame and
 * `gfx_op_end` closes it with END_FRAME + CRC. */
typedef struct {
  uint8_t *buf;      /* caller-owned arena, >= cap bytes */
  size_t cap;        /* arena capacity in bytes */
  size_t len;        /* bytes committed so far, including the header */
  uint8_t frame_seq; /* echoed into the header */
  int open;          /* 1 between begin and end */
  int ops;           /* content ops appended (END_FRAME is framing, not content) */
  int dropped;       /* emits rejected because the arena was full */
} gfx_op_writer;

/* Start a frame: writes the 6-byte header (version, frame_seq, chunk 0 of 1,
 * flags 0, reserved 0) and sets `len` to the header length. Returns
 * GFX_OP_BAD_ARG for a NULL buffer/writer or a `cap` smaller than the smallest
 * legal frame (header + END_FRAME + CRC = 9 bytes). */
int gfx_op_begin(gfx_op_writer *writer, uint8_t *buf, size_t cap,
                 uint8_t frame_seq);

/* Close a frame: appends END_FRAME plus the CRC-16/CCITT-FALSE of everything
 * between the header and that opcode. Returns GFX_OP_FULL when fewer than 3
 * bytes remain (the frame is then still open and still valid — the caller may
 * drop ops and retry, or abandon the frame). */
int gfx_op_end(gfx_op_writer *writer);

/* The header carries transport chunk fields, and NO decoder reassembles them:
 * a frame is one complete picture or it is refused. `gfx_op_set_chunk`
 * therefore accepts only the default chunk 0 of 1 and returns GFX_OP_BAD_ARG
 * for anything else, and the executor refuses a frame whose header declares a
 * split (GFX_EXEC_CHUNKED_UNSUPPORTED). Drawing whatever arrived is how a
 * fragment becomes a truncated scene that still looks like a frame. */
int gfx_op_set_chunk(gfx_op_writer *writer, uint8_t chunk_index,
                     uint8_t chunk_count);

/* Bytes committed so far (header + ops + END_FRAME once closed). */
size_t gfx_op_frame_len(const gfx_op_writer *writer);

/* Reserve one op payload of `payload` bytes and return the slot of the OPCODE
 * byte (the caller writes slot[0] = opcode, then slot[1..payload]). The length
 * is committed in this call, so the emitters — which fill the payload before
 * returning — never expose a half-written op. Returns NULL and bumps `dropped`
 * when the arena is short or the writer is not open.
 *
 * This is the only public way to append an op the table does not cover. A
 * consumer that does so takes on the closed-wire problem above: the executor
 * must know the opcode's payload length. */
uint8_t *gfx_op_reserve(gfx_op_writer *writer, size_t payload);

/* ---- Byte-wise little-endian field IO -----------------------------------
 *
 * Exposed under the `gfxi_` prefix because the generated emitters and the
 * executor must agree on the encoding exactly, and a shared implementation is
 * the only way to guarantee it. They are NEW public API, not a re-export: this
 * is the only header that declares them, and the `gfxi_` spelling follows the
 * convention gyrfalcon.h uses for its two internal seams (`gfxi_clip_test`,
 * `gfxi_dirty_stats`). Write: store `v` little-endian at `dst`. Read: load from
 * `src`. Neither depends on host byte order, alignment or struct padding.
 */
void gfxi_put_u8(uint8_t *dst, uint8_t v);
void gfxi_put_u16(uint8_t *dst, uint16_t v);
void gfxi_put_i16(uint8_t *dst, int16_t v);
void gfxi_put_u32(uint8_t *dst, uint32_t v);
void gfxi_put_i32(uint8_t *dst, int32_t v);
uint8_t gfxi_get_u8(const uint8_t *src);
uint16_t gfxi_get_u16(const uint8_t *src);
int16_t gfxi_get_i16(const uint8_t *src);
uint32_t gfxi_get_u32(const uint8_t *src);
int32_t gfxi_get_i32(const uint8_t *src);

/* ---- Frame-level primitives -------------------------------------------- */

/* CRC-16/CCITT-FALSE (see the header comment). Deterministic, table-free. */
uint16_t gfx_crc16(const uint8_t *bytes, size_t count);

/* Where a frame's CRC starts: 0 for a flagged frame (the header that declares
 * the dialect is authenticated), GFX_WIRE_HEADER_BYTES for a flag-clear one
 * (the historical range, so existing frames and captures stay valid). The
 * writer and the executor both call this, so they cannot disagree. */
#define GFX_CRC_OFFSET(flags)                                            \
  (((flags) & GFX_KDP_EXT_FLAG) != 0U ? 0U : (size_t)GFX_WIRE_HEADER_BYTES)

/* Wire colour is a little-endian RGB565 word — the packing the mirror format
 * has always used (see lk_color_pack_t in gyrfalcon_color.h: "RGB565 ... The
 * KDP wire / mirror format"). These two convert it to and from the engine's
 * lk_rgba with exact integer scaling: 5-bit -> 8-bit is (v * 255 + 15) / 31 and
 * 6-bit -> 8-bit is (v * 255 + 31) / 63, so both ends are 0 and 255 and every
 * intermediate level is monotone. `gfx_rgb565_from_rgba` truncates the low
 * bits (v >> 3 / v >> 2), which is what a 565 source format does.
 *
 * THAT TRUNCATION IS WHY THE PEN HAS AN 8-BIT COLOUR OP: `pen_rgb888` (opcode
 * 83) carries three u8 channels instead, because an 8-bit ink need not be an
 * RGB565 expansion (80,140,255 becomes 82,142,255 through the pair above) and
 * the pen's colour reaches the panel unchanged only as bytes. Every op whose
 * payload is frozen — clear, fill_rect, round_rect, circle, line, text,
 * triangle, cd_disc, fill, stroke and the gradient stops — keeps the 565 word
 * it has always carried. */
lk_rgba gfx_rgb565_to_rgba(uint16_t v565);
uint16_t gfx_rgb565_from_rgba(lk_rgba c);

/* ---- The payload layout the decoder works from -------------------------- */

/* One row of the generated layout table (ops/generated/ops_layout.inc).
 *   blob == GFX_BLOB_NONE   payload is exactly `fixed` bytes
 *   blob == GFX_BLOB_LEN8   payload is fixed + u8 at len_off, times unit
 *   blob == GFX_BLOB_LEN16  payload is fixed + u16 at len_off, times unit
 *   blob == GFX_BLOB_CONST  payload is fixed + unit
 * `unit` is the blob element size (1 for byte strings, 3 for gradient stops,
 * 36 for the transform matrix). */
typedef struct {
  uint8_t opcode;
  uint8_t blob;
  uint16_t fixed;
  uint16_t unit;
  uint8_t len_off;
  const char *name;
} gfx_op_layout;

/* Table access. The opcode space is sparse (0x00-0x08, 0x40-0x44, 0x80-0x84,
 * 0xC0-0xC1), so a linear scan of ~25 rows beats a 256-entry mostly-empty
 * table; both would have to be regenerated anyway. `find` returns NULL for an
 * opcode the table does not define — which is the closed-wire case. */
size_t gfx_op_layout_count(void);
const gfx_op_layout *gfx_op_layout_at(size_t index);
const gfx_op_layout *gfx_op_layout_find(uint8_t opcode);

/* Payload bytes for one op, given the bytes that follow its opcode and how
 * many are available. Returns SIZE_MAX when the payload is truncated — the
 * caller must treat that as a malformed frame, never as "skip and continue". */
size_t gfx_op_payload_size(const gfx_op_layout *layout, const uint8_t *payload,
                           size_t available);

/* ---- Executor ----------------------------------------------------------- */

typedef enum {
  GFX_EXEC_OK = 0,
  GFX_EXEC_TOO_SHORT,   /* fewer bytes than header + END_FRAME + CRC */
  GFX_EXEC_BAD_VERSION, /* header version is not GFX_WIRE_VERSION */
  GFX_EXEC_MALFORMED,   /* unknown opcode, truncated payload, trailing bytes */
  GFX_EXEC_BAD_CRC,     /* END_FRAME's CRC does not cover the payload */
  GFX_EXEC_BAD_FLAGS,   /* flag bits outside bit 0, or reserved byte not zero */
  GFX_EXEC_CHUNKED_UNSUPPORTED, /* the frame declares a split nothing reassembles */
  GFX_EXEC_RETIRED_OPCODE, /* a reserved v3/v4 id, refused in both walks */
  GFX_EXEC_BAD_BACKEND /* no backend, or a backend with no draw_op: refused */
} gfx_exec_status;

/* The whole-frame refusal reason KDP uses for every retired id. Exposed so a
 * consumer can compare a log or a result to the same string both engines emit. */
#define GFX_EXEC_RETIRED_REASON "KDP_RETIRED_OPCODE"

/* What happened. `status` is the first failure or OK; `opcode`/`offset` locate
 * it (for a truncated stream `opcode` is the op that ran out, `offset` its
 * byte offset in the frame). Skips are NOT failures: a frame may carry ops
 * this build cannot draw, and the honest response is to draw everything it can
 * and report what it could not.
 *
 *   ops_seen     ops walked in the payload (content ops, END_FRAME excluded)
 *   ops_drawn    ops that reached the canvas
 *   ops_skipped  ops the executor recognises and cannot draw (see reason)
 *   clip_unwound clip levels the frame pushed and never popped. Clip is
 *                frame-scoped: whatever the frame leaves open, the executor
 *                unwinds at END_FRAME, so the canvas' clip depth after a frame
 *                is exactly the depth it had before it. A producer that relies
 *                on a clip surviving into the next frame is therefore wrong —
 *                and this counter is how it finds out.
 *   state_unwound state scopes the frame pushed and never popped, unwound at
 *                END_FRAME the same way (counted per scope). A frame leaves
 *                the canvas with the pen, blend mode and clip it started with
 *                once these are restored.
 *   state_refused pushes REFUSED because GFX_STATE_MAX scopes were already
 *                open. A refused push writes nothing and moves no pixel; it is
 *                also a counted, named skip in `ops_skipped`, and the frame
 *                keeps running. Silent truncation onto the innermost scope is
 *                not an option on a fixed-memory device: the pop that follows
 *                would restore state its push never saved.
 *   state_underflow pops REFUSED because no scope was open above the frame
 *                base. Also a counted, named skip. A frame can never unbalance
 *                state it did not open.
 *   first_skipped_opcode / first_skipped_reason  the first such op. 0 is the
 *                "none" sentinel and cannot collide with a real skip:
 *                opcode 0 is END_FRAME, which is framing and is never skipped.
 *
 * `stats` is the canvas' cumulative cost record after the frame, or ZERO when
 * the frame was rejected — a rejected frame draws nothing, so reporting the
 * canvas' untouched counters would read as "this frame cost that". For
 * GFX_EXEC_BAD_VERSION, `opcode` carries the version byte that was found (there
 * is no opcode to report: the header was refused before any op was read), and
 * `offset` is 0 — the header's own byte. For GFX_EXEC_RETIRED_OPCODE, `opcode`
 * and `offset` locate the reserved id; its NAME, replacement and reason are
 * read with gfx_op_retired_name / gfx_op_retired_replacement /
 * gfx_op_unsupported_reason rather than guessed from the number. */
typedef struct {
  gfx_exec_status status;
  uint8_t opcode;
  size_t offset;
  int ops_seen;
  int ops_drawn;
  int ops_skipped;
  int clip_unwound;
  int state_unwound;
  int state_refused;
  int state_underflow;
  uint8_t first_skipped_opcode;
  const char *first_skipped_reason;
  gfx_stats stats;
} gfx_exec_result;

/* 1 when this build can draw `opcode`, 0 when it is recognised-but-unsupported
 * or not in the table at all. This is the STATIC classification; an op can
 * still be skipped at run time for a payload reason (a line width above 1, a
 * font face the engine does not have), which the result reports.
 *
 * A guest should treat 0 as "do not emit this": the host will skip it, and the
 * frame will cost bytes to carry an op that draws nothing. */
int gfx_op_supported(uint8_t opcode);

/* Why an opcode is not drawn, for logs and for the gate that pins the
 * classification. NULL for a supported opcode; never NULL for a skipped one.
 * For the seven retired ids it is exactly GFX_EXEC_RETIRED_REASON, KDP's own
 * reason string; for an opcode outside the table it names the v8 table. */
const char *gfx_op_unsupported_reason(uint8_t opcode);

/* The generated retired catalogue (ops.json wire.retired). The first returns
 * NULL for an opcode that is not a retired id; the second returns NULL when
 * the retired row has no replacement. Neither is a table lookup a caller has
 * to repeat: both read the same GFX_RETIRED_OPS rows the refusal does. */
const char *gfx_op_retired_name(uint8_t opcode);
const char *gfx_op_retired_replacement(uint8_t opcode);

/* Enumerate the classification itself. The `ops-stream` gate compares this list
 * against `gfx_op_layout_*` in BOTH directions, so an op added to the table
 * without a classification row is a red gate rather than an op the executor
 * mislabels as "not in the table". `gfx_op_class_opcode` returns 0xFF for an
 * out-of-range index (0xFF is the wasm-only log_i32 sentinel). */
size_t gfx_op_class_count(void);
uint8_t gfx_op_class_opcode(size_t index);

/* Decode and draw one complete frame into `canvas`. Validates first (sizes,
 * then CRC), draws second, so a rejected frame touches no pixel. A NULL
 * canvas is legal for validation-only use: ops are walked and counted, nothing
 * is drawn.
 *
 * Canvas state is restored: a frame may push clips and state scopes, and any
 * still open at END_FRAME are unwound, so a frame cannot leave the canvas more
 * clipped than it found it, nor leave a scope the next frame has to pay for
 * (GFX_STATE_MAX is 8). What it leaves behind is counted, not hidden:
 * `clip_unwound`, `state_unwound`, `state_refused`, `state_underflow`. */
gfx_exec_result gfx_exec_frame(lk_ccanvas *canvas, const uint8_t *frame,
                               size_t len);

/* The same frame, executed against a CALLER-OWNED resource store
 * (include/gyrfalcon_res.h) instead of none. `res` may be NULL, which is
 * exactly gfx_exec_frame.
 *
 * Why this is a second entry point rather than a field in lk_ccanvas: leafOS
 * embeds lk_ccanvas by VALUE in lk_core and gates lk_core's exact size, and the
 * store is 33 KiB — a cost every core would pay for a capability only a
 * producer of images and streamed faces uses. A host that streams resources
 * declares one `gfx_res_store` (static, or in the arena it already owns), calls
 * gfx_res_init once, and passes it to every frame: the store is STATE that
 * outlives a frame, because KDP §4 streams a resource across several of them.
 *
 * With `res` non-NULL the four streaming ops (0x80..0x83), font_face (0x84),
 * `blit` and `text` all become reachable: `blit` draws the highest COMMITTED
 * LOD of a resource and draws NOTHING when there is none (a counted, named
 * skip — never a placeholder and never a blanked frame, docs/KDP.md §4 rule 3),
 * and `text` resolves a committed glyph atlas through the face's fallback chain
 * before falling back to the built-in 6x8 face (docs/KDP.md §5). */
gfx_exec_result gfx_exec_frame_res(lk_ccanvas *canvas, gfx_res_store *res,
                                   const uint8_t *frame, size_t len);

/* The same execution with an EXPLICIT backend (include/gfx_backend.h).
 * Validation, decoding and frame bookkeeping are unchanged; only the per-op
 * pixel call goes through `backend->draw_op`. A NULL backend, or one without
 * a draw_op, is refused by name — never silently defaulted. A GPU backend
 * must delegate every non-admitted op to gfx_backend_reference_draw_op.
 * gfx_exec_frame and gfx_exec_frame_res are the software-reference entries. */
gfx_exec_result gfx_exec_frame_backend(lk_ccanvas *canvas, gfx_res_store *res,
                                       const uint8_t *frame, size_t len,
                                       const gfx_backend_t *backend);

#endif /* GYRFALCON_OPS_H */

/* The per-op emit functions, generated from ops/ops.json:
 *   int gfx_emit_fill_rect(gfx_op_writer *, int16_t x, int16_t y,
 *                          uint16_t w, uint16_t h, uint16_t colour);
 * Included last because they need `gfx_op_writer` above; the generated header
 * includes this one back, and the guard makes that a no-op. */
#include "ops_emit.h"
