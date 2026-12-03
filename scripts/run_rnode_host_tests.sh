#!/usr/bin/env bash
# Host tests for the MeshCore RNode's pure code (no MCU required):
# RNodeKiss (RNode command layer), SizePolicy (what may go on the mesh) and
# TunnelEngine (the gateway tunnel without Reticulum).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "${ROOT}/.pio"

OUT="${ROOT}/.pio/host_test_rnode_kiss"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/meshcore_rnode" \
  "${ROOT}/test/host/test_rnode_kiss.cpp" \
  "${ROOT}/examples/meshcore_rnode/RNodeKiss.cpp" \
  -o "${OUT}"
"${OUT}"

OUT="${ROOT}/.pio/host_test_size_policy"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/meshcore_rnode" \
  -I "${ROOT}/examples/rns_gateway" \
  -I "${ROOT}/test/host" \
  "${ROOT}/test/host/test_size_policy.cpp" \
  "${ROOT}/examples/meshcore_rnode/SizePolicy.cpp" \
  "${ROOT}/examples/rns_gateway/MeshCoreTunnelCodec.cpp" \
  -o "${OUT}"
"${OUT}"

OUT="${ROOT}/.pio/host_test_tunnel_engine"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/meshcore_rnode" \
  -I "${ROOT}/examples/rns_gateway" \
  -I "${ROOT}/test/host" \
  "${ROOT}/test/host/test_tunnel_engine.cpp" \
  "${ROOT}/examples/meshcore_rnode/TunnelEngine.cpp" \
  "${ROOT}/examples/meshcore_rnode/SizePolicy.cpp" \
  "${ROOT}/examples/rns_gateway/MeshCoreTunnelCodec.cpp" \
  -o "${OUT}"
"${OUT}"
