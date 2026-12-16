/* morpho.h — umbrella header for the KIN effects engine.
 *
 * morpho owns effects that expand to gyrfalcon primitive ops. An effect here
 * holds per-frame state and the integer arithmetic that turns tick index and
 * configuration into arguments for an existing gyrfalcon verb; it never
 * rasterises a pixel, never invents a wire op, and never knows the panel size.
 * See docs/MORPHO_ARCHITECTURE.md for the tier contract and the admission
 * rules a new effect has to pass.
 *
 * Members:
 *   mg_cd_effect.h — the CD face driver (gyrfalcon's c_cd_disc).
 *
 * Headers include each other by bare name ("mg_cd_effect.h"), which resolves
 * inside include/morpho/, so a consumer spells #include <morpho/morpho.h>.
 * Integer only, no heap, no mutable globals, no RNG, no clock.
 */
#ifndef MORPHO_MORPHO_H
#define MORPHO_MORPHO_H

#include "morpho_version.h"

#include "mg_cd_effect.h"

#endif /* MORPHO_MORPHO_H */
