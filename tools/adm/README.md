# SAWTCH ADM RENDERER

Hors-ligne : fichier **ADM BWF** (master Atmos / export Nuendo) -> **binaural stereo**, avec le meme moteur
que SAWTCH PANNER / 8D ROOM (HRTF SADIE II, salle, correction casque).

    sawtch_adm in.wav out.wav [--room 0.35] [--dist 2.5] [--tone 1] [--eq ParametricEQ.txt] [--peak -1] [--tail 2] [--info]

- Pas de salle ajoutee par defaut : le mix ADM contient deja la sienne. `--room 0.35` en ajoute une (0 a 1).
- `--tone 1` (defaut) : retire la couleur des HRTF, le timbre reste celui du mix ; `--tone 0` : HRTF d'origine. Meme choix que le bouton Naturel de SAWTCH PANNER et SAWTCH 8D ROOM.
- Beds (DirectSpeakers) : haut-parleurs 7.1.4 fixes ; LFE -> centre (-9 dB).
- Meme loi de distance que SAWTCH PANNER : beds et objets a 0 dB a 2.5 m, -6 dB a chaque doublement (`--dist`) ; le LFE suit.
- Sans `--peak`, le niveau n'est baisse (a -1 dBFS) que si le rendu depasse 0 dBFS.
- Objets : position X/Y/Z de l'ADM suivie dans le temps, conversion cartesien -> polaire ITU-R BS.2127 (comme l'EBU ADM Renderer).
- `--eq` : fichier AutoEq "ParametricEQ.txt" de ton casque.
- Ce n'est pas un "Dolby Atmos renderer" : c'est un renderer ADM ouvert.

# STEREO -> ADM

    stereo_to_adm in.wav out.wav [--amount 1] [--surround 6] [--centre 1] [--lfe 0] [--lufs -18] [--keep-level]

- `stereo_to_adm.command` : double-clic, glisse un fichier stereo (WAV, AIFF, MP3, M4A) ; ecrit `<nom>_ADM.wav` (bed 7.1.2, 48 kHz, 24 bits).
- Voix, basse et batterie restent devant, dans le haut-parleur central (pas de creux ni de graves gonfles au casque) ; seule l'ambiance (reverb, effets larges) va aux cotes, a l'arriere et en haut. `--surround` : son niveau en dB.
- Un fichier mono, ou un stereo sans largeur, reste devant. LFE muet par defaut.
- Baisse a -18 LUFS (repli 5.1 approche) si le fichier est plus fort. `--keep-level` : niveau d'origine.
- Upmix, pas une separation d'instruments : pour de vrais objets, il faut les pistes separees. Pas de bloc proprietaire Dolby `dbmd` dans le fichier.
