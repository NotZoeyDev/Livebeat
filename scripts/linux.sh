#!/bin/sh
# Runs a command where Livebeat for Linux is built, a container with everything it takes:
#   scripts/linux.sh scripts/vendor.sh
#   scripts/linux.sh blood build livebeat.main -o target/Livebeat
# It works on this folder as you, so what it makes is yours and runs outside as well. Needs Docker or Podman.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
[ $# -gt 0 ] || { sed -n '2,5s/^# *//p' "$0" >&2; exit 2; }
if command -v docker >/dev/null; then box=docker; me="-u $(id -u):$(id -g)"
elif command -v podman >/dev/null; then box=podman; me=--userns=keep-id
else echo 'This needs Docker or Podman; without them see docs/building.md' >&2; exit 1; fi

said=$($box build -q -t livebeat-build -f "$root/scripts/linux.Dockerfile" "$root/scripts" 2>&1) || { echo "$said" >&2; exit 1; }
home="${XDG_CACHE_HOME:-$HOME/.cache}/livebeat-build" # keeps what Blood downloads, which it wants outside of this folder
mkdir -p "$home"
exec $box run --rm --init $me -v "$root:$root" -v "$home:$home" -w "$root" -e HOME="$home" -e LIVEBEAT_IN_CONTAINER=1 -e BLOOD_CC="$root/scripts/linux-clang" livebeat-build "$@"
