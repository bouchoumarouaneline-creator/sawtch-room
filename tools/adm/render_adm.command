#!/bin/bash
# Double-clic : glisse le fichier ADM .wav dans la fenetre puis Entree.
cd "$(dirname "$0")"
xattr -dr com.apple.quarantine . 2>/dev/null
echo "Glisse ici le fichier ADM (.wav) puis Entree :"
read -r f
f=$(printf '%s' "$f" | sed 's/\\\(.\)/\1/g; s/[[:space:]]*$//')
echo "Fichier EQ casque AutoEq (optionnel, Entree pour ignorer) :"
read -r e
e=$(printf '%s' "$e" | sed 's/\\\(.\)/\1/g; s/[[:space:]]*$//')
out="$(printf '%s' "$f" | sed 's/\.[^.]*$//')_binaural.wav"
if [ -n "$e" ]; then ./sawtch_adm "$f" "$out" --peak -1 --eq "$e"; else ./sawtch_adm "$f" "$out" --peak -1; fi
echo; echo "Termine : $out"; read -r -p "Entree pour fermer"
