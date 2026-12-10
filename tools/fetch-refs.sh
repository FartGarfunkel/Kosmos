#!/usr/bin/env bash
# Fetch read-only reference copies of open-source engines into ~/.cache/kosmos-ref/<name> (shallow, sparse).
# These are NOT part of the build. Code may be copied from them only under docs/RESEARCH.md §28's rules
# (permissive licences only; keep the copyright notice; record it in third_party/NOTICES.md).
# Usage: tools/fetch-refs.sh [name...]   (no names = all). Re-running updates nothing that already exists.
set -u
REF="${KOSMOS_REF:-$HOME/.cache/kosmos-ref}"
mkdir -p "$REF"

# name | repo | sparse paths ("" = whole repo)
REPOS=(
  "godot|https://github.com/godotengine/godot|core scene servers drivers/gles3 modules editor main LICENSE.txt COPYRIGHT.txt"
  "godot_voxel|https://github.com/Zylann/godot_voxel|"
  "solar_system_demo|https://github.com/Zylann/solar_system_demo|"
  "lumix|https://github.com/nem0/LumixEngine|src data/pipelines LICENSE"
  "esoterica|https://github.com/BobbyAnguelov/Esoterica|Code LICENSE.md"
  "torque3d|https://github.com/TorqueGameEngines/Torque3D|Engine/source Templates/BaseGame/game/core/rendering/shaders LICENSE.md"
  "wicked|https://github.com/turanszkij/WickedEngine|WickedEngine LICENSE.txt"
  "filament|https://github.com/google/filament|shaders libs/ibl filament/src/materials LICENSE"
  "threejs|https://github.com/mrdoob/three.js|src/renderers/shaders src/math LICENSE"
  "terrain3d|https://github.com/TokisanGames/Terrain3D|src LICENSE.txt"
  "road_generator|https://github.com/TheDuckCow/godot-road-generator|addons LICENSE"
  "scatter|https://github.com/HungryProton/scatter|"
  "ocean_waves|https://github.com/2Retr0/GodotOceanWaves|"
  "xegtao|https://github.com/GameTechDev/XeGTAO|Source/Rendering/Shaders LICENSE README.md"
  # the owner's DokuQuest at v1.0.0-alpha.42 (known-good netcode, before the space overhaul; checked out by tag below)
  "dokuquest-a42|https://github.com/FartGarfunkel/DokuQuest-Rewrite|src/net src/server src/client src/launcher src/common CLAUDE.md doc"
  # voxel techniques (owner's links, 2026-12-09)
  "cubiquity|https://github.com/DavidWilliams81/cubiquity|src docs README.md"
  "binarymeshfitting|https://github.com/Lin20/BinaryMeshFitting|"
  "pushingvoxelsforward|https://github.com/Lin20/PushingVoxelsForward|"
  "voxelhex|https://github.com/Ministry-of-Voxel-Affairs/VoxelHex|"
  "lepton|https://github.com/MountainLabz/Lepton|"
)

fetch() {
  local name="$1" url="$2" paths="$3" dir="$REF/$1"
  if [ -d "$dir/.git" ]; then echo "have $name"; return; fi
  if [ -z "$paths" ]; then
    git clone -q --depth 1 "$url" "$dir" || { echo "FAILED $name"; return; }
  else
    git clone -q --depth 1 --filter=blob:none --no-checkout "$url" "$dir" || { echo "FAILED $name"; return; }
    git -C "$dir" sparse-checkout set --no-cone $(for p in $paths; do echo "/$p"; done)
    git -C "$dir" checkout -q || { echo "FAILED checkout $name"; return; }
  fi
  [ "$name" = dokuquest-a42 ] && git -C "$dir" checkout -q v1.0.0-alpha.42
  echo "got $name ($(du -sh "$dir" | cut -f1), $(git -C "$dir" log -1 --format=%h' '%cs))"
}

want=("$@")
for r in "${REPOS[@]}"; do
  IFS='|' read -r name url paths <<<"$r"
  if [ ${#want[@]} -gt 0 ] && [[ ! " ${want[*]} " == *" $name "* ]]; then continue; fi
  fetch "$name" "$url" "$paths" &
done
wait
echo "references in $REF"
