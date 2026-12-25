#!/bin/bash
# Compile et lance tous les tests (macOS ou Linux) :  bash tests/run_all.sh [dossier de travail]
# Un seul echec donne un code de sortie 1. Les journaux restent dans le dossier de travail.
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"; out="${1:-$root/t}"; mkdir -p "$out"; out="$(cd "$out" && pwd)"; cd "$root"
hrtf=Resources/hrtf_sadie_d2_48k.bin
cxx=(${CXX:-clang++} -O2 -std=c++17 -pthread -Icore -Icore/adm)
jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
bad=0

# 1. compilation, en parallele
list=(tools/adm/sawtch_adm.cpp tools/adm/stereo_to_adm.cpp tests/test_*.cpp)
export out; printf '%s\n' "${list[@]}" | xargs -P "$jobs" -I{} sh -c 'o="$out/$(basename "$1" .cpp)"; rm -f "$o"; shift; "$@" -o "$o"' _ {} "${cxx[@]}" {} || bad=1

# 2. lancement, un par un : certains tests mesurent des durees
run() {
  local name="$1"; shift
  if "$@" > "$out/$name.log" 2>&1; then echo "ok     $name"
  else echo "ECHEC  $name"; cat "$out/$name.log"; bad=1; fi
}
run check_ui python3 tests/check_ui.py
run check_adm_ui python3 tests/check_adm_ui.py
for n in core room engine registry eq lfe bed distance tone centre live monitor; do run "$n" "$out/test_$n" "$hrtf"; done
run osc "$out/test_osc"
run route "$out/test_route"
run speakers "$out/test_speakers" "$out" "$hrtf"
run adm python3 tests/test_adm.py "$out/sawtch_adm" "$hrtf"
run stereo_adm python3 tests/test_stereo_adm.py "$out/stereo_to_adm" "$out/sample_adm.wav"   # cree sample_adm.wav
run player "$out/test_player" "$hrtf" "$out/sample_adm.wav"
run timecode "$out/test_timecode" "$hrtf" "$out/sample_adm.wav"

[ $bad = 0 ] && echo "TOUS LES TESTS PASSENT" || echo "DES TESTS ONT ECHOUE"
exit $bad
