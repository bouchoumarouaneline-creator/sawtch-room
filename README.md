# SAWTCH : SAWTCH PANNER + SAWTCH 8D ROOM

Deux plugins VST3 / AU (JUCE 8 + CMake) qui se completent :

| Plugin | Ou | Role |
|---|---|---|
| **SAWTCH PANNER** | 1 par piste | place le son : casque (HRTF + salle) ou haut-parleurs (5.1, 7.1, 7.1.2, 7.1.4, 9.1.6), mode BED, mode ROOM, envoi LFE |
| **SAWTCH 8D ROOM** | bus master ou groupe | voit toutes les pistes en 3D, impose la salle commune, ecoute du bed au casque ou sortie haut-parleurs, correction casque, crossfeed |

macOS : interface HTML (WebView), en / fr / ar. Windows : le son est complet, mais l'interface est encore l'editeur generique de JUCE.
Version : `0.4.<numero du build GitHub>`, affichee sous le nom du plugin et dans le Plug-in Manager du DAW.

## Installer sur Mac
Onglet **Actions** du depot, dernier build vert, artefact `SAWTCH-macOS`. DAW ferme :
```bash
cd ~/Downloads && unzip -o SAWTCH-macOS.zip && unzip -o SAWTCH-mac.zip -d SAWTCH && xattr -cr SAWTCH
mkdir -p ~/Library/Audio/Plug-Ins/VST3 ~/Library/Audio/Plug-Ins/Components
cp -R SAWTCH/*.vst3 ~/Library/Audio/Plug-Ins/VST3/
cp -R SAWTCH/*.component ~/Library/Audio/Plug-Ins/Components/
```
Puis Rescan dans le Plug-in Manager. Les plugins demandent une cle de licence (gratuite) ; sans cle, le son passe sans traitement.

## Utilisation (Nuendo)
**Casque, projet stereo** : `SAWTCH PANNER` en insert sur chaque piste, `SAWTCH 8D ROOM` en insert sur le master.

**Haut-parleurs / ADM** :
1. Bed standard : un groupe **7.1.2** (format accepte comme bed Dolby Atmos ; 7.1.4 et plus sont des formats d'ecoute).
2. Piste mono ou stereo envoyee vers ce groupe : clic droit sur le petit panner de la voie dans la MixConsole, choisir `SAWTCH PANNER`. Un insert sur une piste mono reste mono : c'est la place de *panner de voie* qui donne tous les haut-parleurs.
3. Piste ou groupe deja multicanal : `SAWTCH PANNER` en insert, ou comme panner de voie : il garde le format de la piste et place chaque canal sur les haut-parleurs de sortie (affiche `5.1 > 7.1.4`). Pas les deux a la fois : le niveau baisserait deux fois (`x2` a cote du format).  **OBJECT** deplace L/R, **BED** deplace tous les canaux ensemble, **ROOM** ne sort que la salle (voie FX).
4. `SAWTCH 8D ROOM` sur le groupe ou le master : **Speakers** avant un export multicanal ou ADM ; Binaural / Stereo pour l'ecoute au casque.
5. **LFE** : copie du grave de la piste (sous 120 Hz) vers le canal LFE, 0 a 100 %. Un objet Atmos ne peut pas alimenter le LFE, seul le bed le peut.

**Distance** : loi inverse du carre, -6 dB a chaque doublement. 0 dB a 2.5 m (valeur de depart ; 1 m pour un bed), +6 dB au plus de pres.
Le niveau du son direct est affiche en haut de la carte ; en dore, avec la distance reelle, quand le mur arrete l'objet (agrandir la salle).
Un projet garde le son de la version qui l'a cree (avant 0.4.49 ; 0.4.49 et 0.4.50 : pistes stereo 3 dB plus bas) ; le bouton "Distance" pres des presets passe la piste au niveau actuel.

Le bouton Bypass du DAW commande le Bypass du plugin (sans clic, latence conservee).

## Correction casque (AutoEq)
Bouton **Import** de la carte "Headphone correction" (fichiers AutoEq `* ParametricEQ.txt`), ou deposer les fichiers dans
`~/Library/Application Support/SAWTCH/headphones/`. Appliquee en mode Monitor seulement, jamais en Print, en Bypass ni sur les haut-parleurs.
Le projet retient le **nom** du casque ; si son fichier manque, aucune correction n'est appliquee.

## Architecture
```
 piste 1 [SAWTCH PANNER] --\                                   +--> lit les reglages de salle
 piste 2 [SAWTCH PANNER] ---+--> memoire partagee systeme <----+
 piste N [SAWTCH PANNER] --/    (Source/SharedRegistry.h)  \--> [SAWTCH 8D ROOM]
```
Le **son** reste dans le chemin normal du DAW ; seules les metadonnees (nom, couleur, position, niveaux) passent par la memoire partagee.
128 places, 118 affichees. Un bed en occupe une par haut-parleur.

| Fichier | Contenu |
|---|---|
| `PannerProcessor.*`, `MasterProcessor.*`, `PluginCommon.h` | les deux plugins, parametres |
| `SpatialEngine.h`, `RoomCore.h`, `PannerCore.h` | binaural : HRTF, salle |
| `BedCore.h`, `BedMotion.h`, `SpeakerRoom.h`, `LfeSend.h`, `LayoutUtil.h` | haut-parleurs : VBAP, bed, salle, LFE, formats |
| `HeadphoneEQ.h` | correction casque |
| `SharedRegistry.h`, `License.h`, `WebEditor.*` | memoire partagee, licence, interface |
| `Resources/ui/index.html` | l'interface des deux plugins (role `panner` ou `master`) |
| `tools/adm/` | SAWTCH ADM RENDERER, outil hors-ligne (artefact `SAWTCH-ADM-macOS`) |

`SawtchRoom/` est l'ancienne version 0.2 : elle n'est plus compilee.

## Tests
Lances par GitHub avant chaque build ; un echec bloque la livraison.
```bash
python3 tests/check_ui.py      # interface <-> plugins : parametres, plages, fonctions, evenements, traductions
# niveaux de SAWTCH ADM :
c++ -O2 -std=c++17 -pthread -ISource tools/adm/sawtch_adm.cpp -o /tmp/sawtch_adm && python3 tests/test_adm.py /tmp/sawtch_adm Resources/hrtf_sadie_d2_48k.bin
for t in core room engine registry eq lfe bed distance; do
  g++ -O2 -std=c++17 -pthread -ISource tests/test_$t.cpp -o /tmp/test_$t && /tmp/test_$t Resources/hrtf_sadie_d2_48k.bin
done
```
