# Checks the piece-built track in src/main.c: walks the pieces like build_track(), then looks for stretches of
# road closer than a wall's width to each other, arcs tighter than their own half width (a folded inner edge),
# road below the ground (height 0) and slopes steeper than MAX_SLOPE. A stretch BRIDGE_CLEAR above another
# passes over it.
# Writes output/<name>.png (needs ImageMagick). Run: python3 tools/track_check.py [RIDGE, FLOW, ...: a list in main.c,
# PIECES by default; or a draft file with a PIECES list]
import math, re, subprocess, os, sys
src = open(os.path.join(os.path.dirname(__file__), '..', 'src', 'main.c')).read()
arg = sys.argv[1] if len(sys.argv) > 1 else 'PIECES'
draft, lst = (open(arg).read(), 'PIECES') if os.path.isfile(arg) else (src, arg)
body = draft[draft.index(lst + '[]'):]
body = body[:body.index('};')]
pieces = [(float(a), float(b), float(c), g, float(r)) for a, b, c, g, r in
          re.findall(r'\{(-?[\d.]+), (-?[\d.]+), (-?[\d.]+), (\w+), (-?[\d.]+)(?:, \w+)*\}', body)]
MAX_SLOPE = 0.2
CLEAR = float(re.search(r'#define BRIDGE_CLEAR ([\d.]+)', src).group(1))  # a road this far above another passes over it
SMOOTH = int(re.search(r'#define SMOOTH (\d+)', src).group(1))
x = z = h = y = 0.0; w = pieces[0][2]; pts = [(x, z, w)]; ys = [0.0]; gates = []; ok = True
for size, deg, hw, gate, rise in pieces:
    if gate != '0': gates.append(len(pts) - 1)
    ang = math.radians(deg); length = abs(ang) * size if deg else size; w0 = w
    if deg and size - max(w0, hw) < 3: print(f'arc r={size} folds its inner edge (half width {hw})'); ok = False
    steps = max(1, round(length / 3))
    for k in range(1, steps + 1):
        hm = h - ang / steps / 2; h -= ang / steps
        x += math.sin(hm) * length / steps; z += math.cos(hm) * length / steps; w = w0 + (hw - w0) * k / steps
        pts.append((x, z, w)); ys.append(ys[-1] + rise / steps)
def smooth(a):  # the same moving average as build_track(), twice
    for _ in range(2):
        a = [sum(a[max(0, min(len(a) - 1, i + k))] for k in range(-SMOOTH, SMOOTH + 1)) / (2 * SMOOTH + 1) for i in range(len(a))]
    return a
ys = smooth(ys)
low = min(ys)
slope = max(abs(ys[i + 1] - ys[i]) / math.dist(pts[i][:2], pts[i + 1][:2]) for i in range(len(pts) - 1))
if low < -0.01: print(f'a road edge goes {-low:.1f} below the ground'); ok = False
if slope > MAX_SLOPE: print(f'slope {slope:.2f} is steeper than {MAX_SLOPE}'); ok = False
print(f'height {min(ys):.1f} to {max(ys):.1f}, steepest slope {slope:.2f}')
n = len(pts); worst = (1e9, None)
for i in range(n):
    for j in range(i + 1, n):
        if (j - i) * 3 < 1.6 * (pts[i][2] + pts[j][2]) + 12: continue  # neighbours along the road
        if abs(ys[i] - ys[j]) >= CLEAR: continue  # one passes over the other
        gap = math.dist(pts[i][:2], pts[j][:2]) - pts[i][2] - pts[j][2] - 1
        if gap < worst[0]: worst = (gap, (i, j))
if worst[0] < 4: print('road too close to itself at points', worst[1]); ok = False
print(f'points {n} (MAX_PTS in main.c must be more), length {round(sum(math.dist(pts[i][:2], pts[i+1][:2]) for i in range(n-1)))}, '
      f'closest other stretch {worst[0]:.1f}, gates at {gates}')
xs = [p[0] for p in pts]; zs = [p[1] for p in pts]; S = 1.5; pad = 25
W = int((max(xs) - min(xs) + 2 * pad) / S); H = int((max(zs) - min(zs) + 2 * pad) / S)
img = bytearray(b'\x28' * (W * H * 3))
for i in sorted(range(n), key=lambda i: ys[i]):  # higher road drawn over lower, and lighter
    px, pz, r = pts[i]
    cx = (px - min(xs) + pad) / S; cz = (max(zs) - pz + pad) / S; rr = r / S
    col = (60, 130, 235) if i < 8 else (250, 210, 40) if any(abs(i - g) < 2 for g in gates[:-1]) else (225, 50, 45) if i >= gates[-1] else (225, 225, 225)
    for yy in range(int(cz - rr), int(cz + rr) + 1):
        for xx in range(int(cx - rr), int(cx + rr) + 1):
            if 0 <= yy < H and 0 <= xx < W and (xx - cx) ** 2 + (yy - cz) ** 2 <= rr * rr: img[(yy * W + xx) * 3:(yy * W + xx) * 3 + 3] = bytes(min(255, int(c * (0.75 + ys[i] / 60))) for c in col)
name = os.path.splitext(os.path.basename(arg))[0] if os.path.isfile(arg) else 'track' if lst == 'PIECES' else lst.lower()
out = os.path.join(os.path.dirname(__file__), '..', 'output', name + '.png')
subprocess.run(['magick', 'ppm:-', out], input=b'P6\n%d %d\n255\n' % (W, H) + bytes(img), check=True)
print('OK' if ok else 'PROBLEMS', '->', os.path.normpath(out))
