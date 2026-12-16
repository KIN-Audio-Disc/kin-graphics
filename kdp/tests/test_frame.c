/* test_frame.c — gate `frame-dialect`.
 *
 * Known-answer gate for the two walks, with no renderer linked. Live
 * identity: wire header byte 8; library 0.1.0 (independent axes).
 *  1. the committed flag-clear core vectors are reproduced and decoded with
 *     their original bytes and CRC untouched;
 *  2. flagged extension vectors carry a generated u8 length that the table
 *     validates, and the CRC covers that length byte;
 *  3. a table length mismatch, and extension bytes too short to table-check,
 *     refuse the WHOLE frame by name with no op handed to the consumer;
 *  4. an unknown extension is skipped by name and the rest of the frame runs;
 *  5. a flag-blind decoder refuses every flagged frame by name, not by guess;
 *  6. one flipped CRC-covered payload byte is refused by name, with no op
 *     delivered, even though the frame's layout is otherwise unchanged.
 */
#include <stdio.h>
#include <string.h>

#include "kdp_frame.h"
#include "ops_wire.h"

#define CAP 512
#define KDP_OP_LOG_I32 0xFFU /* the table's no-wire wasm sentinel */

static int failures = 0;

#define CHECK(cond, msg)                                                      \
  do {                                                                        \
    if (!(cond)) {                                                            \
      printf("CHECK FAILED: %s [%s:%d]\n", (msg), __FILE__, __LINE__);        \
      failures++;                                                             \
    }                                                                         \
  } while (0)

/* Committed v8 core/scene byte streams. Wire v8 header byte 8; `rect` moved
 * to 0x13 with a 9-byte payload (the zero u32 reserved word is gone) and text
 * carries Q8 size, BAM16 angle and the pinned 12-byte shadow record. The CRC
 * covers only the payload in a flag-clear frame; flagged vectors additionally
 * authenticate the header. v7 and older frames are refused by BAD_VERSION. */
static const char k_core_hex[] =
    "08 03 00 01 00 00 01 41 08 0c 01 ff 00 00 ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 13 0a 00 14 00 1e 00 28 00 00 0c 01 00 ff 00 ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 4d 78 00 78 00 28 00 28 00 0c 01 ff 00 ff ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 11 3c 00 3c 00 b4 00 3c 00 78 00 aa 00 0c 01 00 ff ff ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 13 96 00 14 00 3c 00 28 00 0c 0c 03 00 ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 10 0a 00 0a 00 c8 00 64 00 0c 03 ff ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 d0 14 00 c8 00 00 00 08 00 00 00 07 00 00 00 00 00 4b 49 4e 20 6f 70 73 0c 01 ff ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 40 00 00 00 00 78 00 78 00 0c 01 42 41 42 ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 13 00 00 00 00 f0 00 f0 00 00 41 0c 01 ff ff 00 ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 13 c8 00 c8 00 14 00 14 00 00 00 1e fb";

static const char k_scene_hex[] =
    "08 03 00 01 00 00 01 41 08 0c 01 ff 00 00 ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 13 0a 00 14 00 1e 00 28 00 00 0c 01 00 ff 00 ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 4d 78 00 78 00 28 00 28 00 0c 01 ff 00 ff ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 11 3c 00 3c 00 b4 00 3c 00 78 00 aa 00 0c 01 00 ff ff ff 00 00 00 ff 00 00 00 ff 00 00 00 00 01 13 96 00 14 00 3c 00 28 00 0c 0c 03 00 ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 10 0a 00 0a 00 c8 00 64 00 0c 03 ff ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 d0 14 00 c8 00 00 00 08 00 00 00 07 00 00 00 00 00 4b 49 4e 20 6f 70 73 12 78 00 78 00 3c 00 00 20 00 10 80 01 07 0c 01 ff ff ff ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 40 00 00 00 00 78 00 78 00 0c 01 42 41 42 ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 13 00 00 00 00 f0 00 f0 00 00 41 0c 01 ff ff 00 ff 00 00 ff ff 00 00 00 ff 01 00 00 00 01 13 c8 00 c8 00 14 00 14 00 00 00 f1 b5";

/* Known-answer flagged frames. The length byte after 0xC7 is the generated
 * GFX_OP_POINT_EXT_LENGTH (8); the CRC covers it. A flagged frame's CRC
 * also covers the 6-byte header (KDP_CRC_OFFSET): the flag picks the walk, so
 * leaving it outside would let one flipped bit re-parse a CRC-valid frame. */
static const char k_flagged_ext_hex[] =
    "08 07 00 01 01 00 01 41 08 d2 04 0a 00 14 00 00 df 0a";
static const char k_unknown_skip_hex[] =
    "08 08 00 01 01 00 d2 04 0a 00 14 00 fe 03 de ad be 01 1e 00 00 91 6e";
static const char k_bad_length_hex[] =
    "08 09 00 01 01 00 01 41 08 d2 03 0a 00 14 00 00 07 8d";
static const char k_unvalidatable_hex[] =
    "08 0a 00 01 01 00 d3 01 00 00 f5 40";

static size_t parse_hex(const char *text, uint8_t *out, size_t cap) {
  size_t n = 0U;
  int high = -1;
  const unsigned char *p = (const unsigned char *)text;

  for (; *p != 0U; ++p) {
    int v;
    unsigned char c = *p;
    if (c == '#') {
      while (*p != 0U && *p != '\n') {
        ++p;
      }
      continue;
    }
    if (c >= '0' && c <= '9') {
      v = (int)(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      v = (int)(c - 'a') + 10;
    } else if (c >= 'A' && c <= 'F') {
      v = (int)(c - 'A') + 10;
    } else {
      continue; /* whitespace */
    }
    if (high < 0) {
      high = v;
    } else if (n < cap) {
      out[n++] = (uint8_t)((high << 4) | v);
      high = -1;
    }
  }
  return n;
}

static void put_u16(uint8_t *p, unsigned v) {
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

/* ---- The op callback: what a consumer is (and is not) handed ------------- */

typedef struct {
  uint8_t opcodes[32];
  size_t lengths[32];
  int count;
} seen_ops;

static void note_op(uint8_t opcode, const uint8_t *payload, size_t len,
                    void *ctx) {
  seen_ops *seen = (seen_ops *)ctx;
  (void)payload;
  if (seen->count < (int)(sizeof(seen->opcodes) / sizeof(seen->opcodes[0]))) {
    seen->opcodes[seen->count] = opcode;
    seen->lengths[seen->count] = len;
  }
  seen->count++;
}

/* ---- 1. committed flag-clear vectors ----------------------------------- */

static void check_committed_vector(const char *what, const char *hex,
                                   int expected_ops) {
  uint8_t frame[CAP];
  size_t len = parse_hex(hex, frame, sizeof(frame));
  kdp_frame_result result;
  seen_ops seen;
  uint8_t flagged[CAP];
  kdp_frame_result flagged_result;
  uint16_t crc;

  memset(&seen, 0, sizeof(seen));
  CHECK(len > 0U && len <= sizeof(frame), "the vector parses into the arena");
  CHECK(len > (size_t)KDP_FRAME_MIN_BYTES,
        "a committed vector is longer than a bare frame");
  if (len <= (size_t)KDP_FRAME_MIN_BYTES) {
    return;
  }
  CHECK(frame[KDP_HDR_VERSION] == (uint8_t)KDP_WIRE_VERSION,
        "the committed vector is the current wire version");
  CHECK(frame[KDP_HDR_FLAGS] == 0U,
        "the committed vector has flags bit 0 clear");

  crc = (uint16_t)((uint16_t)frame[len - 2U] |
                   (uint16_t)((uint16_t)frame[len - 1U] << 8));
  CHECK(crc == kdp_crc16(frame + KDP_WIRE_HEADER_BYTES,
                         len - (size_t)KDP_WIRE_HEADER_BYTES - 3U),
        "the committed vector's CRC still covers exactly the payload bytes");

  result = kdp_frame_decode(frame, len, note_op, &seen);
  CHECK(result.status == KDP_FRAME_OK, what);
  CHECK(result.flags == 0U && result.ext_ops == 0 && result.ops_skipped == 0,
        "a flag-clear vector walks fixed core ops only");
  CHECK(result.ops_seen == expected_ops && result.ops_handed == expected_ops &&
        seen.count == expected_ops,
        "every content op of the committed vector is decoded once");
  CHECK(kdp_frame_flag_blind(frame, len) == NULL,
        "a flag-blind decoder accepts a flag-clear frame");

  /* The dialect flag is INSIDE the CRC for a flagged frame: flipping only the
   * flag makes the decoder verify a range the stored CRC was not computed over,
   * so the frame is refused instead of re-parsed. Before this row existed, the
   * flip kept the bytes valid and a corrupted flag silently changed the walk. */
  memcpy(flagged, frame, len);
  flagged[KDP_HDR_FLAGS] = (uint8_t)KDP_FLAG_EXTENSIONS;
  memset(&seen, 0, sizeof(seen));
  flagged_result = kdp_frame_decode(flagged, len, note_op, &seen);
  /* A flipped flag must never re-parse into a different picture. Since v4 the
   * core vector carries text_run (0xCC), an EXTENSION op, so the extended walk
   * reads a length byte the flag-clear frame never wrote and refuses sooner
   * than the CRC — a named refusal either way, and the CRC still covers the
   * header when the walk does survive to it. The invariant is unchanged: no op
   * reaches the consumer. */
  CHECK(flagged_result.status != KDP_FRAME_OK && flagged_result.reason != NULL,
        "a flipped dialect flag is refused, not silently re-parsed");
  CHECK(seen.count == 0,
        "a refused flag flip hands no op to the consumer");
  CHECK(strcmp(kdp_frame_flag_blind(flagged, len),
               "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME") == 0,
        "a flag-blind decoder refuses a flagged frame BY NAME");
}

/* ---- 2. CRC known answer ------------------------------------------------ */

static void test_crc(void) {
  static const char digits[] = "123456789";
  CHECK(kdp_crc16((const uint8_t *)digits, sizeof(digits) - 1U) == 0x29B1U,
        "CRC-16/CCITT-FALSE known answer is 0x29B1");
}

/* ---- 3. generated extension lengths, emission and validation ----------- */

static void test_flagged_frame(void) {
  uint8_t frame[CAP];
  uint8_t emitted[CAP];
  size_t len = parse_hex(k_flagged_ext_hex, frame, sizeof(frame));
  kdp_frame_result result;
  seen_ops seen;
  kdp_frame_writer w;
  uint8_t clear_payload[GFX_OP_CLEAR_PAYLOAD];
  uint8_t point_payload[GFX_OP_POINT_PAYLOAD];

  CHECK(GFX_OP_POINT_EXT_LENGTH == GFX_OP_POINT_PAYLOAD,
        "the generated extension length is the table's payload byte count");
  CHECK(GFX_OP_POINT_EXT_LENGTH == 4U,
        "the pinned extension length is 4 bytes");
  CHECK(GFX_OP_INPUT_DESC_EXT_LENGTH == 5U &&
        GFX_OP_TEXT_EXT_LENGTH(3U) == 19U,
        "the generator derives fixed and blob extension lengths from the table");

  memset(&seen, 0, sizeof(seen));
  result = kdp_frame_decode(frame, len, note_op, &seen);
  CHECK(result.status == KDP_FRAME_OK, "the flagged extension vector decodes");
  CHECK(result.flags == KDP_FLAG_EXTENSIONS && result.ext_ops == 1 &&
        result.ext_validated == 1 && result.ops_skipped == 0,
        "a known extension's generated length is validated against the table");
  CHECK(result.ops_seen == 2 && result.ops_handed == 2 && seen.count == 2,
        "the core op and the extension op are both handed to the consumer");
  CHECK(seen.opcodes[0] == (uint8_t)GFX_OP_CLEAR &&
        seen.lengths[0] == GFX_OP_CLEAR_PAYLOAD,
        "the core op keeps its fixed payload");
  CHECK(seen.opcodes[1] == (uint8_t)GFX_OP_POINT &&
        seen.lengths[1] == GFX_OP_POINT_EXT_LENGTH,
        "the extension callback sees payload bytes without the length byte");
  CHECK(strcmp(kdp_frame_flag_blind(frame, len),
               "KDP_FLAG_BLIND_REFUSED_FLAGGED_FRAME") == 0,
        "a flagged extension frame is refused by name by a flag-blind decoder");

  /* Emit the same picture with kdp. The writer takes only table payload bytes;
   * it writes the generated length itself. */
  CHECK(kdp_frame_begin(&w, emitted, sizeof(emitted), 0x07U,
                        KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "a flagged frame begins");
  clear_payload[0] = 0x41U;
  clear_payload[1] = 0x08U;
  put_u16(point_payload + GFX_OP_POINT_X_OFF, 10U);
  put_u16(point_payload + GFX_OP_POINT_Y_OFF, 20U);
  CHECK(kdp_frame_append(&w, (uint8_t)GFX_OP_CLEAR, clear_payload,
                         sizeof(clear_payload)) == KDP_FRAME_OK,
        "the core op is appended");
  CHECK(kdp_frame_append(&w, (uint8_t)GFX_OP_POINT, point_payload,
                         sizeof(point_payload)) == KDP_FRAME_OK,
        "the extension op is appended without a caller-written length");
  CHECK(kdp_frame_end(&w) == KDP_FRAME_OK, "the flagged frame closes");
  CHECK(kdp_frame_len(&w) == len && memcmp(emitted, frame, len) == 0,
        "kdp emission reproduces the flagged vector byte for byte");
}

/* ---- 4. named refusals -------------------------------------------------- */

static void expect_named_refusal(const char *what, const char *hex,
                                 kdp_frame_status want, const char *status_name,
                                 const char *reason) {
  uint8_t frame[CAP];
  size_t len = parse_hex(hex, frame, sizeof(frame));
  kdp_frame_result result;
  seen_ops seen;

  memset(&seen, 0, sizeof(seen));
  result = kdp_frame_decode(frame, len, note_op, &seen);
  CHECK(result.status == want, what);
  if (result.reason == NULL || strcmp(result.reason, reason) != 0) {
    fprintf(stderr, "  refusal name for [%s]: got `%s`, want `%s`\n", what,
            result.reason == NULL ? "(null)" : result.reason, reason);
  }
  CHECK(result.reason != NULL && strcmp(result.reason, reason) == 0,
        "the refusal carries its own name");
  CHECK(strcmp(kdp_frame_status_name(result.status), status_name) == 0,
        "the status name agrees with the named refusal");
  CHECK(seen.count == 0 && result.ops_handed == 0,
        "a refused frame hands no op to the consumer");
}

static void test_refusals(void) {
  expect_named_refusal(
      "a known extension whose length does not match the table is refused",
      k_bad_length_hex, KDP_FRAME_EXT_LENGTH_MISMATCH,
      "KDP_FRAME_EXT_LENGTH_MISMATCH", "KDP_EXT_LENGTH_MISMATCH");
  expect_named_refusal(
      "extension bytes too short for a table length check are refused",
      k_unvalidatable_hex, KDP_FRAME_EXT_UNVALIDATABLE,
      "KDP_FRAME_EXT_UNVALIDATABLE", "KDP_EXT_LENGTH_UNVALIDATABLE");

  /* The rest of the vocabulary. Each name is implemented; before these rows a
   * frame could take the wrong branch and still paint, because only the two
   * extension-length names above were asserted.
   *
   * A MINIMUM frame is 9 bytes: header + END_FRAME + CRC. */
  expect_named_refusal("fewer bytes than a frame is refused",
                       "06 07 00 01 00 00 00 00",
                       KDP_FRAME_TOO_SHORT, "KDP_FRAME_TOO_SHORT",
                       "KDP_FRAME_TOO_SHORT");
  expect_named_refusal("a version that is not the wire version is refused",
                       "02 07 00 01 00 00 00 00 00",
                       KDP_FRAME_BAD_VERSION, "KDP_FRAME_BAD_VERSION",
                       "KDP_FRAME_BAD_VERSION");
  expect_named_refusal("a v4 frame from before the retirement is refused",
                       "04 07 00 01 00 00 00 00 00",
                       KDP_FRAME_BAD_VERSION, "KDP_FRAME_BAD_VERSION",
                       "KDP_FRAME_BAD_VERSION");
  expect_named_refusal("a flag bit outside bit 0 is refused",
                       "08 07 00 01 02 00 00 00 00", KDP_FRAME_BAD_FLAGS,
                       "KDP_FRAME_BAD_FLAGS", "KDP_FRAME_BAD_FLAGS");
  expect_named_refusal("a nonzero reserved byte is refused",
                       "08 07 00 01 00 01 00 00 00", KDP_FRAME_BAD_FLAGS,
                       "KDP_FRAME_BAD_FLAGS", "KDP_FRAME_BAD_FLAGS");
  expect_named_refusal("a frame declaring a chunk split is refused",
                       "08 07 00 02 00 00 00 00 00",
                       KDP_FRAME_CHUNKED_UNSUPPORTED,
                       "KDP_FRAME_CHUNKED_UNSUPPORTED",
                       "KDP_FRAME_CHUNKED_UNSUPPORTED");
  expect_named_refusal("a nonzero chunk index is refused",
                       "08 07 01 02 00 00 00 00 00",
                       KDP_FRAME_CHUNKED_UNSUPPORTED,
                       "KDP_FRAME_CHUNKED_UNSUPPORTED",
                       "KDP_FRAME_CHUNKED_UNSUPPORTED");
  expect_named_refusal("bytes after END_FRAME are refused",
                       "08 07 00 01 00 00 00 00 00 41",
                       KDP_FRAME_MALFORMED, "KDP_FRAME_MALFORMED",
                       "KDP_END_FRAME_NOT_LAST");
  /* 0xFE is an unallocated extension, NOT one of the 33 reserved retired ids
   * (seven of which originated in wire v5), which have their own named status
   * in retired-opcode-refusal. */
  expect_named_refusal(
      "a flagged extension with no length byte is refused",
      "08 07 00 01 01 00 01 41 08 fe", KDP_FRAME_MALFORMED,
      "KDP_FRAME_MALFORMED", "KDP_EXT_MISSING_LENGTH");
  expect_named_refusal("an unknown extension longer than the frame is refused",
                       "08 07 00 01 01 00 fe 05 aa bb", KDP_FRAME_MALFORMED,
                       "KDP_FRAME_MALFORMED", "KDP_UNKNOWN_EXT_TRUNCATED");
  expect_named_refusal("an unallocated core opcode is refused",
                       "08 07 00 01 00 00 20 00 00", KDP_FRAME_MALFORMED,
                       "KDP_FRAME_MALFORMED", "KDP_UNKNOWN_CORE_OPCODE");
  expect_named_refusal("a payload that runs past the frame is refused",
                       /* gradient_linear 0x09 is the surviving core op with text's old 7-byte
       * fixed payload, so the same truncated tail still proves the walk refuses
       * a payload that runs past the frame instead of reading the CRC as ink. */
      "08 07 00 01 00 00 09 0a 00 14 00 01 02 34 12 a0 31",
                       KDP_FRAME_MALFORMED, "KDP_FRAME_MALFORMED",
                       "KDP_TRUNCATED_PAYLOAD");
  expect_named_refusal("a frame without END_FRAME is refused",
                       "08 07 00 01 00 00 01 41 08", KDP_FRAME_MALFORMED,
                       "KDP_FRAME_MALFORMED", "KDP_MISSING_END_FRAME");
}

/* The one refusal that belongs to the WRITER: a flagged frame's length byte is a
 * u8, so an op whose whole payload needs more than 255 bytes cannot be
 * described and is dropped whole rather than emitted truncated. */
static void test_ext_too_long(void) {
  uint8_t frame[CAP];
  uint8_t payload[256];
  kdp_frame_writer w;

  memset(payload, 'A', sizeof(payload));
  CHECK(kdp_frame_begin(&w, frame, sizeof(frame), 11u,
                        KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "a flagged frame begins");
  /* text_run's fixed part is 13 bytes and its length field is byte 12, so a
   * WELL-FORMED 245-byte payload says 232 there and a 256-byte one says 243 -
   * both derived from GFX_OP_TEXT_PAYLOAD, never typed as a constant. */
  payload[GFX_OP_TEXT_N_OFF] =
      (uint8_t)(245u - GFX_OP_TEXT_PAYLOAD);
  CHECK(kdp_frame_append(&w, (uint8_t)GFX_OP_TEXT, payload, 245u) ==
            KDP_FRAME_OK,
        "an extension payload of 245 bytes still fits the u8 length");
  payload[GFX_OP_TEXT_N_OFF] =
      (uint8_t)(256u - GFX_OP_TEXT_PAYLOAD);
  CHECK(kdp_frame_append(&w, (uint8_t)GFX_OP_TEXT, payload, 256u) ==
            KDP_FRAME_EXT_TOO_LONG,
        "a 256-byte extension payload is refused as too long for the u8");
  CHECK(kdp_frame_set_chunk(&w, 1u, 2u) == KDP_FRAME_CHUNKED_UNSUPPORTED,
        "a writer cannot declare a chunk split nothing reassembles");
  CHECK(kdp_frame_set_chunk(&w, 0u, 1u) == KDP_FRAME_OK,
        "the default chunk 0 of 1 is still expressible");
}

/* The CRC is the only guard against a payload changed in transit. Emit a
 * valid frame, flip exactly one byte that the CRC covers (the first CLEAR
 * payload byte, after the 6-byte header and the opcode), and prove the decoder
 * refuses by status AND by name with no callback. */
static void test_bad_crc(void) {
  uint8_t frame[CAP];
  uint8_t clear_payload[GFX_OP_CLEAR_PAYLOAD] = {0x41U, 0x08U};
  const size_t flip_at = KDP_WIRE_HEADER_BYTES + 1U;
  kdp_frame_writer w;
  size_t len;
  kdp_frame_result clean;
  kdp_frame_result corrupt;
  seen_ops seen;

  CHECK(kdp_frame_begin(&w, frame, sizeof(frame), 0x0BU, 0U) == KDP_FRAME_OK,
        "the CRC negative row begins a flag-clear frame");
  CHECK(kdp_frame_append(&w, (uint8_t)GFX_OP_CLEAR, clear_payload,
                         sizeof(clear_payload)) == KDP_FRAME_OK,
        "the CRC negative row appends one fixed core op");
  CHECK(kdp_frame_end(&w) == KDP_FRAME_OK, "the CRC negative row closes");
  len = kdp_frame_len(&w);
  CHECK(len > (size_t)KDP_FRAME_MIN_BYTES, "the emitted frame is longer than a bare frame");
  if (len <= (size_t)KDP_FRAME_MIN_BYTES) {
    return;
  }
  CHECK(flip_at < len - 3U,
        "the flipped byte lies in the CRC-covered payload, not the CRC");
  if (flip_at >= len - 3U) {
    return;
  }

  clean = kdp_frame_decode(frame, len, NULL, NULL);
  CHECK(clean.status == KDP_FRAME_OK,
        "the emitted frame decodes before any byte is flipped");

  frame[flip_at] ^= 0x5AU;
  memset(&seen, 0, sizeof(seen));
  corrupt = kdp_frame_decode(frame, len, note_op, &seen);
  CHECK(corrupt.status == KDP_FRAME_BAD_CRC,
        "a flipped CRC-covered payload byte is refused as KDP_FRAME_BAD_CRC");
  CHECK(corrupt.reason != NULL &&
            strcmp(corrupt.reason, "KDP_FRAME_BAD_CRC") == 0,
        "the CRC refusal carries its own reason name KDP_FRAME_BAD_CRC");
  CHECK(strcmp(kdp_frame_status_name(corrupt.status),
               "KDP_FRAME_BAD_CRC") == 0,
        "the status name agrees with the named CRC refusal");
  CHECK(corrupt.ops_handed == 0 && seen.count == 0,
        "a CRC-refused frame hands no op to the consumer");
}

/* ---- 5. unknown extension skip ---------------------------------------- */

static void test_unknown_skip(void) {
  uint8_t frame[CAP];
  size_t len = parse_hex(k_unknown_skip_hex, frame, sizeof(frame));
  kdp_frame_result result;
  seen_ops seen;

  memset(&seen, 0, sizeof(seen));
  result = kdp_frame_decode(frame, len, note_op, &seen);
  CHECK(result.status == KDP_FRAME_OK,
        "a flagged frame with an unknown extension still decodes");
  CHECK(result.ops_skipped == 1 && result.first_skipped_opcode == 0xFEU &&
        strcmp(result.first_skipped_reason,
               "KDP_UNKNOWN_EXTENSION_SKIPPED") == 0,
        "the unknown extension is skipped BY NAME");
  CHECK(result.ext_ops == 2 && result.ext_validated == 1 &&
        result.ops_seen == 3 && result.ops_handed == 2,
        "the known extension is validated and both known ops still run");
  CHECK(seen.opcodes[0] == (uint8_t)GFX_OP_POINT &&
        seen.opcodes[1] == (uint8_t)GFX_OP_CLEAR,
        "skipping the unknown op keeps the rest of the frame in step");
}

/* ---- 7. the state channel: a TLV record travels IN the frame -----------
 *
 * state_core (0xCD) and state_host (0xCB) carry a record instead of fixed
 * fields, and its extent IS the flagged walk's u8 length byte. The generator
 * emits both the field table and the walk (ops/ops.json `record` ->
 * gfx_record_begin_* / gfx_record_put_* / gfx_record_span), so this row proves
 * the three things a producer and a consumer actually meet:
 *
 *   - the length byte a writer emits is the RECORD's own extent, not a number
 *     anyone typed;
 *   - the decoder hands the consumer the record bytes and validates them as a
 *     whole (id, width, value[width]) walk, so a truncated record is refused by
 *     name before any op is delivered;
 *   - a record op in the FLAG-CLEAR dialect — where 0xC0+ ops have no length
 *     byte — is refused by name on both sides rather than guessed at.
 */
static void test_state_record(void) {
  static uint8_t frame[CAP];
  static uint8_t record[128];
  static const uint8_t k_nav_bytes[] = {
    16U, 1U, 0xA5U,                 /* nav_screen: u8 */
    17U, 1U, 0x5AU,                 /* nav_zone: u8 */
    18U, 2U, 0x34U, 0x12U,          /* nav_angle_bam16: u16, little-endian */
    19U, 2U, 0xEFU, 0xBEU,          /* nav_seq: u16, little-endian */
    20U, 2U, 0xD0U, 0x02U,          /* nav_radius: u16 0x02D0, little-endian */
    21U, 1U, 0x21U,                 /* nav_hit_sector: u8 */
    22U, 1U, 0x32U,                 /* nav_hit_target: u8 */
    23U, 1U, 0x43U                  /* nav_hit_action: u8 */
  };
  kdp_frame_writer writer;
  gfx_record_writer rw;
  kdp_frame_result result;
  seen_ops seen;
  size_t record_len;
  size_t prefix_len;
  size_t payload_at;
  uint8_t length_byte;

  CHECK(gfx_record_begin_state_core(&rw, record, sizeof(record)) ==
            GFX_RECORD_OK,
        "a state_core record opens on the generated field table");
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_SCREEN, 2U) == GFX_RECORD_OK,
        "screen encodes by its generated id");
  CHECK(gfx_record_put_i16(&rw, GFX_OP_STATE_CORE_ID_QUEUE_INDEX, -1) ==
            GFX_RECORD_OK,
        "queue_index carries lk_queue_index's -1 = none sentinel");
  record_len = gfx_record_len(&rw);
  CHECK(record_len == 7U,
        "two fields: (id,width,value) twice, 3 + 4 bytes, with the widths "
        "derived from field_types");

  /* ids 16..20 are an APPEND to the core record: the CORE's observed
   * navigation input for this tick (16..19 later emitted from lk_nav_hit_t),
   * not shell state, not an AS decision and not raw encoder/button input.
   * id 20 is the additive raw tap radius AS will classify the zone from.
   * ids 21..23 are the CORE's resolved lane-selection outputs; lane selection
   * itself is a host copy window, not a wire fact and not a new opcode.
   * The generated table owns every id and width. */
  CHECK(GFX_RECORD_STATE_CORE_COUNT == 23U &&
            GFX_OP_STATE_CORE_ID_NAV_SCREEN == 16U &&
            GFX_OP_STATE_CORE_ID_NAV_ZONE == 17U &&
            GFX_OP_STATE_CORE_ID_NAV_ANGLE_BAM16 == 18U &&
            GFX_OP_STATE_CORE_ID_NAV_SEQ == 19U &&
            GFX_OP_STATE_CORE_ID_NAV_RADIUS == 20U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR == 21U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET == 22U &&
            GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION == 23U,
        "nav ids 16..23 are generated after the unchanged 1..15 core fields");
  CHECK((uint8_t)GFX_OP_STATE_CORE == 0xCDU &&
            (uint8_t)KDP_WIRE_VERSION == 8U &&
            kdp_retired_opcode_name((uint8_t)GFX_RETIRED_OP_STROKE_STYLE) != NULL,
        "lane fields add no opcode: state_core stays 0xCD at wire 8, 0xCE retired");
  {
    const gfx_record_field *field;

    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_SCREEN);
    CHECK(field != NULL && field->width == 1U &&
              strcmp(field->name, "nav_screen") == 0,
          "generated nav_screen is id 16 with width 1");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_ZONE);
    CHECK(field != NULL && field->width == 1U &&
              strcmp(field->name, "nav_zone") == 0,
          "generated nav_zone is id 17 with width 1");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_ANGLE_BAM16);
    CHECK(field != NULL && field->width == 2U &&
              strcmp(field->name, "nav_angle_bam16") == 0,
          "generated nav_angle_bam16 is id 18 with width 2");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_SEQ);
    CHECK(field != NULL && field->width == 2U &&
              strcmp(field->name, "nav_seq") == 0,
          "generated nav_seq is id 19 with width 2");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_RADIUS);
    CHECK(field != NULL && field->width == 2U &&
              strcmp(field->name, "nav_radius") == 0,
          "generated nav_radius is id 20 with width 2");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR);
    CHECK(field != NULL && field->width == 1U &&
              strcmp(field->name, "nav_hit_sector") == 0,
          "generated nav_hit_sector is id 21 with width 1");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET);
    CHECK(field != NULL && field->width == 1U &&
              strcmp(field->name, "nav_hit_target") == 0,
          "generated nav_hit_target is id 22 with width 1");
    field = gfx_record_state_core(GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION);
    CHECK(field != NULL && field->width == 1U &&
              strcmp(field->name, "nav_hit_action") == 0,
          "generated nav_hit_action is id 23 with width 1");
  }

  prefix_len = record_len;
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_NAV_SCREEN, 0xA5U) ==
            GFX_RECORD_OK,
        "nav_screen goes through the generated u8 record put");
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_NAV_ZONE, 0x5AU) ==
            GFX_RECORD_OK,
        "nav_zone goes through the generated u8 record put");
  CHECK(gfx_record_put_u16(&rw, GFX_OP_STATE_CORE_ID_NAV_ANGLE_BAM16,
                           0x1234U) == GFX_RECORD_OK,
        "nav_angle_bam16 goes through the generated u16 record put");
  CHECK(gfx_record_put_u16(&rw, GFX_OP_STATE_CORE_ID_NAV_SEQ, 0xBEEFU) ==
            GFX_RECORD_OK,
        "nav_seq goes through the generated u16 record put");
  CHECK(gfx_record_put_u16(&rw, GFX_OP_STATE_CORE_ID_NAV_RADIUS, 0x02D0U) ==
            GFX_RECORD_OK,
        "nav_radius goes through the generated u16 record put");
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR, 0x21U) ==
            GFX_RECORD_OK,
        "nav_hit_sector goes through the generated u8 record put");
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET, 0x32U) ==
            GFX_RECORD_OK,
        "nav_hit_target goes through the generated u8 record put");
  CHECK(gfx_record_put_u8(&rw, GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION, 0x43U) ==
            GFX_RECORD_OK,
        "nav_hit_action goes through the generated u8 record put");
  CHECK(prefix_len == 7U && record[0] == 1U && record[1] == 1U &&
            record[2] == 2U && record[3] == 9U && record[4] == 2U &&
            record[5] == 0xFFU && record[6] == 0xFFU,
        "the 1..15 prefix (screen 2, queue_index -1) is byte-for-byte unchanged");
  record_len = gfx_record_len(&rw);
  CHECK(record_len == prefix_len + sizeof(k_nav_bytes),
        "the eight appended fields add 3 + 3 + 4 + 4 + 4 + 3 + 3 + 3 bytes "
        "to the same record");
  CHECK(memcmp(record + prefix_len, k_nav_bytes, sizeof(k_nav_bytes)) == 0,
        "the appended bytes are exact: u8 values and u16 values little-endian, "
        "including nav_radius and the three lane-selection ids");
  {
    size_t end = 0U;

    CHECK(gfx_record_span(record, record_len, &end) == GFX_RECORD_OK &&
              end == record_len,
          "gfx_record_span walks the extended record and reports its exact end");
  }

  /* A reader built before ids 16..23 existed knows only the first 20 field
   * rows. It skips each unknown id by the width carried on the wire, so it
   * cannot mistake a nav byte for screen or selection. */
  {
    gfx_record_reader old;
    const gfx_record_field *field;
    const uint8_t *value;
    uint8_t width;
    uint8_t id;
    int rc;
    int known = 0;
    int skipped = 0;
    size_t skipped_bytes = 0U;

    CHECK(GFX_RECORD_STATE_CORE_COUNT - 3U == 20U,
          "the simulated OLD reader has exactly the 1..20 field rows");
    old.buf = record;
    old.len = record_len;
    old.at = 0U;
    do {
      rc = gfx_record_next(&old, gfx_record_state_core_fields,
                           GFX_RECORD_STATE_CORE_COUNT - 3U,
                           &field, &value, &width);
      CHECK(rc >= 0, "OLD reader: every id/width pair stays well formed");
      if (rc != 1) {
        break;
      }
      id = old.buf[old.at - 2U - (size_t)width];
      if (field != NULL) {
        known++;
        CHECK(id >= 1U && id <= 20U,
              "OLD reader recognises only ids 1..20");
        if (id == GFX_OP_STATE_CORE_ID_SCREEN) {
          CHECK(width == 1U && value[0] == 2U,
                "OLD reader still reads screen 2, never a nav byte");
        }
        if (id == GFX_OP_STATE_CORE_ID_SELECTION) {
          CHECK(width == 2U && gfx_record_get_i(value, width) == -1,
                "OLD reader still reads selection -1, never a nav byte");
        }
      } else {
        skipped++;
        skipped_bytes += 2U + (size_t)width;
        CHECK(id >= 16U && id <= 23U,
              "OLD reader sees only the eight appended nav ids as unknown");
        CHECK(width == ((id == GFX_OP_STATE_CORE_ID_NAV_ANGLE_BAM16 ||
                         id == GFX_OP_STATE_CORE_ID_NAV_SEQ ||
                         id == GFX_OP_STATE_CORE_ID_NAV_RADIUS) ? 2U : 1U),
              "OLD reader skips each nav id by its declared width");
        if (id == GFX_OP_STATE_CORE_ID_NAV_RADIUS) {
          CHECK(width == 2U && gfx_record_get_u(value, width) == 0x02D0U,
                "OLD reader skips id 20 by width, leaving nav_radius intact");
        }
        if (id == GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR) {
          CHECK(width == 1U && value[0] == 0x21U,
                "OLD reader skips id 21 by width, leaving nav_hit_sector intact");
        }
        if (id == GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET) {
          CHECK(width == 1U && value[0] == 0x32U,
                "OLD reader skips id 22 by width, leaving nav_hit_target intact");
        }
        if (id == GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION) {
          CHECK(width == 1U && value[0] == 0x43U,
                "OLD reader skips id 23 by width, leaving nav_hit_action intact");
        }
      }
    } while (rc == 1);
    CHECK(rc == 0 && old.at == record_len,
          "OLD reader reaches the record end without error");
    CHECK(known == 7 && skipped == 3 && skipped_bytes == 9U,
          "OLD reader consumed seven known fields and skipped the three "
          "new lane-selection fields by width");
  }

  /* The writer emits the length byte from the table's payload rule for this
   * row; for a record row that rule IS the record's extent. */
  CHECK(kdp_frame_begin(&writer, frame, sizeof(frame), 7U,
                        (uint8_t)KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "a flagged frame opens");
  CHECK(kdp_frame_append(&writer, (uint8_t)GFX_OP_STATE_CORE, record,
                         record_len) == KDP_FRAME_OK,
        "a state_core record is appended whole");
  CHECK(kdp_frame_end(&writer) == KDP_FRAME_OK, "the frame closes");

  payload_at = (size_t)KDP_WIRE_HEADER_BYTES + 1U;
  length_byte = frame[payload_at];
  CHECK(length_byte == (uint8_t)record_len,
        "the extension length byte IS the record's extent: no producer typed it");

  memset(&seen, 0, sizeof(seen));
  result = kdp_frame_decode(frame, kdp_frame_len(&writer), note_op, &seen);
  CHECK(result.status == KDP_FRAME_OK,
        "a flagged frame carrying a state record decodes");
  CHECK(result.ext_ops == 1 && result.ext_validated == 1 && seen.count == 1,
        "the record op is validated against the table, not skipped as unknown");
  CHECK(seen.opcodes[0] == (uint8_t)GFX_OP_STATE_CORE &&
            seen.lengths[0] == record_len,
        "and the consumer receives exactly the record's bytes");
  CHECK(memcmp(frame + payload_at + 1U, record, record_len) == 0,
        "append/decode round-trip: the decoded payload is the exact nav record");
  {
    gfx_record_reader decoded;
    const gfx_record_field *field;
    const uint8_t *value;
    uint8_t width;
    int rc;
    int found_radius = 0;
    int found_hit[3] = {0, 0, 0};

    CHECK(gfx_record_open(&decoded, frame + payload_at + 1U, record_len) ==
              GFX_RECORD_OK,
          "the decoded record opens as one whole generated walk");
    do {
      rc = gfx_record_next(&decoded, gfx_record_state_core_fields,
                           GFX_RECORD_STATE_CORE_COUNT, &field, &value,
                           &width);
      if (rc != 1) {
        break;
      }
      if (field != NULL && field->id == GFX_OP_STATE_CORE_ID_NAV_RADIUS) {
        found_radius = 1;
        CHECK(width == 2U && gfx_record_get_u(value, width) == 0x02D0U,
              "the decoded record exposes nav_radius 0x02D0 little-endian");
      }
      if (field != NULL && field->id == GFX_OP_STATE_CORE_ID_NAV_HIT_SECTOR) {
        found_hit[0] = 1;
        CHECK(width == 1U && value[0] == 0x21U,
              "the decoded record exposes nav_hit_sector 0x21");
      }
      if (field != NULL && field->id == GFX_OP_STATE_CORE_ID_NAV_HIT_TARGET) {
        found_hit[1] = 1;
        CHECK(width == 1U && value[0] == 0x32U,
              "the decoded record exposes nav_hit_target 0x32");
      }
      if (field != NULL && field->id == GFX_OP_STATE_CORE_ID_NAV_HIT_ACTION) {
        found_hit[2] = 1;
        CHECK(width == 1U && value[0] == 0x43U,
              "the decoded record exposes nav_hit_action 0x43");
      }
    } while (rc == 1);
    CHECK(rc == 0 && found_radius == 1 && found_hit[0] && found_hit[1] &&
              found_hit[2],
          "decode round-trip reaches ids 20..23, not just the older nav ids");
  }

  /* A record whose declared width overruns it is refused BY NAME, whole. */
  record[0] = (uint8_t)GFX_OP_STATE_CORE_ID_SCREEN;
  record[1] = 4U; /* claims four value bytes that are not there */
  CHECK(kdp_frame_begin(&writer, frame, sizeof(frame), 8U,
                        (uint8_t)KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
        "the malformed-record frame opens");
  CHECK(kdp_frame_append(&writer, (uint8_t)GFX_OP_STATE_CORE, record, 3U) ==
            KDP_FRAME_BAD_ARG,
        "the WRITER refuses a payload that is not a whole record walk");
  /* Hand-assemble the same bytes, because a corrupt producer is exactly the
   * case the decoder has to survive. */
  {
    uint16_t crc;
    size_t at;
    size_t op_at = (size_t)KDP_WIRE_HEADER_BYTES;

    CHECK(kdp_frame_append_unknown_ext(&writer, (uint8_t)GFX_OP_STATE_CORE,
                                       record, 3U) == KDP_FRAME_BAD_ARG,
          "append_unknown_ext is for opcodes the table does NOT know; a record "
          "op is the table's, so it goes through the table-checked append");
    /* Build it by hand: header, 0xCD 0x03 0x01 0x04 0x00, END_FRAME + CRC. */
    frame[KDP_HDR_VERSION] = (uint8_t)KDP_WIRE_VERSION;
    frame[KDP_HDR_FRAME_SEQ] = 9U;
    frame[KDP_HDR_CHUNK_INDEX] = 0U;
    frame[KDP_HDR_CHUNK_COUNT] = 1U;
    frame[KDP_HDR_FLAGS] = (uint8_t)KDP_FLAG_EXTENSIONS;
    frame[KDP_HDR_RESERVED] = 0U;
    at = op_at;
    frame[at] = (uint8_t)GFX_OP_STATE_CORE;
    frame[at + 1U] = 3U;
    frame[at + 2U] = (uint8_t)GFX_OP_STATE_CORE_ID_SCREEN;
    frame[at + 3U] = 4U;
    frame[at + 4U] = 0U;
    at += 5U;
    crc = kdp_crc16(frame + KDP_CRC_OFFSET((uint8_t)KDP_FLAG_EXTENSIONS),
                    at - KDP_CRC_OFFSET((uint8_t)KDP_FLAG_EXTENSIONS));
    frame[at] = (uint8_t)KDP_OP_END_FRAME;
    frame[at + 1U] = (uint8_t)(crc & 0xFFU);
    frame[at + 2U] = (uint8_t)((crc >> 8) & 0xFFU);
    at += 3U;

    memset(&seen, 0, sizeof(seen));
    result = kdp_frame_decode(frame, at, note_op, &seen);
    CHECK(result.status == KDP_FRAME_MALFORMED,
          "a record that is not a whole walk is MALFORMED");
    CHECK(result.reason != NULL &&
              strcmp(result.reason, "KDP_EXT_RECORD_MALFORMED") == 0,
          "and the refusal is NAMED, not a generic malformed frame");
    CHECK(seen.count == 0,
          "no op reaches the consumer: a bad record is refused whole");

    /* The length byte is the record's extent, so a frame that ends before it
     * is TRUNCATED: refused before a byte past the end is read, which is the
     * read the other blob kinds get from the `available` argument. */
    frame[op_at + 1U] = 200U; /* the length byte: it claims 200, 3 are there */
    crc = kdp_crc16(frame + KDP_CRC_OFFSET((uint8_t)KDP_FLAG_EXTENSIONS),
                    at - 3U - KDP_CRC_OFFSET((uint8_t)KDP_FLAG_EXTENSIONS));
    frame[at - 2U] = (uint8_t)(crc & 0xFFU);
    frame[at - 1U] = (uint8_t)((crc >> 8) & 0xFFU);
    memset(&seen, 0, sizeof(seen));
    result = kdp_frame_decode(frame, at, note_op, &seen);
    CHECK(result.status == KDP_FRAME_MALFORMED &&
              result.reason != NULL &&
              strcmp(result.reason, "KDP_EXT_RECORD_TRUNCATED") == 0,
          "a length byte that overruns the frame is TRUNCATED by name, before "
          "the record walk reads past the end");
    CHECK(seen.count == 0, "and again no op reaches the consumer");
  }
}

int main(void) {
  test_crc();
  check_committed_vector("the portable core vector decodes unchanged",
                         k_core_hex, 20);
  check_committed_vector("the full core vector decodes unchanged",
                         k_scene_hex, 21);
  test_flagged_frame();
  test_refusals();
  test_ext_too_long();
  test_bad_crc();
  test_unknown_skip();
  test_state_record();
  /* 0xFF is the wasm-only log_i32 sentinel: neither append path may put it
   * on the wire, even the "unknown extension" escape hatch. */
  {
    kdp_frame_writer w;
    uint8_t frame[CAP];
    CHECK(kdp_frame_begin(&w, frame, sizeof(frame), 0x31U,
                          KDP_FLAG_EXTENSIONS) == KDP_FRAME_OK,
          "the log_i32 writer frame opens");
    CHECK(kdp_frame_append(&w, (uint8_t)KDP_OP_LOG_I32, NULL, 0U) ==
              KDP_FRAME_BAD_ARG &&
          kdp_frame_append_unknown_ext(&w, (uint8_t)KDP_OP_LOG_I32, NULL, 0U) ==
              KDP_FRAME_BAD_ARG,
        "log_i32 is refused by both append paths, not downgraded to unknown");
    CHECK(w.ops == 0, "the refused sentinel commits nothing");
  }
  if (failures != 0) {
    printf("FAILURES: %d (gate frame-dialect)\n", failures);
    return 1;
  }
  printf("OK frame-dialect\n");
  return 0;
}
