/* res_msdf.c — the wire-bound MSDF face view (gyrfalcon_internal.h).
 *
 * A face is reachable only when FONT_FACE declared HAS_MSDF and the resource
 * id (the font id) holds a committed MSDF LOD. The payload is read FIELD BY
 * FIELD into a borrowed sepia_font_t; there is no struct cast at the wire and
 * no host-side metrics/atlas binding. The glyph records use Sepia's canonical
 * 16-byte ABI, so one codepoint lookup and one advance rule serve every
 * native text draw.
 */
#include "gyrfalcon_internal.h"

_Static_assert(sizeof(sepia_glyph_t) == GFX_RES_MSDF_GLYPH_BYTES,
               "the MSDF resource's glyph stride is Sepia's canonical ABI");

static int32_t rd_i32(const uint8_t *p) {
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}

static uint32_t rd_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_u16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* One header predicate for both readers: RES_COMMIT refuses a malformed
 * payload at the barrier, and this face view refuses the same header at draw
 * time. Eleven facts about the 24-byte record are decided here, so a new
 * field or a looser bound cannot be checked by only one of them. */
int gfx_res_msdf_header_ok(const uint8_t *data, uint32_t declared) {
  uint16_t glyph_count = rd_u16(data + 10U);
  uint16_t kern_count = rd_u16(data + 20U);
  uint16_t atlas_w = rd_u16(data + 12U);
  uint16_t atlas_h = rd_u16(data + 14U);
  uint32_t atlas_bytes = rd_u32(data + 16U);
  uint32_t upm = (uint32_t)rd_i32(data);
  uint64_t need;

  if (declared < GFX_RES_MSDF_HEADER_BYTES ||
      declared > GFX_RES_LOD_BYTES) {
    return 0;
  }
  if (glyph_count == 0U || glyph_count > GFX_RES_MSDF_GLYPHS_MAX ||
      rd_u16(data + 22U) != 0U || atlas_w == 0U || atlas_h == 0U ||
      upm < GFX_DOMAIN_RESOURCE_UPM_MIN ||
      upm > GFX_DOMAIN_RESOURCE_UPM_MAX || data[8U] == 0U ||
      rd_i32(data + 4U) <= 0 ||
      (uint64_t)atlas_w * atlas_h * 3U != atlas_bytes) {
    return 0;
  }
  need = GFX_RES_MSDF_HEADER_BYTES +
         (uint64_t)glyph_count * GFX_RES_MSDF_GLYPH_BYTES +
         (uint64_t)kern_count * GFX_RES_MSDF_KERN_BYTES + (uint64_t)atlas_bytes;
  return need <= (uint64_t)declared;
}

static int view_zero(gfx_msdf_face_view *view) {
  uint8_t *p = (uint8_t *)view;
  size_t i;
  for (i = 0U; i < sizeof(*view); ++i) {
    p[i] = 0U;
  }
  return 0;
}

int gfx_res_view_msdf_face(const gfx_res_store *store, uint8_t font,
                           gfx_msdf_face_view *view) {
  const gfx_res_slot *slot = 0;
  const gfx_res_lod *best = 0;
  const uint8_t *data;
  uint16_t glyph_count;
  uint16_t atlas_w;
  uint16_t atlas_h;
  uint16_t kern_count;
  size_t window;
  uint32_t prev_cp = 0U;
  uint64_t prev_key = 0U;
  int i;

  if (view == 0) {
    return 0;
  }
  view_zero(view);
  if (store == 0) {
    return 0;
  }
  for (i = 0; i < GFX_RES_FACES; ++i) {
    if (store->face[i].used != 0U && store->face[i].font == font &&
        (store->face[i].flags & GFX_FONT_FLAG_HAS_MSDF) != 0U) {
      break;
    }
  }
  if (i == GFX_RES_FACES) {
    return 0;
  }
  for (i = 0; i < GFX_RES_SLOTS; ++i) {
    if (store->slot[i].used == 0U || store->slot[i].id != (uint16_t)font ||
        store->slot[i].kind != GFX_RES_KIND_MSDF_FACE) {
      continue;
    }
    for (int j = 0; j < GFX_RES_LODS; ++j) {
      const gfx_res_lod *lod = &store->slot[i].lod[j];
      if (lod->committed != 0U &&
          (best == 0 || lod->lod > best->lod)) {
        best = lod;
      }
    }
    if (best != 0) {
      slot = &store->slot[i];
      break;
    }
  }
  if (slot == 0 || best == 0 || best->fmt != GFX_RES_FMT_MSDF) {
    return 0;
  }
  /* The highest committed LOD wins; its buffer is one fixed pool window. */
  {
    int best_index = -1;
    for (i = 0; i < GFX_RES_LODS; ++i) {
      if (&slot->lod[i] == best) {
        best_index = i;
      }
    }
    if (best_index < 0) {
      return 0;
    }
    window = ((size_t)(slot - store->slot) * GFX_RES_LODS +
              (size_t)best_index) * GFX_RES_LOD_BYTES;
  }
  data = store->pool + window;
  if (!gfx_res_msdf_header_ok(data, best->declared)) {
    return 0;
  }
  glyph_count = rd_u16(data + 10U);
  kern_count = rd_u16(data + 20U);
  atlas_w = rd_u16(data + 12U);
  atlas_h = rd_u16(data + 14U);
  view->face.glyphs = (const sepia_glyph_t *)(data + GFX_RES_MSDF_HEADER_BYTES);
  view->face.kerns = (const sepia_kern_t *)(data + GFX_RES_MSDF_HEADER_BYTES +
                     (size_t)glyph_count * GFX_RES_MSDF_GLYPH_BYTES);
  view->face.glyph_count = glyph_count;
  view->face.kern_count = kern_count;
  /* Canonical codepoints: sorted, unique and valid Unicode scalars. */
  for (i = 0U; i < glyph_count; ++i) {
    uint32_t cp = view->face.glyphs[i].codepoint;
    if (cp <= prev_cp && i != 0U) return view_zero(view), 0;
    if (cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
      return view_zero(view), 0;
    }
    prev_cp = cp;
  }
  /* Kern records are strict (left<<16|right) sorted, with no duplicates. */
  for (i = 0U; i < kern_count; ++i) {
    const sepia_kern_t *k = &view->face.kerns[i];
    uint64_t key = ((uint64_t)k->left_cp << 16) | (uint64_t)k->right_cp;
    if ((i != 0U && key <= prev_key) ||
        (k->left_cp >= 0xD800U && k->left_cp <= 0xDFFFU) ||
        (k->right_cp >= 0xD800U && k->right_cp <= 0xDFFFU)) {
      return view_zero(view), 0;
    }
    prev_key = key;
  }
  view->face.upm = rd_i32(data);
  view->face.ascender_fu = 0;
  view->face.descender_fu = 0;
  view->face.linegap_fu = 0;
  view->face.pxrange_q8 = rd_i32(data + 4U);
  view->face.bake_px = data[8U];
  view->face.reserved[0] = 0U;
  view->face.reserved[1] = 0U;
  view->face.reserved[2] = 0U;
  view->atlas = data + GFX_RES_MSDF_HEADER_BYTES +
                (size_t)glyph_count * GFX_RES_MSDF_GLYPH_BYTES +
                (size_t)kern_count * GFX_RES_MSDF_KERN_BYTES;
  view->atlas_w = (int)atlas_w;
  view->atlas_h = (int)atlas_h;
  if (!sepia_atlas_validate(&view->face, view->atlas,
                            view->atlas_w, view->atlas_h)) {
    return view_zero(view);
  }
  return 1;
}
