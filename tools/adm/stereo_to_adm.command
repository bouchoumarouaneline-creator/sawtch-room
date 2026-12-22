#!/bin/bash
# Double-clic : glisse un fichier stereo dans la fenetre puis Entree -> ADM bed 7.1.2 a cote du fichier.
cd "$(dirname "$0")"
xattr -dr com.apple.quarantine . 2>/dev/null
echo "Glisse ici le fichier stereo (WAV, AIFF, MP3, M4A...) puis Entree :"
read -r f
f=$(printf '%s' "$f" | sed 's/\\\(.\)/\1/g; s/[[:space:]]*$//')
out="$(printf '%s' "$f" | sed 's/\.[^.]*$//')_ADM.wav"
tmp=$(mktemp -d)
if afconvert -f WAVE -d LEF32@48000 -r 127 "$f" "$tmp/in.wav" && ./stereo_to_adm "$tmp/in.wav" "$out"; then echo; echo "Termine : $out"; else echo; echo "ECHEC : rien n'a ete cree"; fi
rm -rf "$tmp"
read -r -p "Entree pour fermer"
