# SAWTCH ADM (application macOS)

Ouvre un ADM BWF (master Atmos / export Nuendo), l'ecoute au casque en direct, montre les objets dans la salle 3D (muet / solo par piste)
et exporte en binaural. Un fichier stereo (WAV, AIFF, MP3, M4A) est transforme en ADM, bed 7.1.2.

    apps/adm/build_app.sh <dossier de sortie> [version]

- macOS 11+, Apple Silicon et Intel. Compile avec clang seul : ni Xcode, ni JUCE.
- `Source/AdmCore.h` : lecture ADM et rendu (le meme que `tools/adm/sawtch_adm`) ; `Source/AdmPlayer.h` : ecoute ; `Source/StereoToAdm.h` : stereo -> ADM.
- L'ecoute est libre ; l'export et la creation d'ADM demandent la licence SAWTCH (la meme cle que les plug-ins).
- `-DSAWTCH_DEV` ajoute les essais automatiques (`SAWTCH_DEV_SCRIPT`), jamais dans la version livree.
