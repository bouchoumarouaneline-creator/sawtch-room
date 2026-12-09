# SAWTCH ROOM v0.2 (Panner binaural + Room)

Plugin VST3 / AU / Standalone pour Mac (JUCE + CMake).
v0.1 = **Object Panner binaural** : mono/stereo -> stereo binaural (HRTF SADIE II KEMAR embarquee).
Parametres : Azimuth (+ = droite), Elevation, Distance, Room (None/Studio/Salle/Grande salle), Room Mix, Bypass.
Latence declaree : 256 echantillons. Pas encore : VU-metres, correction casque, vue 3D (versions suivantes).

## Compiler sur Mac (une seule fois)

```bash
xcode-select --install        # outils de compilation Apple (si pas deja installes)
brew install cmake            # ou telecharger CMake sur cmake.org

cd SawtchRoom
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j 8
```

Le 1er `cmake -B build` telecharge JUCE (il faut internet). La compilation prend quelques minutes.

A la fin, le plugin est copie automatiquement dans :
- `~/Library/Audio/Plug-Ins/VST3/SAWTCH ROOM.vst3`
- `~/Library/Audio/Plug-Ins/Components/SAWTCH ROOM.component` (AU)

## Tester dans Nuendo
1. `Studio > VST Plug-in Manager` puis **Update**.
2. Sur une piste (mono ou stereo) : Insert > cherche **SAWTCH ROOM**.
3. Bouge **Azimuth** (-180..180). Ecoute au casque.
4. Automatise Azimuth/Elevation. Teste **Bypass**.

## Tester le coeur DSP sans JUCE
```bash
cd tests
g++ -O2 -std=c++17 -Wall -Wextra -I../Source test_core.cpp -o test_core
./test_core ../Resources/hrtf_sadie_d2_48k.bin
```

## Regenerer la HRTF embarquee
```bash
cd tools
python3 make_hrtf_bin.py D2_48K_24bit_256tap_FIR_SOFA.sofa ../Resources/hrtf_sadie_d2_48k.bin 5
```
(Le dernier nombre = pas de la grille en degres ; 5 = 1440 directions, ~3 Mo.)

## Limites connues de v0.1
- HRIR la plus proche + fondu (pas d'interpolation) : on pourra entendre un peu de "grain" sur les mouvements lents.
- Entree stereo = sommee en mono avant spatialisation.
- Pas de latence declaree (l'onset de la HRIR ~2 ms).
- Licence de la HRTF : verifier avant toute distribution commerciale.

## Compiler SANS Terminal : GitHub Actions (Mac + Windows automatiquement)
1. Cree un compte gratuit sur github.com puis un depot (repository) **Private** ou **Public**.
2. Glisse-depose TOUT le contenu du dossier `SawtchRoom` (y compris le dossier cache `.github`) dans le depot
   (bouton "Add file > Upload files"), puis **Commit**.
3. Onglet **Actions** : le build demarre tout seul (15-30 min la 1ere fois). Pastille verte = OK.
4. Clique sur le build termine : en bas, **Artifacts** : `SAWTCH-ROOM-macOS` et `SAWTCH-ROOM-Windows`.
5. Mac : dezippe, puis dans Terminal (une seule fois) :
   `xattr -cr ~/Downloads/SAWTCH-ROOM-mac/*` ; copie `SAWTCH ROOM.vst3` dans `~/Library/Audio/Plug-Ins/VST3/`
   et `SAWTCH ROOM.component` dans `~/Library/Audio/Plug-Ins/Components/`.
   (`xattr` enleve le blocage de Gatekeeper : le plugin n'est pas signe Apple.)
Si le dossier `.github` n'est pas envoye par glisser-deposer : "Add file > Create new file", nom `.github/workflows/build.yml`, colle le contenu du fichier.

## Tests du coeur (sans JUCE) : 3 fichiers
```bash
cd tests
g++ -O2 -std=c++17 -pthread -I../Source test_room.cpp   -o test_room   && ./test_room   ../Resources/hrtf_sadie_d2_48k.bin
g++ -O2 -std=c++17 -pthread -I../Source test_engine.cpp -o test_engine && ./test_engine ../Resources/hrtf_sadie_d2_48k.bin
```
