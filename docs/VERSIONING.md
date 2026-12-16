# Versioning

Four libraries live in one repository but ship separately. That means **one
repository revision is not one releasable thing** — a consumer pins an engine,
not a tree. This document is the rule that makes a pin meaningful.

## Scheme

Semantic versioning, **per library**, from `0.1.0` while pre-1.0:

LIVE KDP IDENTITY: wire.version=8; library=0.1.0; active=36; retired=33; rect=0x13.

| Bump | Trigger |
|---|---|
| **major** | any breaking change to a public header: removed or renamed symbol, changed parameter meaning, changed geometry/format convention, changed byte output of a golden |
| **minor** | additive only: new verb, new function, new optional parameter at the end of an argument list |
| **patch** | behaviour-identical: performance, internal refactor, documentation, test coverage |

Pre-1.0 the rules still apply; `0.x` is not a licence to break consumers
silently, it is a statement that the API may still grow.

### What counts as breaking in each engine

- **gyrfalcon** — the committed golden hashes are the contract. *Any* change
  that moves a hash is at minimum a **minor** bump, and a **major** one if a
  consumer could notice without being told (radius convention, dither order,
  aperture rule, packing). Performance work that holds every hash is a patch.
- **noctilio** — a changed tile format, changed latency contract, or changed
  resampler phase semantics is major. A new DSP primitive is minor. The
  vocoder's latency numbers are part of the API: preferring the pre-latency
  cursor is observable to a consumer.
- **nautilus** — from `0.2.0` the rules apply: the gesture surface (sample /
  event / context ABI, tick units) is part of the contract, so 2-D points or
  millisecond timing in the gesture API would be major, while a new event type
  or a new tunable is minor. Animation and HID remain unshipped; the coordinate
  and detent models keep the same rules when they move.
- **arachnid** — versioning applies from its first line: the logging core is
  0.1.0; the other seven legs are reserved.
- **kdp** — the library version in `kdp/include/kdp_version.h` is independent
  of the wire version in `kdp/ops/ops.json`. A wire bump that changes opcode
  meaning or payload is forced by `wire.version` and refused by header byte;
  it does not itself set the library number. The header change is the
  library-version record. The first public release is library **0.1.0**;
  the in-tree `0.0.x` headers were pre-release. Wire v7/v8 re-meant active
  opcode `0x43` (`transform`) for text under a one-off owner waiver, so the
  behavioural wire changes are not retroactively described by `0.0.1`.
  Consumers pin a **commit SHA**; `kdp-v0.1.0` is only the tag name to put on
  that gated commit if and when the owner authorizes tagging.

### Two axes, one pin

`wire.version` (currently 8) names the byte a decoder reads before any op; the
library version (currently 0.1.0) names the source tree. They move separately:
wire 8 with library 0.1.0 is the intended release identity, and neither number
is a dependency pin. A dependency pin is the gated commit SHA — it cannot be
re-pointed, while a tag can. Do not derive one axis from the other in a gate;
`kdp/tests/check_identity.py` pins both literals independently and rejects a
stale header or stale live-doc number.

## Tags

Per-library, prefixed:

```
gyrfalcon-v0.2.0
noctilio-v0.2.0
nautilus-v0.1.0
kdp-v0.1.0
```

The two bare tags `v0.1.0` and `v0.1.1` are **historical only**: they date
from 2026-10-20 and interleave with the per-engine tags rather than predating
`AGENTS.md`'s correction. They point at tree states, not engine releases. Do
not add another bare tag. The KDP library release, when tagged, is
`kdp-v0.1.0` (annotated, on its gated commit); creating that tag is a separate
owner decision, not part of the identity change.

A tag is created **only on a commit whose full gate is green** for that
library:

```
cd <engine> && cmake --preset host-debug && cmake --build build/host-debug \
  && ctest --preset host-debug
```

### The pin is a commit; a tag is a name for one

A consumer pins a **commit**. That is not a new mechanism: a submodule gitlink
is a sha either way, so the tag was never the stored form of a pin — only the
name a human read beside it. A consumer may therefore pin a gated commit that
was never tagged, and that pin is not weaker. It is stricter: a sha cannot be
re-pointed or deleted, and a tag can.

What the tag used to carry was the claim *"this commit's gate was green."* That
claim travels in the version-bump commit instead — the commit that moves the
header is the version record, its message states the gate it passed and the
measurement behind it, and `git show <sha>` is what a consumer reads. A tag,
when one is created, points at that commit and repeats its summary.

The obligation this moves, stated so it does not get quietly dropped: **the
version bump lands in the same batch as the change that earns it, and that
commit names its gate result.** A pin whose sha is truthful and whose version
string is not is the worst of both — a consumer reads 0.9.0 from a library that
contains an op 0.9.0 does not have, and no tag would have caught it either.

## Where the version lives

**One source per library: a checked-in header.**

```
gyrfalcon/include/gyrfalcon_version.h
noctilio/include/noctilio/noctilio_version.h
nautilus/include/nautilus/nautilus.h      (existing macros)
kdp/include/kdp_version.h                 (library identity only; wire in ops.json)
```

`CMakeLists.txt` reads that header with a regex and passes the value to
`project(... VERSION ...)`, so the header is authoritative and the build system
cannot disagree with it. A gate asserts the two agree, which is cheaper than
trusting comment discipline.

Rationale for a checked-in header rather than a `configure_file`-generated one:
both engines build with `-ffreestanding -nostdlib` for wasm32, and a generated
header adds a build-directory include path to every consumer. A three-line
header is not worth that.

## Why this is groundwork for Arachnid

Arachnid is a debug, logging and statistics engine. Its records name the engine
build they describe — "this frame cost came from gyrfalcon 0.2.0, this DSP load
from noctilio 0.2.0". That is only possible if each engine can report its own
version from inside a freestanding context, which is exactly what the version
macros provide. A debug corpus annotated with vague versions is worse than no
annotation.

## Release checklist

1. Gate green on the presets the library documents (gyrfalcon: `host-debug`,
   `host-release`; noctilio: `host-debug`, `host-sse`, `host-neon`).
2. The commit message carries the change in the repo's voice — the rationale,
   the measurement, and any known loss stated rather than suppressed. There is
   no changelog file to update: **the version-bump commit below is the version
   record**, and it is the per-version summary a consumer pinning it reads. A
   tag, if you create one, points at that commit and repeats the summary.
3. Bump the library's version header, and nothing else's.
4. If you tag, tag `<engine>-v<version>` **on the commit that was gated**, not
   on a later commit that also touched the library — use `-a` so the tag
   carries the summary. Tagging is optional and is no longer what makes a pin
   meaningful; what is not optional is that the bump commit names its gate.
5. If the op table changed, `python3 gyrfalcon/tools/genops/genops.py --check`
   must pass — the table carries its own `"version"` integer, which is a wire
   version and is independent of the library version.
