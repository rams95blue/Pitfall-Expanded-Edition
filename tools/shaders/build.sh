#!/bin/sh
# Rebuilds src/qol/ssao_shaders_bin.h and post_shaders_bin.h from the HLSL in src/qol/ssao_shaders.h,
# src/qol/post_shaders.h and third_party/smaa/SMAA.hlsl.
# Needs mingw-w64 (i686), Wine, and Microsoft's 32-bit d3dcompiler_47.dll, e.g. from
# https://github.com/mozilla/fxc2 (dll/d3dcompiler_47_32.dll). Wine's own d3dcompiler cannot
# compile these shaders (no SM3 loops/branches/sin/cos yet).
#   tools/shaders/build.sh path/to/d3dcompiler_47_32.dll
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
dll=${1:?usage: build.sh d3dcompiler_47_32.dll}
tmp=$(mktemp -d)
i686-w64-mingw32-g++ -O1 -static "$here/shadercc.cpp" -o "$tmp/shadercc.exe"
cp "$dll" "$tmp/d3dcompiler_ms.dll"
cp "$root/third_party/smaa/SMAA.hlsl" "$tmp/SMAA.hlsl"
(cd "$tmp" && WINEDEBUG=-all wine shadercc.exe d3dcompiler_ms.dll out.h post.h SMAA.hlsl)
cp "$tmp/out.h" "$root/src/qol/ssao_shaders_bin.h"
cp "$tmp/post.h" "$root/src/qol/post_shaders_bin.h"
rm -rf "$tmp"
echo "wrote src/qol/ssao_shaders_bin.h and src/qol/post_shaders_bin.h"
