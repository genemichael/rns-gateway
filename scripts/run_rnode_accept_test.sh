#!/usr/bin/env bash
# Acceptance test: the real Python Reticulum RNode driver against the MeshCore
# RNode's command layer and size policy, over a virtual serial port.
# No hardware. Needs Python 3 with Reticulum:  pip install rns
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "${ROOT}/.pio"

OUT="${ROOT}/.pio/host_rnode_kiss_stdio"
c++ -std=c++17 -Wall -Wextra -O0 \
  -I "${ROOT}/examples/meshcore_rnode" \
  -I "${ROOT}/examples/rns_gateway" \
  -I "${ROOT}/test/host" \
  "${ROOT}/test/host/rnode_kiss_stdio.cpp" \
  "${ROOT}/examples/meshcore_rnode/RNodeKiss.cpp" \
  "${ROOT}/examples/meshcore_rnode/SizePolicy.cpp" \
  "${ROOT}/examples/rns_gateway/MeshCoreTunnelCodec.cpp" \
  -o "${OUT}"
python3 "${ROOT}/test/host/rnode_accept_test.py" "${OUT}"
