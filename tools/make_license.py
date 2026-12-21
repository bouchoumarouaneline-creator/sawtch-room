#!/usr/bin/env python3
"""SAWTCH ROOM - fabrique une cle de licence pour un client.

  python3 make_license.py client@email.com [--key ~/sawtch_private_key.json]

Ecrit  license_<email>.key  (a envoyer au client) et affiche la cle.
Le client : colle la cle dans le plugin (bouton Activate), ou met le fichier
dans  ~/Library/Application Support/SAWTCH/license.key
Pur Python, aucune dependance.
"""
import argparse, hashlib, json, os, re, sys

TAG = "SAWTCH-ROOM-LICENSE-1|"

def digest(email):
    return int(hashlib.sha256((TAG + email).encode("utf-8")).hexdigest(), 16)

def make_key(email, priv):
    n, d = int(priv["n"], 16), int(priv["d"], 16)
    sig = pow(digest(email), d, n)
    return "SAWTCH1.%s.%0512x" % (email.encode("utf-8").hex(), sig)

def check_key(key, pub_n, pub_e=65537):
    k = "".join(key.split())
    tag, eh, sh = k.split(".")
    email = bytes.fromhex(eh).decode("utf-8")
    return tag == "SAWTCH1" and pow(int(sh, 16), pub_e, pub_n) == digest(email), email

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("email")
    ap.add_argument("--key", default=os.path.expanduser("~/sawtch_private_key.json"))
    a = ap.parse_args()
    email = a.email.strip().lower()
    if not re.match(r"^[^@\s]+@[^@\s]+\.[^@\s]+$", email):
        sys.exit("Email invalide")
    with open(a.key) as f:
        priv = json.load(f)
    key = make_key(email, priv)
    ok, _ = check_key(key, int(priv["n"], 16))
    assert ok, "auto-verification echouee"
    out = "license_%s.key" % re.sub(r"[^a-z0-9]+", "_", email)
    with open(out, "w") as f:
        f.write(key + "\n")
    print("Licence pour", email)
    print("Fichier :", out)
    print(key)

if __name__ == "__main__":
    main()
