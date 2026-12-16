/* gyrfalcon_res.h — the KDP resource store: what `blit` and `text` draw from.
 *
 * KDP carries resources OUT OF BAND on the same stream (docs/KDP.md §4,
 * "Progressive images"): a producer declares a resource and one of its levels
 * of detail, streams the payload in chunks behind live frames, and COMMITS it.
 * `blit` and `text` then reference a resource by id and draw whatever has been
 * committed for it. This header is the store those four streaming ops fill and
 * those two draws read.
 *
 * THE FOUR RULES THE STORE EXISTS TO KEEP (docs/KDP.md §4), each of them a
 * property of the STATE here rather than of a caller's good behaviour:
 *
 *  1. Draw the HIGHEST COMMITTED LOD held for a resource. Every LOD record
 *     keeps its own wire `lod` level and its own commit flag, so `gfx_res_view`
 *     answers the highest level that was actually committed, not the last one
 *     that was announced.
 *  2. Never draw a PARTIALLY RECEIVED LOD. `RES_COMMIT` is the barrier: a
 *     record with `committed == 0` is invisible to every reader here, and a
 *     commit that arrives before the declared byte count is REFUSED (named),
 *     so the previous LOD keeps drawing instead of a half-image replacing it.
 *  3. A draw of a resource with no committed LOD draws NOTHING. Every reader
 *     returns 0 and leaves the caller's frame untouched — "nothing" is not a
 *     black rectangle and not a cleared frame; the op is a counted, named skip
 *     and the pixels that were there stay there.
 *  4. `RES_EVICT` frees a resource. Eviction clears the id's slot AND its
 *     payload, so the next `blit` misses exactly as if the resource had never
 *     arrived, and the pool space is reusable immediately.
 *
 * And the font half (docs/KDP.md §5): `FONT_FACE` declares a face, its
 * HAS_ATLAS flag and its fallback chain, and `gfx_res_view_atlas` walks the
 * resolution order — committed atlas for the font id, then the fallback face's
 * atlas — returning 0 at the end so the caller uses its own system face. This
 * engine's ONE local face IS its system face (the built-in 6x8 table), so step
 * 2 of the §5 order ("a local font matching family + weight + flags") has no
 * registry to match against here and cannot shadow a streamed atlas; that
 * collapse is stated in the operator table rather than hidden.
 *
 * BUDGET, AND WHO PAYS IT. The store is a plain struct with a fixed payload
 * pool — no allocation anywhere, before or after init, and no pointer into
 * itself, so a caller may place it in .bss, on the stack, or in an arena it
 * already owns:
 *
 *   GFX_RES_POOL_BYTES = 2 resources x 2 LODs x 196,608 B = 786,432 B
 *   + up to GFX_RES_BOOKKEEPING_BYTES (1 KiB) of descriptors
 *   = GFX_RES_STORE_BYTES 787,456 B (769 KiB), pinned by the
 *     _Static_assert below.
 *
 * THAT NUMBER IS A DECISION, NOT A ROUND NUMBER. The owner first set 65,536 B
 * on 2026-11-16 against what the product composed then: a 176x176 RGB565
 * medallion at 61,952 B, a 52x52 RGB565 tile at 5,408 B and a 96-glyph 1-bit
 * atlas at 3,076 B. The full-quality Book face did not fit: its 32 px /
 * pxrange 4 bake is a 24 B header, 99 x 16 B glyph records and a 161,472 B
 * atlas = 163,080 B with kerns omitted. The 16 px / pxrange 2 rebake fitted
 * the old window but changed glyph topology (holes in T, M, N, Z and *), so
 * the owner chose the full quality cascade for leafOS v0.35.0 and raised one
 * LOD window to 196,608 B = three wasm pages, leaving 33,528 B over the Book
 * face. The AP510DL carries 512 Mbit (64 MiB) of PSRAM scratch
 * (FIRMWARE/AP510DL_TEMPLATE/docs/HARDWARE.md), so the 786,432 B pool spends
 * 1.17% of it. The window this replaced was 2,048 B, which could not hold the
 * atlas, let alone the medallion, and refused both by name. The full
 * arithmetic lives at GFX_RES_LOD_BYTES, where whoever next raises it will
 * look first.
 *
 * It is ALLOCATED BY THE CALLER, not fixed inside the executor, and the budget
 * is what makes that more than tidiness: `lk_ccanvas` is embedded BY VALUE in
 * leafOS's `lk_core`, whose exact size leafOS gates (tests/test_text_raster.c,
 * "if that number moves again, this gate should stop and ask"). A store inside
 * the canvas would spend 769 KiB of a 240x240 panel's core arena and stop that
 * gate, for a capability only a producer of images and streamed faces needs. A
 * caller that streams resources passes a `gfx_res_store` to
 * `gfx_exec_frame_res`; a caller that does not keeps calling `gfx_exec_frame`,
 * pays 0 bytes, and sees exactly the behaviour it had before this existed.
 *
 * Nothing here knows about ops: the wire decode lives in src/ops_exec.c and
 * this file owns the state, the payload formats and the two draw loops. Both
 * loops write through c_plot — the engine's ONE work writer — so the clip
 * stack, the round aperture, the dirty mask and the cost counters see every
 * pixel a resource paints, exactly as they see a c_rect's. The glyph loop is
 * c_text's own shape (src/ctext.c): one c_op_begin per run, then one c_plot per
 * INKED pixel, so a streamed face and the built-in face cost the same and
 * differ only in which table the bits come from.
 *
 * Freestanding, integer-only, allocation-free, no clock, no libm.
 */
#ifndef GYRFALCON_RES_H
#define GYRFALCON_RES_H

#include <stddef.h>
#include <stdint.h>

#include "gyrfalcon_color.h"
#include "ops_wire.h" /* one generated image/sprite flag domain */

/* ---- Capacity ---------------------------------------------------------- */

/* Resource ids held at once. The wire's id is a u16, so the store is a small
 * linear table searched by id, not an indexed array: an id is a handle a
 * producer chooses. TWO is the owner's number (2026-11-16) and it is the pool
 * restated — two windows' worth of ids live at once, which is the medallion on
 * screen plus the atlas drawing over it, or a tile while the next medallion
 * streams. A window this size is not the cheap thing eight 2 KiB ones were, so
 * a third id is REFUSED BY NAME at RES_DECLARE and the producer's escalation
 * is an evict, not a bigger table. */
#define GFX_RES_SLOTS 2
/* LOD records per resource. Two levels of detail is what KDP §4 describes (a
 * cheap LOD 0 that lands immediately, a sharp LOD 1 that replaces it), and two
 * is also the honest number of payload windows a resource can hold at once. A
 * third level is REFUSED BY NAME while both are committed rather than
 * overwriting one: the committed payloads are what is on screen, and a stream
 * that has not committed is the only record that may be recycled. */
#define GFX_RES_LODS 2
/* Payload bytes per LOD — the OWNER'S DECISION, raised for the v0.35.0 full
 * quality cascade. The arithmetic that chose it:
 *
 *   a 176x176 RGB565 medallion     176 x 176 x 2            =  61,952 B
 *   a  52x 52 RGB565 tile           52 x  52 x 2            =   5,408 B
 *   a  96-glyph 1-bit atlas, 16x16   4 + 96 x 2 x 16         =   3,076 B
 *   full-quality Book MSDF face     24 + 99 x 16 + 161,472  = 163,080 B
 *
 * 65,536 B held the first three but not the Book face at 32 px / pxrange 4.
 * The 16 px / pxrange 2 bake fitted, but its glyph topology changed (holes in
 * T, M, N, Z and *), so full quality won: one window is now 196,608 B (three
 * wasm pages). 2 slots x 2 LODs x 196,608 = 786,432 B of pool (768 KiB),
 * plus at most 1 KiB of descriptors = 787,456 B (769 KiB), 1.17% of the
 * AP510DL's 512 Mbit (64 MiB) PSRAM scratch
 * (FIRMWARE/AP510DL_TEMPLATE/docs/HARDWARE.md). It replaces 2,048 B, the size
 * KDP §4's own worked example declares (RES_DECLARE(res=7, kind=IMAGE, lod=0,
 * 32x32, RGB565, 2048)) — a 32x32 icon exactly, and smaller than the atlas, so
 * the old window refused a real streamed face by name. A declaration above
 * the window is still REFUSED BY NAME at RES_DECLARE rather than truncated,
 * and the _Static_asserts below pin the budget, the worst-case atlas and the
 * full-quality face against it. */
#define GFX_RES_LOD_BYTES 196608

#define GFX_RES_POOL_BYTES (GFX_RES_SLOTS * GFX_RES_LODS * GFX_RES_LOD_BYTES)
/* Descriptor allowance: 2 slots x 2 LOD records + 8 faces + the pool. Capped
 * so that adding a field to a record is a compile error here rather than an
 * unstated cost in a caller's arena (the records take 264 B of the 1,024 B; the
 * allowance is headroom, not a measurement, and the assert below is what makes
 * it one). */
#define GFX_RES_BOOKKEEPING_BYTES 1024
#define GFX_RES_STORE_BYTES (GFX_RES_POOL_BYTES + GFX_RES_BOOKKEEPING_BYTES)

/* Declared faces (FONT_FACE). A face is (id, flags, weight, fallback); 8 is
 * the number a UI with a text, a heading and a mono face needs, doubled. */
#define GFX_RES_FACES 8
/* Family name kept per face, silently truncated to this many bytes. Nothing in
 * this build matches on it (§5 step 2 has no local registry here); it is kept
 * because it is what the wire carried, and a future local face table reads it
 * from here rather than from a second copy. */
#define GFX_RES_FAMILY_BYTES 16

/* ---- Wire enums (ops/ops.json res_declare / font_face, docs/KDP.md §3.1) -- */

#define GFX_RES_KIND_IMAGE 0
#define GFX_RES_KIND_GLYPH_ATLAS 1
/* An MSDF face resource carries one header, sepia_glyph_t records and the
 * packed RGB888 field, so FONT_FACE can bind a face that the native text op
 * reads without any host-side metrics/atlas call. */
#define GFX_RES_KIND_MSDF_FACE 2
#define GFX_RES_KIND_COUNT 3

#define GFX_RES_FMT_RGB565 0  /* 2 B/px: little-endian u16, 5-6-5 */
#define GFX_RES_FMT_RGB565A 1 /* 3 B/px: u16 5-6-5 then u8 alpha */
#define GFX_RES_FMT_JPEG 2    /* declared, stored, NOT drawable: no decoder */
#define GFX_RES_FMT_PNG 3     /* declared, stored, NOT drawable: no decoder */
#define GFX_RES_FMT_RGB444 4  /* 2 B/px: little-endian `(r << 8) | (g << 4) | b` */
#define GFX_RES_FMT_MSDF 5     /* 3 B/px: packed RGB888 signed field (Sepia) */
#define GFX_RES_FMT_COUNT 6

/* ONE generated flag domain for BOTH image branches. The rotated branch
 * routes through the sprite sampler and the scaled branch through image.c;
 * reinterpreting wire bit 0 in only one of them was a second authority. The
 * names below are aliases of the table's GFX_DOMAIN_IMAGE_* values, so an
 * executor check, a sampler check and a producer all read the same number. */
#define GFX_IMAGE_FLAG_REVERSE_Y GFX_DOMAIN_IMAGE_FLAG_REVERSE_Y
#define GFX_IMAGE_FLAG_ROW_FADE GFX_DOMAIN_IMAGE_FLAG_ROW_FADE
#define GFX_IMAGE_FLAG_CLIP_MEDALLION GFX_DOMAIN_IMAGE_FLAG_CLIP_MEDALLION
#define GFX_IMAGE_FLAG_CLIP_REFLECT GFX_DOMAIN_IMAGE_FLAG_CLIP_REFLECT
#define GFX_IMAGE_FLAG_KNOWN GFX_DOMAIN_IMAGE_FLAG_KNOWN
#define GFX_IMAGE_DITHER_EXACT 0u
#define GFX_IMAGE_DITHER_ORDERED GFX_DOMAIN_IMAGE_DITHER_MAX
/* The sprite sampler's legacy names are the SAME domain, not a narrower one. */
#define GFX_SPRITE_FLAG_MIRROR_Y GFX_IMAGE_FLAG_REVERSE_Y
#define GFX_SPRITE_FLAG_ROW_FADE GFX_IMAGE_FLAG_ROW_FADE
#define GFX_SPRITE_FLAG_KNOWN GFX_IMAGE_FLAG_KNOWN
#define GFX_SPRITE_DITHER_EXACT GFX_IMAGE_DITHER_EXACT
#define GFX_SPRITE_DITHER_ORDERED GFX_IMAGE_DITHER_ORDERED

/* The generic image op's bounded flags (ops.json `image`, 0xCA). The wire u8
 * IS these constants: no mapping table, and a bit outside GFX_IMAGE_FLAG_KNOWN
 * is a counted, named refusal at the executor. REVERSE-Y and ROW-FADE reproduce
 * leafOS's reflection; the two CLIP bits are EXPLICIT producers' selectors for
 * the medallion disc (image.c:338-340) and the mirrored foot (image.c:425-432),
 * never bits inferred from a box's position. */

#define GFX_FONT_FLAG_ITALIC 0x01u
#define GFX_FONT_FLAG_MONOSPACE 0x02u
#define GFX_FONT_FLAG_HAS_ATLAS 0x04u
#define GFX_FONT_FLAG_HAS_MSDF 0x08u
#define GFX_FONT_FLAG_KNOWN                                                    \
  (GFX_FONT_FLAG_ITALIC | GFX_FONT_FLAG_MONOSPACE |                           \
   GFX_FONT_FLAG_HAS_ATLAS | GFX_FONT_FLAG_HAS_MSDF)

/* MSDF face resource payload, little-endian, field by field (never a struct
 * cast at the wire):
 *   i32 upm, i32 pxrange_q8, u8 bake_px, u8 reserved,
 *   u16 glyph_count, u16 atlas_w, u16 atlas_h, u32 atlas_bytes,
 *   u16 kern_count, u16 reserved                              (24 B)
 *   glyph_count * 16 B sepia_glyph_t records (canonical codepoint order)
 *   kern_count * 6 B sepia_kern_t records, strict (left<<16|right) order
 *   atlas_w * atlas_h * 3 B RGB888 field
 * Kern records are absent by construction here: one glyph lookup authority
 * (sepia_glyph_by_codepoint) and one advance rule, no duplicate fallback. */
#define GFX_RES_MSDF_HEADER_BYTES 24u
#define GFX_RES_MSDF_KERN_BYTES 6u
#define GFX_RES_MSDF_GLYPH_BYTES 16u
#define GFX_RES_MSDF_GLYPHS_MAX 255u
/* The original 32 px / pxrange 4 Book bake: 99 codepoints, no kern records.
 * This is the payload the enlarged LOD exists to hold; both the byte count and
 * the fit are compile-time contracts, not a producer's promise. */
#define GFX_RES_MSDF_BOOK_GLYPHS 99u
#define GFX_RES_MSDF_BOOK_ATLAS_BYTES 161472u
#define GFX_RES_MSDF_BOOK_BYTES                                             \
  (GFX_RES_MSDF_HEADER_BYTES +                                            \
   GFX_RES_MSDF_BOOK_GLYPHS * GFX_RES_MSDF_GLYPH_BYTES +                  \
   GFX_RES_MSDF_BOOK_ATLAS_BYTES)
_Static_assert(GFX_RES_MSDF_BOOK_BYTES == 163080u,
               "the Book face is 24 + 99 x 16 + 161,472 = 163,080 B");
_Static_assert(GFX_RES_MSDF_BOOK_BYTES <= GFX_RES_LOD_BYTES,
               "one LOD window must hold the full-quality Book face");
/* "fallback_font_id chains ... or KDP_FONT_FALLBACK_SYSTEM (0xFF) to stop at
 * the client's own system font" (docs/KDP.md §5). */
#define GFX_FONT_FALLBACK_SYSTEM 0xFFu

/* ---- The glyph-atlas payload ------------------------------------------
 *
 * A GLYPH_ATLAS payload is four header bytes then `count` glyph cells, each
 * `cell_h` rows of ceil(cell_w / 8) bytes, MSB-first, row-major, 1 = ink —
 * the packing font_6x8 already uses, one bit per pixel, because a 64-colour
 * panel wants coverage and not colour. Glyph `i` covers the code point
 * `first + i`, and is the only streamed thing the store interprets: there is
 * no rasteriser here, `gfx_res_draw_text` reads a cell's bits and plots each
 * INKED pixel through c_plot — the same loop shape c_text uses for font_6x8,
 * so the two faces differ in which table the bits come from and in nothing
 * else.
 *
 *   u8 cell_w, u8 cell_h, u8 first, u8 count
 *   then count * cell_h * ceil(cell_w / 8) bytes
 *
 * cell_w/cell_h above GFX_RES_ATLAS_CELL_MAX are refused at commit rather than
 * clamped: the bound is what keeps one streamed face inside one LOD window
 * (a 16x16 cell for 96 glyphs is 4 + 96 x 2 x 16 = 3,076 B, which the 196,608 B
 * window holds with room to spare — the _Static_assert below pins exactly
 * that, so a worst-case face cannot become undeclarable by accident).
 */
#define GFX_RES_ATLAS_HEADER 4u
#define GFX_RES_ATLAS_CELL_MAX 16
#define GFX_RES_ATLAS_GLYPHS_MAX 96u /* printable ASCII 32..127 */
/* The largest atlas this header can describe: every glyph at the cell bound. */
#define GFX_RES_ATLAS_ROWBYTES_MAX ((GFX_RES_ATLAS_CELL_MAX + 7) / 8)
#define GFX_RES_ATLAS_BYTES_MAX                                       \
  (GFX_RES_ATLAS_HEADER +                                             \
   GFX_RES_ATLAS_GLYPHS_MAX * GFX_RES_ATLAS_ROWBYTES_MAX * GFX_RES_ATLAS_CELL_MAX)

/* ---- Records ----------------------------------------------------------- */

/* One level of detail. `present` means RES_DECLARE opened it and the stream is
 * being received; `committed` means RES_COMMIT closed it and it may be drawn.
 * A record is DRAWABLE only when `committed` is set — that single flag is rule
 * 2, in one place. */
typedef struct {
  uint32_t declared;  /* bytes the producer promised at RES_DECLARE */
  uint32_t received;  /* contiguous bytes accepted so far */
  uint16_t w, h;      /* the box the producer declared for this LOD */
  uint8_t present;
  uint8_t committed;
  uint8_t lod; /* the wire's level, kept so "highest committed" is answerable */
  uint8_t fmt; /* GFX_RES_FMT_* */
} gfx_res_lod;

typedef struct {
  uint16_t id; /* the wire's resource id */
  uint8_t used;
  uint8_t kind; /* GFX_RES_KIND_*: what the payload means */
  gfx_res_lod lod[GFX_RES_LODS];
} gfx_res_slot;

typedef struct {
  char family[GFX_RES_FAMILY_BYTES];
  uint16_t weight;
  uint8_t font;
  uint8_t flags; /* GFX_FONT_FLAG_* */
  uint8_t fallback;
  uint8_t used;
  uint8_t family_len;
} gfx_res_face;

typedef struct gfx_res_store {
  gfx_res_slot slot[GFX_RES_SLOTS];
  gfx_res_face face[GFX_RES_FACES];
  /* The payload pool. Every LOD owns a fixed GFX_RES_LOD_BYTES window, so
   * there is no allocator, no fragmentation and no accounting that can drift:
   * LOD i of slot s lives at window (s * GFX_RES_LODS + i). */
  uint8_t pool[GFX_RES_POOL_BYTES];
} gfx_res_store;

_Static_assert(sizeof(gfx_res_store) <= GFX_RES_STORE_BYTES,
               "the resource store must fit its stated budget: "
               "GFX_RES_POOL_BYTES + GFX_RES_BOOKKEEPING_BYTES");
_Static_assert(sizeof(gfx_res_store) >= GFX_RES_POOL_BYTES,
               "the pool is IN the store, not beside it");
_Static_assert(GFX_RES_LOD_BYTES >= GFX_RES_ATLAS_BYTES_MAX,
               "a worst-case glyph atlas (96 glyphs of 16x16) must fit one LOD "
               "window, or a real streamed face is refused by name");

/* A READER'S VIEW of one committed LOD: the payload pointer, the box and the
 * format, so an op can draw without knowing the slot/LOD index arithmetic.
 * Zeroed by a reader that found nothing (rule 3). */
typedef struct {
  const uint8_t *data; /* the payload inside the store's pool */
  uint32_t bytes;      /* the declared size <= GFX_RES_LOD_BYTES */
  uint16_t w, h;
  uint8_t fmt;
  uint8_t lod;
} gfx_res_view;

/* ---- Lifecycle --------------------------------------------------------- */

/* Zero everything: every slot free, every face undeclared. No allocation ever
 * happens after this point, and this point allocates nothing either. */
void gfx_res_init(gfx_res_store *store);

/* ---- The four streaming ops (KDP §3.1 0x80..0x83, docs/KDP.md §4) -------
 *
 * Each returns NULL when the op was ACCEPTED, or a static reason string when
 * it was refused, so the executor can count and name it through the one skip
 * channel it already has. A refusal never changes a drawable record: a bad
 * chunk is dropped whole (never stored partially), so the LOD in the store is
 * exactly the LOD that was committed.
 *
 * A NULL store is a refused declare/chunk/commit and a no-op evict, because a
 * host that never attached a store has no place to put a resource. */

/* Declare one LOD. `kind` is GFX_RES_KIND_*, `fmt` GFX_RES_FMT_*, `w`/`h` the
 * declared box and `bytes` the payload size that will follow. Refused when the
 * kind or format is not in the wire enums, when `bytes` exceeds
 * GFX_RES_LOD_BYTES, when every slot is taken by another id, when this LEVEL is
 * already committed (one payload window per level — the committed pixels are
 * not overwritten by an incoming stream), or when both records hold committed
 * levels. A declaration NEVER destroys a drawable LOD; only an uncommitted
 * stream can lose its window. */
const char *gfx_res_declare(gfx_res_store *store, uint16_t id, int kind,
                            int lod, int w, int h, int fmt, uint32_t bytes);

/* One payload chunk. Refused when no declaration is open for the id, when
 * `offset` is not the byte count already received (the receiver enforces
 * contiguity — ops.json res_chunk), and when `offset + n` would run past the
 * DECLARED size (rule 2: a partially received LOD never becomes drawable, and
 * a chunk that overflows the declaration is refused by name instead of being
 * clipped to fit or written past the window). */
const char *gfx_res_chunk(gfx_res_store *store, uint16_t id, uint32_t offset,
                          const uint8_t *data, uint16_t n);

/* Commit the most recently declared LOD of `id` (rule 2's barrier). Refused
 * when nothing is open, when the payload is incomplete (`received !=
 * declared`), when a non-zero `crc32` does not match the payload (a zero CRC
 * means the sender computed none — ops.json res_commit), and when the payload
 * cannot describe the box it declares at its own format. On acceptance the
 * record becomes drawable; on refusal it stays invisible. */
const char *gfx_res_commit(gfx_res_store *store, uint16_t id, uint32_t crc32);

/* Free the id's slot and every LOD in it (rule 4). Idempotent; a NULL store or
 * an id that was never declared is a no-op. */
void gfx_res_evict(gfx_res_store *store, uint16_t id);

/* Declare a face (KDP §5, opcode 0x84). `family` is copied and truncated to
 * GFX_RES_FAMILY_BYTES. Refused when every face slot is taken by another font
 * id, or when `flags` sets a bit the wire does not define. Re-declaring a known
 * font id REPLACES its record, which is how a producer re-points a fallback. */
const char *gfx_res_font_face(gfx_res_store *store, int font, int flags,
                              int weight, int fallback, const char *family,
                              int n);

/* ---- Readers ----------------------------------------------------------- */

/* Rule 1 + rule 3 in one call: 1 and `*out` filled when `id` holds a committed
 * LOD (the highest level it holds), 0 and `*out` zeroed when it does not. */
int gfx_res_view_highest(const gfx_res_store *store, uint16_t id,
                         gfx_res_view *out);

/* KDP §5's resolution order, as far as this engine can resolve it: (1) a
 * committed GLYPH_ATLAS for `font` when its declared face set HAS_ATLAS, then
 * (3) the same for `fallback_font_id` and its own fallback chain, bounded so a
 * cycle cannot spin. Returns 0 when the chain ends, which is the caller's cue
 * to use its system face (step 4). Step 2 (a local face matching family +
 * weight + flags) has no registry in this engine: its only local face IS the
 * system face, so a match there could only shadow a streamed atlas. */
int gfx_res_view_atlas(const gfx_res_store *store, uint8_t font,
                       gfx_res_view *out);

/* CRC-32 (reflected, poly 0xEDB88320, init/xorout 0xFFFFFFFF) over `len`
 * bytes — the same algorithm the KDP encoder uses for RES_COMMIT. Bitwise, no
 * table: a commit is at most GFX_RES_LOD_BYTES long and happens once per LOD,
 * so 2 KiB of table for the hot path would be cost with no consumer. */
uint32_t gfx_res_crc32(const uint8_t *data, size_t len);

/* ---- The two draws ----------------------------------------------------
 *
 * Both are the last place a resource becomes pixels, and both are called with
 * a view a reader just returned, so neither can be reached with a LOD that was
 * never committed. */

/* Draw `w x h` of an IMAGE view at (x, y), 1:1, in `alpha` coverage (0..255).
 * fmt 0/1/4: RGB565 / RGB565A / RGB444 are decoded to lk_rgba with the wire's
 * own expander and written through c_plot, the engine's single work writer, so
 * the clip stack, the aperture, the dirty record and the touched count are the
 * shared ones. RGB444's tight 2 B/texel is expanded nibble * 17 exactly as the
 * art's own class does: byte 0's high nibble is green, byte 0's low nibble is
 * blue and byte 1's low nibble is red, all full-scale 0..255 levels. fmt 2/3
 * (JPEG/PNG) draw NOTHING here — a decoder is not this layer's business — and
 * the caller refuses them by name instead of drawing a placeholder. Returns 1
 * when it drew, 0 when it drew nothing. */
int gfx_res_draw_image(lk_ccanvas *c, int x, int y, int w, int h,
                       const gfx_res_view *image, int alpha);

/* The sprite verb (ops.json `sprite`, src/sprite.c): ONE integer RGB444 blit
 * over a committed IMAGE view. `angle` is BAM16; 0 is the plain 1:1 draw from
 * (x, y) as top-left, and a non-zero angle makes (x, y) the centre of the
 * inclusive [-w/2, w/2] x [-h/2, h/2] destination square and inverse-maps each
 * pixel with the fused Q16 +32768 rule, clamping the source to the LOD box.
 * `flags` carries GFX_SPRITE_FLAG_MIRROR_Y and GFX_SPRITE_FLAG_ROW_FADE;
 * `dither` is GFX_SPRITE_DITHER_EXACT or GFX_SPRITE_DITHER_ORDERED. Both are
 * bounded enums checked by the caller (the executor) before this verb runs;
 * this function draws nothing and returns 0 for an RGB444 view it cannot
 * address. The leafOS FOOTPRINTS are enforced here before any texel is read:
 * the rotated medallion disc, the centred medallion square's disc and the
 * mirrored reflection's disc (ops.json `sprite`). Every painted pixel goes
 * through c_plot — never a second writer — after ONE destination-pixel
 * quantisation through the one blue-noise policy (the wire `dither` field is
 * frozen and inert). Returns 1 when it reached
 * the canvas, 0 otherwise. */
int gfx_res_draw_sprite(lk_ccanvas *c, int x, int y, int w, int h,
                        const gfx_res_view *image, uint16_t angle,
                        uint8_t flags, uint8_t dither, uint8_t alpha);

/* The generic image verb (ops.json `image`, src/image_draw.c): ONE integer
 * loop that scales a committed RGB444 IMAGE LOD into an ARBITRARY w x h box.
 * Unlike gfx_res_draw_image (1:1) and gfx_res_draw_sprite (the LOD's own box),
 * this one maps the destination edge-to-edge into the SOURCE SIZE THE VIEW
 * CARRIES: `sx = w==1 ? 0 : i*(sw-1)/(w-1)`, `sy = h==1 ? 0 :
 * j*(sh-1)/(h-1)`, with REVERSE-Y taking `(sh-1) - j*(sh-1)/(h-1)` (and the
 * h == 1 fold keeping sh-1). ROW-FADE is `base*(h-1-j)/(h-1)` (h == 1 keeps
 * base) and skips a row that rounds to zero. `flags` carries the two row bits
 * plus the two explicit footprint selectors GFX_IMAGE_FLAG_CLIP_MEDALLION and
 * GFX_IMAGE_FLAG_CLIP_REFLECT; those predicates are evaluated before a texel
 * is read or a blue-noise threshold is taken. `dither` carries the frozen
 * GFX_IMAGE_DITHER_EXACT/ORDERED wire values but is inert: the ONE quantisation
 * through lk_color_quant_px at the DESTINATION (x+i, y+j) uses the tile and
 * channel phase for both values. Every pixel goes through c_plot, so clip,
 * aperture, dirty mask and touched count are the shared ones. No float, no
 * allocation, no second rasteriser and no second transform path: the executor
 * refuses a non-identity matrix by name. Returns 1 when it reached the canvas,
 * 0 for a view/box/field it cannot draw (no pixel moved). */
int gfx_res_draw_image_scaled(lk_ccanvas *c, int x, int y, int w, int h,
                              const gfx_res_view *image, uint8_t flags,
                              uint8_t dither, uint8_t alpha);

/* Draw the run `s` in `ink` from a GLYPH_ATLAS view at (x, y), advancing by the
 * atlas' own cell width. A code point outside [first, first + count) advances
 * but draws nothing — no '?' is invented, because a streamed face has no
 * substitute glyph and the engine's built-in one belongs to the other face.
 * Bits are plotted through c_plot exactly as c_text plots font_6x8's, so
 * z-order is call order and the glyph goes through the clip stack, the
 * aperture and the dirty record like any other draw. Returns the number of
 * cells it actually painted. */
int gfx_res_draw_text(lk_ccanvas *c, int x, int y, const gfx_res_view *atlas,
                      const char *s, lk_rgba ink);

#endif /* GYRFALCON_RES_H */
