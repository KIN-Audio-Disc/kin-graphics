/* res_store.c — the KDP resource store (include/gyrfalcon_res.h).
 *
 * The four streaming ops in KDP §4 fill this; `blit` and `text` read it. Two
 * commitments shape every function here:
 *
 *  1. A REFUSAL CHANGES NOTHING DRAWABLE. Every entry point validates before it
 *     writes, and returns a static reason string instead of half-applying. So
 *     the LOD a reader can see is always either the one that was committed or
 *     the one that was committed before it — never a record left behind by a
 *     malformed chunk, a short commit or a CRC that did not match.
 *
 *  2. NOTHING HERE ALLOCATES, EVER. The payload lives in a fixed pool inside
 *     the caller's gfx_res_store (one GFX_RES_LOD_BYTES window per LOD), and
 *     the record tables are fixed arrays. There is no free list, no
 *     compaction and no arithmetic that can drift: LOD i of slot s is the
 *     window at (s * GFX_RES_LODS + i), computed in one place.
 *
 * No float, no libm, no clock: the only non-obvious arithmetic is the CRC and
 * the rgb565 widen, and both are integer by construction.
 */
#include "gyrfalcon_res.h"

#include "gyrfalcon_internal.h" /* c_plot, c_op_begin: the one work writer */
#include "gyrfalcon_ops.h"      /* gfxi_get_u16, gfx_rgb565_to_rgba, the wire */

/* ---- Fixed-size window arithmetic, stated once ------------------------- */

static size_t res_window_index(int slot, int lod_index) {
  return ((size_t)slot * (size_t)GFX_RES_LODS + (size_t)lod_index) *
         (size_t)GFX_RES_LOD_BYTES;
}

static uint8_t *res_window(gfx_res_store *store, int slot, int lod_index) {
  return &store->pool[res_window_index(slot, lod_index)];
}

static const uint8_t *res_window_ro(const gfx_res_store *store, int slot,
                                    int lod_index) {
  return &store->pool[res_window_index(slot, lod_index)];
}

/* Zero `n` bytes at `p`. Freestanding, and deliberately not memset(): the
 * native build would take libc's and the wasm32 build takes support.c's, which
 * means the two builds would be exercising different code for the one
 * operation that clears a whole 769 KiB store. A word-wise loop is the same
 * instruction the compiler would emit for either. */
static void res_zero(void *dst, size_t n) {
  uint8_t *p = (uint8_t *)dst;
  size_t i;
  for (i = 0U; i < n; ++i) {
    p[i] = 0U;
  }
}

/* ---- Lookup ------------------------------------------------------------ */

static int res_find_slot(const gfx_res_store *store, uint16_t id) {
  int i;
  for (i = 0; i < GFX_RES_SLOTS; ++i) {
    if (store->slot[i].used != 0U && store->slot[i].id == id) {
      return i;
    }
  }
  return -1;
}

static int res_free_slot(const gfx_res_store *store) {
  int i;
  for (i = 0; i < GFX_RES_SLOTS; ++i) {
    if (store->slot[i].used == 0U) {
      return i;
    }
  }
  return -1;
}

/* The record a stream is being received into: at most one per slot, because
 * gfx_res_declare abandons any other open record in the slot. -1 when no
 * declaration is open for this slot. */
static int res_open_lod(const gfx_res_slot *slot) {
  int i;
  for (i = 0; i < GFX_RES_LODS; ++i) {
    if (slot->lod[i].present != 0U && slot->lod[i].committed == 0U) {
      return i;
    }
  }
  return -1;
}

static int res_face(const gfx_res_store *store, int font) {
  int i;
  for (i = 0; i < GFX_RES_FACES; ++i) {
    if (store->face[i].used != 0U && (int)store->face[i].font == font) {
      return i;
    }
  }
  return -1;
}

/* ---- Lifecycle --------------------------------------------------------- */

void gfx_res_init(gfx_res_store *store) {
  if (store == 0) {
    return;
  }
  res_zero(store, sizeof(*store));
}

/* ---- RES_DECLARE (0x80) ------------------------------------------------ */

const char *gfx_res_declare(gfx_res_store *store, uint16_t id, int kind,
                            int lod, int w, int h, int fmt, uint32_t bytes) {
  gfx_res_slot *slot;
  gfx_res_lod *record = 0;
  int slot_index;
  int i;
  int chosen = -1;

  if (store == 0) {
    return "res_declare: no resource store is attached to this frame";
  }
  if (kind < 0 || kind >= GFX_RES_KIND_COUNT) {
    return "res_declare: `kind` is not IMAGE (0) or GLYPH_ATLAS (1)";
  }
  if (fmt < 0 || fmt >= GFX_RES_FMT_COUNT) {
    return "res_declare: `fmt` is not 0 rgb565, 1 rgb565a, 2 jpeg, 3 png or 4 rgb444";
  }
  if (w <= 0 || h <= 0) {
    return "res_declare: a LOD must declare a non-zero box";
  }
  if (bytes > (uint32_t)GFX_RES_LOD_BYTES) {
    /* Refused BY NAME, never truncated to the window: a producer that is told
     * "too big" can raise the budget or shrink the image, while one whose
     * payload was clipped would ship a resource that is silently wrong. The
     * number is in the message because it is the owner's budget: a 176x176
     * medallion (61,952 B), a worst-case 96-glyph atlas (3,076 B) and the
     * full-quality Book face (163,080 B) all fit it, and a 320x320 RGB565 full
     * frame (204,800 B) does not. */
    return "res_declare: the declared payload is larger than "
           "GFX_RES_LOD_BYTES (196608)";
  }
  if (lod < 0 || lod > 255) {
    return "res_declare: `lod` is not a wire u8";
  }

  slot_index = res_find_slot(store, id);
  if (slot_index < 0) {
    slot_index = res_free_slot(store);
    if (slot_index < 0) {
      return "res_declare: every GFX_RES_SLOTS (2) slot is taken";
    }
    slot = &store->slot[slot_index];
    res_zero(slot, sizeof(*slot));
    slot->used = 1U;
    slot->id = id;
    slot->kind = (uint8_t)kind;
  } else {
    slot = &store->slot[slot_index];
    /* A re-declaration of the same id is always the same kind: a resource does
     * not change from an image into a glyph atlas between LODs, and letting it
     * would make `blit` and `text` disagree about one id. */
    if ((int)slot->kind != kind) {
      return "res_declare: this resource id was declared with another kind";
    }
  }

  /* Where this LOD lives, and the one rule that keeps "progressive" honest: a
   * DRAWABLE record is never taken away to make room. The only thing that can
   * lose its window is a stream that has not committed — an abandoned stream
   * can never satisfy `received == declared`, so recycling it costs nobody a
   * pixel. That is why a partially received LOD can never displace the LOD
   * that is on screen (docs/KDP.md §4 rule 2: "until it arrives the new LOD
   * does not exist as far as drawing is concerned"). */
  for (i = 0; i < GFX_RES_LODS; ++i) {
    if (slot->lod[i].present != 0U && (int)slot->lod[i].lod == lod) {
      if (slot->lod[i].committed != 0U) {
        /* One payload window per level: writing a second copy would either
         * corrupt the pixels that are drawing or need a buffer the budget does
         * not have, so this is refused rather than half-done. The producer's
         * own escalation path is the one KDP §4 shows — a higher level — or an
         * explicit evict. */
        return "res_declare: this LOD level is already COMMITTED";
      }
      chosen = i; /* an OPEN stream at this level is restarted */
      break;
    }
  }
  if (chosen < 0) {
    for (i = 0; i < GFX_RES_LODS; ++i) {
      if (slot->lod[i].present == 0U) {
        chosen = i;
        break;
      }
    }
  }
  if (chosen < 0) {
    for (i = 0; i < GFX_RES_LODS; ++i) {
      if (slot->lod[i].committed == 0U) {
        chosen = i; /* abandon a stream that was left open at another level */
        break;
      }
    }
  }
  if (chosen < 0) {
    return "res_declare: every GFX_RES_LODS (2) level of this resource is "
           "COMMITTED";
  }
  for (i = 0; i < GFX_RES_LODS; ++i) {
    if (i != chosen && slot->lod[i].present != 0U &&
        slot->lod[i].committed == 0U) {
      slot->lod[i].present = 0U;
      slot->lod[i].received = 0U;
    }
  }

  record = &slot->lod[chosen];
  res_zero(record, sizeof(*record));
  record->present = 1U;
  record->committed = 0U;
  record->lod = (uint8_t)lod;
  record->fmt = (uint8_t)fmt;
  record->w = (uint16_t)w;
  record->h = (uint16_t)h;
  record->declared = bytes;
  record->received = 0U;
  /* The window is cleared with the record so a freshly declared LOD can never
   * be read through a stale byte of the LOD it replaced. */
  res_zero(res_window(store, slot_index, chosen), (size_t)GFX_RES_LOD_BYTES);
  return 0;
}

/* ---- RES_CHUNK (0x81) -------------------------------------------------- */

const char *gfx_res_chunk(gfx_res_store *store, uint16_t id, uint32_t offset,
                          const uint8_t *data, uint16_t n) {
  gfx_res_slot *slot;
  gfx_res_lod *record;
  uint8_t *window;
  int slot_index;
  int lod_index;
  size_t i;

  if (store == 0) {
    return "res_chunk: no resource store is attached to this frame";
  }
  slot_index = res_find_slot(store, id);
  if (slot_index < 0) {
    return "res_chunk: no RES_DECLARE is open for this resource id";
  }
  slot = &store->slot[slot_index];
  lod_index = res_open_lod(slot);
  if (lod_index < 0) {
    return "res_chunk: no RES_DECLARE is open for this resource id (the last "
           "LOD was committed)";
  }
  record = &slot->lod[lod_index];
  if (offset != record->received) {
    /* ops.json res_chunk: "Chunks arrive in order; the receiver enforces
     * contiguity." A gap would leave a hole in the payload that no commit can
     * distinguish from real data, so the chunk is dropped WHOLE. */
    return "res_chunk: `offset` is not the byte count already received";
  }
  if ((uint32_t)n > record->declared - record->received) {
    /* The deliverable's "overflows the declared size" rule, refused by name:
     * writing it would run past the LOD's own window and into its neighbour's. */
    return "res_chunk: this chunk runs past the size RES_DECLARE promised";
  }
  if (n != 0U && data == 0) {
    return "res_chunk: a non-empty chunk with no blob";
  }
  window = res_window(store, slot_index, lod_index);
  for (i = 0U; i < (size_t)n; ++i) {
    window[record->received + i] = data[i];
  }
  record->received += (uint32_t)n;
  return 0;
}

/* ---- Payload validation, run at the commit barrier --------------------- */

/* Does `record` + its window describe a drawable payload? Checked ONCE, at
 * RES_COMMIT, so a malformed LOD never becomes drawable and every reader can
 * trust what it holds. Returns NULL when the payload is sound. */
static const char *res_validate_payload(const gfx_res_lod *record,
                                        const uint8_t *window, int kind) {
  uint64_t required;
  uint32_t rowbytes;
  uint32_t cell_w;
  uint32_t cell_h;
  uint32_t count;

  if (kind == GFX_RES_KIND_IMAGE) {
    if (record->fmt == GFX_RES_FMT_RGB565) {
      required = (uint64_t)record->w * (uint64_t)record->h * 2U;
    } else if (record->fmt == GFX_RES_FMT_RGB565A) {
      required = (uint64_t)record->w * (uint64_t)record->h * 3U;
    } else if (record->fmt == GFX_RES_FMT_RGB444) {
      /* Tight 2 B/texel, the art format the sprite reads. The same declared
       * box is now checkable at the same barrier as RGB565: a stream that
       * promises a 32x32 RGB444 image but carries 2 KiB cannot become
       * drawable and then read past its window. */
      required = (uint64_t)record->w * (uint64_t)record->h * 2U;
    } else {
      /* JPEG and PNG are declared and stored but have no decoder in this
       * build; their payload is opaque here, so nothing can be validated and
       * nothing can be drawn (gfx_res_draw_image refuses the format). */
      return 0;
    }
    if (required > (uint64_t)record->declared) {
      return "res_commit: the declared size cannot hold w x h pixels at this "
             "format";
    }
    return 0;
  }

  if (kind == GFX_RES_KIND_MSDF_FACE) {
    /* The same header predicate the draw-time face view uses, so a payload
     * that was refused at the barrier cannot become drawable later through
     * a second, looser reading of the same 24 bytes. The format byte is a
     * property of the LOD record, not of the streamed header. */
    if (record->fmt != GFX_RES_FMT_MSDF) {
      return "res_commit: an MSDF face needs the MSDF format and its 24-byte header";
    }
    if (!gfx_res_msdf_header_ok(window, record->declared)) {
      return "res_commit: the MSDF header cannot describe its glyphs and field";
    }
    return 0;
  }

  if (kind == GFX_RES_KIND_GLYPH_ATLAS) {
    if (record->declared < (uint32_t)GFX_RES_ATLAS_HEADER) {
      return "res_commit: a glyph atlas needs the four byte cell header";
    }
    cell_w = window[0];
    cell_h = window[1];
    count = window[3];
    if (cell_w < 1U || cell_w > (uint32_t)GFX_RES_ATLAS_CELL_MAX ||
        cell_h < 1U || cell_h > (uint32_t)GFX_RES_ATLAS_CELL_MAX) {
      return "res_commit: the atlas cell is outside "
             "1..GFX_RES_ATLAS_CELL_MAX (16)";
    }
    if (count < 1U || count > GFX_RES_ATLAS_GLYPHS_MAX) {
      return "res_commit: the atlas glyph count is outside 1..96";
    }
    rowbytes = (cell_w + 7U) / 8U;
    required = (uint64_t)GFX_RES_ATLAS_HEADER +
               (uint64_t)count * (uint64_t)rowbytes * (uint64_t)cell_h;
    if (required > (uint64_t)record->declared) {
      return "res_commit: the atlas header claims more glyph bytes than the "
             "declared size holds";
    }
    return 0;
  }

  return "res_commit: the resource kind is not one this build stores";
}

/* ---- RES_COMMIT (0x82) ------------------------------------------------- */

const char *gfx_res_commit(gfx_res_store *store, uint16_t id, uint32_t crc32) {
  gfx_res_slot *slot;
  gfx_res_lod *record;
  const uint8_t *window;
  const char *why;
  int slot_index;
  int lod_index;

  if (store == 0) {
    return "res_commit: no resource store is attached to this frame";
  }
  slot_index = res_find_slot(store, id);
  if (slot_index < 0) {
    return "res_commit: no RES_DECLARE is open for this resource id";
  }
  slot = &store->slot[slot_index];
  lod_index = res_open_lod(slot);
  if (lod_index < 0) {
    return "res_commit: no RES_DECLARE is open for this resource id";
  }
  record = &slot->lod[lod_index];
  if (record->received != record->declared) {
    /* Rule 2. The record stays INVISIBLE: whatever LOD was committed before
     * this declaration keeps drawing, so a stalled stream costs a frame's
     * sharpness and not a frame's content. */
    return "res_commit: the LOD is incomplete (received != declared)";
  }
  window = res_window_ro(store, slot_index, lod_index);
  if (crc32 != 0U) {
    /* "A zero CRC means the sender did not compute one" (ops.json res_commit). */
    if (gfx_res_crc32(window, (size_t)record->declared) != crc32) {
      return "res_commit: the payload's crc32 does not match the sender's";
    }
  }
  why = res_validate_payload(record, window, (int)slot->kind);
  if (why != 0) {
    return why;
  }
  record->committed = 1U;
  return 0;
}

/* ---- RES_EVICT (0x83) -------------------------------------------------- */

void gfx_res_evict(gfx_res_store *store, uint16_t id) {
  int slot_index;
  int i;

  if (store == 0) {
    return;
  }
  slot_index = res_find_slot(store, id);
  if (slot_index < 0) {
    return; /* rule 4 is idempotent: evicting what was never declared is legal */
  }
  for (i = 0; i < GFX_RES_LODS; ++i) {
    res_zero(res_window(store, slot_index, i), (size_t)GFX_RES_LOD_BYTES);
  }
  res_zero(&store->slot[slot_index], sizeof(store->slot[slot_index]));
}

/* ---- FONT_FACE (0x84) -------------------------------------------------- */

const char *gfx_res_font_face(gfx_res_store *store, int font, int flags,
                              int weight, int fallback, const char *family,
                              int n) {
  gfx_res_face *face;
  int index;
  int i;

  if (store == 0) {
    return "font_face: no resource store is attached to this frame";
  }
  if (font < 0 || font > 255) {
    return "font_face: `font` is not a wire u8";
  }
  if (fallback < 0 || fallback > 255) {
    return "font_face: `fallback` is not a wire u8";
  }
  if ((flags & ~(int)GFX_FONT_FLAG_KNOWN) != 0) {
    return "font_face: `flags` sets a bit the wire does not define";
  }
  if (n < 0 || (n != 0 && family == 0)) {
    return "font_face: a non-empty family name with no blob";
  }

  index = res_face(store, font);
  if (index < 0) {
    for (i = 0; i < GFX_RES_FACES; ++i) {
      if (store->face[i].used == 0U) {
        index = i;
        break;
      }
    }
    if (index < 0) {
      return "font_face: every GFX_RES_FACES (8) face slot is taken";
    }
  }
  face = &store->face[index];
  res_zero(face, sizeof(*face));
  face->used = 1U;
  face->font = (uint8_t)font;
  face->flags = (uint8_t)flags;
  /* `weight` is the wire's u16 and the store's u16: nothing representable is
   * clamped away, and no local registry reads it in this build. */
  face->weight = (uint16_t)weight;
  face->fallback = (uint8_t)fallback;
  if (n > GFX_RES_FAMILY_BYTES) {
    n = GFX_RES_FAMILY_BYTES;
  }
  face->family_len = (uint8_t)n;
  for (i = 0; i < n; ++i) {
    face->family[i] = family[i];
  }
  return 0;
}

/* ---- Readers ----------------------------------------------------------- */

int gfx_res_view_highest(const gfx_res_store *store, uint16_t id,
                         gfx_res_view *out) {
  int slot_index;
  int best = -1;
  int i;

  if (out == 0) {
    return 0;
  }
  out->data = 0;
  out->bytes = 0U;
  out->w = 0U;
  out->h = 0U;
  out->fmt = 0U;
  out->lod = 0U;
  if (store == 0) {
    return 0;
  }
  slot_index = res_find_slot(store, id);
  if (slot_index < 0) {
    return 0;
  }
  for (i = 0; i < GFX_RES_LODS; ++i) {
    const gfx_res_lod *record = &store->slot[slot_index].lod[i];
    if (record->present == 0U || record->committed == 0U) {
      continue;
    }
    if (best < 0 || record->lod > store->slot[slot_index].lod[best].lod) {
      best = i;
    }
  }
  if (best < 0) {
    return 0; /* rule 3: declared-and-not-committed draws nothing */
  }
  out->data = res_window_ro(store, slot_index, best);
  out->bytes = store->slot[slot_index].lod[best].declared;
  out->w = store->slot[slot_index].lod[best].w;
  out->h = store->slot[slot_index].lod[best].h;
  out->fmt = store->slot[slot_index].lod[best].fmt;
  out->lod = store->slot[slot_index].lod[best].lod;
  return 1;
}

/* One step of KDP §5's resolution: the committed atlas for `font`, but only
 * when the face declared for it is a face at all and set HAS_ATLAS. */
static int res_atlas_for(const gfx_res_store *store, int font,
                         gfx_res_view *out) {
  int face_index = res_face(store, font);
  int slot_index;

  if (face_index < 0) {
    return 0;
  }
  if ((store->face[face_index].flags & GFX_FONT_FLAG_HAS_ATLAS) == 0U) {
    return 0;
  }
  slot_index = res_find_slot(store, (uint16_t)font);
  if (slot_index < 0 || (int)store->slot[slot_index].kind !=
                            GFX_RES_KIND_GLYPH_ATLAS) {
    return 0;
  }
  return gfx_res_view_highest(store, (uint16_t)font, out);
}

int gfx_res_view_atlas(const gfx_res_store *store, uint8_t font,
                       gfx_res_view *out) {
  int guard;

  if (out == 0) {
    return 0;
  }
  out->data = 0;
  out->bytes = 0U;
  out->w = 0U;
  out->h = 0U;
  out->fmt = 0U;
  out->lod = 0U;
  if (store == 0) {
    return 0;
  }

  /* (1) a committed atlas for this font id, then (3) the face named by
   * fallback_font_id, resolved by the same rules, and ITS fallback in turn.
   * (2) — a local face matching family + weight + flags — has no registry in
   * this engine: its only local face is the system face the caller falls back
   * to, so a match there would shadow a streamed atlas and the order would be
   * a lie. The walk is bounded by the face table, so a producer that points two
   * faces at each other costs GFX_RES_FACES steps and then falls through to the
   * system face instead of spinning. */
  for (guard = 0; guard <= GFX_RES_FACES; ++guard) {
    int face_index;
    int next;
    if (res_atlas_for(store, (int)font, out)) {
      return 1;
    }
    face_index = res_face(store, (int)font);
    if (face_index < 0) {
      return 0; /* an undeclared face has set no HAS_ATLAS and no fallback */
    }
    next = (int)store->face[face_index].fallback;
    if (next == (int)GFX_FONT_FALLBACK_SYSTEM || next == (int)font) {
      return 0; /* the chain stops at this client's own system font */
    }
    font = (uint8_t)next;
  }
  return 0;
}

/* ---- CRC-32 ------------------------------------------------------------ */

uint32_t gfx_res_crc32(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFU;
  size_t i;
  int bit;

  if (data == 0) {
    return 0U;
  }
  for (i = 0U; i < len; ++i) {
    crc ^= (uint32_t)data[i];
    for (bit = 0; bit < 8; ++bit) {
      /* Reflected poly 0xEDB88320: shift right and xor the poly when the bit
       * shifted out was set. */
      crc = (crc >> 1) ^ (0xEDB88320U & (0u - (crc & 1U)));
    }
  }
  return crc ^ 0xFFFFFFFFU;
}

/* ---- The two draws ----------------------------------------------------- */

int gfx_res_draw_image(lk_ccanvas *c, int x, int y, int w, int h,
                       const gfx_res_view *image, int alpha) {
  int bytes_per_pixel;
  int stride;
  int row;
  int col;

  if (c == 0 || image == 0 || image->data == 0) {
    return 0;
  }
  if (w <= 0 || h <= 0) {
    return 0;
  }
  /* 1:1 or nothing. BLIT carries a destination box AND the resource declares
   * one; a box that is not the resource's own box would need a scaler this
   * build does not have, and drawing it sheared would be a picture that looks
   * right while the op is a lie. */
  if ((uint32_t)w > (uint32_t)image->w || (uint32_t)h > (uint32_t)image->h) {
    return 0;
  }
  if (image->fmt == GFX_RES_FMT_RGB565 || image->fmt == GFX_RES_FMT_RGB444) {
    bytes_per_pixel = 2;
  } else if (image->fmt == GFX_RES_FMT_RGB565A) {
    bytes_per_pixel = 3;
  } else {
    return 0; /* jpeg/png: stored, but no decoder in this build */
  }
  if ((uint64_t)w * (uint64_t)h * (uint64_t)bytes_per_pixel >
      (uint64_t)image->bytes) {
    return 0; /* the payload cannot address the box that was asked for */
  }
  if (alpha < 0) {
    alpha = 0;
  }
  if (alpha > 255) {
    alpha = 255;
  }

  /* ONE public draw call for the op, exactly as c_image counts itself, then
   * one c_plot per source pixel: the single work writer, so clip, the aperture,
   * the dirty mask, the bbox and touched_pixels are the shared ones. */
  c_op_begin(c);
  stride = (int)image->w;
  for (row = 0; row < h; ++row) {
    const uint8_t *src =
        image->data + (size_t)row * (size_t)stride * (size_t)bytes_per_pixel;
    for (col = 0; col < w; ++col) {
      const uint8_t *px = src + (size_t)col * (size_t)bytes_per_pixel;
      lk_rgba colour;
      int a;
      if (image->fmt == GFX_RES_FMT_RGB444) {
        /* The art's own nibble * 17 expansion, byte 0 = green/blue, byte 1 =
         * red, exactly as leafOS lk_image_at reads a little-endian RGB444
         * texel. Full 0..255 levels, not a 5/6-bit approximation. */
        colour.r = (uint8_t)((uint32_t)(px[1] & 0x0FU) * 17U);
        colour.g = (uint8_t)((uint32_t)(px[0] >> 4) * 17U);
        colour.b = (uint8_t)((uint32_t)(px[0] & 0x0FU) * 17U);
      } else {
        colour = gfx_rgb565_to_rgba(gfxi_get_u16(px));
      }
      if (bytes_per_pixel == 3) {
        /* Coverage modulates the source alpha with c_blit_a8's rounding, which
         * for an opaque (255) wire alpha is the alpha itself. */
        a = ((int)px[2] * alpha + 127) / 255;
      } else {
        a = alpha;
      }
      colour.a = (uint8_t)a;
      c_plot(c, x + col, y + row, colour);
    }
  }
  return 1;
}

int gfx_res_draw_text(lk_ccanvas *c, int x, int y, const gfx_res_view *atlas,
                      const char *s, lk_rgba ink) {
  const uint8_t *header;
  const uint8_t *bits;
  uint32_t cell_w;
  uint32_t cell_h;
  uint32_t first;
  uint32_t count;
  uint32_t rowbytes;
  uint64_t need;
  int64_t cx;
  int drawn = 0;

  if (atlas == 0 || atlas->data == 0 || s == 0) {
    return 0;
  }
  if (atlas->bytes < (uint32_t)GFX_RES_ATLAS_HEADER) {
    return 0;
  }
  header = atlas->data;
  cell_w = header[0];
  cell_h = header[1];
  first = header[2];
  count = header[3];
  if (cell_w < 1U || cell_w > (uint32_t)GFX_RES_ATLAS_CELL_MAX ||
      cell_h < 1U || cell_h > (uint32_t)GFX_RES_ATLAS_CELL_MAX || count < 1U) {
    return 0;
  }
  rowbytes = (cell_w + 7U) / 8U;
  need = (uint64_t)GFX_RES_ATLAS_HEADER +
         (uint64_t)count * (uint64_t)rowbytes * (uint64_t)cell_h;
  if (need > (uint64_t)atlas->bytes) {
    return 0;
  }

  if (c == 0) {
    return 0; /* validation-only walk: no pixels either way */
  }
  /* One draw call for the run — c_text's shape, so a streamed face and the
   * built-in face cost the same — and one c_plot per INKED pixel. */
  c_op_begin(c);
  cx = (int64_t)x;
  for (; *s != '\0'; ++s) {
    uint32_t ch = (uint32_t)(unsigned char)*s;
    if (ch >= first && ch < first + count) {
      uint32_t index = ch - first;
      uint32_t row;
      uint32_t col;
      bits = atlas->data + (size_t)GFX_RES_ATLAS_HEADER +
             (size_t)index * (size_t)rowbytes * (size_t)cell_h;
      for (row = 0U; row < cell_h; ++row) {
        const uint8_t *row_bits = bits + (size_t)row * (size_t)rowbytes;
        for (col = 0U; col < cell_w; ++col) {
          uint8_t byte = row_bits[col >> 3];
          if (((byte >> (uint32_t)(7U - (col & 7U))) & 1U) != 0U) {
            /* The advance is 64-bit so a run walking off INT_MAX cannot
             * overflow, exactly as c_text's does. */
            c_plot(c, (int)(cx + (int64_t)col), y + (int)row, ink);
          }
        }
      }
      drawn++;
    }
    /* An unmapped code point ADVANCES and draws nothing: no '?' is invented
     * here, because the substitute glyph belongs to a face this atlas is not. */
    cx += (int64_t)cell_w;
  }
  return drawn;
}
