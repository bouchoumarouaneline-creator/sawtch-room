# Utilisation de SAWTCH PANNER et SAWTCH 8D ROOM

## Dans Nuendo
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
