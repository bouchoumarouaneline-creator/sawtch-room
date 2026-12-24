# SAWTCH PANNER + SAWTCH 8D ROOM

Son spatial au casque et sur haut-parleurs, de la stereo a Dolby Atmos (ADM). Plugins VST3 / AU et application Mac.

| | Role |
|---|---|
| **SAWTCH PANNER** | un par piste : place le son au casque (HRTF + salle) ou sur haut-parleurs, 5.1 a 9.1.6 |
| **SAWTCH 8D ROOM** | sur le master ou un groupe : toutes les pistes en 3D, salle commune, ecoute du bed au casque |
| **SAWTCH ADM** (beta) | application Mac : ecoute, Mixdown et creation de fichiers ADM |

## Telecharger
**[Derniere version pour Mac](https://github.com/bouchoumarouaneline-creator/sawtch-room/releases/latest)** : macOS 11 ou plus, Apple Silicon et Intel.

Windows : pas encore de version publiee. Le son est complet, mais l'interface est encore celle, generique, de JUCE.

## Installer sur Mac
1. Fermer le DAW, puis ouvrir les fichiers `.zip` telecharges.
2. Copier les `.vst3` dans `~/Library/Audio/Plug-Ins/VST3` et les `.component` dans `~/Library/Audio/Plug-Ins/Components`.
3. Ouvrir le DAW et relancer l'analyse des plugins (Nuendo : Studio > Gestionnaire de plug-ins VST).

Les plugins ne sont pas encore notarises par Apple. Si macOS les bloque :
```bash
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/SAWTCH\ {PANNER,8D\ ROOM}.vst3 ~/Library/Audio/Plug-Ins/Components/SAWTCH\ {PANNER,8D\ ROOM}.component
```
Une cle de licence (gratuite) est demandee ; sans cle, le son passe sans traitement.

## Documentation
- [Utilisation dans Nuendo](docs/utilisation.md) : casque, haut-parleurs, ADM, LFE, distance, correction casque
- [Application SAWTCH ADM](docs/adm-app.md) et [outils ADM en ligne de commande](docs/adm-tools.md)
- [Developpement](docs/developpement.md) : dossiers, compilation, tests

Licence : voir [LICENSE](LICENSE).
