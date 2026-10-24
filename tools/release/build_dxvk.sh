#!/bin/sh
# Builds third_party/dxvk/d3d9.dll (32-bit DXVK, Direct3D 9 only) from the tagged source.
# Needs: git, meson, ninja, glslang (glslangValidator), i686-w64-mingw32 gcc/g++.
#   tools/release/build_dxvk.sh [tag]      (default v3.1.1)
set -e
TAG=${1:-v3.1.1}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
WORK=${TMPDIR:-/tmp}/dxvk-build
rm -rf "$WORK" && mkdir -p "$WORK"
git clone --depth 1 --branch "$TAG" --recurse-submodules --shallow-submodules https://github.com/doitsujin/dxvk "$WORK/src"
cd "$WORK/src"
meson setup --cross-file build-win32.txt --buildtype release -Denable_dxgi=false -Denable_d3d8=false \
  -Denable_d3d10=false -Denable_d3d11=false -Dbuild_id=false "$WORK/build"
ninja -C "$WORK/build"
i686-w64-mingw32-strip -o "$ROOT/third_party/dxvk/d3d9.dll" "$WORK/build/src/d3d9/d3d9.dll"
cp LICENSE "$ROOT/third_party/dxvk/LICENSE"
echo "third_party/dxvk/d3d9.dll ($TAG)"
