#!/usr/bin/env python3
"""Interface de l'application SAWTCH ADM : textes presents dans les 3 langues, messages connus des deux cotes."""
import os, re, subprocess, sys, tempfile, shutil
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "apps", "adm")
h, m = open(root + "/adm.html", encoding="utf-8").read(), open(root + "/AdmApp.mm", encoding="utf-8").read()
bad = []
block = h[h.index("const T={"):h.index("let L='en'")]
keys = {l: set(re.findall(r'(?:[{,])(\w+):"', re.search(r"^%s:(\{.*\})" % l, block, re.M)[1])) for l in ("en", "fr", "ar")}
for l in ("fr", "ar"):
    if keys[l] != keys["en"]: bad.append("textes %s : %s" % (l, sorted(keys[l] ^ keys["en"])))
used = set(re.findall(r":'(s[A-Z]\w+)'", h[h.index("const SN={"):h.index("function sum")])) | set(re.findall(r'data-i="(\w+)"', h)) | set(re.findall(r"\bt\('(\w+)'\)", h))
codes = set(re.findall(r'error: @"(\w+)"', m)) | set(re.findall(r'\berr = [^;]*@"(\w+)"', m)) | set(re.findall(r'return [^;]*@"(unreadable|mono|multi|long)"', m))
codes -= {"licence", "cancel"}
if used | codes > keys["en"] or not (used | codes) <= keys["en"]: bad.append("textes manquants : %s" % sorted((used | codes) - keys["en"]))
sent = set(re.findall(r"send\('(\w+)'", h)); known = set(re.findall(r'\[c isEqualToString: @"(\w+)"\]', m[:m.index("#ifdef SAWTCH_DEV   //")]))
if sent != known: bad.append("messages page/application : %s" % sorted(sent ^ known))
ids = set(re.findall(r'id="(\w+)"', h)); asked = set(re.findall(r"\$\('(\w+)'\)", h))
if not asked <= ids: bad.append("elements absents : %s" % sorted(asked - ids))
print("interface SAWTCH ADM : %s" % ("ok (%d textes x 3 langues)" % len(keys["en"]) if not bad else "\n".join(bad)))
sys.exit(bool(bad))
