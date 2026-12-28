#!/usr/bin/env bash
# Build nvtop and package it as a Debian package (.deb).
# The Windows CPU temperature helper and PawnIO setup are bundled in the package;
# nvtop copies and starts the helper by itself when running in WSL, and uses the
# standard hwmon/thermal interfaces on native Linux.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build"

cd "$ROOT"

cmake -S . -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr \
  -DNVTOP_CPU_TEMP_FILE_DEFAULT="" \
  -DNVTOP_WSL_HELPER_DIR=/usr/lib/nvtop \
  -DNVTOP_BUNDLE_WSL_CPU_HELPER=ON

cmake --build "$BUILD_DIR" -j"$(nproc)"

cpack --config "$BUILD_DIR/CPackConfig.cmake" -G DEB -B "$BUILD_DIR"

echo
echo "Package built:"
ls -l "$BUILD_DIR"/nvtop_*.deb
echo
echo "Install it with:"
echo "  sudo apt install $BUILD_DIR/nvtop_*.deb"
