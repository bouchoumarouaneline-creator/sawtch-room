"""
SAWTCH ROOM - lecteur SOFA minimal (sans h5py)
==============================================
Lit les fichiers SOFA "SimpleFreeFieldHRIR" (HDF5) comme ceux de SADIE II :
  - positions des sources (azimut, elevation, rayon)
  - reponses impulsionnelles HRIR (M mesures x 2 oreilles x N echantillons)
  - frequence d'echantillonnage

LIMITES : lecteur MINIMAL ecrit pour ce type de fichier (HDF5 "layout v3",
chunks B-tree v1, filtres shuffle + deflate). Pour d'autres fichiers SOFA,
utiliser h5py / netCDF4 / pysofaconventions.

Utilisation :
    from sawtch_sofa_reader import read_sofa_hrir
    hrtf = read_sofa_hrir("D2_48K_24bit_256tap_FIR_SOFA.sofa")
    hrtf["ir"]        # (M, 2, N)  [gauche, droite]
    hrtf["pos"]       # (M, 3)     azimut deg (0=devant, +90=GAUCHE), elevation deg, rayon m
    hrtf["fs"]        # frequence d'echantillonnage
"""

import struct
import zlib
import numpy as np


def _parse_ohdr(b, off):
    """Lit un 'object header' HDF5 v2 et retourne {type_message: [donnees,...]}."""
    assert b[off:off + 4] == b"OHDR", "pas un object header HDF5 v2"
    flags = b[off + 5]
    p = off + 6
    if flags & 0x20:
        p += 16
    if flags & 0x10:
        p += 4
    szb = 1 << (flags & 3)
    size = int.from_bytes(b[p:p + szb], "little")
    p += szb
    chunks = [(p, p + size)]
    msgs = {}
    while chunks:
        p, end = chunks.pop(0)
        while p + 4 <= end:
            t = b[p]
            sz = struct.unpack("<H", b[p + 1:p + 3])[0]
            q = p + 4 + (2 if flags & 0x04 else 0)
            data = b[q:q + sz]
            if t == 0x10:
                a, l = struct.unpack("<QQ", data[:16])
                chunks.append((a + 4, a + l - 4))
            elif t != 0:
                msgs.setdefault(t, []).append(data)
            p = q + sz
    return msgs


def _dims(dataspace):
    ver, rank = dataspace[0], dataspace[1]
    p = 4 if ver == 2 else 8
    return struct.unpack("<" + "Q" * rank, dataspace[p:p + 8 * rank])


def _read_btree_chunks(b, addr, ndims):
    """Parcourt un B-tree v1 de chunks. Retourne [(taille, masque_filtres, offsets, adresse)]."""
    assert b[addr:addr + 4] == b"TREE"
    ntype, level = b[addr + 4], b[addr + 5]
    used = struct.unpack("<H", b[addr + 6:addr + 8])[0]
    assert ntype == 1, "B-tree de chunks attendu"
    p = addr + 24
    keysz = 8 + 8 * (ndims + 1)
    out = []
    for _ in range(used):
        size, mask = struct.unpack("<II", b[p:p + 8])
        offs = struct.unpack("<" + "Q" * (ndims + 1), b[p + 8:p + 8 + 8 * (ndims + 1)])
        child = struct.unpack("<Q", b[p + keysz:p + keysz + 8])[0]
        if level == 0:
            out.append((size, mask, offs[:ndims], child))
        else:
            out += _read_btree_chunks(b, child, ndims)
        p += keysz + 8
    return out


def _read_dataset(b, ohdr_off):
    m = _parse_ohdr(b, ohdr_off)
    dims = _dims(m[1][0])
    lay = m[8][0]
    assert lay[0] == 3 and lay[1] == 2, "seuls les datasets 'chunked' sont geres ici"
    nd = lay[2]
    btree = struct.unpack("<Q", lay[3:11])[0]
    cdims = struct.unpack("<" + "I" * nd, lay[11:11 + 4 * nd])[:-1]
    elsize = struct.unpack("<I", lay[11 + 4 * (nd - 1):11 + 4 * nd])[0]
    assert elsize == 8, "float64 attendu"
    out = np.zeros(dims, dtype="<f8")
    for size, mask, offs, addr in _read_btree_chunks(b, btree, len(dims)):
        raw = b[addr:addr + size]
        if not (mask & 0x2):
            pass  # filtre 1 (deflate) actif -> on decompresse
        if not (mask & 0x1) or True:
            raw = zlib.decompress(raw)
        n = len(raw) // 8
        arr = np.frombuffer(raw, dtype=np.uint8).reshape(8, n).T.reshape(-1)  # shuffle inverse
        chunk = np.frombuffer(arr.tobytes(), dtype="<f8").reshape(cdims)
        sl = tuple(slice(o, min(o + c, d)) for o, c, d in zip(offs, cdims, dims))
        sub = tuple(slice(0, s.stop - s.start) for s in sl)
        out[sl] = chunk[sub]
    return out


def read_sofa_hrir(path):
    """Retourne dict(ir=(M,2,N), pos=(M,3), fs=float, delay=(1,2) ou (M,2))."""
    b = open(path, "rb").read()
    assert b[:8] == b"\x89HDF\r\n\x1a\n", "fichier HDF5 attendu"
    # on repere les datasets par leur forme (fichier SOFA SimpleFreeFieldHRIR)
    ir = pos = fs = delay = None
    p = 0
    while True:
        p = b.find(b"OHDR", p)
        if p < 0:
            break
        try:
            m = _parse_ohdr(b, p)
            if 1 in m and 8 in m and m[8][0][1] == 2:
                dims = _dims(m[1][0])
                if len(dims) == 3 and dims[1] == 2 and dims[0] > 2:
                    ir = _read_dataset(b, p)
                elif len(dims) == 2 and dims[1] == 3 and dims[0] > 1:
                    pos = _read_dataset(b, p)
                elif dims == (1,):
                    fs = float(_read_dataset(b, p)[0])
                elif len(dims) == 2 and dims == (1, 2):
                    delay = _read_dataset(b, p)
        except Exception:
            pass
        p += 4
    assert ir is not None and pos is not None, "HRIR/positions introuvables"
    return {"ir": ir, "pos": pos, "fs": fs, "delay": delay}


if __name__ == "__main__":
    import sys
    h = read_sofa_hrir(sys.argv[1])
    print("IR", h["ir"].shape, "pos", h["pos"].shape, "fs", h["fs"], "delay", h["delay"])
