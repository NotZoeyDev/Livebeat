#!/bin/sh
# The Linux side of package.sh: an AppImage with the app, its nodes and all they need that not every system has, into
# target/dist. It runs in the container of linux.sh by itself, as what is built on a new system does not start on older ones;
# with --here it takes the tools of this one instead. See packed_folder in build.blood for what the app does with it.
set -eu
APPIMAGETOOL=1.9.1
APPIMAGETOOL_SHA256=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
RUNTIME=20251108 # what starts an AppImage, and is part of it
RUNTIME_SHA256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

root=$(cd "$(dirname "$0")/.." && pwd)
fail() { echo "$1" >&2; exit 1; }
[ "$(uname -m)" = x86_64 ] || fail 'This needs an x86-64 processor'
if [ -z "${LIVEBEAT_IN_CONTAINER:-}" ] && [ "${1:-}" != --here ]; then exec "$root/scripts/linux.sh" scripts/package-linux.sh; fi

dist="$root/target/dist"
work="$root/target/package"
tools="$root/target/tools"
app="$work/Livebeat.AppDir"
inside="$app/usr/share/livebeat"
folder="$work/folder"

# Runs a program and shows what it said only when it fails.
quietly() {
  "$@" >"$work/said" 2>&1 || { cat "$work/said" >&2; fail "failed: $*"; }
}
place() { # from to
  mkdir -p "$(dirname "$2")"
  cp "$1" "$2"
}
fetch() { # url sha256 name
  [ -f "$tools/$3" ] || curl -fsSL -o "$tools/$3" "$1"
  echo "$2  $tools/$3" | sha256sum -c - >/dev/null 2>&1 || { rm -f "$tools/$3"; fail "$3 is not what it should be; try again"; }
  chmod +x "$tools/$3"
}

[ -f "$root/native/vendor/lib/libSDL3.a" ] || fail 'Run scripts/linux.sh scripts/vendor.sh first'
version=$(sed -nE 's/^ *version: "([0-9]+\.[0-9]+\.[0-9]+)".*/\1/p' "$root/package.blood" | head -1)
[ -n "$version" ] || fail 'package.blood does not say a version like 1.2.3'
BLOOD=${BLOOD:-$HOME/.blood/bin/blood}
BLOOD_CC=${BLOOD_CC:-$root/scripts/linux-clang}
export BLOOD BLOOD_CC
[ -x "$BLOOD" ] || fail 'Blood is missing; see docs/building.md'

cd "$root"
echo "Livebeat $version"
rm -rf "$work"
mkdir -p "$dist" "$tools" "$folder" "$app/usr/bin" "$app/usr/lib" "$inside"
fetch "https://github.com/AppImage/appimagetool/releases/download/$APPIMAGETOOL/appimagetool-x86_64.AppImage" $APPIMAGETOOL_SHA256 "appimagetool-$APPIMAGETOOL"
fetch "https://github.com/AppImage/type2-runtime/releases/download/$RUNTIME/runtime-x86_64" $RUNTIME_SHA256 "runtime-$RUNTIME"

echo '  the app'
quietly "$BLOOD" build livebeat.main --release -o "$folder/Livebeat"

# Only what is in Git: a node made for one show is nobody else's.
git -c safe.directory="$root" -c core.quotepath=off ls-files examples nodes stage surfaces | grep -v '_tests\.blood$' >"$work/files"
while IFS= read -r file; do place "$file" "$folder/$file"; done <"$work/files"
place AGENTS.md "$folder/AGENTS.md"
# The picture every new Image node starts with.
place images/livebeat.png "$folder/images/livebeat.png"
# Nodes can be written and built there as well, with Blood installed.
sed 's/"\.", //' workspace.blood >"$folder/workspace.blood"

echo '  its nodes'
# With its files beside it, the program works right there instead of in the user's folder.
quietly "$folder/Livebeat" ready-nodes
rm -rf "$folder/target" "$folder/.blood" "$folder/package.lock"

echo '  the bundle'
mv "$folder/Livebeat" "$app/usr/bin/Livebeat"
mv "$folder" "$inside/folder"
cat /proc/sys/kernel/random/uuid >"$inside/build-id"
# What some systems lack. Everything else belongs to the system: drivers, PipeWire, and what these work with.
for name in libxkbcommon.so.0 libxcb-randr.so.0; do
  from=$(ldd "$app/usr/bin/Livebeat" | awk -v name=$name '$1 == name { print $3 }')
  if [ -n "$from" ]; then cp -L "$from" "$app/usr/lib/$name"; fi
done
quietly strip --strip-unneeded "$app/usr/bin/Livebeat"
quietly patchelf --set-rpath '$ORIGIN/../lib' "$app/usr/bin/Livebeat"
# For the arrows of the lists; see add_font in native/linux/window.c.
font=$(find /usr/share/fonts -name DejaVuSans.ttf | head -1)
[ -n "$font" ] || fail 'The font DejaVu Sans is missing'
place "$font" "$inside/fonts/DejaVuSans.ttf"
for file in native/vendor/include/licenses/*.txt; do place "$file" "$inside/licenses/$(basename "$file")"; done
place native/win/DejaVuSansMono-LICENSE.txt "$inside/licenses/DejaVu.txt"
place native/model/LICENSES.txt "$inside/licenses/3D models.txt"
place native/ndi/LICENSE.txt "$inside/licenses/NDI headers.txt"
place LICENSE "$inside/licenses/Livebeat.txt"
home_of_blood=$(dirname "$(realpath "$BLOOD")")
for name in LICENSE THIRD-PARTY-NOTICES.md UNICODE-LICENSE.txt; do
  if [ -f "$home_of_blood/$name" ]; then place "$home_of_blood/$name" "$inside/licenses/Blood ${name%.*}.txt"; fi
done

place native/icon.png "$app/livebeat.png"
place native/icon.png "$app/usr/share/icons/hicolor/1024x1024/apps/livebeat.png"
cat >"$app/livebeat.desktop" <<END
[Desktop Entry]
Type=Application
Name=Livebeat
Comment=Live visuals that dance to your music
Exec=Livebeat
Icon=livebeat
Categories=AudioVideo;Audio;Video;
Keywords=VJ;visuals;music;
StartupWMClass=livebeat
Terminal=false
X-AppImage-Version=$version
END
place "$app/livebeat.desktop" "$app/usr/share/applications/livebeat.desktop"
ln -s usr/bin/Livebeat "$app/AppRun"
ln -s livebeat.png "$app/.DirIcon"
quietly desktop-file-validate "$app/livebeat.desktop"

echo '  the AppImage'
made="$dist/Livebeat-$version-x86_64.AppImage"
rm -f "$made"
# Without FUSE, which a container has not, it unpacks itself first.
quietly env ARCH=x86_64 "$tools/appimagetool-$APPIMAGETOOL" --appimage-extract-and-run --no-appstream --runtime-file "$tools/runtime-$RUNTIME" "$app" "$made"
oldest=$(objdump -T "$app/usr/bin/Livebeat" | grep -o 'GLIBC_[0-9.]*' | sort -Vu | tail -1)
rm -rf "$work"
echo "$made  $(du -h "$made" | cut -f1 | tr -d ' ')  needs $oldest"
