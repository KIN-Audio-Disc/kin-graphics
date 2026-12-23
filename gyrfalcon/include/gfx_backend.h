/* gfx_backend.h — the backend instruction set, one seam below the decoder.
 *
 * KDP owns the grammar (kdp/ops/ops.json). ops_exec.c owns validation, decode,
 * transform refusals and frame bookkeeping. This header owns ONLY the contract
 * between that decoder and a pixel backend: one function, one op at a time,
 * with the executor state opaque. Software C is the reference; nemaGFX is a
 * candidate. A candidate takes an op only where a byte-exact differential
 * device golden proves it — otherwise it delegates to the reference below.
 *
 * This header names no opcode, payload field, generated id or candidate
 * mapping: those belong to KDP and to branchOS/config/nema_op_map.json.
 * Admission by differential golden is specified in docs/BACKEND_SEAM.md.
 */
#ifndef GFX_BACKEND_H
#define GFX_BACKEND_H

#include <stddef.h>
#include <stdint.h>

/* Per-frame executor state. A backend never reads its fields; it receives the
 * opcode and the already validated payload and returns 1 drawn / 0 skipped. */
typedef struct gfx_backend_exec gfx_backend_exec_t;

enum gfx_backend_kind {
  GFX_BACKEND_REFERENCE = 0, /* the one software C implementation */
  GFX_BACKEND_GPU = 1        /* candidate: needs an admitted device golden */
};

typedef struct gfx_backend {
  const char *name; /* diagnostics only, never a wire value */
  int kind;         /* gfx_backend_kind */
  int (*draw_op)(gfx_backend_exec_t *state, uint8_t opcode,
                 const uint8_t *payload, size_t payload_size,
                 const char **why);
} gfx_backend_t;

/* The reference backend. gfx_exec_frame and gfx_exec_frame_res use it. */
const gfx_backend_t *gfx_backend_software(void);

/* Delegate ONE op to the software reference. A GPU backend MUST use this for
 * every op it has not been admitted to: inventing a pixel rule in a backend
 * would be a second rasteriser, which ADR 0001 forbids. */
int gfx_backend_reference_draw_op(gfx_backend_exec_t *state, uint8_t opcode,
                                  const uint8_t *payload, size_t payload_size,
                                  const char **why);

#endif /* GFX_BACKEND_H */
