#!/usr/bin/env bash
# bake-kin — bake the KIN transport icons (U+E001-U+E006) for LeafOS.
#
# The KIN face lives in Glyphs (KIN.glyphs) and reaches sepia as an OTF
# exported through the Glyphs MCP font_export job. This script is the
# repeatable second half: OTF -> MSDF artefact (sepia_metrics.h + atlas).
# The Glyphs export itself stays manual (it needs the bridge + a saved
# doc with a Regular instance); everything after the export is here.
#
# Usage:
#   ./bake-kin.sh [--font <otf>] [--out <dir>] [--size <px>] [--pxrange <px>]
#
# Defaults:
#   --font  $KIN_FONT_OTF or /Volumes/KIN/FIRMWARE/FONTS/kin-export/KINfont-Regular.otf
#   --out   $KIN_BAKE_OUT or <repo>/sepia/tools/fontbake/out/kin-icons
#   --codepoints U+E001-U+E006 (play/pause/rewind/shuffle/loop/fastforward)
#   --licence-id KIN-original-plentynights-lab
#   --attribution "KIN (c) plentynights lab, 2026."
#   --size 32 --pxrange 4
#
# Gates (mirrors the documented fontbake selftest): bake is reproducible,
# metrics sorted, atlas covers, pxrange agrees, licence recorded. Exit 2
# is a fontbake refusal (same codes as fontbake.py).

set -euo pipefail

KIN_FONT_OTF="${KIN_FONT_OTF:-$HOME/Desktop/FIRMWARE/FONTS/kin-export/KINfont-Regular.otf}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# <kin-engines>/sepia/tools/fontbake -> kin-engines root is three up.
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
OUT="${KIN_BAKE_OUT:-$REPO_ROOT/sepia/tools/fontbake/out/kin-icons}"
FONT="$KIN_FONT_OTF"
SIZE=32
PXRANGE=4

while [ $# -gt 0 ]; do
  case "$1" in
    --font) FONT="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --size) SIZE="$2"; shift 2 ;;
    --pxrange) PXRANGE="$2"; shift 2 ;;
    -h|--help) sed -n '2,30p' "$0" | sed 's/^# //;s/^#*$//'; exit 0 ;;
    *) echo "unknown arg: $1" >&2; exit 2 ;;
  esac
done

VENV_PY="${SEPIA_PYTHON:-$HOME/.cache/sepia-fontbake/venv/bin/python}"
if [ ! -x "$VENV_PY" ]; then
  echo "bake-kin: sepia venv python not found: $VENV_PY" >&2
  echo "  python3 -m venv ~/.cache/sepia-fontbake/venv && ~/.cache/sepia-fontbake/venv/bin/pip install fonttools==4.67.0 pillow==13.0.0" >&2
  exit 2
fi
if [ ! -f "$FONT" ]; then
  echo "bake-kin: font not found: $FONT" >&2
  echo "  Export it first: Glyphs MCP font_export (instance Regular, format otf) to that path, or pass --font." >&2
  exit 2
fi
KIN_ENGINES="${KIN_ENGINES:-$HOME/Desktop/FIRMWARE/kin-engines}"
# If this script was invoked from a copied tree, prefer the checkout that
# contains fontbake.py next to this script; else the env default.
if [ -f "$SCRIPT_DIR/fontbake.py" ]; then
  KIN_ENGINES="$(cd "$SCRIPT_DIR/../../.." && pwd)"
fi

"$VENV_PY" "$KIN_ENGINES/sepia/tools/fontbake/fontbake.py" \
  --font "$FONT" --out "$OUT" \
  --codepoints "U+E001-U+E006" \
  --licence-id KIN-original-plentynights-lab \
  --attribution "KIN (c) plentynights lab, 2026." \
  --size "$SIZE" --pxrange "$PXRANGE"

"$VENV_PY" "$KIN_ENGINES/sepia/tools/fontbake/selftest.py" \
  --font "$FONT" --licence-id KIN-original-plentynights-lab \
  --attribution "KIN (c) plentynights lab, 2026." \
  --codepoints "U+E001-U+E006"

echo "bake-kin: OK -> $OUT"
echo "  next: leafos/scripts/install-kin-face.mjs $OUT"
