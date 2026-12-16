/* test_motion_state.c — gate `motion-state-record`.
 *
 * The CORE's motion/transition readback is a TLV record on additive extension
 * op 0xCF. Every identity in this file comes from the GENERATED view of
 * ops/ops.json: the opcode and field ids, the record field table and its
 * widths, the generated op/layout rows the byte sweep walks, and the golden
 * the sweep derives from those rows. Nothing here is a second catalogue.
 *
 * It proves four things:
 *  1. ids and widths are generated, ascending and disjoint from both existing
 *     core-owned and shell-owned records; 0xCE stays retired, 0xCF is fresh;
 *  2. a record built with the generated put_* helpers walks field by field,
 *     with the exact little-endian values and the generated span length;
 *  3. an OLD reader, given only the generated motion field table, skips an id
 *     it does not know — including the additive generation id 48 and its
 *     paired target id 49 — by that id's DECLARED width and keeps reading;
 *  4. the op is in BOTH dialect sweeps: the generated op/layout rows say TLV,
 *     the golden carries its flagged-only row, the flagged writer reproduces
 *     that frame and the flag-clear writer refuses the record by name.
 */
#include <stdio.h>
#include <string.h>

#include "kdp_frame.h"
#include "ops_wire.h"

#define CAP 256U
#define GOLDEN_LINE 4096U
#define GOLDEN_FIELD 1024U
#define SWEEP_SEQ 0x5AU

static int failures = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      printf("CHECK FAILED: %s [%s:%d]\n", (msg), __FILE__, __LINE__);        \
      failures++;                                                             \
    }                                                                         \
  } while (0)

/* ---- The generated row the sweep compiles ------------------------------- */

typedef struct {
  const char *name;
  uint8_t opcode;
  const char *kind;
} gen_op_row;

static const gen_op_row g_ops[] = {
#define GFX_OP_ROW(name, ident, opcode, kind, wasm, sig, engine) \
  {#name, (uint8_t)(opcode), #kind},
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
  const char *name;
} gen_layout_row;

static const gen_layout_row g_layouts[] = {
#define GFX_WIRE_ROW(ident, opcode, fixed, blob, unit, len_off, name) \
  {(uint8_t)(opcode), (uint8_t)(blob), (name)},
#include "ops_layout.inc"
#undef GFX_WIRE_ROW
};

#define LAYOUT_COUNT (sizeof(g_layouts) / sizeof(g_layouts[0]))

/* ---- Generated ids and widths ------------------------------------------- */

typedef struct {
  uint8_t id;
  uint8_t width;
  const char *name;
} field_pin;

#define PIN(id_macro, width_value, name_text) \
  {(uint8_t)(id_macro), (uint8_t)(width_value), (name_text)}

/* The width column is the contract's wire width, not a second id: there is no
 * generated per-field width macro, only the generated field table checked
 * against these pins below. */
static const field_pin k_fields[] = {
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 1U, "motion_slot"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_CURVE, 1U, "motion_curve"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_ACTIVE_MASK, 1U, "motion_active_mask"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_ELAPSED_TICKS, 2U, "motion_elapsed_ticks"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_DURATION_TICKS, 2U, "motion_duration_ticks"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_FROM_Q16, 4U, "motion_from_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_TO_Q16, 4U, "motion_to_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_VALUE_Q16, 4U, "motion_value_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_VELOCITY_Q16, 4U, "motion_velocity_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_BOUNCE_Q16, 4U, "motion_bounce_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_BRANCH, 1U, "motion_branch"),
    PIN(GFX_OP_MOTION_STATE_ID_TRANSITION_ACTIVE, 1U, "transition_active"),
    PIN(GFX_OP_MOTION_STATE_ID_TRANSITION_KIND, 1U, "transition_kind"),
    PIN(GFX_OP_MOTION_STATE_ID_TRANSITION_FROM, 1U, "transition_from"),
    PIN(GFX_OP_MOTION_STATE_ID_TRANSITION_TO, 1U, "transition_to"),
    PIN(GFX_OP_MOTION_STATE_ID_TRANSITION_PROG_Q16, 4U, "transition_prog_q16"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_GENERATION, 2U,
        "motion_cursor_reset_generation"),
    PIN(GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_TARGET_Q16, 4U,
        "motion_cursor_reset_target_q16"),
};

#define FIELD_COUNT (sizeof(k_fields) / sizeof(k_fields[0]))

static void check_schema(void) {
  size_t i;
  size_t j;

  CHECK(GFX_OP_MOTION_STATE >= GFX_KDP_EXT_MIN_OPCODE,
        "motion_state is in the extension opcode range");
  CHECK(strcmp(GFX_OP_MOTION_STATE_KIND, "state") == 0,
        "the generated kind is state, not a draw");
  CHECK(GFX_OP_MOTION_STATE != GFX_OP_STATE_CORE &&
            GFX_OP_MOTION_STATE != GFX_OP_STATE_HOST,
        "motion_state is a third record op, not a rewritten existing one");
  CHECK(GFX_OP_MOTION_STATE != GFX_RETIRED_OP_STROKE_STYLE,
        "0xCF is fresh; retired stroke_style stays at 0xCE");
  CHECK(kdp_retired_opcode_name((uint8_t)GFX_OP_MOTION_STATE) == NULL,
        "the fresh opcode is not in the reserved id list");
  CHECK(strcmp(kdp_retired_opcode_name(
                   (uint8_t)GFX_RETIRED_OP_STROKE_STYLE),
               GFX_RETIRED_OP_STROKE_STYLE_NAME) == 0,
        "stroke_style keeps its retired name forever");

  CHECK(GFX_OP_MOTION_STATE_FIELD_COUNT == FIELD_COUNT,
        "the generated field count is the contract's 18 ids");
  CHECK(GFX_RECORD_MOTION_STATE_COUNT == FIELD_COUNT,
        "the generated field table has one row per contract field");
  for (i = 0U; i < FIELD_COUNT; ++i) {
    const gfx_record_field *field =
        gfx_record_motion_state(k_fields[i].id);
    CHECK(field != NULL, "each contract id is in the generated record table");
    if (field == NULL) {
      continue;
    }
    CHECK(field->id == k_fields[i].id && field->width == k_fields[i].width &&
              strcmp(field->name, k_fields[i].name) == 0,
          "the generated id/width/name match the contract pin");
    CHECK(gfx_record_state_core(k_fields[i].id) == NULL &&
              gfx_record_state_host(k_fields[i].id) == NULL,
          "motion ids are disjoint from the other two core/shell records");
    if (i > 0U) {
      CHECK(k_fields[i].id > k_fields[i - 1U].id,
            "record ids ascend and never repeat");
    }
  }
  for (i = 0U; i < GFX_RECORD_STATE_CORE_COUNT; ++i) {
    CHECK(gfx_record_motion_state(gfx_record_state_core_fields[i].id) == NULL,
          "no state_core id was re-meaned as a motion field");
  }
  for (i = 0U; i < GFX_RECORD_STATE_HOST_COUNT; ++i) {
    CHECK(gfx_record_motion_state(gfx_record_state_host_fields[i].id) == NULL,
          "no state_host id was re-meaned as a motion field");
  }
  for (i = 0U; i < FIELD_COUNT; ++i) {
    for (j = 0U; j < FIELD_COUNT; ++j) {
      if (i != j) {
        CHECK(k_fields[i].id != k_fields[j].id, "the 18 ids are disjoint");
      }
    }
  }
}

/* ---- Generated record put/walk ------------------------------------------- */

static void check_walk(void) {
  uint8_t buf[CAP];
  gfx_record_writer w;
  gfx_record_reader r;
  const gfx_record_field *field;
  const uint8_t *value;
  uint8_t width;
  size_t end = 0U;
  size_t at;
  size_t i;
  int rc;

  CHECK(gfx_record_begin_motion_state(&w, buf, sizeof(buf)) == GFX_RECORD_OK,
        "the generated record writer opens");
  CHECK(gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 3U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_CURVE, 2U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_ACTIVE_MASK,
                          0xA5U) == GFX_RECORD_OK &&
        gfx_record_put_u16(&w, GFX_OP_MOTION_STATE_ID_MOTION_ELAPSED_TICKS,
                           17U) == GFX_RECORD_OK &&
        gfx_record_put_u16(&w, GFX_OP_MOTION_STATE_ID_MOTION_DURATION_TICKS,
                           60U) == GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_FROM_Q16,
                           -65536) == GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_TO_Q16,
                           131072) == GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_VALUE_Q16,
                           32768) == GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_VELOCITY_Q16,
                           -4) == GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_BOUNCE_Q16,
                           8192) == GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_BRANCH, 1U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_TRANSITION_ACTIVE, 1U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_TRANSITION_KIND, 2U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_TRANSITION_FROM, 3U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_TRANSITION_TO, 4U) ==
            GFX_RECORD_OK &&
        gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_TRANSITION_PROG_Q16,
                           32768) == GFX_RECORD_OK &&
        gfx_record_put_u16(
            &w, GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_GENERATION,
            0xBEEFU) == GFX_RECORD_OK &&
        gfx_record_put_i32(
            &w, GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_TARGET_Q16,
            -196608) == GFX_RECORD_OK,
        "every field is written with its generated id and put_* width");
  CHECK(gfx_record_put_i32(&w, GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 0) ==
            GFX_RECORD_BAD_ARG,
        "a wrong width for a generated id is refused without a byte");
  at = gfx_record_len(&w);
  CHECK(at <= GFX_WIRE_EXT_PAYLOAD_MAX,
        "a full motion record fits the flagged walk's u8 length");
  CHECK(gfx_record_span(buf, at, &end) == GFX_RECORD_OK && end == at,
        "the record's whole extent parses as (id, width, value[width])");

  CHECK(gfx_record_open(&r, buf, at) == GFX_RECORD_OK,
        "the generated reader opens the whole record");
  for (i = 0U; i < FIELD_COUNT; ++i) {
    int32_t signed_value;
    uint32_t unsigned_value;
    rc = gfx_record_next(&r, gfx_record_motion_state_fields,
                         GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                         &width);
    CHECK(rc == 1 && field != NULL && field->id == k_fields[i].id &&
              width == k_fields[i].width,
          "the walk visits the generated ids in order at their widths");
    if (rc != 1 || field == NULL) {
      break;
    }
    if (width == 1U || width == 2U) {
      unsigned_value = gfx_record_get_u(value, width);
      CHECK(unsigned_value == (i == 0U ? 3U : i == 1U ? 2U
                               : i == 2U ? 0xA5U : i == 3U ? 17U
                               : i == 4U ? 60U : i == 10U ? 1U
                               : i == 11U ? 1U : i == 12U ? 2U
                               : i == 13U ? 3U : i == 16U ? 0xBEEFU : 4U),
            "the u8/u16 value is read little-endian from the declared width");
    } else {
      signed_value = gfx_record_get_i(value, width);
      CHECK(signed_value == (i == 5U ? -65536 : i == 6U ? 131072
                             : i == 7U ? 32768 : i == 8U ? -4
                             : i == 9U ? 8192 : i == 17U ? -196608 : 32768),
            "the i32 value keeps its sign, including transition_prog_q16");
    }
  }
  CHECK(gfx_record_next(&r, gfx_record_motion_state_fields,
                        GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                        &width) == 0 && r.at == at,
        "the walk ends exactly at the generated record length");
}

/* An old reader knows only the motion fields. It sees the shell's str8 id
 * inside this record, finds no field row, and must skip it by the width byte
 * the wire declared — then the next motion field is still readable. */
static void check_old_reader_skip(void) {
  uint8_t buf[CAP];
  gfx_record_writer w;
  gfx_record_reader r;
  const gfx_record_field *field;
  const uint8_t *value;
  uint8_t width;
  size_t len;

  CHECK(gfx_record_begin_motion_state(&w, buf, sizeof(buf)) == GFX_RECORD_OK,
        "the producer opens a motion record");
  CHECK(gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 7U) ==
            GFX_RECORD_OK,
        "the first known field is written");
  len = gfx_record_len(&w);
  CHECK(len + 5U <= sizeof(buf), "the unknown field fits the arena");
  buf[len++] = (uint8_t)GFX_OP_STATE_HOST_ID_LABEL;
  buf[len++] = 3U; /* str8's width byte IS its byte count */
  buf[len++] = 'o';
  buf[len++] = 'l';
  buf[len++] = 'd';
  w.len = len; /* the generated writer's extent includes the skipped id */
  CHECK(gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_CURVE, 4U) ==
            GFX_RECORD_OK,
        "a later known field follows the unknown id");
  len = gfx_record_len(&w);

  CHECK(gfx_record_open(&r, buf, len) == GFX_RECORD_OK,
        "the whole record, including the unknown id, spans cleanly");
  CHECK(gfx_record_next(&r, gfx_record_motion_state_fields,
                        GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                        &width) == 1 &&
            field != NULL && field->id == GFX_OP_MOTION_STATE_ID_MOTION_SLOT &&
            gfx_record_get_u(value, width) == 7U,
        "the old reader sees the first known field");
  CHECK(gfx_record_next(&r, gfx_record_motion_state_fields,
                        GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                        &width) == 1 &&
            field == NULL && width == 3U && value != NULL &&
            value[0] == 'o' && value[1] == 'l' && value[2] == 'd',
        "an unknown id is SKIPPED by its declared width, not guessed");
  CHECK(gfx_record_next(&r, gfx_record_motion_state_fields,
                        GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                        &width) == 1 &&
            field != NULL &&
            field->id == GFX_OP_MOTION_STATE_ID_MOTION_CURVE &&
            gfx_record_get_u(value, width) == 4U,
        "the field after the skipped one is read normally");
  CHECK(gfx_record_next(&r, gfx_record_motion_state_fields,
                        GFX_RECORD_MOTION_STATE_COUNT, &field, &value,
                        &width) == 0,
        "the old reader ends at the record boundary");
}

/* The core-owned generation field was the newest id when it landed. A reader
 * that knows only ids 32..47 must skip id 48 by its generated u16 width
 * (2 bytes), then read the next field normally — the skip-safe additive
 * contract in ops.json. Its table is now a two-field prefix. */
static void check_generation_skip(void) {
  gfx_record_field old_fields[GFX_RECORD_MOTION_STATE_COUNT - 2U];
  uint8_t buf[CAP];
  gfx_record_writer w;
  gfx_record_reader r;
  const gfx_record_field *field;
  const uint8_t *value;
  uint8_t width;
  size_t len;
  size_t i;

  memcpy(old_fields, gfx_record_motion_state_fields, sizeof(old_fields));
  CHECK(gfx_record_begin_motion_state(&w, buf, sizeof(buf)) == GFX_RECORD_OK,
        "the producer opens a record with the generation field");
  CHECK(gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 9U) ==
            GFX_RECORD_OK &&
        gfx_record_put_u16(
            &w, GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_GENERATION,
            0x1234U) == GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_CURVE, 5U) ==
            GFX_RECORD_OK,
        "the generation field sits between two fields the old reader knows");
  len = gfx_record_len(&w);
  CHECK(gfx_record_open(&r, buf, len) == GFX_RECORD_OK,
        "the whole record spans cleanly at the generated width");

  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 2U,
                        &field, &value, &width) == 1 &&
            field != NULL &&
            field->id == GFX_OP_MOTION_STATE_ID_MOTION_SLOT,
        "the id-32..47 reader sees the first known field");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 2U,
                        &field, &value, &width) == 1 &&
            field == NULL && width == 2U && value != NULL &&
            value[0] == 0x34U && value[1] == 0x12U,
        "id 48 is skipped by its generated u16 width, little-endian");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 2U,
                        &field, &value, &width) == 1 &&
            field != NULL &&
            field->id == GFX_OP_MOTION_STATE_ID_MOTION_CURVE &&
            gfx_record_get_u(value, width) == 5U,
        "the field after the skipped generation is still readable");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 2U,
                        &field, &value, &width) == 0 && r.at == len,
        "the old reader ends at the record boundary");
  for (i = 0U; i < GFX_RECORD_MOTION_STATE_COUNT - 2U; ++i) {
    CHECK(old_fields[i].id == gfx_record_motion_state_fields[i].id &&
              old_fields[i].width == gfx_record_motion_state_fields[i].width,
          "the old reader's table is a prefix of the generated table");
  }
}

/* The target paired with that generation is the newest id. A reader that
 * knows ids 32..48 must skip id 49 by its generated i32 width (4 bytes), then
 * read the next field normally — the same additive, skip-safe contract. */
static void check_target_skip(void) {
  gfx_record_field old_fields[GFX_RECORD_MOTION_STATE_COUNT - 1U];
  uint8_t buf[CAP];
  gfx_record_writer w;
  gfx_record_reader r;
  const gfx_record_field *field;
  const uint8_t *value;
  uint8_t width;
  size_t len;
  size_t i;

  memcpy(old_fields, gfx_record_motion_state_fields, sizeof(old_fields));
  CHECK(gfx_record_begin_motion_state(&w, buf, sizeof(buf)) == GFX_RECORD_OK,
        "the producer opens a record with the paired target field");
  CHECK(gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_SLOT, 11U) ==
            GFX_RECORD_OK &&
        gfx_record_put_i32(
            &w, GFX_OP_MOTION_STATE_ID_MOTION_CURSOR_RESET_TARGET_Q16,
            327680) == GFX_RECORD_OK &&
        gfx_record_put_u8(&w, GFX_OP_MOTION_STATE_ID_MOTION_CURVE, 6U) ==
            GFX_RECORD_OK,
        "the paired target sits between two fields the old reader knows");
  len = gfx_record_len(&w);
  CHECK(gfx_record_open(&r, buf, len) == GFX_RECORD_OK,
        "the whole record spans cleanly at the generated width");

  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 1U,
                        &field, &value, &width) == 1 &&
            field != NULL &&
            field->id == GFX_OP_MOTION_STATE_ID_MOTION_SLOT,
        "the id-32..48 reader sees the first known field");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 1U,
                        &field, &value, &width) == 1 &&
            field == NULL && width == 4U && value != NULL &&
            value[0] == 0x00U && value[1] == 0x00U &&
            value[2] == 0x05U && value[3] == 0x00U,
        "id 49 is skipped by its generated i32 width, little-endian");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 1U,
                        &field, &value, &width) == 1 &&
            field != NULL &&
            field->id == GFX_OP_MOTION_STATE_ID_MOTION_CURVE &&
            gfx_record_get_u(value, width) == 6U,
        "the field after the skipped target is still readable");
  CHECK(gfx_record_next(&r, old_fields, GFX_RECORD_MOTION_STATE_COUNT - 1U,
                        &field, &value, &width) == 0 && r.at == len,
        "the old reader ends at the record boundary");
  for (i = 0U; i < GFX_RECORD_MOTION_STATE_COUNT - 1U; ++i) {
    CHECK(old_fields[i].id == gfx_record_motion_state_fields[i].id &&
              old_fields[i].width == gfx_record_motion_state_fields[i].width,
          "the id-32..48 reader's table is a prefix of the generated table");
  }
}

/* ---- Both dialect sweeps ------------------------------------------------- */

typedef struct {
  uint8_t opcode;
  size_t len;
} captured;

static void capture(uint8_t opcode, const uint8_t *payload, size_t len,
                    void *ctx) {
  captured *seen = (captured *)ctx;
  seen->opcode = opcode;
  seen->len = len;
  (void)payload;
}

static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int parse_hex(const char *text, uint8_t *out, size_t cap, size_t *len) {
  size_t i;
  int high = -1;

  *len = 0U;
  if (strcmp(text, "-") == 0) {
    return 1;
  }
  for (i = 0U; text[i] != '\0'; ++i) {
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
  return high < 0;
}

static const gen_layout_row *find_layout(uint8_t opcode) {
  size_t i;
  for (i = 0U; i < LAYOUT_COUNT; ++i) {
    if (g_layouts[i].opcode == opcode) {
      return &g_layouts[i];
    }
  }
  return NULL;
}

static void check_sweep_rows(void) {
  size_t i;
  int op_seen = 0;
  int layout_seen = 0;
  const gen_layout_row *layout = find_layout((uint8_t)GFX_OP_MOTION_STATE);

  for (i = 0U; i < OP_COUNT; ++i) {
    if (strcmp(g_ops[i].name, "motion_state") == 0) {
      op_seen++;
      CHECK(g_ops[i].opcode == (uint8_t)GFX_OP_MOTION_STATE &&
                strcmp(g_ops[i].kind, "state") == 0,
            "the generated op row is motion_state at the fresh opcode");
    }
    if (i < LAYOUT_COUNT && g_layouts[i].opcode == (uint8_t)GFX_OP_MOTION_STATE) {
      layout_seen++;
    }
  }
  CHECK(op_seen == 1, "the op sweep's compiled catalogue has exactly one row");
  CHECK(layout_seen == 1 && layout != NULL,
        "the layout sweep's compiled catalogue has exactly one row");
  if (layout == NULL) {
    return;
  }
  CHECK(strcmp(layout->name, "motion_state") == 0 &&
            layout->blob == (uint8_t)GFX_BLOB_TLV,
        "the generated layout classifies the op as a TLV record");
  CHECK(GFX_OP_MOTION_STATE >= (uint8_t)KDP_EXT_MIN_OPCODE,
        "the generated layout walks it in the extension range");
}

static void check_golden_row(const char *path) {
  FILE *handle = fopen(path, "r");
  char line[GOLDEN_LINE];
  char name[64];
  char expect[32];
  char payload_hex[GOLDEN_FIELD];
  char core_hex[GOLDEN_FIELD];
  char ext_hex[GOLDEN_FIELD];
  uint8_t payload[CAP];
  uint8_t core[CAP];
  uint8_t ext[CAP];
  size_t payload_len = 0U;
  size_t core_len = 0U;
  size_t ext_len = 0U;
  int row = 0;
  int code = -1;

  CHECK(handle != NULL, "the sweep golden is available to this gate");
  if (handle == NULL) {
    return;
  }
  while (fgets(line, sizeof(line), handle) != NULL) {
    if (sscanf(line, "%63s %x %31s %1023s %1023s %1023s", name, &code,
               expect, payload_hex, core_hex, ext_hex) != 6) {
      continue;
    }
    if (strcmp(name, "motion_state") == 0) {
      row++;
      break;
    }
  }
  fclose(handle);
  CHECK(row == 1, "the golden has one motion_state sweep row");
  if (row != 1) {
    return;
  }
  CHECK(code == (int)GFX_OP_MOTION_STATE,
        "the golden opcode is the generated fresh opcode");
  CHECK(strcmp(expect, "flagged-only") == 0,
        "both dialect sweeps name this record flagged-only");
  CHECK(strcmp(core_hex, "-") == 0,
        "the flag-clear side is the named TLV refusal, not a frame");
  CHECK(parse_hex(payload_hex, payload, sizeof(payload), &payload_len) == 1 &&
            parse_hex(core_hex, core, sizeof(core), &core_len) == 1 &&
            parse_hex(ext_hex, ext, sizeof(ext), &ext_len) == 1,
        "the golden fields parse");
  CHECK(payload_len > 0U && core_len == 0U && ext_len > 0U,
        "the golden carries a flagged frame and no flag-clear frame");
  if (payload_len == 0U || ext_len == 0U) {
    return;
  }
  {
    size_t end = 0U;
    gfx_record_reader r;
    CHECK(gfx_record_span(payload, payload_len, &end) == GFX_RECORD_OK &&
              end == payload_len,
          "the sweep payload is a whole generated record");
    CHECK(gfx_record_open(&r, payload, payload_len) == GFX_RECORD_OK,
          "the sweep payload opens with the generated reader");
  }

  /* Flagged writer: the same bytes the flagged half of the sweep emits. */
  {
    uint8_t frame[CAP];
    kdp_frame_writer writer;
    captured seen = {0U, 0U};
    kdp_frame_result result;
    CHECK(kdp_frame_begin(&writer, frame, sizeof(frame), (uint8_t)SWEEP_SEQ,
                          (uint8_t)KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
          "the flagged writer opens");
    CHECK(kdp_frame_append(&writer, (uint8_t)GFX_OP_MOTION_STATE, payload,
                           payload_len) == KDP_FRAME_OK &&
              kdp_frame_end(&writer) == KDP_FRAME_OK,
          "the flagged writer emits the record with its u8 extent");
    CHECK(kdp_frame_len(&writer) == ext_len &&
              memcmp(frame, ext, ext_len) == 0,
          "the emitted flagged frame is byte-identical to the golden");
    result = kdp_frame_decode(ext, ext_len, capture, &seen);
    CHECK(result.status == KDP_FRAME_OK && seen.opcode ==
              (uint8_t)GFX_OP_MOTION_STATE && seen.len == payload_len,
          "the flagged half of the sweep delivers the record once");
    CHECK(result.ext_ops == 1 && result.ext_validated == 1,
          "the flagged sweep validates the record's generated extent");
    CHECK(strcmp(kdp_frame_flag_blind(ext, ext_len),
                 "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME") == 0,
          "an old reader refuses the flagged frame by name");
  }

  /* Flag-clear writer: the other half of the sweep, a named refusal. */
  {
    uint8_t frame[CAP];
    kdp_frame_writer writer;
    CHECK(kdp_frame_begin(&writer, frame, sizeof(frame), (uint8_t)SWEEP_SEQ,
                          0U) == KDP_FRAME_OK,
          "the flag-clear writer opens");
    CHECK(kdp_frame_append(&writer, (uint8_t)GFX_OP_MOTION_STATE, payload,
                           payload_len) == KDP_FRAME_BAD_ARG,
          "the flag-clear half of the sweep refuses a TLV record by name");
    CHECK(kdp_frame_len(&writer) == (size_t)KDP_WIRE_HEADER_BYTES &&
              writer.ops == 0 && writer.dropped == 0,
          "the refused append commits nothing");
  }
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s <op-sweep.golden.txt>\n", argv[0]);
    return 2;
  }
  check_schema();
  check_walk();
  check_old_reader_skip();
  check_generation_skip();
  check_target_skip();
  check_sweep_rows();
  check_golden_row(argv[1]);
  if (failures != 0) {
    printf("motion-state-record: %d CHECK(s) failed\n", failures);
    return 1;
  }
  printf("motion-state-record: generated ids/widths, TLV walk, old-reader "
         "skip and both dialect sweeps agree\n");
  return 0;
}
