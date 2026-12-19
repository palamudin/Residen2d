#!/usr/bin/env python3
"""Bake Resident2d's material atlas from Matter Lab Studio (reference/Resident3d/benchmarks/matter-lab/bake.cjs).
Writes 3 WebP strips per recipe order (granite, basalt, porphyry, lava), 256 px per layer:
  albedo.webp   RGB = Basecolor (sRGB),  A = Roughness
  normal.webp   RGB = Normal (tangent, +Y), A = Occlusion
  emission.webp RGB = Emission (sRGB)
Usage (repository root, Node.js 22+ and Pillow): python3 src/materials/make.py [seed] [lavaSteps]"""
import os, subprocess, sys, shutil
from PIL import Image
root = os.path.dirname(os.path.abspath(__file__))
lab = os.path.join(root, '..', '..', 'reference', 'Resident3d', 'benchmarks', 'matter-lab')
seed = sys.argv[1] if len(sys.argv) > 1 else '218'
steps = sys.argv[2] if len(sys.argv) > 2 else '20'
subprocess.run(['node', 'bake.cjs', 'all', seed, '512', steps], cwd=lab, check=True)
names = ['Granite', 'Basalt', 'Porphyry', 'Lava']
S = 256
out = {k: Image.new('RGBA', (S * 4, S)) for k in ['albedo', 'normal', 'emission']}
for k, n in enumerate(names):
    d = os.path.join(lab, 'materials', f'{n}-{seed}-512-s{steps if n == "Lava" else 0}')
    L = lambda f, m='RGB': Image.open(os.path.join(d, f)).convert(m).resize((S, S), Image.LANCZOS)
    a = L('Basecolor.png'); a.putalpha(L('Roughness.png', 'L')); out['albedo'].paste(a, (k * S, 0))
    nm = L('Normal.png'); nm.putalpha(L('Occlusion.png', 'L')); out['normal'].paste(nm, (k * S, 0))
    out['emission'].paste(L('Emission.png').convert('RGBA'), (k * S, 0))
for k, im in out.items():
    im.save(os.path.join(root, k + '.webp'), 'WEBP', quality=88, method=6, exact=True)
    print(k, os.path.getsize(os.path.join(root, k + '.webp')), 'bytes')
shutil.rmtree(os.path.join(lab, 'materials'))
