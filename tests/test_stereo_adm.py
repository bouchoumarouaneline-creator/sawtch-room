#!/usr/bin/env python3
"""stereo -> ADM : python3 tests/test_stereo_adm.py <stereo_to_adm>"""
import array, math, os, random, struct, subprocess, sys, tempfile
import xml.etree.ElementTree as ET

exe, FS, NF, failures = os.path.abspath(sys.argv[1]), 48000, 96000, 0


def check(ok, msg):
    global failures
    print("  [%s] %s" % ("ok   " if ok else "ECHEC", msg)); failures += not ok


def wav(path, l, r, rate=FS, ch=2):
    a = array.array("f", [v for p in zip(l, r) for v in p]).tobytes()
    b = b"WAVEfmt " + struct.pack("<IHHIIHH", 16, 3, ch, rate, rate * ch * 4, ch * 4, 32) + b"data" + struct.pack("<I", len(a)) + a
    open(path, "wb").write(b"RIFF" + struct.pack("<I", len(b)) + b)


def run(l, r, *args, **k):
    with tempfile.TemporaryDirectory() as d:
        i, o = d + "/i.wav", d + "/o.wav"; wav(i, l, r, **k)
        p = subprocess.run([exe, i, o, *args], capture_output=True)
        if p.returncode: return None, None
        b = open(o, "rb").read()
    assert struct.unpack("<I", b[4:8])[0] == len(b) - 8
    c, p = {}, 12
    while p < len(b):
        n = struct.unpack("<I", b[p + 4:p + 8])[0]; c[b[p:p + 4]] = b[p + 8:p + 8 + n]; p += 8 + n + (n & 1)
    raw = c[b"data"]; v = [int.from_bytes(raw[k:k + 3], "little", signed=True) / 8388607 for k in range(0, len(raw), 3)]
    return c, [v[k::10] for k in range(10)]


rms = lambda v: 10 * math.log10(sum(x * x for x in v) / len(v) + 1e-20)
rnd = random.Random(1); noise = lambda a=0.1: [rnd.gauss(0, 1) * a for _ in range(NF)]
m, a, b = noise(), noise(0.05), noise(0.05); L, R = [x + y for x, y in zip(m, a)], [x + y for x, y in zip(m, b)]
c, o = run(L, R, "--keep-level", "--amount", "0")
s = math.sqrt(.5)
check(max(rms([x + s * z - y for x, y, z in zip(o[k], t, o[2])]) for k, t in ((0, L), (1, R))) < -120, "repli stereo identique a l'original (amount 0)")
root = ET.fromstring(c[b"axml"]); tag = lambda e: e.tag.split("}")[-1]
ids = {v for e in root.iter() for k, v in e.attrib.items() if k.endswith("ID") and tag(e) != "audioBlockFormat"}
refs = {e.text for e in root.iter() if tag(e).endswith("Ref")}
check(refs <= ids and len(c[b"chna"]) == 404, "metadonnees ADM : toutes les references existent")
check(all(c[b"chna"][4 + 40 * k + 2:][:12].decode() in ids for k in range(10)), "chna et axml d'accord")
_, o = run(m, m, "--keep-level"); check(max(map(rms, o[4:])) < -100, "mono : rien autour, tout devant")
_, o = run(m, [0] * NF, "--keep-level"); check(max(map(rms, o[4:])) < -60, "son tout a gauche : reste devant a gauche")
_, o = run(a, b, "--keep-level"); check(min(map(rms, o[4:])) > rms(o[0]) - 6, "ambiance : autour de l'auditeur")
_, o = run(a, b, "--keep-level", "--surround", "0"); p = lambda q: 10 * math.log10(sum(10 ** (rms(x) / 10) for x in q))
check(abs(p(o) - p([a, b])) < 1.5, "--surround 0 : puissance conservee")
_, o = run([x * 9 for x in m], [x * 9 for x in m]); check(max(max(map(abs, x)) for x in o) <= 0.892, "crete sous -1 dBFS")
check(run(m, m, rate=44100)[0] is None and run(m, m, ch=1)[0] is None, "44.1 kHz ou mono : refuses proprement")
if len(sys.argv) > 2:   # petit fichier ADM pour tests/test_player.cpp
    with tempfile.TemporaryDirectory() as d:
        wav(d + "/i.wav", L * 5, R * 5); subprocess.run([exe, d + "/i.wav", sys.argv[2]], check=True, stdout=subprocess.DEVNULL)
print("%d echec(s)" % failures); sys.exit(failures > 0)
