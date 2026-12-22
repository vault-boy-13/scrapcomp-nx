#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}"
export DEVKITA64="$DEVKITPRO/devkitA64"
cd "$ROOT"
BUILD=build/switch-workspace
CONFIG=(--fresh)
TARGET=()
if [[ $# -gt 0 ]]; then
  BUILD=build/switch-game
  CONFIG=(-DSCRAP_BUILD_GAME_SWITCH=ON "-DSCRAP_GENERATED_DIR:STRING=$1"
    "-DSCRAP_SWITCH_TRACE_XPP=${2:-OFF}" "-DSCRAP_GP_AOT=${SCRAP_GP_AOT:-OFF}"
    "-DSCRAP_SWITCH_NATIVE_XMV=${SCRAP_SWITCH_NATIVE_XMV:-OFF}")
  if [[ "${SCRAP_SWITCH_RUNTIME_UAM:-ON}" == ON ]]; then
    UAM_NAME="${SCRAP_UAM_BUILD_NAME:-switch-game-uam}"
    [[ "$UAM_NAME" =~ ^switch-game-uam(-[a-z0-9][a-z0-9-]*)?$ ]] || exit 2
    BUILD="build/$UAM_NAME"
    UAM_OBJECT="$(cygpath -u "${SCRAP_UAM_RUNTIME_OBJECT:?run tools/uam/build.py first}")"
    CONFIG+=(-DSCRAP_SWITCH_RUNTIME_UAM=ON -DSCRAP_SWITCH_UAM_ABC=OFF "-DSCRAP_UAM_RUNTIME_OBJECT:STRING=$UAM_OBJECT")
  else
    CONFIG+=(-DSCRAP_SWITCH_RUNTIME_UAM=OFF)
  fi
  TARGET=(--target scrapcomp_switch_nro)
fi
rtk proxy cmake -S . -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/switch-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo "${CONFIG[@]}"
rtk proxy cmake --build "$BUILD" "${TARGET[@]}" --parallel 4
