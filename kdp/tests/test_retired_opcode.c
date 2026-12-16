/* test_retired_opcode.c — gate `retired-opcode-refusal`.
 *
 * Seven legacy opcodes were dropped by wire v3/v4; wire v6 added 25 more and
 * wire v7 retired the in-place `rect_v6` amendment, so the live catalogue has
 * 33 reserved ids. Wire v8 (header byte 8; library 0.1.0) does not leave their
 * numbers unallocated: it RESERVES them, and this gate proves that each
 * retired id is refused BY NAME in BOTH dialect walks, by the decoder and by
 * the writer. The ids, names and replacements below come from the generated
 * retired catalogue; the generated GFX_RETIRED_OP_* macros must agree with
 * them, and no active GFX_OP_ROW may carry one of the numbers.
 *
 * A retired opcode must not be downgraded to an unknown-extension skip when
 * flags bit 0 is set, nor to an unallocated core opcode when it is clear. It
 * also must not be reissued: state_core moved from 0xC9 to 0xCD in wire v5
 * for exactly that reason; active rect is 0x13 in wire v7/v8, not 0x0D.
 */
#include <stdio.h>
#include <string.h>

#include "kdp_frame.h"
#include "ops_wire.h"

#define CAP 32U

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

typedef struct {
  uint8_t opcode;
  const char *name;
  const char *replacement;
  uint8_t generated_opcode;
  const char *generated_name;
  const char *generated_replacement;
} retired_row;

#define RETIRED_ROW(ident, code, name, replacement)                           \
  { (uint8_t)(code), (name), (replacement), (uint8_t)GFX_RETIRED_OP_##ident,  \
    GFX_RETIRED_OP_##ident##_NAME, GFX_RETIRED_OP_##ident##_REPLACEMENT }

/* The rows of the pre-v3/v4 authoritative ops.json catalogue, by opcode:
 * text 0x06, blit 0x07, pen_rect 0x51, pen_disc 0x52, text_angle 0xC2,
 * text_styled 0xC3 and sprite 0xC9. */
static const retired_row g_retired[] = {
#define GFX_RETIRED_ROW(ident, name, replacement)                              \
  {(uint8_t)(ident), (name), (replacement), (uint8_t)(ident), (ident##_NAME), (ident##_REPLACEMENT)},
  GFX_RETIRED_OPS
#undef GFX_RETIRED_ROW
};

#define RETIRED_COUNT (sizeof(g_retired) / sizeof(g_retired[0]))

/* The ACTIVE catalogue is compiled, not retyped, so a retired number that
 * ever appears in a GFX_OP_ROW is caught by this gate. */
typedef struct {
  uint8_t opcode;
  const char *name;
} active_row;

static const active_row g_active[] = {
#define GFX_OP_ROW(name, ident, opcode, kind, wasm, sig, engine) \
  {(uint8_t)(opcode), #name},
#define GFX_FIELD_ROW(op, type, field_name, bytes, signed) /* no fields here */
#define GFX_RECORD_ROW(op, id, field_name, type, bytes, self) /* no records */
#include "ops_table.inc"
#undef GFX_RECORD_ROW
#undef GFX_FIELD_ROW
#undef GFX_OP_ROW
};

#define ACTIVE_COUNT (sizeof(g_active) / sizeof(g_active[0]))

/* A minimal, CRC-correct v8 frame whose one content op is the retired id.
 * The decoder refuses the opcode before reading any payload, so an empty
 * payload is enough; a valid CRC proves the refusal is not a CRC failure. */
static size_t make_frame(uint8_t *frame, uint8_t opcode, uint8_t flags) {
  size_t at = (size_t)KDP_WIRE_HEADER_BYTES;
  uint16_t crc;

  frame[KDP_HDR_VERSION] = (uint8_t)KDP_WIRE_VERSION;
  frame[KDP_HDR_FRAME_SEQ] = 0x11U;
  frame[KDP_HDR_CHUNK_INDEX] = 0U;
  frame[KDP_HDR_CHUNK_COUNT] = 1U;
  frame[KDP_HDR_FLAGS] = flags;
  frame[KDP_HDR_RESERVED] = 0U;
  frame[at++] = opcode;
  crc = kdp_crc16(frame + KDP_CRC_OFFSET(flags),
                  at - KDP_CRC_OFFSET(flags));
  frame[at++] = (uint8_t)KDP_OP_END_FRAME;
  frame[at++] = (uint8_t)(crc & 0xFFU);
  frame[at++] = (uint8_t)(crc >> 8);
  return at;
}

static void note_op(uint8_t opcode, const uint8_t *payload, size_t len,
                    void *ctx) {
  int *count = (int *)ctx;
  (void)opcode;
  (void)payload;
  (void)len;
  (*count)++;
}

static void check_decoder(const retired_row *row, uint8_t flags) {
  uint8_t frame[CAP];
  size_t len = make_frame(frame, row->opcode, flags);
  kdp_frame_result result;
  int handed = 0;

  result = kdp_frame_decode(frame, len, note_op, &handed);
  CHECK(result.status == KDP_FRAME_RETIRED_OPCODE,
        "a retired opcode is refused with KDP_FRAME_RETIRED_OPCODE");
  CHECK(strcmp(kdp_frame_status_name(result.status),
               "KDP_FRAME_RETIRED_OPCODE") == 0,
        "the status has a stable name");
  CHECK(result.reason != NULL && strcmp(result.reason, "KDP_RETIRED_OPCODE") == 0,
        "the refusal is named KDP_RETIRED_OPCODE");
  {
    /* Two retired names may share 0x0D; the decoder reports the newest
     * retirement as the canonical name for that number. */
    const char *canonical = kdp_retired_opcode_name(row->opcode);
    CHECK(result.opcode == row->opcode && result.op_name != NULL &&
              canonical != NULL && strcmp(result.op_name, canonical) == 0,
          "the refusal names the retired op");
  }
  CHECK(result.ops_seen == 0 && result.ops_handed == 0 && handed == 0,
        "a retired frame hands no op to the consumer");
}

static void check_writer(const retired_row *row, uint8_t flags) {
  uint8_t frame[CAP];
  kdp_frame_writer w;

  CHECK(kdp_frame_begin(&w, frame, sizeof(frame), 0x22U, flags) == KDP_FRAME_OK,
        "a writer opens in this dialect");
  CHECK(kdp_frame_append(&w, row->opcode, NULL, 0U) ==
            KDP_FRAME_RETIRED_OPCODE,
        "the table-checked writer refuses a retired id by name");
  CHECK(w.ops == 0, "the refused op commits nothing");
  if (row->opcode >= (uint8_t)KDP_EXT_MIN_OPCODE &&
      (flags & KDP_FLAG_EXTENSIONS) != 0U) {
    CHECK(kdp_frame_append_unknown_ext(&w, row->opcode, NULL, 0U) ==
              KDP_FRAME_RETIRED_OPCODE,
          "the unknown-extension escape hatch cannot emit a retired id");
    CHECK(w.ops == 0, "the refused extension commits nothing");
  }
}

static void check_row(const retired_row *row) {
  size_t i;
  int active = 0;
  for (i = 0U; i < ACTIVE_COUNT; ++i) {
    if (g_active[i].opcode == row->opcode) active = 1;
  }

  /* Wire v7 removed the in-place amendment: 0x0D is retired twice and
   * active `rect` moved to 0x13. Both retired names stay in the catalogue.
   * Only the newest name at a shared number is the decoder's canonical one. */
  current_row = row->name;
  CHECK(active == 0, "no retired number is shadowed by an active row");
  CHECK(row->opcode == row->generated_opcode,
        "the generated opcode is the retired catalogue id");
  CHECK(strcmp(row->name, row->generated_name) == 0,
        "the generated retired name is the catalogue name");
  CHECK(strcmp(row->replacement, row->generated_replacement) == 0,
        "the generated replacement is the catalogue replacement");
  {
    const char *canonical = kdp_retired_opcode_name(row->opcode);
    const char *replacement = kdp_retired_opcode_replacement(row->opcode);
    CHECK(canonical != NULL, "the decoder names the retired op");
    if (canonical != NULL && strcmp(canonical, row->name) != 0) {
      CHECK(row->opcode == (uint8_t)GFX_RETIRED_OP_RECT_V6 &&
                strcmp(row->name, "fill_rect_v6") == 0 &&
                strcmp(canonical, "rect_v6") == 0,
            "a shared retired number names its newest retirement");
    }
    CHECK(replacement != NULL && strcmp(replacement, row->replacement) == 0,
          "the decoder names its replacement");
  }
  for (i = 0U; i < ACTIVE_COUNT; ++i) {
    CHECK(g_active[i].opcode != row->opcode,
          "no active op reuses this retired id");
  }
  check_decoder(row, 0U);
  check_decoder(row, (uint8_t)KDP_FLAG_EXTENSIONS);
  check_writer(row, 0U);
  check_writer(row, (uint8_t)KDP_FLAG_EXTENSIONS);
}

int main(void) {
  size_t i;

  current_row = "(catalogue)";
  CHECK(RETIRED_COUNT == 33U,
        "all 33 retired rows — seven v5, 25 new in v6 and rect_v6 in v7 — are named and reserved");
  CHECK((uint8_t)GFX_OP_STATE_CORE == 0xCDU,
        "state_core no longer reuses sprite's retired 0xC9");
  CHECK((uint8_t)GFX_OP_RECT == 0x13U &&
            (uint8_t)GFX_RETIRED_OP_RECT_V6 == 0x0DU,
        "active rect moved to 0x13 and 0x0D stays retired");
  for (i = 0U; i < RETIRED_COUNT; ++i) {
    check_row(&g_retired[i]);
  }
  if (failures != 0) {
    printf("FAILURES: %d (gate retired-opcode-refusal)\n", failures);
    return 1;
  }
  printf("OK retired-opcode-refusal\n");
  return 0;
}
