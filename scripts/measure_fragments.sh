#!/usr/bin/env bash
# Measures how many tunnel fragments one Reticulum packet becomes, using the
# real codec. Host only, no hardware. Airtime figures are calculated.
# Usage: scripts/measure_fragments.sh [node-name-length]
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NAME_LEN="${1:-12}"
mkdir -p "${ROOT}/.pio"
OUT="${ROOT}/.pio/host_measure_fragments"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/rns_gateway" \
  "${ROOT}/test/host/measure_fragments.cpp" \
  "${ROOT}/examples/rns_gateway/MeshCoreTunnelCodec.cpp" \
  -o "${OUT}"
"${OUT}" "${NAME_LEN}"
