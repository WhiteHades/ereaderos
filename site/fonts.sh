#!/usr/bin/env bash
# Cuts Allo to what the site shows: Latin text, weights 400 to 700, its own roundness.
# Both fonts are SIL OFL 1.1; see project/legal. Run after a font update.
set -euo pipefail
cd "$(dirname "$0")"
uv run -q --no-project --with fonttools --with brotli python -m fontTools.varLib.instancer node_modules/allo-font/fonts/webfonts/AlloVariable.woff2 wght=400:700 ROND=50 -o /tmp/allo.ttf -q
uv run -q --no-project --with fonttools --with brotli python -m fontTools.subset /tmp/allo.ttf --unicodes=U+0020-007E,U+00A0-00FF,U+2010-2015,U+2018-201D,U+2022,U+2026,U+00D7 \
    --layout-features=kern,liga,calt,ccmp,locl,mark,tnum --flavor=woff2 --output-file=src/assets/fonts/allo.woff2
rm /tmp/allo.ttf
