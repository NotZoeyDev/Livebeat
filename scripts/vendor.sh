#!/bin/sh
# Builds the pinned GLSL -> SPIR-V -> MSL translator into native/vendor/{include,lib}. On Linux the graphics driver takes
# SPIR-V itself, so there it is only the first half, with FFmpeg, dav1d and SDL beside it and the renderer of Blood's `ui`.
# Run once after cloning, or after changing a revision below.
set -eu
GLSLANG_REV=9ca251cdc6cc97f1e464eae7f2a5bf152ca0bcb6
SPIRV_CROSS_REV=41c2648c7d1d45b9c97922af2f6ad75e26802c29
# Linux only
FFMPEG_REV=c76d21d928d5f6e10e3c7c896ce0c29681baacff # n8.1.4
DAV1D_REV=fea5342874fecce9020b0580073962b1e4999b15 # 1.6.0
SDL_REV=4efb4a0d95e8187a77f2574d197e6843e483c5bf # release-3.4.22
WGPU_VERSION=v29.0.1.1
WGPU_SHA256=95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a

root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
out="$root/native/vendor"
system=$(uname -s)
if [ "$system" = Linux ]; then jobs=$(nproc); else jobs=$(sysctl -n hw.ncpu); fi

fetch() { # url rev dir
  git init -q "$work/$3"
  git -C "$work/$3" fetch -q --depth 1 "$1" "$2"
  git -C "$work/$3" checkout -q FETCH_HEAD
}
# Runs a program and shows what it said only when it fails.
quietly() {
  "$@" >"$work/said" 2>&1 || { tail -40 "$work/said" >&2; echo "failed: $*" >&2; exit 1; }
}
build() { # dir cmake-flags...
  dir=$1; shift
  if [ "$system" = Linux ]; then set -- -DCMAKE_POSITION_INDEPENDENT_CODE=ON "$@"
  else set -- -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 "$@"; fi
  quietly cmake -S "$work/$dir" -B "$work/$dir/b" -DCMAKE_BUILD_TYPE=Release "$@"
  quietly cmake --build "$work/$dir/b" -j "$jobs"
}

linux() {
  [ "$(uname -m)" = x86_64 ] || { echo 'Livebeat for Linux needs an x86-64 processor' >&2; exit 1; }
  for tool in cmake meson ninja nasm make pkg-config unzip curl; do
    command -v $tool >/dev/null || { echo "$tool is missing; see docs/building.md" >&2; exit 1; }
  done
  fetch https://github.com/KhronosGroup/glslang "$GLSLANG_REV" glslang
  fetch https://github.com/FFmpeg/FFmpeg "$FFMPEG_REV" ffmpeg
  fetch https://code.videolan.org/videolan/dav1d.git "$DAV1D_REV" dav1d
  fetch https://github.com/libsdl-org/SDL "$SDL_REV" sdl
  curl -fsSL -o "$work/wgpu.zip" "https://github.com/gfx-rs/wgpu-native/releases/download/$WGPU_VERSION/wgpu-linux-x86_64-release.zip"
  echo "$WGPU_SHA256  $work/wgpu.zip" | sha256sum -c - >/dev/null
  unzip -q "$work/wgpu.zip" -d "$work/wgpu"

  # native/linux/engine.c compiles native/win/scene.hlsl with this as well, hence HLSL.
  build glslang -DENABLE_OPT=OFF -DENABLE_HLSL=ON -DENABLE_GLSLANG_BINARIES=OFF -DGLSLANG_TESTS=OFF -DBUILD_SHARED_LIBS=OFF
  build sdl -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_AUDIO=OFF \
    -DSDL_CAMERA=OFF -DSDL_GPU=OFF -DSDL_RENDER=OFF -DSDL_JOYSTICK=OFF -DSDL_HAPTIC=OFF -DSDL_HIDAPI=OFF -DSDL_SENSOR=OFF \
    -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DCMAKE_INSTALL_PREFIX="$work/made" -DCMAKE_INSTALL_LIBDIR=lib
  quietly cmake --install "$work/sdl/b"
  quietly meson setup "$work/dav1d/b" "$work/dav1d" --prefix="$work/made" --libdir=lib --buildtype=release --default-library=static \
    -Denable_tools=false -Denable_tests=false
  quietly ninja -C "$work/dav1d/b" install
  # Only what reads videos and pictures, and writes PNG and JPEG. Without --enable-gpl this stays under the LGPL.
  (
    cd "$work/ffmpeg"
    export PKG_CONFIG_PATH="$work/made/lib/pkgconfig"
    quietly ./configure --cc="${LIVEBEAT_CLANG:-clang}" --prefix="$work/made" --enable-static --disable-shared --enable-pic \
      --disable-programs --disable-doc --disable-debug --disable-autodetect --disable-network --disable-avdevice --disable-avfilter \
      --disable-encoders --enable-encoder=png,mjpeg --disable-muxers --disable-devices --disable-hwaccels --disable-bsfs \
      --enable-bsf=h264_mp4toannexb,hevc_mp4toannexb,vp9_superframe_split,av1_frame_merge,extract_extradata \
      --enable-zlib --enable-libdav1d --pkg-config-flags=--static
    quietly make -j "$jobs"
    quietly make install
  )

  rm -rf "$out/include" "$out/lib"
  mkdir -p "$out/include/glslang/Include" "$out/include/glslang/Public" "$out/include/webgpu" "$out/include/licenses" "$out/lib"
  cp "$work"/glslang/glslang/Include/glslang_c_*.h "$work"/glslang/glslang/Include/visibility.h "$out/include/glslang/Include/"
  cp "$work"/glslang/glslang/Public/resource_limits_c.h "$out/include/glslang/Public/"
  cp -R "$work"/made/include/libav* "$work"/made/include/libsw* "$work"/made/include/SDL3 "$out/include/"
  find "$work/wgpu/include" -name '*.h' -exec cp {} "$out/include/webgpu/" \;
  cp "$work"/glslang/b/glslang/libglslang.a "$work"/glslang/b/glslang/libglslang-default-resource-limits.a "$out/lib/"
  cp "$work"/made/lib/lib*.a "$work/wgpu/lib/libwgpu_native.a" "$out/lib/"
  cp "$work/glslang/LICENSE.txt" "$out/include/licenses/glslang.txt"
  cp "$work/ffmpeg/COPYING.LGPLv2.1" "$out/include/licenses/FFmpeg.txt"
  cp "$work/dav1d/COPYING" "$out/include/licenses/dav1d.txt"
  cp "$work/sdl/LICENSE.txt" "$out/include/licenses/SDL.txt"
  curl -fsSL -o "$out/include/licenses/wgpu-native.txt" "https://raw.githubusercontent.com/gfx-rs/wgpu-native/$WGPU_VERSION/LICENSE.MIT"
  echo "vendored into $out"
}
if [ "$system" = Linux ]; then linux; exit; fi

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
