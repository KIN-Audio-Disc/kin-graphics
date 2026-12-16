/* wire_prefix.inc — the ONE flagged-length/TLV/retired prefix walk.
 *
 * KDP's decoder and gyrfalcon's executor used to repeat the same decisions:
 * is this a retired id, does a flagged extension carry a length byte, is a
 * TLV record's declared extent inside the frame, does the generated layout
 * agree with that extent, and where does the next op start. Those are wire
 * rules, not engine policy, so they live in one body. Both engines include
 * this file with the generated layout type and payload function they already
 * compile from ops_core.inc; no opcode, field id or handshake changes here.
 *
 * Include with:
 *   OPS_PREFIX_LAYOUT_T     the engine's generated layout struct type
 *   OPS_PREFIX_PAYLOAD_FN   its generated payload-size function
 *   OPS_PREFIX_LINKAGE      `static` for a private copy in each engine
 *   OPS_PREFIX_FN           the local function name
 *   OPS_PREFIX_IS_RETIRED(op)  the engine's retired-id predicate
 * and undef all five afterwards. The status is a classification: each engine
 * maps it onto its own named refusal, so neither borrows the other's reason
 * strings. A NEW wire rule belongs here, not in two walks.
 */

#ifndef OPS_PREFIX_LAYOUT_T
#error "wire_prefix.inc: define the OPS_PREFIX_* macros before including"
#endif

typedef enum {
  OPS_PREFIX_OK = 0,
  OPS_PREFIX_RETIRED,
  OPS_PREFIX_MISSING_LENGTH,
  OPS_PREFIX_RECORD_TRUNCATED,
  OPS_PREFIX_RECORD_MALFORMED,
  OPS_PREFIX_LENGTH_UNVALIDATABLE,
  OPS_PREFIX_LENGTH_MISMATCH,
  OPS_PREFIX_UNKNOWN_EXT_TRUNCATED,
  OPS_PREFIX_UNKNOWN_CORE_OPCODE,
  OPS_PREFIX_RECORD_WITHOUT_LENGTH,
  OPS_PREFIX_TRUNCATED_PAYLOAD
} ops_prefix_status;

OPS_PREFIX_LINKAGE ops_prefix_status OPS_PREFIX_FN(
    const uint8_t *frame, size_t len, size_t offset,
    const OPS_PREFIX_LAYOUT_T *layout, int flagged, size_t *prefix,
    const uint8_t **payload, size_t *payload_size, int *unknown_ext) {
  uint8_t opcode = frame[offset];
  size_t available = len - offset;
  size_t expected;

  if (prefix != NULL) {
    *prefix = 0U;
  }
  if (payload != NULL) {
    *payload = NULL;
  }
  if (payload_size != NULL) {
    *payload_size = 0U;
  }
  if (unknown_ext != NULL) {
    *unknown_ext = 0;
  }

  /* A reserved id is refused BEFORE either dialect reads a length byte, so
   * a flagged frame cannot turn it into an unknown-extension skip. */
  if (OPS_PREFIX_IS_RETIRED(opcode)) {
    return OPS_PREFIX_RETIRED;
  }

  if (flagged && opcode >= (uint8_t)GFX_KDP_EXT_MIN_OPCODE) {
    uint8_t n;

    if (available < 2U) {
      return OPS_PREFIX_MISSING_LENGTH;
    }
    n = frame[offset + 1U];
    if (layout != NULL) {
      /* A TLV record's u8 length byte IS its extent: prove it fits before
       * the generated payload walk reads any of its bytes. Every other blob
       * kind gets its bound from the frame itself. */
      int tlv = layout->blob == (uint8_t)GFX_BLOB_TLV;
      size_t bound = tlv ? (size_t)n : available - 2U;
      if (tlv && available - 2U < (size_t)n) {
        return OPS_PREFIX_RECORD_TRUNCATED;
      }
      expected = OPS_PREFIX_PAYLOAD_FN(layout, frame + offset + 2U, bound);
      if (expected == SIZE_MAX) {
        return tlv ? OPS_PREFIX_RECORD_MALFORMED
                   : OPS_PREFIX_LENGTH_UNVALIDATABLE;
      }
      if (expected != (size_t)n) {
        return OPS_PREFIX_LENGTH_MISMATCH;
      }
    } else {
      if (available - 2U < (size_t)n) {
        return OPS_PREFIX_UNKNOWN_EXT_TRUNCATED;
      }
      if (unknown_ext != NULL) {
        *unknown_ext = 1;
      }
    }
    if (prefix != NULL) {
      *prefix = 2U;
    }
    if (payload != NULL && layout != NULL) {
      *payload = frame + offset + 2U;
    }
    if (payload_size != NULL) {
      *payload_size = (size_t)n;
    }
    return OPS_PREFIX_OK;
  }

  if (layout == NULL) {
    return OPS_PREFIX_UNKNOWN_CORE_OPCODE;
  }
  if (layout->blob == (uint8_t)GFX_BLOB_TLV) {
    /* A record's extent is the flag-set walk's u8 length byte. This walk has
     * none; deriving one from the bytes that follow would swallow the rest of
     * the frame. */
    return OPS_PREFIX_RECORD_WITHOUT_LENGTH;
  }
  expected = OPS_PREFIX_PAYLOAD_FN(layout, frame + offset + 1U,
                                   available - 1U);
  if (expected == SIZE_MAX) {
    return OPS_PREFIX_TRUNCATED_PAYLOAD;
  }
  if (prefix != NULL) {
    *prefix = 1U;
  }
  if (payload != NULL) {
    *payload = frame + offset + 1U;
  }
  if (payload_size != NULL) {
    *payload_size = expected;
  }
  return OPS_PREFIX_OK;
}
