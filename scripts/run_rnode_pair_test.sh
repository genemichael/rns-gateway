#!/usr/bin/env bash
# End-to-end host test: two real Python Reticulum instances talking through
# two simulated MeshCore RNodes (RNodeKiss + SizePolicy + TunnelEngine) and a
# simulated mesh. No hardware. Takes a minute or two.
# Needs Python 3 with Reticulum:  pip install rns
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "${ROOT}/.pio"

OUT="${ROOT}/.pio/host_rnode_pair_sim"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/meshcore_rnode" \
  -I "${ROOT}/examples/rns_gateway" \
  -I "${ROOT}/test/host" \
  "${ROOT}/test/host/rnode_pair_sim.cpp" \
  "${ROOT}/examples/meshcore_rnode/RNodeKiss.cpp" \
  "${ROOT}/examples/meshcore_rnode/SizePolicy.cpp" \
  "${ROOT}/examples/meshcore_rnode/TunnelEngine.cpp" \
  "${ROOT}/examples/rns_gateway/MeshCoreTunnelCodec.cpp" \
  -o "${OUT}"
python3 "${ROOT}/test/host/rnode_pair_test.py" "${OUT}"
