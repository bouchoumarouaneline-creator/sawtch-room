#!/usr/bin/env python3
"""Niveaux de SAWTCH ADM : fabrique de petits fichiers ADM, les rend, mesure la sortie.
   python3 tests/test_adm.py <sawtch_adm> <hrtf.bin>"""
import math, os, struct, subprocess, sys, tempfile

exe, hrtf = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
FS, failures = 48000, 0


def check(ok, msg):
    global failures
    print("  [%s] %s" % ("ok   " if ok else "ECHEC", msg))
    failures += not ok


def write_adm(path, kind, hz, amp=0.1, swap=()):
    obj = kind == "OBJ"
    code, typ = ("0003", "Objects") if obj else ("0001", "DirectSpeakers")
    label = "Obj" if obj else "RC_" + kind
    xml = ('<audioFormatExtended><audioChannelFormat audioChannelFormatID="AC_%s1001" audioChannelFormatName="%s" '
           'typeLabel="%s" typeDefinition="%s"><audioBlockFormat audioBlockFormatID="AB_%s1001_00000001">'
           '%s<cartesian>1</cartesian><position coordinate="X">0</position><position coordinate="Y">1</position>'
           '<position coordinate="Z">0</position></audioBlockFormat></audioChannelFormat></audioFormatExtended>'
           % (code, label, code, typ, code, "" if obj else "<speakerLabel>%s</speakerLabel>" % label)).encode()
    for old, new in swap:
        assert old in xml
        xml = xml.replace(old, new)
    xml += b" " * (len(xml) % 2)
    chna = struct.pack("<HHH", 1, 1, 1) + b"ATU_00000001" + ("AT_%s1001_01AP_%s1001" % (code, code)).encode() + b"\0"
    data = b"".join(struct.pack("<f", amp * math.sin(2 * math.pi * hz * i / FS)) for i in range(FS))
    chunk = lambda n, b: n + struct.pack("<I", len(b)) + b
    body = (b"WAVE" + chunk(b"fmt ", struct.pack("<HHIIHH", 3, 1, FS, FS * 4, 4, 32)) + chunk(b"chna", chna)
            + chunk(b"axml", xml) + chunk(b"data", data))
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body)) + body)


def render(kind, hz, *args, amp=0.1, swap=()):
    with tempfile.TemporaryDirectory() as d:
        i, o = os.path.join(d, "i.wav"), os.path.join(d, "o.wav")
        write_adm(i, kind, hz, amp, swap)
        subprocess.run([exe, i, o, "--hrtf", hrtf, *args], check=True, stdout=subprocess.DEVNULL, timeout=60)
        with open(o, "rb") as f:
            b = f.read()
    p = b.index(b"data") + 8
    v = [int.from_bytes(b[k:k + 3], "little", signed=True) / 8388608 for k in range(p + 6 * 12000, p + 6 * 36000, 3)]
    return 10 * math.log10(sum(x * x for x in v) / len(v) + 1e-20), max(map(abs, v))


db = lambda *a, **k: render(*a, **k)[0]
near = lambda a, b, tol: abs(a - b) < tol
c, lfe, obj = (db(k, 50, "--dry") for k in ("C", "LFE", "OBJ"))
print("  50 Hz, 2.5 m : C %.1f dB, LFE %.1f dB, objet %.1f dB" % (c, lfe, obj))
check(near(c, obj, 0.1), "bed et objet au meme niveau")
check(near(lfe, -23.01 - 9.12, 0.2), "LFE : -9 dB, sans autre gain")
check(near(c - lfe, 5.7, 0.5), "LFE equilibre avec le bed, comme SAWTCH PANNER")
for k in ("C", "LFE", "OBJ"):
    a, b = db(k, 50, "--dry", "--dist", "2.5"), db(k, 50, "--dry", "--dist", "5")
    check(near(a - b, 6.02, 0.1), "%s : -6 dB quand la distance double" % k)
check(near(db("C", 8000, "--dry", "--dist", "2.5") - db("C", 8000, "--dry", "--dist", "1.25"), -6.02, 0.5), "aigus presque intacts a 2.5 m")
check(near(db("OBJ", 1000), db("OBJ", 1000, "--dry"), 0.001), "aucune salle ajoutee par defaut")
check(not near(db("OBJ", 1000), db("OBJ", 1000, "--room", "0.35"), 0.05), "--room ajoute la salle")
check(render("C", 1000, "--dry", amp=0.99)[1] < 0.9, "sans --peak : pas de saturation")
# fichier abime : l'angle ou le gain est demesure ; le rendu doit finir, et rester audible
X, Y = b'coordinate="X">0<', b'coordinate="Y">1<'
for bad in (b"1e30", b"-1e30", b"inf", b"nan"):
    for name, swap in (("azimut", ((X, b'coordinate="azimuth">' + bad + b"<"), (Y, b'coordinate="elevation">0<'))),
                       ("gain", ((b"<cartesian>", b'<gain gainUnit="dB">' + bad.replace(b"-", b"") + b"</gain><cartesian>"),))):
        try:
            ok = near(db("OBJ", 1000, swap=swap), db("OBJ", 1000), 12)
        except (subprocess.SubprocessError, ValueError):
            ok = False
        check(ok, "%s %s : le rendu finit, niveau normal" % (name, bad.decode()))
print("\n%s (%d echec(s))" % ("ECHEC" if failures else "TOUS LES TESTS PASSENT", failures))
sys.exit(1 if failures else 0)
