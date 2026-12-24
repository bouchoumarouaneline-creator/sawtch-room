#!/usr/bin/env python3
"""SAWTCH ROOM - genere la paire de cles de licence (a faire UNE SEULE FOIS).

  python3 make_keypair.py [fichier_prive.json]

- La cle PRIVEE reste chez toi (ne jamais la mettre sur GitHub, ne jamais l'envoyer a un client).
- Le module PUBLIC est a coller dans core/LicensePublicKey.h (kModulusHex).
Pur Python, aucune dependance.
"""
import json, os, random, sys

def is_probable_prime(n, k=40):
    if n < 2: return False
    for p in (2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37):
        if n % p == 0: return n == p
    d, r = n - 1, 0
    while d % 2 == 0: d //= 2; r += 1
    rng = random.SystemRandom()
    for _ in range(k):
        a = rng.randrange(2, n - 1)
        x = pow(a, d, n)
        if x in (1, n - 1): continue
        for _ in range(r - 1):
            x = pow(x, 2, n)
            if x == n - 1: break
        else:
            return False
    return True

def gen_prime(bits):
    rng = random.SystemRandom()
    while True:
        c = rng.getrandbits(bits) | (1 << (bits - 1)) | (1 << (bits - 2)) | 1
        if is_probable_prime(c): return c

def main():
    path = sys.argv[1] if len(sys.argv) > 1 else os.path.expanduser("~/sawtch_private_key.json")
    if os.path.exists(path):
        sys.exit("Refus : %s existe deja (ne jamais ecraser la cle privee)." % path)
    e = 65537
    while True:
        p, q = gen_prime(1024), gen_prime(1024)
        if p == q: continue
        n = p * q
        phi = (p - 1) * (q - 1)
        if n.bit_length() == 2048 and phi % e != 0: break
    d = pow(e, -1, phi)
    with open(path, "w") as f:
        json.dump({"n": "%x" % n, "e": "%x" % e, "d": "%x" % d}, f)
    os.chmod(path, 0o600)
    print("Cle privee ecrite dans", path)
    print("Module public (a coller dans core/LicensePublicKey.h) :")
    print("%x" % n)

if __name__ == "__main__":
    main()
