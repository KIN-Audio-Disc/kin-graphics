# kin-graphics

Graphics family repository: the KDP display protocol and its executor, the
gyrfalcon renderer, sepia text/font rasterisation, and morpho effects.

## Engines

| Engine       | Role |
| ------------ | ---- |
| `kdp`        | Display protocol: grammar, executor, generated op surface and goldens |
| `gyrfalcon`  | Integer renderer; consumes sepia translation units |
| `sepia`      | Font/text rasterisation and font artefact baking |
| `morpho`     | Integer effects; builds against gyrfalcon |
| `shared/`    | `wire_prefix.inc`, the shared flagged-length/TLV prefix walk |

Each engine remains its own CMake root with its own presets and build tree; the
root CMake file only orchestrates the per-engine gate.

## Provenance

Migrated from `kin-engines` at commit `34a44cdd` (full SHA
`34a44cdd51ae10f39dd3c4fbb1e5a448641e6a25`). Source files are copied verbatim
from that commit; the root aggregator was reduced to this family's four
engines. Consumer pins in leafOS, branchOS and the website are updated
separately — this repository does not change them.

## Build and test

From the repository root:

```sh
cmake --preset host-debug
cmake --build --preset host-debug
ctest --preset host-tests --output-on-failure --no-tests=error
```

The root configure/build drives each engine's `host-debug` preset in the
engine's own source directory; `ctest` runs each engine's own suite. A suite that
runs zero tests fails the gate (`--no-tests=error`). The same triple runs on push
and pull requests in `.github/workflows/gates.yml`.

## Licence

AGPL-3.0 — see `LICENSE`. Original code is AGPL-3.0; third-party and separately
licensed components keep their own terms, listed in `NOTICE`.
