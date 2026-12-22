# SAWTCH ADM RENDERER

Hors-ligne : fichier **ADM BWF** (master Atmos / export Nuendo) -> **binaural stereo**, avec le meme moteur
que SAWTCH PANNER / 8D ROOM (HRTF SADIE II, salle, correction casque).

    sawtch_adm in.wav out.wav [--room 0.35] [--dist 2.5] [--eq ParametricEQ.txt] [--peak -1] [--tail 2] [--info]

- Pas de salle ajoutee par defaut : le mix ADM contient deja la sienne. `--room 0.35` en ajoute une (0 a 1).
- Beds (DirectSpeakers) : haut-parleurs 7.1.4 fixes ; LFE -> centre (-9 dB).
- Meme loi de distance que SAWTCH PANNER : beds et objets a 0 dB a 2.5 m, -6 dB a chaque doublement (`--dist`) ; le LFE suit.
- Sans `--peak`, le niveau n'est baisse (a -1 dBFS) que si le rendu depasse 0 dBFS.
- Objets : position X/Y/Z de l'ADM suivie dans le temps, conversion cartesien -> polaire ITU-R BS.2127 (comme l'EBU ADM Renderer).
- `--eq` : fichier AutoEq "ParametricEQ.txt" de ton casque.
- Ce n'est pas un "Dolby Atmos renderer" : c'est un renderer ADM ouvert.
