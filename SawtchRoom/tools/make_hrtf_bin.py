"""
Convertit un fichier SOFA (SADIE II, KEMAR) en petit fichier binaire embarque dans le plugin.

    python3 make_hrtf_bin.py D2_48K_24bit_256tap_FIR_SOFA.sofa ../Resources/hrtf_sadie_d2_48k.bin [pas_en_degres]

Format (little-endian) :
    "SHRT"  | version u32 (=1) | nPoints u32 | nTaps u32 | fs f32
    azimuth f32[nPoints] (deg, convention SOFA : +90 = gauche)
    elevation f32[nPoints] (deg)
    ir f32[nPoints][2][nTaps]   (voie 0 = gauche, voie 1 = droite)
On ne garde qu'une grille reguliere (par defaut 5 degres) pour garder le plugin leger.
"""
import struct
import sys

import numpy as np

from sawtch_sofa_reader import read_sofa_hrir


def unit(az, el):
    a, e = np.radians(az), np.radians(el)
    return np.stack([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)], axis=-1)


def main(src, dst, step=5.0):
    h = read_sofa_hrir(src)
    pos, ir, fs = h["pos"], h["ir"], h["fs"]
    vecs = unit(pos[:, 0], pos[:, 1])
    chosen = []
    for el in np.arange(-90.0, 90.0 + 1e-6, step):
        n_az = max(1, int(round((360.0 / step) * np.cos(np.radians(el)))))
        for i in range(n_az):
            az = 360.0 * i / n_az
            k = int(np.argmax(vecs @ unit(az, el)))
            if k not in chosen:
                chosen.append(k)
    chosen = np.array(chosen)
    n, taps = len(chosen), ir.shape[2]
    with open(dst, "wb") as f:
        f.write(b"SHRT")
        f.write(struct.pack("<IIIf", 1, n, taps, float(fs)))
        f.write(pos[chosen, 0].astype("<f4").tobytes())
        f.write(pos[chosen, 1].astype("<f4").tobytes())
        f.write(ir[chosen].astype("<f4").tobytes())
    print(f"OK -> {dst} : {n} directions, {taps} taps, {fs:.0f} Hz")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], float(sys.argv[3]) if len(sys.argv) > 3 else 5.0)
