# SAWTCH v0.3 : SAWTCH PANNER + SAWTCH 8D ROOM

Deux plugins VST3 / AU (JUCE + CMake), installes ensemble et complementaires :
- **SAWTCH PANNER** (1 par piste) : binaural HRTF + salle, detecte mono/stereo, prend le nom et la couleur de la piste du DAW.
- **SAWTCH 8D ROOM** (bus master) : voit toutes les pistes en 3D, "Objects & Bed" (128 canaux, le Bed = effet de salle), correction casque, reglages de la salle commune.

Interface HTML (WebView) sur macOS ; editeur generique JUCE sur Windows pour l'instant.

## Compiler avec GitHub (sans Terminal)
Voir l'onglet Actions du depot : chaque push construit Mac + Windows. Artefacts : `SAWTCH-macOS` (contient `SAWTCH PANNER` et `SAWTCH 8D ROOM`, en .vst3 et .component).

## Installer sur Mac
```bash
cd ~/Downloads && unzip -o SAWTCH-macOS.zip && unzip -o SAWTCH-mac.zip -d SAWTCH && xattr -cr SAWTCH
mkdir -p ~/Library/Audio/Plug-Ins/VST3 ~/Library/Audio/Plug-Ins/Components
cp -R SAWTCH/*.vst3 ~/Library/Audio/Plug-Ins/VST3/
cp -R SAWTCH/*.component ~/Library/Audio/Plug-Ins/Components/
```

## Utilisation (Nuendo)
1. `SAWTCH 8D ROOM` en insert sur le bus **master** (une seule instance).
2. `SAWTCH PANNER` en insert sur **chaque piste** (mono ou stereo).
3. Bouge Azimut/Elevation/Distance dans le Panner : la piste bouge dans la salle 3D du Master, avec la couleur de la piste du DAW.

## Architecture v0.3 : 2 plugins separes qui se completent
Le projet produit **2 plugins VST3 (et AU)**, installes ensemble :

| Plugin | Ou | Contenu |
|---|---|---|
| **SAWTCH PANNER** | 1 par piste | salle 3D + les 8 controles + vu-metre Output 2.0 (leger, optimise) |
| **SAWTCH 8D ROOM** | sur le bus master | tous les reglages : correction casque, Monitor/Print, Binaural/Stereo, liste des objets, "Objects & Bed" 128 canaux, salle, sortie 2.0 |

```
 piste 1 [SAWTCH PANNER] --\                                   +--> lit les reglages de salle du Master
 piste 2 [SAWTCH PANNER] ---+--> memoire partagee systeme <----+
 piste N [SAWTCH PANNER] --/    (Source/SharedRegistry.h)  \--> [SAWTCH 8D ROOM] (bus master)
```
- Le **son** reste dans le chemin normal du DAW (chaque Panner rend son binaural) : compatible avec tous les DAWs.
- Seules les **metadonnees** (nom, couleur de la piste du DAW, mono/stereo, azimut, elevation, distance, niveau) passent par la memoire partagee.
- Mono = icone Q ; stereo = un seul objet en forme de 8 couche (micro bidirectionnel).
- **Le BED contient l'effet de salle (Room Mix)** : chaque Panner mesure son niveau direct (l'objet) et son niveau d'effet de salle ; le Master repartit l'effet de salle de toutes les pistes sur les 10 canaux du bed. Le Bed est toujours vert ; les objets prennent la couleur de leur piste (LED 11-128).
- Fonctionne aussi si le DAW isole les plugins dans des process separes (memoire partagee systeme).
- `Resources/ui/index.html` : meme fichier pour les deux plugins ; le role (`master` / `panner`) est passe par JUCE.

Test du registre : `g++ -O2 -std=c++17 -pthread -I../Source test_registry.cpp -o test_registry && ./test_registry`

## Protocole interface <-> plugin (JUCE, evenements JSON)
| Evenement | Sens | Contenu |
|---|---|---|
| `objects` | Master | `[{i,n,c,h,a,e,d,l,r,m}]` : id, nom, couleur DAW `#rrggbb`, canaux (1 mono / 2 stereo), azimut, elevation, distance, niveau direct, **niveau d'effet de salle (bed)**, Room Mix % |
| `track` | Panner | `{n,c,h}` : nom, couleur DAW, canaux de la piste |
| `master` | Panner | `{p,w,l,h,a}` : Master present ? + dimensions et absorption de la salle |
| `meters` | les deux | `{s:[L,R]}` sortie 2.0 (+ `l` : niveau d'entree du Panner) |
Parametres (ids) : `azimuth elevation distance roomMix width length height absorption bypass correction outputMode monitorMode`. Role passe au demarrage : `role = "panner" | "master"`.

## Fichiers
`Source/PannerProcessor.*`, `Source/MasterProcessor.*` (les deux plugins) · `Source/WebEditor.*` (WebView) · `Source/SpatialEngine.h`, `RoomCore.h`, `PannerCore.h` (DSP, testes sans JUCE) · `Source/SharedRegistry.h` (memoire partagee) · `Resources/ui/index.html` (interface).

## Tests du DSP (sans JUCE)
```bash
cd tests
for t in test_core test_room test_engine test_registry; do g++ -O2 -std=c++17 -pthread -I../Source $t.cpp -o $t; done
./test_core ../Resources/hrtf_sadie_d2_48k.bin; ./test_room ../Resources/hrtf_sadie_d2_48k.bin
./test_engine ../Resources/hrtf_sadie_d2_48k.bin; ./test_registry
```

## Correction casque (AutoEq)
Deposez des fichiers AutoEq `* ParametricEQ.txt` dans `~/Library/Application Support/SAWTCH/headphones/`
(Mac) : SAWTCH 8D ROOM les detecte tout seul (toutes les ~5 s) et les propose dans la carte
"Headphone correction". La correction s'applique seulement en mode Monitor, jamais en Print ni en Bypass.
Le choix est le parametre automatisable `hpIndex` (0 = aucune, 1..63 = presets tries par nom).
