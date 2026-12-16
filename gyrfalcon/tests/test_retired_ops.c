/* test_retired_ops.c — gate `retired-opcode-refusal`.
 *
 * Wire v5 does not leave the seven ids dropped by v3/v4 unallocated: it
 * RESERVES them, and this gate proves gyrfalcon refuses every one of them BY
 * NAME in BOTH dialect walks, with the same reason KDP gives. The numbers,
 * names and replacement ops below are the old catalogue; the generated
 * GFX_RETIRED_OP_* macros must agree with them, and no active GFX_OP_ROW may
 * carry one of the numbers.
 *
 * A retired id must not be downgraded to an unknown-extension skip when flags
 * bit 0 is set, nor to an unallocated core opcode when it is clear. The whole
 * frame is refused in pass 1, before a length byte is read, so no pixel moves
 * and no op is handed to the rasteriser. `state_core` moved off sprite's
 * retired number in v5; both facts are checked against the generated table.
 */
#include <stdio.h>
#include <string.h>

#include "gate.h"
#include "gyrfalcon_ops.h"

#define FRAME_CAP 32U

typedef struct {
  uint8_t old_opcode;
  uint8_t generated_opcode;
  const char *name;
  const char *replacement;
  const char *generated_name;
  const char *generated_replacement;
} retired_row;

#define RETIRED_ROW(ident, code, name, replacement)                           \
  { (uint8_t)(code), (uint8_t)GFX_RETIRED_OP_##ident, name, replacement,      \
    GFX_RETIRED_OP_##ident##_NAME, GFX_RETIRED_OP_##ident##_REPLACEMENT }

/* The pre-v3/v4 authoritative catalogue: text, blit, pen_rect, pen_disc,
 * text_angle, text_styled and sprite. The generated macros are the v5 view of
 * exactly these rows. */
static const retired_row g_retired[] = {
#define GFX_RETIRED_ROW(ident, name, replacement)                              \
  {(uint8_t)(ident), (uint8_t)(ident), (name), (replacement),                \
   (ident##_NAME), (ident##_REPLACEMENT)},
  GFX_RETIRED_OPS
#undef GFX_RETIRED_ROW
};

#define RETIRED_COUNT (sizeof(g_retired) / sizeof(g_retired[0]))

/* The ACTIVE catalogue is compiled from the generated table, not retyped, so
 * a retired number that is ever reissued catches this gate. */
typedef struct {
  uint8_t opcode;
} active_row;

static const active_row g_active[] = {
#define GFX_OP_ROW(name, ident, opcode, kind, wasm, sig, engine)              \
  {(uint8_t)(opcode)},
#define GFX_FIELD_ROW(op, type, field, bytes, signed) /* no fields here */
#define GFX_RECORD_ROW(op, id, field, type, bytes, self) /* no records here */
#include "ops_table.inc"
#undef GFX_RECORD_ROW
#undef GFX_FIELD_ROW
#undef GFX_OP_ROW
};

#define ACTIVE_COUNT (sizeof(g_active) / sizeof(g_active[0]))

/* A minimal, CRC-correct v5 frame whose one content op is the retired id. */
static size_t build_frame(uint8_t *frame, uint8_t opcode, uint8_t flags) {
  size_t at = (size_t)GFX_WIRE_HEADER_BYTES;
  uint16_t crc;

  frame[GFX_WIRE_HDR_VERSION] = (uint8_t)GFX_WIRE_VERSION;
  frame[GFX_WIRE_HDR_FRAME_SEQ] = 0x11U;
  frame[GFX_WIRE_HDR_CHUNK_INDEX] = 0U;
  frame[GFX_WIRE_HDR_CHUNK_COUNT] = 1U;
  frame[GFX_WIRE_HDR_FLAGS] = flags;
  frame[GFX_WIRE_HDR_RESERVED] = 0U;
  frame[at++] = opcode;
  crc = gfx_crc16(frame + GFX_CRC_OFFSET(flags),
                  at - GFX_CRC_OFFSET(flags));
  frame[at++] = (uint8_t)GFX_OP_END_FRAME;
  frame[at++] = (uint8_t)(crc & 0xFFU);
  frame[at++] = (uint8_t)(crc >> 8);
  return at;
}

static void check_row(const retired_row *row) {
  size_t i;
  size_t flags;
  const gfx_op_layout *owner = gfx_op_layout_find(row->generated_opcode);
  const char *canonical;

  /* Wire v7 removed the in-place amendment: 0x0D is retired twice and active
   * rect moved to 0x13. The first generated row (rect_v6) names the refusal;
   * fill_rect_v6 stays in the catalogue as v6 provenance. */
  CHECK(owner == NULL, "no retired number is shadowed by an active row");
  canonical = gfx_op_retired_name(row->generated_opcode);
  CHECK(canonical != NULL, "every retired number has a generated name");
  if (canonical != NULL && strcmp(canonical, row->name) != 0) {
    CHECK(row->generated_opcode == (uint8_t)GFX_RETIRED_OP_RECT_V6 &&
              strcmp(row->name, "fill_rect_v6") == 0 &&
              strcmp(canonical, "rect_v6") == 0,
          "a shared retired number names its newest retirement");
  }

  CHECK(row->old_opcode == row->generated_opcode,
        "the generated retired opcode is the old catalogue number");
  CHECK(strcmp(row->name, row->generated_name) == 0,
        "the generated retired name is the old op's name");
  CHECK(strcmp(row->replacement, row->generated_replacement) == 0,
        "the generated replacement is the op that absorbed it");
  CHECK(strcmp(gfx_op_retired_name(row->generated_opcode), canonical) == 0,
        "the executor names the retired op from the generated catalogue");
  CHECK(strcmp(gfx_op_retired_replacement(row->generated_opcode),
               row->replacement) == 0,
        "and names the replacement without a hand-mirrored table");
  CHECK(strcmp(gfx_op_unsupported_reason(row->generated_opcode),
               GFX_EXEC_RETIRED_REASON) == 0,
        "its reason is KDP's reason, byte for byte");
  CHECK(gfx_op_supported(row->generated_opcode) == 0,
        "a retired id is not a supported opcode");
  CHECK(gfx_op_layout_find(row->generated_opcode) == NULL,
        "and it is not an active row in the generated layout table");
  for (i = 0U; i < ACTIVE_COUNT; ++i) {
    CHECK(g_active[i].opcode != row->generated_opcode,
          "no active wire op reuses this retired number");
  }

  for (flags = 0U; flags < 2U; ++flags) {
    uint8_t dialect = (flags == 0U) ? 0U : (uint8_t)GFX_KDP_EXT_FLAG;
    uint8_t frame[FRAME_CAP];
    size_t len = build_frame(frame, row->generated_opcode, dialect);
    lk_ccanvas canvas;
    uint8_t work[LK_COLOR_WORK_BYTES];
    uint8_t before[LK_COLOR_WORK_BYTES];
    gfx_exec_result result;

    memset(work, 0, sizeof(work));
    c_init(&canvas, work, NULL, LK_COLOR_W, LK_COLOR_H);
    memcpy(before, work, sizeof(work));
    result = gfx_exec_frame(&canvas, frame, len);
    CHECK(result.status == GFX_EXEC_RETIRED_OPCODE,
          "a retired id is refused in both dialect walks");
    CHECK(result.opcode == row->generated_opcode &&
              result.offset == (size_t)GFX_WIRE_HEADER_BYTES,
          "the refusal locates the reserved id in the frame");
    CHECK(result.ops_seen == 0 && result.ops_drawn == 0 &&
              result.ops_skipped == 0,
          "no op is seen, drawn or skipped as an unknown extension");
    CHECK(strcmp(gfx_op_retired_name(result.opcode), canonical) == 0,
          "the refusal can be NAMED from the result's opcode");
    CHECK(strcmp(gfx_op_unsupported_reason(result.opcode),
                 GFX_EXEC_RETIRED_REASON) == 0,
          "and its reason is KDP's KDP_RETIRED_OPCODE");
    CHECK(memcmp(before, work, sizeof(work)) == 0,
          "a retired frame paints no pixel at all");
  }
}

int main(void) {
  size_t i;

  CHECK(RETIRED_COUNT == 33U,
        "all 33 retired rows are named and reserved (v7 adds rect_v6 at 0x0D)");
  CHECK((uint8_t)GFX_OP_RECT == 0x13U &&
            (uint8_t)GFX_RETIRED_OP_RECT_V6 == 0x0DU,
        "active rect moved to 0x13 and 0x0D stays retired");
  CHECK((uint8_t)GFX_OP_STATE_CORE != (uint8_t)GFX_RETIRED_OP_SPRITE,
        "state_core no longer reuses sprite's retired number");
  CHECK((uint8_t)GFX_OP_STATE_CORE == 0xCDU,
        "state_core is the v5 number, not the old one");
  for (i = 0U; i < RETIRED_COUNT; ++i) {
    check_row(&g_retired[i]);
  }
  return gate_finish("retired-opcode-refusal");
}
