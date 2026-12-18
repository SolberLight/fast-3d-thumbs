"""Generates the synthetic sample files used for the README preview (stdlib only).

  python gen_samples.py models OUTDIR            -> gear.stl vase.stl tower.stl knot.obj terrain.obj
                                                    honeycomb.3mf knob.stl (knob.stl feeds the 3DM preview)
  python gen_samples.py pack3mf OUT.3mf THUMB.png -> 3MF with the gear mesh + an embedded thumbnail
  python gen_samples.py pack3dm OUT.3dm PREVIEW.bmp -> minimal Rhino V8 .3dm holding only a compressed preview image
"""
import math
import struct
import sys
import zipfile
import zlib
from pathlib import Path


def quad(tris, a, b, c, d):
    tris.append((a, b, c))
    tris.append((a, c, d))


def radial(rfunc, z0, z1, nz, nt, cap_bottom=True, cap_top=True):
    rings = []
    for k in range(nz + 1):
        z = z0 + (z1 - z0) * k / nz
        ring = []
        for j in range(nt):
            t = 2 * math.pi * j / nt
            r = rfunc(t, z)
            ring.append((r * math.cos(t), r * math.sin(t), z))
        rings.append(ring)
    tris = []
    for k in range(nz):
        for j in range(nt):
            j2 = (j + 1) % nt
            quad(tris, rings[k][j], rings[k][j2], rings[k + 1][j2], rings[k + 1][j])
    if cap_bottom:
        c = (0.0, 0.0, z0)
        for j in range(nt):
            tris.append((c, rings[0][(j + 1) % nt], rings[0][j]))
    if cap_top:
        c = (0.0, 0.0, z1)
        for j in range(nt):
            tris.append((c, rings[-1][j], rings[-1][(j + 1) % nt]))
    return tris


def gear(teeth=18, r_root=24.0, r_tip=28.5, r_hole=6.0, h=8.0, per=20):
    n = teeth * per

    def prof(t):
        ph = (t * teeth / (2 * math.pi)) % 1.0
        if ph < 0.15:
            s = ph / 0.15
        elif ph < 0.45:
            s = 1.0
        elif ph < 0.6:
            s = 1.0 - (ph - 0.45) / 0.15
        else:
            s = 0.0
        return r_root + (r_tip - r_root) * s

    ob, ot, ib, it = [], [], [], []
    for j in range(n):
        t = 2 * math.pi * j / n
        c, s = math.cos(t), math.sin(t)
        r = prof(t)
        ob.append((r * c, r * s, 0.0)); ot.append((r * c, r * s, h))
        ib.append((r_hole * c, r_hole * s, 0.0)); it.append((r_hole * c, r_hole * s, h))
    tris = []
    for j in range(n):
        k = (j + 1) % n
        quad(tris, ob[j], ob[k], ot[k], ot[j])
        quad(tris, ib[k], ib[j], it[j], it[k])
        quad(tris, ot[j], ot[k], it[k], it[j])
        quad(tris, ob[k], ob[j], ib[j], ib[k])
    # raised hub
    hub = radial(lambda t, z: 11.0, h, h + 3.0, 1, 64, cap_bottom=False, cap_top=False)
    tris += hub
    for j in range(64):
        t0, t1 = 2 * math.pi * j / 64, 2 * math.pi * (j + 1) / 64
        quad(tris, (11 * math.cos(t0), 11 * math.sin(t0), h + 3), (11 * math.cos(t1), 11 * math.sin(t1), h + 3),
             (r_hole * math.cos(t1), r_hole * math.sin(t1), h + 3), (r_hole * math.cos(t0), r_hole * math.sin(t0), h + 3))
    tris += radial(lambda t, z: r_hole, h, h + 3.0, 1, 64, cap_bottom=False, cap_top=False)
    return tris


def vase():
    return radial(lambda t, z: (17 + 7 * math.sin(z / 15 + 0.4)) * (1 + 0.06 * math.cos(10 * t + z * 0.06)),
                  0, 95, 120, 160, cap_top=False)


def tower():
    def r(t, z):
        a = t - z * 0.036
        n = 4.0
        se = (abs(math.cos(a)) ** n + abs(math.sin(a)) ** n) ** (-1 / n)
        return (15 - z * 0.06) * se
    return radial(r, 0, 85, 170, 128)


def knob():
    def r(t, z):
        if z <= 14:
            return 16 + 1.1 * math.cos(30 * t)
        return 16 * math.sqrt(max(0.0, 1 - ((z - 14) / 7) ** 2)) + 0.01
    return radial(r, 0, 21, 60, 240)


def hex_cell(cx, cy, R, wall, h, floor=2.0):
    ang = [math.radians(60 * i) for i in range(6)]
    Ri = R - wall / math.cos(math.radians(30))
    o = [(cx + R * math.cos(a), cy + R * math.sin(a)) for a in ang]
    i = [(cx + Ri * math.cos(a), cy + Ri * math.sin(a)) for a in ang]
    tris = []
    for j in range(6):
        k = (j + 1) % 6
        quad(tris, (*o[j], 0), (*o[k], 0), (*o[k], h), (*o[j], h))
        quad(tris, (*i[k], floor), (*i[j], floor), (*i[j], h), (*i[k], h))
        quad(tris, (*o[j], h), (*o[k], h), (*i[k], h), (*i[j], h))
        tris.append(((cx, cy, 0), (*o[k], 0), (*o[j], 0)))
        tris.append(((cx, cy, floor), (*i[j], floor), (*i[k], floor)))
    return tris


def honeycomb():
    R, d = 12.0, math.sqrt(3) * 12.0
    tris = hex_cell(0, 0, R, 1.6, 72)
    heights = [52, 60, 44, 64, 48, 56]
    for n, hgt in enumerate(heights):
        a = math.radians(30 + 60 * n)
        tris += hex_cell(d * math.cos(a), d * math.sin(a), R, 1.6, hgt)
    return tris


def write_stl(path, tris):
    with open(path, 'wb') as f:
        f.write(b'fast3dthumbs sample'.ljust(80, b' '))
        f.write(struct.pack('<I', len(tris)))
        for a, b, c in tris:
            f.write(struct.pack('<12fH', 0, 0, 0, *a, *b, *c, 0))


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def norm(a): return mul(a, 1 / math.sqrt(dot(a, a)))


def write_obj_grid(path, verts, n, m, wrap_n, wrap_m, name):
    """Quads over an n x m vertex grid (OBJ, 1-based, Y-up)."""
    with open(path, 'w', newline='\n') as f:
        f.write(f'# fast3dthumbs sample\no {name}\n')
        for v in verts:
            f.write(f'v {v[0]:.4f} {v[1]:.4f} {v[2]:.4f}\n')
        for i in range(n if wrap_n else n - 1):
            for j in range(m if wrap_m else m - 1):
                i2, j2 = (i + 1) % n, (j + 1) % m
                a, b, c, d = i * m + j, i * m + j2, i2 * m + j2, i2 * m + j
                f.write(f'f {a + 1} {b + 1} {c + 1} {d + 1}\n')


def knot_obj(path, p=2, q=3, R=20.0, r=8.0, tube=4.2, n=420, m=24):
    def C(t):
        rr = R + r * math.cos(q * t)
        return (rr * math.cos(p * t), r * math.sin(q * t), rr * math.sin(p * t))  # Y-up
    verts = []
    for i in range(n):
        t = 2 * math.pi * i / n
        P = C(t)
        T = norm(sub(C(t + 1e-4), P))
        A = norm(P)
        N = norm(sub(A, mul(T, dot(A, T))))
        B = cross(T, N)
        for j in range(m):
            a = 2 * math.pi * j / m
            verts.append(add(P, add(mul(N, tube * math.cos(a)), mul(B, tube * math.sin(a)))))
    write_obj_grid(path, verts, n, m, True, True, 'knot')


def terrain_obj(path, n=90):
    verts = []
    for i in range(n):
        for j in range(n):
            x, z = (i / (n - 1) - 0.5) * 100, (j / (n - 1) - 0.5) * 100
            h = (9 * math.sin(x / 13) * math.cos(z / 17) + 5 * math.sin((x + z) / 9) + 3 * math.cos(x / 5 - z / 7)
                 + 14 * math.exp(-((x - 12) ** 2 + (z + 8) ** 2) / 500))
            verts.append((x, max(h, -4.0) * 1.7, z))
    write_obj_grid(path, verts, n, n, False, False, 'terrain')


def write_3mf(path, tris, thumb_png=None):
    index, verts, faces = {}, [], []
    for tri in tris:
        face = []
        for v in tri:
            key = (round(v[0], 4), round(v[1], 4), round(v[2], 4))
            if key not in index:
                index[key] = len(verts)
                verts.append(key)
            face.append(index[key])
        if len(set(face)) == 3:
            faces.append(face)
    model = ['<?xml version="1.0" encoding="UTF-8"?>\n<model unit="millimeter" xml:lang="en-US" '
             'xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02">\n<resources>\n'
             '<object id="1" type="model">\n<mesh>\n<vertices>\n']
    model += [f'<vertex x="{x:.4f}" y="{y:.4f}" z="{z:.4f}" />\n' for x, y, z in verts]
    model.append('</vertices>\n<triangles>\n')
    model += [f'<triangle v1="{a}" v2="{b}" v3="{c}" />\n' for a, b, c in faces]
    model.append('</triangles>\n</mesh>\n</object>\n</resources>\n<build>\n<item objectid="1" />\n</build>\n</model>\n')
    types = ('<?xml version="1.0" encoding="UTF-8"?>\n<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">'
             '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml" />'
             '<Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml" />'
             '<Default Extension="png" ContentType="image/png" /></Types>')
    rels = ('<?xml version="1.0" encoding="UTF-8"?>\n<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">'
            '<Relationship Target="/3D/3dmodel.model" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel" />')
    if thumb_png:
        rels += ('<Relationship Target="/Metadata/thumbnail.png" Id="rel1" '
                 'Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail" />')
    rels += '</Relationships>'
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as z:
        z.writestr('[Content_Types].xml', types)
        z.writestr('_rels/.rels', rels)
        z.writestr('3D/3dmodel.model', ''.join(model))
        if thumb_png:
            z.writestr('Metadata/thumbnail.png', Path(thumb_png).read_bytes())


def write_3dm(path, bmp_path):
    bmp = Path(bmp_path).read_bytes()
    off = struct.unpack_from('<I', bmp, 10)[0]
    _, w, h, planes, bpp, comp, _ = struct.unpack_from('<IiiHHII', bmp, 14)
    assert bpp == 24 and comp == 0
    bits = bmp[off:off + ((w * 24 + 31) // 32) * 4 * abs(h)]
    crc = lambda b: zlib.crc32(b) & 0xFFFFFFFF
    chunk = lambda tc, payload: struct.pack('<IQ', tc, len(payload)) + payload
    z = zlib.compress(bits, 9)
    record = struct.pack('<IiiHHIIiiII', 40, w, h, 1, 24, 0, len(bits), 0, 0, 0, 0)
    record += struct.pack('<I', len(bits)) + struct.pack('<I', crc(bits)) + b'\x01'
    record += chunk(0x40008000, z + struct.pack('<I', crc(z)))
    preview = chunk(0x20008025, record + struct.pack('<I', crc(record)))
    table = chunk(0x10000014, preview + struct.pack('<Iq', 0xFFFFFFFF, 0))
    body = (b'3D Geometry File Format       80'
            + chunk(0x00000001, b'fast3dthumbs sample: preview image only\x00') + table)
    body += chunk(0x00007FFF, struct.pack('<Q', len(body) + 20))
    Path(path).write_bytes(body)


if __name__ == '__main__':
    cmd = sys.argv[1]
    if cmd == 'models':
        out = Path(sys.argv[2]); out.mkdir(parents=True, exist_ok=True)
        write_stl(out / 'gear.stl', gear())
        write_stl(out / 'vase.stl', vase())
        write_stl(out / 'tower.stl', tower())
        write_stl(out / 'knob.stl', knob())
        knot_obj(out / 'knot.obj')
        terrain_obj(out / 'terrain.obj')
        write_3mf(out / 'honeycomb.3mf', honeycomb())
    elif cmd == 'pack3mf':
        write_3mf(sys.argv[2], gear(), thumb_png=sys.argv[3])
    elif cmd == 'pack3dm':
        write_3dm(sys.argv[2], sys.argv[3])
