#!/bin/sh
# Builds Livebeat for other computers, for the system it runs on, into target/dist:
#   macOS    Livebeat.app for Apple silicon, in a .dmg whose window asks to drag it into Applications
#   Windows  the installer and the zip of scripts/package.ps1
#   Linux    the AppImage of scripts/package-linux.sh
# Needs what building needs (see docs/building.md). dmgbuild, which lays out the .dmg, is fetched once into target/tools.
set -eu
IDENTIFIER=moe.panties.livebeat
OLDEST_MACOS=15.0 # as in scripts/vendor.sh
DMGBUILD=1.6.5

root=$(cd "$(dirname "$0")/.." && pwd)
fail() { echo "$1" >&2; exit 1; }

case $(uname -s) in
  Darwin) ;;
  MINGW* | MSYS* | CYGWIN*) exec powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$root/scripts/package.ps1")" ;;
  Linux) exec "$root/scripts/package-linux.sh" "$@" ;;
  *) fail 'Livebeat runs on macOS, Windows and Linux only' ;;
esac
[ "$(sysctl -n hw.optional.arm64 2>/dev/null)" = 1 ] || fail 'This needs a Mac with Apple silicon'

dist="$root/target/dist"
work="$root/target/package"
tools="$root/target/tools"
app="$work/Livebeat.app"
inside="$app/Contents/Resources"
# What the app unpacks where it works; see packed_folder in build.blood.
folder="$work/folder"

# Runs a program and shows what it said only when it fails.
quietly() {
  "$@" >"$work/said" 2>&1 || { cat "$work/said" >&2; fail "failed: $*"; }
}
place() { # from to
  mkdir -p "$(dirname "$2")"
  cp "$1" "$2"
}
find_blood() {
  if [ -n "${BLOOD:-}" ]; then echo "$BLOOD"
  elif [ -x "$HOME/.blood/bin/blood" ]; then echo "$HOME/.blood/bin/blood"
  else command -v blood || fail 'Blood is missing; see docs/building.md'
  fi
}
fetch_dmgbuild() {
  [ -d "$tools/dmgbuild-$DMGBUILD" ] && return
  mkdir -p "$tools"
  rm -rf "$tools/dmgbuild.new"
  cat >"$work/wanted.txt" <<END
dmgbuild==$DMGBUILD --hash=sha256:e19ab8c5e8238e6455d9ccb9175817be7fd62b9cdd1eef20f63dd88e0ec469ab
ds-store==1.3.1 --hash=sha256:fbacbb0bd5193ab3e66e5a47fff63619f15e374ffbec8ae29744251a6c8f05b5
mac-alias==2.2.2 --hash=sha256:504ab8ac546f35bbd75ad014d6ad977c426660aa721f2cd3acf3dc2f664141bd
END
  quietly /usr/bin/python3 -m pip install --disable-pip-version-check --no-deps --only-binary :all: --require-hashes \
    --target "$tools/dmgbuild.new" -r "$work/wanted.txt"
  mv "$tools/dmgbuild.new" "$tools/dmgbuild-$DMGBUILD"
}

[ -f "$root/native/vendor/lib/libglslang.a" ] || fail 'Run scripts/vendor.sh first'
version=$(sed -nE 's/^ *version: "([0-9]+\.[0-9]+\.[0-9]+)".*/\1/p' "$root/package.blood" | head -1)
[ -n "$version" ] || fail 'package.blood does not say a version like 1.2.3'
BLOOD=$(find_blood)
export BLOOD

cd "$root"
echo "Livebeat $version"
rm -rf "$work"
mkdir -p "$dist" "$folder" "$app/Contents/MacOS" "$inside"

echo '  the app'
quietly "$BLOOD" build livebeat.main --release -o "$folder/Livebeat"
[ "$(lipo -archs "$folder/Livebeat")" = arm64 ] || fail 'The program is not built for Apple silicon'

# Only what is in Git: a node made for one show is nobody else's.
git -c core.quotepath=off ls-files examples nodes stage surfaces | grep -v '_tests\.blood$' >"$work/files"
while IFS= read -r file; do place "$file" "$folder/$file"; done <"$work/files"
place AGENTS.md "$folder/AGENTS.md"
# The picture every new Image node starts with.
place images/livebeat.png "$folder/images/livebeat.png"
# Nodes can be written and built there as well, with Blood installed.
sed 's/"\.", //' workspace.blood >"$folder/workspace.blood"

echo '  its nodes'
# With its files beside it, the program works right there instead of in Application Support.
quietly "$folder/Livebeat" ready-nodes
rm -rf "$folder/target" "$folder/.blood" "$folder/package.lock"

echo '  the bundle'
mv "$folder/Livebeat" "$app/Contents/MacOS/Livebeat"
mv "$folder" "$inside/folder"
uuidgen >"$inside/build-id"
vendor=native/vendor
place $vendor/include/glslang/LICENSE.txt "$inside/licenses/glslang.txt"
place $vendor/include/spirv_cross/LICENSE "$inside/licenses/SPIRV-Cross.txt"
place $vendor/syphon/License.txt "$inside/licenses/Syphon.txt"
place native/model/LICENSES.txt "$inside/licenses/3D models.txt"
place native/ndi/LICENSE.txt "$inside/licenses/NDI headers.txt"
home_of_blood=$(dirname "$(realpath "$BLOOD")")
for name in LICENSE THIRD-PARTY-NOTICES.md UNICODE-LICENSE.txt; do
  if [ -f "$home_of_blood/$name" ]; then place "$home_of_blood/$name" "$inside/licenses/Blood ${name%.*}.txt"; fi
done

icons="$work/Livebeat.iconset"
mkdir "$icons"
for size in 16 32 128 256 512; do
  quietly sips -z $size $size native/icon.png --out "$icons/icon_${size}x$size.png"
  quietly sips -z $((size * 2)) $((size * 2)) native/icon.png --out "$icons/icon_${size}x$size@2x.png"
done
quietly iconutil -c icns "$icons" -o "$inside/Livebeat.icns"

cat >"$app/Contents/Info.plist" <<END
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleExecutable</key><string>Livebeat</string>
  <key>CFBundleIconFile</key><string>Livebeat</string>
  <key>CFBundleIdentifier</key><string>$IDENTIFIER</string>
  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
  <key>CFBundleName</key><string>Livebeat</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.music</string>
  <key>LSMinimumSystemVersion</key><string>$OLDEST_MACOS</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSMicrophoneUsageDescription</key><string>Livebeat listens to your music to move the visuals with it.</string>
  <key>NSAudioCaptureUsageDescription</key><string>Livebeat listens to what your Mac plays to move the visuals with it.</string>
  <key>NSCameraUsageDescription</key><string>Livebeat shows your camera in the visuals when you add a camera node.</string>
  <key>NSLocalNetworkUsageDescription</key><string>Livebeat sends its picture over NDI, and receives others, when you switch that on.</string>
  <key>NSBonjourServices</key><array><string>_ndi._tcp</string></array>
  <key>NSHumanReadableCopyright</key><string>NDI® is a registered trademark of Vizrt NDI AB.</string>
  <key>NSAppleEventsUsageDescription</key><string>A script you allowed in a Script node wants to work with this app.</string>
</dict>
</plist>
END
quietly plutil -lint "$app/Contents/Info.plist"
# Signed for no one in particular, without which Apple silicon runs nothing.
quietly codesign --force --sign - "$app"
quietly codesign --verify --deep --strict "$app"

echo '  the disk image'
fetch_dmgbuild
quietly clang -fobjc-arc -framework Cocoa scripts/dmg_picture.m -o "$work/dmg_picture"
quietly "$work/dmg_picture" "$work/picture.tiff"
dmg="$dist/Livebeat-$version-arm64.dmg"
rm -f "$dmg"
quietly env PYTHONPATH="$tools/dmgbuild-$DMGBUILD" /usr/bin/python3 -m dmgbuild -s scripts/dmg.py \
  -D app="$app" -D picture="$work/picture.tiff" Livebeat "$dmg"
quietly hdiutil verify "$dmg"

rm -rf "$work"
echo "$dmg  $(du -h "$dmg" | cut -f1 | tr -d ' ')"
