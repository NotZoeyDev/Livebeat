#!/bin/sh
# Builds the pinned GLSL -> SPIR-V -> MSL translator into native/vendor/{include,lib}.
# Run once after cloning, or after changing a revision below.
set -eu
GLSLANG_REV=9ca251cdc6cc97f1e464eae7f2a5bf152ca0bcb6
SPIRV_CROSS_REV=41c2648c7d1d45b9c97922af2f6ad75e26802c29

root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
out="$root/native/vendor"
jobs=$(sysctl -n hw.ncpu)

fetch() { # url rev dir
  git init -q "$work/$3"
  git -C "$work/$3" fetch -q --depth 1 "$1" "$2"
  git -C "$work/$3" checkout -q FETCH_HEAD
}
build() { # dir cmake-flags...
  dir=$1; shift
  cmake -S "$work/$dir" -B "$work/$dir/b" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 "$@" >/dev/null
  cmake --build "$work/$dir/b" -j "$jobs" >/dev/null
}

fetch https://github.com/KhronosGroup/glslang "$GLSLANG_REV" glslang
fetch https://github.com/KhronosGroup/SPIRV-Cross "$SPIRV_CROSS_REV" spirv-cross
build glslang -DENABLE_OPT=OFF -DENABLE_HLSL=OFF -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF
build spirv-cross -DSPIRV_CROSS_CLI=OFF -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_ENABLE_HLSL=OFF \
  -DSPIRV_CROSS_ENABLE_CPP=OFF -DSPIRV_CROSS_ENABLE_REFLECT=OFF -DSPIRV_CROSS_ENABLE_UTIL=OFF

rm -rf "$out/include" "$out/lib"
mkdir -p "$out/include/glslang/Include" "$out/include/glslang/Public" "$out/include/spirv_cross" "$out/lib"
cp "$work"/glslang/glslang/Include/glslang_c_*.h "$work"/glslang/glslang/Include/visibility.h "$out/include/glslang/Include/"
cp "$work"/glslang/glslang/Public/resource_limits_c.h "$out/include/glslang/Public/"
cp "$work"/spirv-cross/spirv_cross_c.h "$work"/spirv-cross/spirv.h "$out/include/spirv_cross/"
cp "$work"/glslang/LICENSE.txt "$out/include/glslang/"
cp "$work"/spirv-cross/LICENSE "$out/include/spirv_cross/"
cp "$work"/glslang/b/glslang/libglslang.a "$work"/glslang/b/glslang/libglslang-default-resource-limits.a "$out/lib/"
cp "$work"/spirv-cross/b/libspirv-cross-c.a "$work"/spirv-cross/b/libspirv-cross-msl.a \
   "$work"/spirv-cross/b/libspirv-cross-glsl.a "$work"/spirv-cross/b/libspirv-cross-core.a "$out/lib/"
echo "vendored into $out"
