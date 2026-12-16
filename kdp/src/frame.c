/* frame.c — KDP framing over the generated op table.
 *
 * No renderer, no allocation, no libc, no clock. The only authority for an
 * op's payload bytes is ops/generated/ops_layout.inc, emitted from
 * ops/ops.json by tools/genops/genops.py; this file adds only the two walks,
 * CRC, bounds and the named refusals described in kdp_frame.h.
 */
#include "kdp_frame.h"

#include "ops_wire.h"

typedef struct {
  uint8_t opcode;
  uint8_t blob;
  uint16_t fixed;
  uint16_t unit;
  uint8_t len_off;
  const char *name;
} kdp_op_layout;

static const kdp_op_layout g_layouts[] = {
#define GFX_WIRE_ROW(ident, opcode, fixed, blob, unit, len_off, name) \
  {(uint8_t)(opcode), (uint8_t)(blob), (uint16_t)(fixed), (uint16_t)(unit), \
   (uint8_t)(len_off), name},
#include "ops_layout.inc"
#undef GFX_WIRE_ROW
};

#define LAYOUT_COUNT (sizeof(g_layouts) / sizeof(g_layouts[0]))

static const kdp_op_layout *find_layout(uint8_t opcode) {
  size_t i;
  for (i = 0U; i < LAYOUT_COUNT; ++i) {
    if (g_layouts[i].opcode == opcode) {
      return &g_layouts[i];
    }
  }
  return NULL;
}

/* RETIRED ids are not "unknown": ops.json names all seven and the generator
 * emits the rows. A retired opcode gets a named refusal in BOTH walks rather
 * than being skipped as an unknown extension (flag set) or reported as an
 * unallocated core opcode (flag clear). No active layout can carry one of
 * these numbers — genops refuses a table that reissues a retired id. */
typedef struct {
  uint8_t opcode;
  const char *name;
  const char *replacement;
} kdp_retired_op;

static const kdp_retired_op g_retired[] = {
#define GFX_RETIRED_ROW(ident, name, replacement) \
  {(uint8_t)(ident), (name), (replacement)},
GFX_RETIRED_OPS
#undef GFX_RETIRED_ROW
};

/* The generated table's no-wire sentinel: `log_i32` is a wasm import, not a
 * wire op, so kdp_frame_append_unknown_ext must never put 0xFF on the wire. */
#define KDP_OP_LOG_I32 0xFFU

#define RETIRED_COUNT (sizeof(g_retired) / sizeof(g_retired[0]))

static const kdp_retired_op *find_retired(uint8_t opcode) {
  size_t i;
  /* Wire v7 removes the in-place amendment: genops refuses any active layout
   * row on a retired number, so there is no shadowing to work around. Two
   * retired names may share 0x0D; the first (rect_v6) names the refusal. */
  for (i = 0U; i < RETIRED_COUNT; ++i) {
    if (g_retired[i].opcode == opcode) {
      return &g_retired[i];
    }
  }
  return NULL;
}

const char *kdp_retired_opcode_name(uint8_t opcode) {
  const kdp_retired_op *row = find_retired(opcode);
  return (row != NULL) ? row->name : NULL;
}

const char *kdp_retired_opcode_replacement(uint8_t opcode) {
  const kdp_retired_op *row = find_retired(opcode);
  return (row != NULL) ? row->replacement : NULL;
}

const char *kdp_frame_status_name(kdp_frame_status status) {
  switch (status) {
  case KDP_FRAME_OK:                   return "KDP_FRAME_OK";
  case KDP_FRAME_BAD_ARG:              return "KDP_FRAME_BAD_ARG";
  case KDP_FRAME_FULL:                 return "KDP_FRAME_FULL";
  case KDP_FRAME_NOT_OPEN:             return "KDP_FRAME_NOT_OPEN";
  case KDP_FRAME_TOO_SHORT:            return "KDP_FRAME_TOO_SHORT";
  case KDP_FRAME_BAD_VERSION:          return "KDP_FRAME_BAD_VERSION";
  case KDP_FRAME_BAD_FLAGS:            return "KDP_FRAME_BAD_FLAGS";
  case KDP_FRAME_MALFORMED:            return "KDP_FRAME_MALFORMED";
  case KDP_FRAME_BAD_CRC:              return "KDP_FRAME_BAD_CRC";
  case KDP_FRAME_EXT_LENGTH_MISMATCH:  return "KDP_FRAME_EXT_LENGTH_MISMATCH";
  case KDP_FRAME_EXT_UNVALIDATABLE:    return "KDP_FRAME_EXT_UNVALIDATABLE";
  case KDP_FRAME_EXT_TOO_LONG:         return "KDP_FRAME_EXT_TOO_LONG";
  case KDP_FRAME_CHUNKED_UNSUPPORTED:  return "KDP_FRAME_CHUNKED_UNSUPPORTED";
  case KDP_FRAME_RETIRED_OPCODE:       return "KDP_FRAME_RETIRED_OPCODE";
  default:                             return "KDP_FRAME_UNKNOWN_STATUS";
  }
}

/* ---- CRC ---------------------------------------------------------------- */

static void put_u16(uint8_t *dst, uint16_t v) {
  dst[0] = (uint8_t)(v & 0xFFU);
  dst[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static uint16_t get_u16(const uint8_t *src) {
  return (uint16_t)((uint16_t)src[0] | (uint16_t)((uint16_t)src[1] << 8));
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, size_t count) {
  size_t i;
  for (i = 0U; i < count; ++i) {
    dst[i] = src[i];
  }
}

/* The payload arithmetic and the CRC are GENERATED, not written here: both
 * engines compile ops_core.inc so the decoder's idea of an op's size and the
 * executor's cannot drift apart. Only the names differ. */
#define OPS_LAYOUT_T kdp_op_layout
#define OPS_PAYLOAD_FN kdp_layout_payload_size
#define OPS_PAYLOAD_LINKAGE static
#define OPS_CRC_FN kdp_crc16
#define OPS_GET_U16 get_u16
#include "ops_core.inc"
#undef OPS_LAYOUT_T
#undef OPS_PAYLOAD_FN
#undef OPS_PAYLOAD_LINKAGE
#undef OPS_CRC_FN
#undef OPS_GET_U16

/* Flagged length bytes, TLV extents and retired ids are wire rules shared
 * with gyrfalcon's executor. This engine supplies its generated layout type,
 * payload function and retired predicate; every refusal below keeps KDP's
 * own status and reason string. */
#define OPS_PREFIX_LAYOUT_T kdp_op_layout
#define OPS_PREFIX_PAYLOAD_FN kdp_layout_payload_size
#define OPS_PREFIX_LINKAGE static
#define OPS_PREFIX_FN kdp_wire_prefix
#define OPS_PREFIX_IS_RETIRED(op) (find_retired((uint8_t)(op)) != NULL)
#include "../../shared/wire_prefix.inc"
#undef OPS_PREFIX_IS_RETIRED
#undef OPS_PREFIX_FN
#undef OPS_PREFIX_LINKAGE
#undef OPS_PREFIX_PAYLOAD_FN
#undef OPS_PREFIX_LAYOUT_T

size_t kdp_op_payload_size(uint8_t opcode, const uint8_t *payload,
                           size_t available) {
  return kdp_layout_payload_size(find_layout(opcode), payload, available);
}

/* ---- Writer ------------------------------------------------------------- */

static uint8_t *reserve_op(kdp_frame_writer *writer, size_t payload) {
  uint8_t *slot;

  if (writer == NULL || writer->buf == NULL || !writer->open) {
    return NULL;
  }
  if (writer->len >= writer->cap ||
      payload > writer->cap - writer->len - 1U) {
    writer->dropped++;
    return NULL;
  }
  slot = writer->buf + writer->len;
  writer->len += payload + 1U; /* +1 for the opcode */
  writer->ops++;
  return slot;
}

kdp_frame_status kdp_frame_begin(kdp_frame_writer *writer, uint8_t *buf,
                                 size_t cap, uint8_t frame_seq, uint8_t flags) {
  if (writer == NULL || buf == NULL || cap < (size_t)KDP_FRAME_MIN_BYTES ||
      (flags & (uint8_t)~KDP_FLAG_EXTENSIONS) != 0U) {
    return KDP_FRAME_BAD_ARG;
  }
  writer->buf = buf;
  writer->cap = cap;
  writer->len = (size_t)KDP_WIRE_HEADER_BYTES;
  writer->frame_seq = frame_seq;
  writer->flags = flags;
  writer->open = 1;
  writer->ops = 0;
  writer->dropped = 0;

  buf[KDP_HDR_VERSION] = (uint8_t)KDP_WIRE_VERSION;
  buf[KDP_HDR_FRAME_SEQ] = frame_seq;
  buf[KDP_HDR_CHUNK_INDEX] = 0U;
  buf[KDP_HDR_CHUNK_COUNT] = 1U;
  buf[KDP_HDR_FLAGS] = flags;
  buf[KDP_HDR_RESERVED] = 0U;
  return KDP_FRAME_OK;
}

kdp_frame_status kdp_frame_set_chunk(kdp_frame_writer *writer,
                                     uint8_t chunk_index, uint8_t chunk_count) {
  if (writer == NULL || writer->buf == NULL || !writer->open ||
      chunk_count == 0U || chunk_index >= chunk_count) {
    return KDP_FRAME_BAD_ARG;
  }
  /* Nothing reassembles a split frame, so a writer that asks for one is asking
   * for a picture no decoder will draw. Refuse at the producer rather than
   * emit a frame whose fragments are each refused on arrival. */
  if (chunk_count != 1U || chunk_index != 0U) {
    return KDP_FRAME_CHUNKED_UNSUPPORTED;
  }
  writer->buf[KDP_HDR_CHUNK_INDEX] = chunk_index;
  writer->buf[KDP_HDR_CHUNK_COUNT] = chunk_count;
  return KDP_FRAME_OK;
}

kdp_frame_status kdp_frame_append(kdp_frame_writer *writer, uint8_t opcode,
                                  const uint8_t *payload, size_t payload_len) {
  const kdp_op_layout *layout;
  size_t expected;
  uint8_t *slot;
  int flagged_ext;

  if (writer == NULL || writer->buf == NULL || !writer->open ||
      opcode == (uint8_t)KDP_OP_END_FRAME ||
      opcode == (uint8_t)KDP_OP_LOG_I32 || /* wasm-only: no wire opcode */
      (payload_len != 0U && payload == NULL)) {
    return KDP_FRAME_BAD_ARG;
  }
  if (find_retired(opcode) != NULL) {
    return KDP_FRAME_RETIRED_OPCODE;
  }
  layout = find_layout(opcode);
  if (layout == NULL) {
    /* Unknown ops have no generated length; append_unknown_ext is the only
     * way onto the wire for them, and only in the extension dialect. */
    return KDP_FRAME_BAD_ARG;
  }
  expected = kdp_layout_payload_size(layout, payload, payload_len);
  if (expected != payload_len) {
    return KDP_FRAME_BAD_ARG;
  }
  flagged_ext = ((writer->flags & KDP_FLAG_EXTENSIONS) != 0U &&
                 opcode >= (uint8_t)KDP_EXT_MIN_OPCODE);
  if (layout->blob == GFX_BLOB_TLV && !flagged_ext) {
    /* A record's extent is the flag-set walk's u8 length byte. Without that
     * byte the frame carries bytes no decoder can size, so the producer is
     * refused HERE rather than having its frame refused on arrival. */
    return KDP_FRAME_BAD_ARG;
  }
  if (flagged_ext && payload_len > 255U) {
    /* The generated u8 length cannot express it; refuse the op whole. */
    return KDP_FRAME_EXT_TOO_LONG;
  }

  slot = reserve_op(writer, payload_len + (flagged_ext ? 1U : 0U));
  if (slot == NULL) {
    return KDP_FRAME_FULL;
  }
  slot[0] = opcode;
  if (flagged_ext) {
    /* No caller supplies this byte: it is the table's payload size. */
    slot[1] = (uint8_t)expected;
    copy_bytes(slot + 2U, payload, payload_len);
  } else {
    copy_bytes(slot + 1U, payload, payload_len);
  }
  return KDP_FRAME_OK;
}

kdp_frame_status kdp_frame_append_unknown_ext(kdp_frame_writer *writer,
                                              uint8_t opcode,
                                              const uint8_t *payload,
                                              size_t payload_len) {
  uint8_t *slot;

  if (writer == NULL || writer->buf == NULL || !writer->open ||
      opcode < (uint8_t)KDP_EXT_MIN_OPCODE ||
      opcode == (uint8_t)KDP_OP_LOG_I32 || /* never an "unknown extension" */
      (writer->flags & KDP_FLAG_EXTENSIONS) == 0U ||
      find_layout(opcode) != NULL || payload_len > 255U ||
      (payload_len != 0U && payload == NULL)) {
    return KDP_FRAME_BAD_ARG;
  }
  if (find_retired(opcode) != NULL) {
    return KDP_FRAME_RETIRED_OPCODE;
  }
  slot = reserve_op(writer, payload_len + 1U); /* opcode + u8 length + payload */
  if (slot == NULL) {
    return KDP_FRAME_FULL;
  }
  slot[0] = opcode;
  slot[1] = (uint8_t)payload_len;
  copy_bytes(slot + 2U, payload, payload_len);
  return KDP_FRAME_OK;
}

kdp_frame_status kdp_frame_end(kdp_frame_writer *writer) {
  uint8_t *p;
  size_t payload_len;
  uint16_t crc;

  if (writer == NULL || writer->buf == NULL || !writer->open) {
    return KDP_FRAME_NOT_OPEN;
  }
  p = reserve_op(writer, 2U); /* END_FRAME carries only the u16 CRC */
  if (p == NULL) {
    return KDP_FRAME_FULL;
  }
  writer->ops--; /* framing, not content */
  payload_len = (writer->len - 3U) - KDP_CRC_OFFSET(writer->flags);
  crc = kdp_crc16(writer->buf + KDP_CRC_OFFSET(writer->flags), payload_len);
  p[0] = (uint8_t)KDP_OP_END_FRAME;
  put_u16(p + 1U, crc);
  writer->open = 0;
  return KDP_FRAME_OK;
}

size_t kdp_frame_len(const kdp_frame_writer *writer) {
  return (writer == NULL) ? 0U : writer->len;
}

/* ---- Decoder ------------------------------------------------------------ */

static kdp_frame_result walk(const uint8_t *frame, size_t len,
                             kdp_frame_op_fn op, void *ctx) {
  kdp_frame_result result;
  size_t offset;
  size_t frame_end = 0U;
  int saw_end = 0;
  uint8_t flags;

  result.status = KDP_FRAME_OK;
  result.reason = NULL;
  result.op_name = NULL;
  result.flags = 0U;
  result.opcode = 0U;
  result.offset = 0U;
  result.ops_seen = 0;
  result.ops_handed = 0;
  result.ops_skipped = 0;
  result.ext_ops = 0;
  result.ext_validated = 0;
  result.first_skipped_opcode = 0U;
  result.first_skipped_reason = NULL;

  if (frame == NULL || len < (size_t)KDP_FRAME_MIN_BYTES) {
    result.status = KDP_FRAME_TOO_SHORT;
    result.reason = "KDP_FRAME_TOO_SHORT";
    result.offset = len;
    return result;
  }
  if (frame[KDP_HDR_VERSION] != (uint8_t)KDP_WIRE_VERSION) {
    result.status = KDP_FRAME_BAD_VERSION;
    result.reason = "KDP_FRAME_BAD_VERSION";
    result.opcode = frame[KDP_HDR_VERSION];
    return result;
  }
  flags = frame[KDP_HDR_FLAGS];
  result.flags = flags;
  if ((flags & (uint8_t)~KDP_FLAG_EXTENSIONS) != 0U ||
      frame[KDP_HDR_RESERVED] != 0U) {
    result.status = KDP_FRAME_BAD_FLAGS;
    result.reason = "KDP_FRAME_BAD_FLAGS";
    result.offset = (size_t)KDP_HDR_FLAGS;
    return result;
  }
  /* Chunk fields are declared in the header and reassembled by nothing. A frame
   * that claims to be one part of several is refused by name before a byte is
   * walked, because drawing a fragment is the failure mode this prevents. */
  if (frame[KDP_HDR_CHUNK_COUNT] != 1U || frame[KDP_HDR_CHUNK_INDEX] != 0U) {
    result.status = KDP_FRAME_CHUNKED_UNSUPPORTED;
    result.reason = "KDP_FRAME_CHUNKED_UNSUPPORTED";
    result.offset = (size_t)KDP_HDR_CHUNK_INDEX;
    return result;
  }

  offset = (size_t)KDP_WIRE_HEADER_BYTES;
  while (offset < len) {
    uint8_t opcode = frame[offset];
    const kdp_op_layout *layout;
    const uint8_t *payload = NULL;
    size_t payload_len = 0U;
    size_t prefix = 0U;
    size_t advance;
    int unknown_ext = 0;
    ops_prefix_status wp;

    if (opcode == (uint8_t)KDP_OP_END_FRAME) {
      if (len - offset != 3U) {
        result.status = KDP_FRAME_MALFORMED;
        result.reason = "KDP_END_FRAME_NOT_LAST";
        result.opcode = opcode;
        result.offset = offset;
        return result;
      }
      frame_end = offset;
      saw_end = 1;
      break;
    }

    layout = find_layout(opcode);
    result.opcode = opcode;
    result.offset = offset;
    result.op_name = (layout != NULL) ? layout->name : NULL;

    /* One shared wire walk classifies the prefix; KDP owns the named
     * refusals it maps those classes onto. A retired id is still refused
     * whole, before a length byte is read, in either dialect. */
    wp = kdp_wire_prefix(frame, len, offset, layout,
                         (flags & KDP_FLAG_EXTENSIONS) != 0U, &prefix,
                         &payload, &payload_len, &unknown_ext);
    if (wp == OPS_PREFIX_RETIRED) {
      const kdp_retired_op *retired = find_retired(opcode);
      result.status = KDP_FRAME_RETIRED_OPCODE;
      result.reason = "KDP_RETIRED_OPCODE";
      if (retired != NULL) {
        result.op_name = retired->name;
      }
      return result;
    }
    if ((flags & KDP_FLAG_EXTENSIONS) != 0U &&
        opcode >= (uint8_t)KDP_EXT_MIN_OPCODE &&
        wp != OPS_PREFIX_MISSING_LENGTH) {
      result.ext_ops++;
    }
    switch (wp) {
    case OPS_PREFIX_OK:
      break;
    case OPS_PREFIX_MISSING_LENGTH:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_EXT_MISSING_LENGTH";
      return result;
    case OPS_PREFIX_RECORD_TRUNCATED:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_EXT_RECORD_TRUNCATED";
      return result;
    case OPS_PREFIX_RECORD_MALFORMED:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_EXT_RECORD_MALFORMED";
      return result;
    case OPS_PREFIX_LENGTH_UNVALIDATABLE:
      result.status = KDP_FRAME_EXT_UNVALIDATABLE;
      result.reason = "KDP_EXT_LENGTH_UNVALIDATABLE";
      return result;
    case OPS_PREFIX_LENGTH_MISMATCH:
      result.status = KDP_FRAME_EXT_LENGTH_MISMATCH;
      result.reason = "KDP_EXT_LENGTH_MISMATCH";
      return result;
    case OPS_PREFIX_UNKNOWN_EXT_TRUNCATED:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_UNKNOWN_EXT_TRUNCATED";
      return result;
    case OPS_PREFIX_UNKNOWN_CORE_OPCODE:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_UNKNOWN_CORE_OPCODE";
      return result;
    case OPS_PREFIX_RECORD_WITHOUT_LENGTH:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_EXT_RECORD_WITHOUT_LENGTH";
      return result;
    case OPS_PREFIX_TRUNCATED_PAYLOAD:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_TRUNCATED_PAYLOAD";
      return result;
    default:
      result.status = KDP_FRAME_MALFORMED;
      result.reason = "KDP_TRUNCATED_PAYLOAD";
      return result;
    }
    if ((flags & KDP_FLAG_EXTENSIONS) != 0U &&
        opcode >= (uint8_t)KDP_EXT_MIN_OPCODE && layout != NULL &&
        payload != NULL) {
      result.ext_validated++;
    }
    if (unknown_ext != 0) {
      if (result.ops_skipped == 0) {
        result.first_skipped_opcode = opcode;
        result.first_skipped_reason = "KDP_UNKNOWN_EXTENSION_SKIPPED";
      }
      result.ops_skipped++;
    }

    advance = prefix + payload_len;
    result.ops_seen++;
    if (payload != NULL && op != NULL) {
      op(opcode, payload, payload_len, ctx);
      result.ops_handed++;
    }
    offset += advance;
  }

  if (!saw_end) {
    result.status = KDP_FRAME_MALFORMED;
    result.reason = "KDP_MISSING_END_FRAME";
    result.offset = len;
    return result;
  }
  if (get_u16(frame + frame_end + 1U) !=
      kdp_crc16(frame + KDP_CRC_OFFSET(flags),
                frame_end - KDP_CRC_OFFSET(flags))) {
    result.status = KDP_FRAME_BAD_CRC;
    result.reason = "KDP_FRAME_BAD_CRC";
    result.opcode = (uint8_t)KDP_OP_END_FRAME;
    result.offset = frame_end;
    return result;
  }
  result.offset = frame_end;
  result.opcode = 0U;
  result.op_name = NULL;
  return result;
}

kdp_frame_result kdp_frame_decode(const uint8_t *frame, size_t len,
                                  kdp_frame_op_fn op, void *ctx) {
  kdp_frame_result checked = walk(frame, len, NULL, NULL);

  if (checked.status != KDP_FRAME_OK) {
    return checked;
  }
  return walk(frame, len, op, ctx);
}

const char *kdp_frame_flag_blind(const uint8_t *frame, size_t len) {
  if (frame == NULL || len < (size_t)KDP_WIRE_HEADER_BYTES) {
    return "KDP_FLAG_BLIND_TOO_SHORT";
  }
  if (frame[KDP_HDR_VERSION] != (uint8_t)KDP_WIRE_VERSION) {
    return "KDP_FLAG_BLIND_BAD_VERSION";
  }
  /* A flag-blind decoder does not parse lengths or ops: the header flag is
   * enough to refuse the frame, by name, before any guess is made. */
  if ((frame[KDP_HDR_FLAGS] & KDP_FLAG_EXTENSIONS) != 0U) {
    return "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME";
  }
  return NULL;
}
