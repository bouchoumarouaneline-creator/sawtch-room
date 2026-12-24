# Developpement

## Architecture
```
 piste 1 [SAWTCH PANNER] --\                                   +--> lit les reglages de salle
 piste 2 [SAWTCH PANNER] ---+--> memoire partagee systeme <----+
 piste N [SAWTCH PANNER] --/    (core/SharedRegistry.h)    \--> [SAWTCH 8D ROOM]
```
Le **son** reste dans le chemin normal du DAW ; seules les metadonnees (nom, couleur, position, niveaux) passent par la memoire partagee.
128 places, 118 affichees. Un bed en occupe une par haut-parleur.

| Dossier | Contenu |
|---|---|
| `core/` | moteur sonore, sans JUCE : HRTF, salle, bed et haut-parleurs, LFE, correction casque, memoire partagee |
| `core/adm/` | lecture et rendu ADM, direct, OSC, timecode, stereo -> ADM |
| `plugins/` | SAWTCH PANNER et SAWTCH 8D ROOM (JUCE) ; `ui/index.html` est l'interface des deux |
| `apps/adm/` | application macOS SAWTCH ADM ([details](adm-app.md)) |
| `tools/adm/` | outils ADM en ligne de commande ([details](adm-tools.md)) |
| `tools/*.py` | fabrication du fichier HRTF et des licences |
| `Resources/` | HRTF SADIE II |
| `tests/` | tests du moteur et des interfaces |

## Compiler
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"
cmake --build build --config Release --parallel
```
Sur un Mac, les plugins sont copies dans `~/Library/Audio/Plug-Ins` a la fin du build, sauf si la variable `CI` existe.

## Tester
```bash
bash tests/run_all.sh
```

## GitHub Actions
Trois etapes : `tests` (Linux), puis `windows` et `macos`. Un test qui echoue bloque la livraison.
La version est `0.4.<numero du build>` : ne pas renommer `.github/workflows/build.yml`, le numero repartirait de 1.
Si aucune machine Mac n'est libre, **Re-run failed jobs** relance le Mac seul, avec le meme numero.
Les fichiers d'un build sont gardes 14 jours ; les versions publiees sont dans Releases.
