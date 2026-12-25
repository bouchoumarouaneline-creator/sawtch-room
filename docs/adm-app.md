# SAWTCH ADM (application macOS)

Ouvre un ADM BWF (master Atmos / export Nuendo), l'ecoute au casque en direct, montre les objets dans la salle 3D (muet / solo par piste)
et exporte le mix (Mixdown) en binaural, stereo, 5.1, 7.1, 7.1.2 ou 7.1.4. Un fichier stereo (WAV, AIFF, MP3, M4A) est transforme en ADM, bed 7.1.2.

    apps/adm/build_app.sh <dossier de sortie> [version]

- macOS 11+, Apple Silicon et Intel. Compile avec clang seul : ni Xcode, ni JUCE.
- `core/adm/AdmCore.h` : lecture ADM et rendu (le meme que [l'outil en ligne de commande](adm-tools.md)) ; `core/adm/AdmPlayer.h` : ecoute ; `core/adm/StereoToAdm.h` : stereo -> ADM.
- `core/adm/AdmSpeakers.h` : Mixdown haut-parleurs et niveaux 7.1.2 (bed et objets ensemble, avant le volume). WAV 24 bits, aligne a l'echantillon, niveaux gardes ; RF64 au-dela de 4 Go.
  Ordre des canaux (norme WAV) : L R C LFE Lrs Rrs Lss Rss, puis Lts Rts (7.1.2) ou Ltf Rtf Ltr Rtr (7.1.4). Stereo : Lo/Ro du 5.1, sans LFE. En ligne de commande : `sawtch_adm in.wav out.wav --format 7.1.4`.
- Ecoute en direct sur enceintes (`core/adm/AdmLive.h`, `apps/adm/LiveAudio.h`) : stereo, 5.1, 7.1, 7.1.2 ou 7.1.4. Chaque haut-parleur va sur la sortie de la carte son qui porte son nom, sinon dans l'ordre si la carte n'en donne pas ; le choix est garde pour chaque carte.
  Les noms longs sont reconnus aussi (Left, Center, Sub, Left Rear...). Une sortie choisie a la main passe avant ; `Sorties automatiques` revient aux noms de la carte (`core/adm/SpeakerRoute.h`).
  Ni HRTF ni correction casque ; a 0 dB, le niveau est celui de Nuendo. Le bouton Test envoie un bruit rose (-26 dBFS, le meme partout) sur un seul haut-parleur, jusqu'au prochain appui (60 s au plus).
  Reglage de -12 a +6 dB par haut-parleur, garde par sortie de la carte ; a 0 dB le signal est intact. Le binaural ne change pas.
- `core/adm/AdmOsc.h` : bouton Live, positions envoyees par Nuendo (Studio > External OSC Renderer Setup, 127.0.0.1, port 4001, `/adm/obj/[index]/xyz`).
- `core/adm/AdmLive.h`, `apps/adm/LiveAudio.h` : son du direct, lu sur le cable SAWTCH 128 (SAWTCH BRIDGE 1.5+). Canaux 1-10 = bed 7.1.2 (L R C LFE Lss Rss Lrs Rrs Lts Rts), 11-128 = objets ; numero d'objet = numero de canal. macOS demande l'autorisation du micro.
- `core/adm/AdmTimecode.h`, `apps/adm/MidiTimecode.h` : timecode de Nuendo (MTC) sur le port MIDI virtuel `SAWTCH ADM Timecode` (Transport > Project Synchronization Setup > Destinations). Le fichier ouvert joue, s'arrete et se deplace avec la session ; son debut se regle (hh:mm:ss:ff), ou vient du bext. Toutes les cadences de Nuendo sont reconnues, de 23,976 a 60 : MTC ne dit pas 23,976, 24,98, 29,97, 50, 59,94 ni 60, c'est la vitesse des messages qui les distingue. En direct, le timecode est seulement affiche.
- Bouton Setup : demarre le direct et montre, ligne par ligne, ce qui est connecte (cable, micro, enceintes, son, positions, timecode) ou ce qui manque. Si la carte son nomme toutes les enceintes d'un format (5.1 a 7.1.4) et qu'aucun choix n'a ete fait pour elle, il choisit ce format et baisse le volume a -20 dB ; un choix deja fait n'est jamais change.
  Il peut aussi demarrer le direct a l'ouverture, et creer une session Nuendo (dossier + copie du modele .npr choisi une fois, garde dans `SAWTCH/nuendo-template.npr`), sans jamais remplacer un fichier.
- L'ecoute est libre ; l'export et la creation d'ADM demandent la licence SAWTCH (la meme cle que les plug-ins).
- `-DSAWTCH_DEV` ajoute les essais automatiques (`SAWTCH_DEV_SCRIPT`), jamais dans la version livree.
