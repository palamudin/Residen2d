#!/bin/sh
# Build Resident2d: C -> one wasm module (no Emscripten, no libc), inlined into one HTML page.
#   src/sim2d.c + src/index.html + src/materials/*.webp  ->  dist/index.html
set -e
cd "$(dirname "$0")"
mkdir -p dist
clang --target=wasm32 -O3 -msimd128 -ffast-math -fno-builtin -nostdlib -Wl,--no-entry \
  -Wl,--initial-memory=67108864 -Wl,--max-memory=67108864 -o dist/sim2d.wasm src/sim2d.c
python3 - <<'PY'
import base64
b = base64.b64encode(open('dist/sim2d.wasm', 'rb').read()).decode()
m = lambda k: base64.b64encode(open(f'src/materials/{k}.webp', 'rb').read()).decode()
html = open('src/index.html').read().replace('__SIM2D_WASM_BASE64__', b)
for k in ('albedo', 'normal', 'emission'):  # Matter Lab material atlas (src/materials/make.py)
    html = html.replace(f'__MAT_{k.upper()}__', m(k))
open('dist/index.html', 'w').write(html)
PY
ls -l dist
