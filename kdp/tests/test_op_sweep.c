/* test_op_sweep.c — gate `op-sweep-byte-identity`.
 *
 * This is the executable half of the opcode sweep. The catalogue it walks is
 * COMPILED from ops/generated/ops_table.inc (the pinned, generated view of
 * ops/ops.json) — not a list typed into this file. For every GFX_OP_ROW it
 * reads the matching row of tests/fixtures/op-sweep.golden.txt, feeds that
 * payload through kdp_frame_append in BOTH dialects, compares the whole frame
 * byte-for-byte with the golden, and decodes it back with kdp_frame_decode.
 *
 * A missing or extra golden row, a renamed op, a changed opcode, a byte that
 * differs from the golden, or an undocumented dialect difference is a failure.
 * The three intentional asymmetries are NAMED and asserted here:
 *   ext-length    extension opcodes carry a generated u8 length only when flags
 *                 bit 0 is set; the payload bytes are otherwise identical;
 *   flagged-only  state_core (0xCD) / state_host (0xCB) are TLV records whose
 *                 extent IS that length byte, so a flag-clear writer refuses
 *                 them and a flag-clear decoder refuses a rewritten frame;
 *   framing       end_frame is emitted by kdp_frame_end, never appended;
 *   no-wire       log_i32 is a wasm import with no opcode at all.
 *
 * The golden's freshness is gated separately by `op-sweep-golden-check`
 * (tools/opsweep/opsweep.py --check).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kdp_frame.h"
#include "ops_wire.h"

#define SWEEP_CAP 512U
#define SWEEP_LINE 4096U
#define SWEEP_SEQ 0x5AU
#define SWEEP_FORMAT 1

static int failures = 0;
static const char *current_row = "(none)";

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      printf("CHECK FAILED [%s]: %s [%s:%d]\n", current_row, (msg),           \
             __FILE__, __LINE__);                                             \
      failures++;                                                             \
    }                                                                         \
  } while (0)

/* ---- The generated catalogue, never a hand-written copy ------------------ */

typedef struct {
  const char *name;
  uint8_t opcode;
} sweep_op_row;

static const sweep_op_row g_ops[] = {
#define GFX_OP_ROW(name, ident, opcode, kind, wasm, sig, engine) \
  {#name, (uint8_t)(opcode)},
#define GFX_FIELD_ROW(op, type, field_name, bytes, signed) /* no fields here */
#define GFX_RECORD_ROW(op, id, field_name, type, bytes, self) /* no records */
#include "ops_table.inc"
#undef GFX_RECORD_ROW
#undef GFX_FIELD_ROW
#undef GFX_OP_ROW
};

#define OP_COUNT (sizeof(g_ops) / sizeof(g_ops[0]))

typedef struct {
  uint8_t opcode;
  uint8_t blob;
} sweep_layout_row;

static const sweep_layout_row g_layouts[] = {
#define GFX_WIRE_ROW(ident, opcode, fixed, blob, unit, len_off, name) \
  {(uint8_t)(opcode), (uint8_t)(blob)},
#include "ops_layout.inc"
#undef GFX_WIRE_ROW
};

#define LAYOUT_COUNT (sizeof(g_layouts) / sizeof(g_layouts[0]))

static const sweep_layout_row *find_layout(uint8_t opcode) {
  size_t i;
  for (i = 0U; i < LAYOUT_COUNT; ++i) {
    if (g_layouts[i].opcode == opcode) {
      return &g_layouts[i];
    }
  }
  return NULL;
}

/* ---- Golden fixture ------------------------------------------------------ */

typedef struct {
  char name[64];
  int has_opcode;
  uint8_t opcode;
  char expect[32];
  uint8_t payload[SWEEP_CAP];
  size_t payload_len;
  uint8_t core[SWEEP_CAP];
  size_t core_len;
  uint8_t ext[SWEEP_CAP];
  size_t ext_len;
} sweep_row;

static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int parse_hex(const char *text, uint8_t *out, size_t cap, size_t *len) {
  size_t i;
  size_t count;
  int high = -1;

  *len = 0U;
  if (strcmp(text, "-") == 0) {
    return 1;
  }
  count = strlen(text);
  if (count == 0U || (count & 1U) != 0U) {
    return 0;
  }
  for (i = 0U; i < count; ++i) {
    int value = hex_value(text[i]);
    if (value < 0) {
      return 0;
    }
    if (high < 0) {
      high = value;
    } else {
      if (*len >= cap) {
        return 0;
      }
      out[(*len)++] = (uint8_t)((high << 4) | value);
      high = -1;
    }
  }
  return 1;
}

static int decimal(const char *text) {
  return (int)strtoul(text, NULL, 10);
}

static size_t load_golden(const char *path, sweep_row *rows, size_t max) {
  FILE *handle = fopen(path, "r");
  char line[SWEEP_LINE];
  int format = -1;
  int wire = -1;
  int header = -1;
  int seq = -1;
  int count = -1;
  size_t seen = 0U;

  if (handle == NULL) {
    printf("CHECK FAILED: cannot open golden %s\n", path);
    failures++;
    return 0U;
  }
  while (fgets(line, sizeof(line), handle) != NULL) {
    char *token[8];
    int used = 0;
    char *part = strtok(line, " \t\r\n");

    while (part != NULL && used < (int)(sizeof(token) / sizeof(token[0]))) {
      token[used++] = part;
      part = strtok(NULL, " \t\r\n");
    }
    if (used == 0 || token[0][0] == '#') {
      continue;
    }
    if (strcmp(token[0], "format") == 0 && used == 2) {
      format = decimal(token[1]);
    } else if (strcmp(token[0], "wire") == 0 && used == 2) {
      wire = decimal(token[1]);
    } else if (strcmp(token[0], "header") == 0 && used == 2) {
      header = decimal(token[1]);
    } else if (strcmp(token[0], "seq") == 0 && used == 2) {
      seq = (int)strtoul(token[1], NULL, 16);
    } else if (strcmp(token[0], "count") == 0 && used == 2) {
      count = decimal(token[1]);
    } else if (used == 6) {
      sweep_row *row;
      if (seen >= max) {
        CHECK(0, "golden has more rows than the compile-time table");
        continue;
      }
      row = &rows[seen++];
      snprintf(row->name, sizeof(row->name), "%s", token[0]);
      if (strcmp(token[1], "-") == 0) {
        row->has_opcode = 0;
      } else {
        row->has_opcode = 1;
        row->opcode = (uint8_t)strtoul(token[1], NULL, 16);
      }
      snprintf(row->expect, sizeof(row->expect), "%s", token[2]);
      if (!parse_hex(token[3], row->payload, sizeof(row->payload),
                     &row->payload_len) ||
          !parse_hex(token[4], row->core, sizeof(row->core), &row->core_len) ||
          !parse_hex(token[5], row->ext, sizeof(row->ext), &row->ext_len)) {
        current_row = row->name;
        CHECK(0, "a golden hex field is malformed or overruns the buffer");
      }
    } else {
      CHECK(0, "an unrecognised golden line was found");
    }
  }
  fclose(handle);

  current_row = "(golden header)";
  CHECK(format == SWEEP_FORMAT, "the golden format is the one this test reads");
  CHECK(wire == (int)KDP_WIRE_VERSION,
        "the golden was generated from the current wire version");
  CHECK(header == (int)KDP_WIRE_HEADER_BYTES,
        "the golden was generated from the current header size");
  CHECK(seq == (int)SWEEP_SEQ, "the golden's frame_seq is the fixed sweep pin");
  CHECK(count == (int)OP_COUNT,
        "the golden row count equals the generated op row count");
  CHECK((int)seen == count, "the golden contains every declared row");
  return seen;
}

/* ---- Decode capture ------------------------------------------------------ */

typedef struct {
  uint8_t opcode;
  uint8_t payload[SWEEP_CAP];
  size_t len;
  int count;
} seen_ops;

static void capture(uint8_t opcode, const uint8_t *payload, size_t len,
                    void *ctx) {
  seen_ops *seen = (seen_ops *)ctx;
  if (seen->count == 0) {
    seen->opcode = opcode;
    seen->len = (len <= sizeof(seen->payload)) ? len : sizeof(seen->payload);
    if (len <= sizeof(seen->payload)) {
      memcpy(seen->payload, payload, len);
    }
  }
  seen->count++;
}

/* ---- One emitted frame, one dialect -------------------------------------- */

static void check_dialect(const sweep_row *row, uint8_t flags,
                          const uint8_t *want, size_t want_len) {
  uint8_t buf[SWEEP_CAP];
  kdp_frame_writer writer;
  kdp_frame_result result;
  seen_ops seen;
  size_t frame_len;
  int framing = (strcmp(row->expect, "framing") == 0);
  int ext_range = (row->opcode >= (uint8_t)KDP_EXT_MIN_OPCODE);

  if (want_len == 0U || want_len > sizeof(buf)) {
    CHECK(0, "the golden frame fits the host arena");
    return;
  }
  CHECK(kdp_frame_begin(&writer, buf, sizeof(buf), (uint8_t)SWEEP_SEQ,
                        flags) == KDP_FRAME_OK,
        "the frame opens in this dialect");
  if (!framing) {
    CHECK(kdp_frame_append(&writer, row->opcode, row->payload,
                           row->payload_len) == KDP_FRAME_OK,
          "the golden payload is appended through the table writer");
  }
  CHECK(kdp_frame_end(&writer) == KDP_FRAME_OK, "the frame closes");
  frame_len = kdp_frame_len(&writer);
  CHECK(frame_len == want_len, "the emitted frame has the golden length");
  if (frame_len > sizeof(buf)) {
    return;
  }
  CHECK(memcmp(buf, want, want_len) == 0,
        "every emitted byte matches the golden frame");
  CHECK(buf[KDP_HDR_VERSION] == (uint8_t)KDP_WIRE_VERSION &&
            buf[KDP_HDR_FRAME_SEQ] == (uint8_t)SWEEP_SEQ &&
            buf[KDP_HDR_CHUNK_INDEX] == 0U &&
            buf[KDP_HDR_CHUNK_COUNT] == 1U && buf[KDP_HDR_FLAGS] == flags &&
            buf[KDP_HDR_RESERVED] == 0U,
        "the header is the one the golden records");

  memset(&seen, 0, sizeof(seen));
  result = kdp_frame_decode(buf, frame_len, capture, &seen);
  CHECK(result.status == KDP_FRAME_OK && result.reason == NULL,
        "the emitted frame decodes without a refusal");
  CHECK(result.flags == flags, "the decoder reads the dialect from the header");
  if (framing) {
    CHECK(seen.count == 0 && result.ops_seen == 0 && result.ops_handed == 0,
          "end_frame is framing, not a content op");
  } else {
    CHECK(seen.count == 1 && result.ops_seen == 1 &&
              result.ops_handed == 1,
          "the op reaches the consumer exactly once");
    CHECK(seen.opcode == row->opcode && seen.len == row->payload_len &&
              memcmp(seen.payload, row->payload, row->payload_len) == 0,
          "the decoder hands back the golden payload bytes unchanged");
  }
  if (flags == 0U) {
    CHECK(kdp_frame_flag_blind(buf, frame_len) == NULL,
          "a flag-blind decoder accepts the flag-clear frame");
    CHECK(result.ext_ops == 0 && result.ext_validated == 0,
          "the fixed walk never counts an extension length");
  } else {
    CHECK(strcmp(kdp_frame_flag_blind(buf, frame_len),
                 "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME") == 0,
          "a flag-blind decoder refuses the flagged frame BY NAME");
    if (ext_range && !framing) {
      CHECK(result.ext_ops == 1 && result.ext_validated == 1,
            "the generated extension length is validated on arrival");
    } else {
      CHECK(result.ext_ops == 0 && result.ext_validated == 0,
            "a core op stays fixed-walk inside a flagged frame");
    }
  }
}

/* ---- The named exception: TLV records cannot use the fixed walk ---------- */

static void check_tlv_dialect_refusal(const sweep_row *row) {
  uint8_t buf[SWEEP_CAP];
  uint8_t rewritten[SWEEP_CAP];
  kdp_frame_writer writer;
  kdp_frame_result result;
  seen_ops seen;

  /* Producer side: the writer has no length byte to give a record, so it must
   * refuse before committing a single payload byte. */
  current_row = row->name;
  CHECK(kdp_frame_begin(&writer, buf, sizeof(buf), (uint8_t)SWEEP_SEQ,
                        0U) == KDP_FRAME_OK,
        "a flag-clear frame opens for the record-op refusal");
  CHECK(kdp_frame_append(&writer, row->opcode, row->payload,
                         row->payload_len) == KDP_FRAME_BAD_ARG,
        "state_core/state_host are refused by the flag-clear writer");
  CHECK(kdp_frame_len(&writer) == (size_t)KDP_WIRE_HEADER_BYTES &&
            writer.ops == 0 && writer.dropped == 0,
        "the refused append commits nothing");

  /* Consumer side: build the flag-clear shape from the GOLDEN flagged frame
   * (no hand-written vector), repair its CRC so layout is otherwise valid,
   * and require the named record refusal instead of a guessed extent. */
  if (row->ext_len < (size_t)KDP_WIRE_HEADER_BYTES + 3U ||
      row->ext_len > sizeof(rewritten)) {
    CHECK(0, "the golden flagged record frame fits the arena");
    return;
  }
  memcpy(rewritten, row->ext, row->ext_len);
  rewritten[KDP_HDR_FLAGS] = 0U;
  /* Drop the byte at KDP_WIRE_HEADER_BYTES + 1 (the extension length);
   * the opcode at KDP_WIRE_HEADER_BYTES stays in place. */
  memmove(rewritten + KDP_WIRE_HEADER_BYTES + 1U,
          rewritten + KDP_WIRE_HEADER_BYTES + 2U,
          row->ext_len - (size_t)KDP_WIRE_HEADER_BYTES - 2U);
  {
    size_t clear_len = row->ext_len - 1U;
    size_t end = clear_len - 3U;
    uint16_t crc = kdp_crc16(rewritten + KDP_WIRE_HEADER_BYTES,
                             end - (size_t)KDP_WIRE_HEADER_BYTES);
    rewritten[end] = (uint8_t)(crc & 0xFFU);
    rewritten[end + 1U] = (uint8_t)(crc >> 8);
    memset(&seen, 0, sizeof(seen));
    result = kdp_frame_decode(rewritten, clear_len, capture, &seen);
    if (result.status != KDP_FRAME_MALFORMED || result.reason == NULL ||
            strcmp(result.reason, "KDP_EXT_RECORD_WITHOUT_LENGTH") != 0) {
      fprintf(stderr, "  tlv rewrite: status=%s reason=%s offset=%zu\n",
              kdp_frame_status_name(result.status),
              result.reason == NULL ? "(null)" : result.reason,
              result.offset);
    }
    CHECK(result.status == KDP_FRAME_MALFORMED &&
              result.reason != NULL &&
              strcmp(result.reason, "KDP_EXT_RECORD_WITHOUT_LENGTH") == 0,
          "a flag-clear TLV record is refused BY NAME on arrival");
    CHECK(seen.count == 0 && result.ops_handed == 0,
          "the refused record hands no payload to the consumer");
  }
}

static const char *generated_expectation(uint8_t opcode,
                                         const sweep_layout_row *layout) {
  if (layout == NULL) {
    return "no-wire";
  }
  if (opcode == (uint8_t)KDP_OP_END_FRAME) {
    return "framing";
  }
  if (layout->blob == (uint8_t)GFX_BLOB_TLV) {
    return "flagged-only";
  }
  if (opcode >= (uint8_t)KDP_EXT_MIN_OPCODE) {
    return "ext-length";
  }
  return "fixed-dialects";
}

/* ---- state_core's additive lane-selection fields in the golden ---------- */

/* These three ids are TLV additions on the existing state_core row. The
 * golden payload must walk through the GENERATED record reader and expose
 * each id, width and value; there is no new op row and 0xCE stays retired. */
static void check_state_core_lane_fields(const sweep_row *row) {
  gfx_record_reader reader;
  const gfx_record_field *field;
  const uint8_t *value;
  uint8_t width;
  int rc;
  int found[3] = {0, 0, 0};

  current_row = row->name;
  CHECK((uint8_t)GFX_OP_STATE_CORE == 0xCDU &&
            (uint8_t)KDP_WIRE_VERSION == 8U,
        "lane selection keeps state_core at 0xCD in wire 8: no new opcode");
  CHECK((uint8_t)GFX_RETIRED_OP_STROKE_STYLE == 0xCEU &&
            kdp_retired_opcode_name((uint8_t)GFX_RETIRED_OP_STROKE_STYLE) != NULL,
        "retired stroke_style keeps 0xCE reserved; it is not reused");
  CHECK(GFX_RECORD_STATE_CORE_COUNT == 23U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR == 21U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET == 22U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION == 23U,
        "the generated record owns ids 21..23 after the unchanged 1..20");
  {
    const gfx_record_field *check = gfx_record_state_core(
        (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR);
    CHECK(check != NULL && check->width == 1U &&
              strcmp(check->name, "nav_hit_sector") == 0,
          "the generated reader names nav_hit_sector at width 1");
    check = gfx_record_state_core(
        (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET);
    CHECK(check != NULL && check->width == 1U &&
              strcmp(check->name, "nav_hit_target") == 0,
          "the generated reader names nav_hit_target at width 1");
    check = gfx_record_state_core(
        (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION);
    CHECK(check != NULL && check->width == 1U &&
              strcmp(check->name, "nav_hit_action") == 0,
          "the generated reader names nav_hit_action at width 1");
  }
  CHECK(gfx_record_open(&reader, row->payload, row->payload_len) ==
            GFX_RECORD_OK,
        "the golden state_core payload opens as one generated record");
  do {
    rc = gfx_record_next(&reader, gfx_record_state_core_fields,
                         GFX_RECORD_STATE_CORE_COUNT, &field, &value, &width);
    if (rc != 1) {
      break;
    }
    if (field == NULL) {
      continue;
    }
    if (field->id == (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR) {
      found[0] = 1;
      CHECK(width == 1U && value[0] == 0x68U,
            "the golden payload carries nav_hit_sector as a u8");
    }
    if (field->id == (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET) {
      found[1] = 1;
      CHECK(width == 1U && value[0] == 0x79U,
            "the golden payload carries nav_hit_target as a u8");
    }
    if (field->id == (uint8_t)GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION) {
      found[2] = 1;
      CHECK(width == 1U && value[0] == 0x8AU,
            "the golden payload carries nav_hit_action as a u8");
    }
  } while (rc == 1);
  CHECK(rc == 0 && reader.at == row->payload_len && found[0] && found[1] &&
            found[2],
        "the golden walk reaches all three new fields and ends at its extent");
}

/* ---- The sweep ----------------------------------------------------------- */

int main(int argc, char **argv) {
  sweep_row rows[OP_COUNT];
  size_t count;
  size_t i;
  size_t framed = 0U;
  size_t flagged_only = 0U;
  size_t no_wire = 0U;

  if (argc != 2) {
    fprintf(stderr, "usage: %s <op-sweep.golden.txt>\n", argv[0]);
    return 2;
  }
  count = load_golden(argv[1], rows, OP_COUNT);
  if (count != OP_COUNT) {
    printf("op-sweep: %zu golden row(s), %zu generated row(s)\n",
           count, (size_t)OP_COUNT);
    return 1;
  }

  for (i = 0U; i < OP_COUNT; ++i) {
    const sweep_row *row = &rows[i];
    const sweep_op_row *op = &g_ops[i];
    const sweep_layout_row *layout = find_layout(op->opcode);
    const char *want = generated_expectation(op->opcode, layout);

    current_row = op->name;
    CHECK(strcmp(row->name, op->name) == 0,
          "the golden row order/name matches the generated table");
    CHECK(strcmp(row->expect, want) == 0,
          "the golden names the same dialect behaviour as the table");

    if (strcmp(want, "no-wire") == 0) {
      uint8_t buf[SWEEP_CAP];
      kdp_frame_writer writer;
      no_wire++;
      CHECK(op->opcode == 0xFFU,
            "the no-wire row uses the generated sentinel opcode");
      CHECK(!row->has_opcode && row->payload_len == 0U &&
                row->core_len == 0U && row->ext_len == 0U,
            "the no-wire row has no payload and no frames");
      if (kdp_frame_begin(&writer, buf, sizeof(buf), (uint8_t)SWEEP_SEQ,
                          0U) == KDP_FRAME_OK) {
        CHECK(kdp_frame_append(&writer, op->opcode, NULL, 0U) ==
                  KDP_FRAME_BAD_ARG,
              "the no-wire sentinel is refused by the writer");
      }
      continue;
    }

    CHECK(row->has_opcode && row->opcode == op->opcode,
          "the golden opcode matches the generated opcode");
    CHECK(row->payload_len <= 255U,
          "the sweep payload fits the extension dialect's u8 length");
    if (strcmp(want, "flagged-only") != 0) {
      CHECK(row->core_len >= (size_t)KDP_FRAME_MIN_BYTES &&
                row->ext_len >= (size_t)KDP_FRAME_MIN_BYTES,
            "both golden frames are whole frames");
    }

    if (strcmp(want, "framing") == 0 ||
        strcmp(want, "fixed-dialects") == 0) {
      CHECK(row->core_len == row->ext_len,
            "a core op's frame length is dialect-independent");
      if (row->core_len == row->ext_len && row->core_len >= 9U) {
        CHECK(memcmp(row->core + KDP_WIRE_HEADER_BYTES,
                     row->ext + KDP_WIRE_HEADER_BYTES,
                     row->core_len - (size_t)KDP_FRAME_MIN_BYTES) == 0,
              "a core op's bytes are identical in both dialects");
      }
    } else if (strcmp(want, "ext-length") == 0) {
      CHECK(row->ext_len == row->core_len + 1U,
            "an extension op differs by exactly one length byte");
      if (row->ext_len == row->core_len + 1U && row->core_len >= 8U) {
        CHECK(row->ext[KDP_WIRE_HEADER_BYTES] == row->opcode &&
                  row->ext[KDP_WIRE_HEADER_BYTES + 1U] == row->payload_len &&
                  memcmp(row->ext + KDP_WIRE_HEADER_BYTES + 2U,
                         row->core + KDP_WIRE_HEADER_BYTES + 1U,
                         row->payload_len) == 0,
              "the generated u8 length is the only op-byte difference");
      }
    } else if (strcmp(want, "flagged-only") == 0) {
      flagged_only++;
      CHECK(row->core_len == 0U,
            "a TLV record has no flag-clear golden frame by design");
      check_tlv_dialect_refusal(row);
      if (strcmp(row->name, "state_core") == 0) {
        check_state_core_lane_fields(row);
      }
    }

    if (strcmp(want, "flagged-only") == 0) {
      /* The flag-clear side was asserted as a named refusal above; there is
       * no flag-clear golden frame to emit for a TLV record. */
      check_dialect(row, (uint8_t)KDP_FLAG_EXTENSIONS, row->ext, row->ext_len);
    } else {
      framed++;
      check_dialect(row, 0U, row->core, row->core_len);
      check_dialect(row, (uint8_t)KDP_FLAG_EXTENSIONS, row->ext, row->ext_len);
    }
  }

  printf("op-sweep: %zu opcode row(s), %zu framed row(s), "
         "%zu flagged-only row(s), %zu no-wire row(s)\n",
         (size_t)OP_COUNT, framed, flagged_only, no_wire);
  if (failures != 0) {
    printf("op-sweep: %d CHECK(s) failed\n", failures);
    return 1;
  }
  printf("op-sweep: every opcode matches its byte golden in both dialects\n");
  return 0;
}
