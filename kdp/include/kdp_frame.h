/* kdp_frame.h — the KDP v5 frame writer, decoder and dialect refusals.
 *
 * KDP v0.0.1 owns the op table (ops/ops.json) and the framing; gyrfalcon owns
 * every pixel verb. This header is protocol only: a decoder calls back with
 * decoded ops, it never rasterises and never imports the renderer.
 *
 * Wire (docs/KDP_V0.0.1_ADR.md):
 *
 *   header := u8 version(5), u8 frame_seq, u8 chunk_index, u8 chunk_count,
 *             u8 flags, u8 reserved(0)          -- 6 bytes, outside the CRC
 *   op     := u8 opcode, payload fields in table order, blob when declared
 *   ext    := u8 opcode(0xC0+), u8 n, payload[n]  -- only when flags bit 0 set
 *   frame  := header op* END_FRAME(u16 crc16)
 *
 * Flags bit 0 clear is the CLOSED fixed walk: payload sizes come from the
 * generated table, and an unknown opcode is MALFORMED. Bit 0 set opens the
 * extension walk for 0xC0+ only: the generated u8 length n must equal the
 * table's payload bytes for a KNOWN extension, and an UNKNOWN extension is
 * skipped and named. Core opcodes are fixed-walk in both dialects, so a
 * flagged frame may mix them with extensions without changing their bytes.
 *
 * CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, no final xor)
 * covers all payload bytes after the header, including generated length
 * bytes, up to but excluding END_FRAME. Known answer for "123456789": 0x29B1.
 *
 * ── THE HEADER IS INSIDE THE CRC WHEN THE DIALECT FLAG IS SET ───────────
 * The flag picks the walk, and the two walks disagree about where every
 * extension field starts. A flag outside the CRC therefore lets one flipped
 * header bit re-parse a frame that already passed its CRC into a different
 * picture: same bytes, same CRC, different geometry. So a flagged frame's CRC
 * covers the 6-byte header too (KDP_CRC_OFFSET). A flag-clear frame keeps the
 * historical payload-only range, which is why no frame ever produced changes
 * a byte. A flag-blind older decoder still refuses every flagged frame by
 * name instead of guessing a walk.
 */
#ifndef KDP_FRAME_H
#define KDP_FRAME_H

#include <stddef.h>
#include <stdint.h>

#include "kdp_version.h"
/* The wire version is DERIVED, never restated: genops emits it from ops.json into
 * ops/generated/ops_wire.h, which is the same table every other artefact comes
 * from. A hand-written copy here is how v3 survived a v4 bump in the first
 * place. */
#include "ops_wire.h"

#define KDP_WIRE_VERSION       GFX_WIRE_VERSION
#define KDP_WIRE_HEADER_BYTES  6U
#define KDP_FRAME_MIN_BYTES    9U /* header + END_FRAME opcode + CRC */

enum {
  KDP_HDR_VERSION = 0,
  KDP_HDR_FRAME_SEQ = 1,
  KDP_HDR_CHUNK_INDEX = 2,
  KDP_HDR_CHUNK_COUNT = 3,
  KDP_HDR_FLAGS = 4,
  KDP_HDR_RESERVED = 5
};

#define KDP_FLAG_EXTENSIONS    0x01U
#define KDP_EXT_MIN_OPCODE     0xC0U

/* End frame is framing, never content: its CRC covers the payload before it.
 * Its payload is the two CRC bytes; the opcode itself is not counted as an
 * emitted op. */
#define KDP_OP_END_FRAME       0x00U

/* Where a frame's CRC starts. The dialect flag decides the walk, so a flagged
 * frame's CRC must cover the header that declares it; a flag-clear frame keeps
 * the payload-only range every frame in the field was written with. Both the
 * writer and the decoder call this, so they cannot disagree. */
#define KDP_CRC_OFFSET(flags)                                            \
  (((flags) & KDP_FLAG_EXTENSIONS) != 0U ? 0U : (size_t)KDP_WIRE_HEADER_BYTES)

typedef enum {
  KDP_FRAME_OK = 0,
  KDP_FRAME_BAD_ARG,
  KDP_FRAME_FULL,
  KDP_FRAME_NOT_OPEN,
  KDP_FRAME_TOO_SHORT,
  KDP_FRAME_BAD_VERSION,
  KDP_FRAME_BAD_FLAGS,
  KDP_FRAME_MALFORMED,
  KDP_FRAME_BAD_CRC,
  KDP_FRAME_EXT_LENGTH_MISMATCH,
  KDP_FRAME_EXT_UNVALIDATABLE,
  KDP_FRAME_EXT_TOO_LONG,
  KDP_FRAME_CHUNKED_UNSUPPORTED,
  KDP_FRAME_RETIRED_OPCODE
} kdp_frame_status;

/* Stable refusal names, for logs and for named-refusal gates. */
const char *kdp_frame_status_name(kdp_frame_status status);

/* The seven retired ids are RESERVED, not unallocated: both the writer and the
 * decoder name them instead of treating them as unknown extension skips or as
 * fresh opcodes. Both tables come from wire.retired in ops/ops.json, through
 * the generated GFX_RETIRED_OPS rows. */
const char *kdp_retired_opcode_name(uint8_t opcode);
const char *kdp_retired_opcode_replacement(uint8_t opcode);

/* CRC-16/CCITT-FALSE. Freestanding, byte-wise, table-free. */
uint16_t kdp_crc16(const uint8_t *bytes, size_t count);

/* ---- Writer ------------------------------------------------------------- */

typedef struct {
  uint8_t *buf;      /* caller-owned arena, >= cap bytes */
  size_t cap;
  size_t len;        /* bytes committed, including the 6-byte header */
  uint8_t frame_seq;
  uint8_t flags;     /* KDP_FLAG_EXTENSIONS or 0 */
  int open;
  int ops;           /* content ops; END_FRAME is not one */
  int dropped;       /* appends refused because the arena was short */
} kdp_frame_writer;

/* Start a frame. `flags` must be 0 or KDP_FLAG_EXTENSIONS; any other bit and
 * a nonzero reserved byte are refused by name. */
kdp_frame_status kdp_frame_begin(kdp_frame_writer *writer, uint8_t *buf,
                                 size_t cap, uint8_t frame_seq, uint8_t flags);

/* The header carries transport chunk fields, but NO decoder reassembles them:
 * a frame is one complete picture or it is refused. A declared split is
 * `KDP_FRAME_CHUNKED_UNSUPPORTED` by name on both sides, because the
 * alternative — drawing whatever arrived — paints a truncated scene and calls
 * it a frame. The default a writer begins with is chunk 0 of 1. */
kdp_frame_status kdp_frame_set_chunk(kdp_frame_writer *writer,
                                     uint8_t chunk_index, uint8_t chunk_count);

/* Append one KNOWN op. A retired id is refused by name: it is reserved, not
 * an unallocated number a producer may claim. `payload` is the table's field
 * bytes (without the
 * opcode and without an extension length). The length byte, when the dialect
 * needs one, comes from the generated layout row in ops/generated/ops_layout.inc;
 * a caller cannot supply it. The payload size is checked against that row, so
 * a field-order drift cannot produce a frame the decoder misreads.
 *
 * A RECORD op (state_core 0xCD, state_host 0xCB) is the one row whose payload
 * size is not a constant: its bytes are a TLV record, its extent is the record
 * itself, and that extent is what the extension length byte carries. Build the
 * bytes with the generated walk (gfx_record_begin_state_core +
 * gfx_record_put_*, gfx_record_len) and pass them here with a flagged writer;
 * the rows are checked by the same walk, so a truncated record is refused here
 * rather than on arrival, and a record in a flag-clear frame is refused because
 * that walk has no length byte to give it an extent. */
kdp_frame_status kdp_frame_append(kdp_frame_writer *writer, uint8_t opcode,
                                  const uint8_t *payload, size_t payload_len);

/* Append an op absent from the table under the extension dialect. This is the
 * only API that takes an explicit wire length: there is no generated length
 * to use for an opcode the table does not declare. Known opcodes AND reserved
 * retired ids are refused here so no caller can bypass the table-derived
 * length or emit a frame the v5 decoder must refuse by name. */
kdp_frame_status kdp_frame_append_unknown_ext(kdp_frame_writer *writer,
                                              uint8_t opcode,
                                              const uint8_t *payload,
                                              size_t payload_len);

/* Append END_FRAME + CRC. On KDP_FRAME_FULL the frame is still open, so the
 * caller may drop ops and retry. */
kdp_frame_status kdp_frame_end(kdp_frame_writer *writer);

size_t kdp_frame_len(const kdp_frame_writer *writer);

/* ---- Decoder ------------------------------------------------------------ */

typedef void (*kdp_frame_op_fn)(uint8_t opcode, const uint8_t *payload,
                                size_t payload_len, void *ctx);

typedef struct {
  kdp_frame_status status;
  const char *reason;          /* a named refusal, or NULL when OK */
  const char *op_name;         /* generated table name, when known */
  uint8_t flags;
  uint8_t opcode;
  size_t offset;
  int ops_seen;                /* content ops walked */
  int ops_handed;              /* ops delivered to the callback */
  int ops_skipped;             /* unknown extensions, skipped by name */
  int ext_ops;                 /* extension-range ops seen */
  int ext_validated;           /* known extension lengths checked vs table */
  uint8_t first_skipped_opcode;
  const char *first_skipped_reason;
} kdp_frame_result;

/* Validate the whole frame first (layout, lengths, CRC), then call `op` for
 * each content op in a second pass, so a refused frame has no side effects.
 * `op` may be NULL for validation only. */
kdp_frame_result kdp_frame_decode(const uint8_t *frame, size_t len,
                                  kdp_frame_op_fn op, void *ctx);

/* What an older, flag-blind decoder does: it refuses a flagged frame BY NAME
 * before reading any op. Returns NULL only for a frame it may decode. */
const char *kdp_frame_flag_blind(const uint8_t *frame, size_t len);

/* Table-derived payload size for one op, from the generated layout row.
 * Returns SIZE_MAX for an unknown opcode or a truncated variable payload.
 * A RECORD op (state_core 0xCD, state_host 0xCB) has no length field inside
 * its payload, so pass its extent in `available`: the answer is that extent
 * when the bytes are a whole (id, width, value[width]) walk and SIZE_MAX when
 * they are not. */
size_t kdp_op_payload_size(uint8_t opcode, const uint8_t *payload,
                           size_t available);

#endif /* KDP_FRAME_H */
