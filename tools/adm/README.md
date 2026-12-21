# SAWTCH ADM RENDERER

Hors-ligne : fichier **ADM BWF** (master Atmos / export Nuendo) -> **binaural stereo**, avec le meme moteur
que SAWTCH PANNER / 8D ROOM (HRTF SADIE II, salle, correction casque).

    sawtch_adm in.wav out.wav [--room 0.35 | --dry] [--dist 2.5] [--eq ParametricEQ.txt] [--peak -1] [--tail 2] [--info]

- Beds (DirectSpeakers) : haut-parleurs 7.1.4 fixes ; LFE -> centre (-9 dB).
- Objets : position X/Y/Z de l'ADM suivie dans le temps, conversion cartesien -> polaire ITU-R BS.2127 (comme l'EBU ADM Renderer).
- `--eq` : fichier AutoEq "ParametricEQ.txt" de ton casque.
- Ce n'est pas un "Dolby Atmos renderer" : c'est un renderer ADM ouvert.
