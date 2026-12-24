#!/usr/bin/env python3
"""Verifie que l'interface (index.html) et les plugins (C++) parlent bien des memes choses :
parametres, plages, valeurs par defaut, fonctions natives, evenements, textes des trois langues.
Un bouton relie a rien, ou une plage differente, fait echouer le build."""
import json, pathlib, re, shutil, subprocess, sys

root = pathlib.Path(__file__).resolve().parent.parent
ui = (root / "plugins/ui/index.html").read_text(encoding="utf-8")
src = {p.name: p.read_text(encoding="utf-8") for d in ("core", "plugins") for p in (root / d).glob("*.*")}
cpp = "\n".join(src.values())
errors = []


def check(ok, text):
    print(("  [ok]    " if ok else "  [ECHEC] ") + text)
    if not ok:
        errors.append(text)


# parametres a curseur : id, plage, valeur par defaut
num = r"(-?[\d.]+)f"
native = {m[1]: tuple(float(m[i]) for i in (2, 3, 4))
          for m in re.finditer(r'\{ "(\w+)", "[^"]+", %s, %s, %s, "' % (num, num, num), src["PluginCommon.h"])}
page = {m[1]: tuple(float(m[i]) for i in (2, 3, 4))
        for m in re.finditer(r"(\w+):\{min:(-?[\d.]+),max:(-?[\d.]+),def:(-?[\d.]+)", ui)}
check(len(native) >= 14, "%d parametres trouves dans PluginCommon.h" % len(native))
for k in sorted(native.keys() | page.keys()):
    check(native.get(k) == page.get(k), "%s : plugin %s, interface %s" % (k, native.get(k), page.get(k)))

# chaque parametre du plugin a un relais vers l'interface, et chaque relais a un parametre
declared = set(re.findall(r'ParameterID \{ "(\w+)"', cpp)) | set(native)
relays = set()
for name in ("kSliderIds", "kToggleIds", "kComboIds"):
    relays |= set(re.findall(r'"(\w+)"', re.search(name + r"\[\] = \{(.*?)\};", src["WebEditor.cpp"], re.S)[1]))
check(declared == relays, "parametres = relais (difference : %s)" % (sorted(declared ^ relays) or "aucune"))
used = set(page) | set(re.findall(r"get(?:Slider|Toggle|ComboBox)State\('(\w+)'\)", ui))
check(relays == used, "relais = interface (difference : %s)" % (sorted(relays ^ used) or "aucune"))

# fonctions natives et evenements
offered = set(re.findall(r'withNativeFunction \("(\w+)"', cpp))
called = set(re.findall(r"(?:getNativeFunction|\bnf)\('(\w+)'\)", ui))
check(offered == called, "fonctions natives (difference : %s)" % (sorted(offered ^ called) or "aucune"))
sent = set(re.findall(r'emitEventIfBrowserIsVisible \("(\w+)"', cpp))
heard = set(re.findall(r"B\.addEventListener\('(\w+)'", ui))
check(sent == heard, "evenements (difference : %s)" % (sorted(sent ^ heard) or "aucune"))

# textes : memes cles dans les trois langues, et chaque cle utilisee existe
start = ui.index("const T={en:")
table = ui[start:ui.index("// ---- parameters", start)]
langs = {}
for m in re.finditer(r"^(?:const T=\{)?(en|fr|ar):\{(.*)\}(?:,|\};)$", table, re.M):
    body = re.sub(r'"(?:[^"\\]|\\.)*"', '""', m[2])
    langs[m[1]] = set(re.findall(r"(\w+):\"\"", body))
check(set(langs) == {"en", "fr", "ar"}, "trois langues trouvees")
for lang in ("fr", "ar"):
    check(langs.get(lang) == langs.get("en"), "textes %s = en (difference : %s)" % (lang, sorted(langs.get(lang, set()) ^ langs.get("en", set())) or "aucune"))
keys = set(re.findall(r'data-i="(\w+)"', ui)) | set(re.findall(r"\bt\('([\w]+)'\)", ui))
check(keys <= langs.get("en", set()), "textes utilises sans traduction : %s" % (sorted(keys - langs.get("en", set())) or "aucun"))

# valeurs affichees : jamais "-0" (un parametre a 0 revient du DAW a -0.000008)
fx = re.search(r"const fx=(\(v,n\)=>\{.*?\});\n", ui)
check(fx is not None and ".toFixed(d.n)" not in ui and not re.search(r"pos\[\w\]\.toFixed", ui), "nombres affiches par fx()")
if fx and shutil.which("osascript"):   # Mac : on execute vraiment la fonction
    js = "const fx=%s;[fx(-8e-6,0),fx(-.04,1),fx(0,0),fx(-.6,0),fx(-12.34,1),fx(50,0)].join(' ')" % fx[1]
    out = subprocess.run(["osascript", "-l", "JavaScript", "-e", js], capture_output=True, text=True).stdout.strip()
    check(out == "0 0.0 0 -1 -12.3 50", "fx : " + out)

print("\nTOUT EST RELIE" if not errors else "\nECHEC (%d)" % len(errors))
sys.exit(1 if errors else 0)
