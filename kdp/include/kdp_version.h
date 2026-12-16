/* kdp_version.h — the KDP library's own identity (NOT the wire version).
 *
 * LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=35; retired=33; rect=0x13.
 *
 * Library version 0.1.0 is the first public KDP release. The earlier 0.0.x
 * headers described the in-tree pre-release; wire v7/v8 changed the behaviour
 * of the existing text transform opcode (0x43) without renumbering it. That
 * behaviour change is carried by the wire header byte, not by this library
 * identity, so the first public library release is 0.1.0.
 *
 * The WIRE header byte is DERIVED from `kdp/ops/ops.json:wire.version`
 * (generated into `ops/generated/ops_wire.h` as GFX_WIRE_VERSION, currently 8).
 * This header deliberately does not define a wire version: the table is the
 * sole authority, and a consumer refuses older frames by name before reading
 * an op. Library version and wire version are independent axes. The dependency
 * pin is a commit SHA, not a version number; `kdp-v0.1.0` is only a tag name
 * the owner may later put on the gated commit.
 *
 * Frame dialect is still selected by flags bit 0; it is a third axis and is
 * not a version.
 */
#ifndef KDP_VERSION_H
#define KDP_VERSION_H

#define KDP_VERSION_MAJOR 0U
#define KDP_VERSION_MINOR 1U
#define KDP_VERSION_PATCH 0U
#define KDP_VERSION_STRING "0.1.0"

#endif /* KDP_VERSION_H */
