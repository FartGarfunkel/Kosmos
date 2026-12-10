#!/usr/bin/env bash
# Run the Windows build (build-win/bin/kosmos.exe, cmake/mingw-w64.cmake) under Wine like tools/headless.sh runs the
# Linux one: a hidden window, the live API on, no router port forwarding, a strict live port, the null audio device.
#   tools/wine.sh [userdir] [extra kosmos args...]      e.g. tools/wine.sh /tmp/kwin --editor --live-port 8013
# Then drive it with tools/kctl (KOSMOS_PORT=<port> tools/kctl wait-ready). Log: <userdir>/engine.log
# Wine gets its own prefix (WINEPREFIX, default ~/.cache/kosmos-wine): never ~/.wine. Stop everything in that prefix
# with: WINEPREFIX=<prefix> wineserver -k
# KOSMOS_WINE_XVFB=1 renders on a private Xvfb display instead (software GL: slow, but nothing touches the desktop).
set -e
here="$(cd "$(dirname "$0")/.." && pwd)"
ud="${1:-${TMPDIR:-/tmp}/kosmos-wine}"; shift || true
mkdir -p "$ud"
ud="$(cd "$ud" && pwd)"
export WINEPREFIX="${WINEPREFIX:-$HOME/.cache/kosmos-wine}"
export WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-mscoree,mshtml=;winemenubuilder.exe=d}"   # no Mono/Gecko prompts, no menu entries
export KOSMOS_NO_UPNP="${KOSMOS_NO_UPNP:-1}" KOSMOS_STRICT_PORT="${KOSMOS_STRICT_PORT:-1}" KOSMOS_HEADLESS=1
mkdir -p "$WINEPREFIX"
winpath() { printf 'Z:%s' "$(realpath -m "$1" | sed 's|/|\\|g')"; }
exe="${KOSMOS_WIN_EXE:-$here/build-win/bin/kosmos.exe}"
if [ -n "$KOSMOS_WINE_XVFB" ]; then
  d=":$((90 + RANDOM % 9))"
  Xvfb "$d" -screen 0 1920x1080x24 -nolisten tcp > "$ud/xvfb.log" 2>&1 &
  xp=$!
  trap 'kill $xp 2>/dev/null' EXIT
  export DISPLAY="$d"
  unset WAYLAND_DISPLAY
  sleep 1
  wine "$exe" --userdir "$(winpath "$ud")" --size 1600x900 --hidden "${@:---editor}" > "$ud/engine.log" 2>&1
else
  exec wine "$exe" --userdir "$(winpath "$ud")" --size 1600x900 --hidden "${@:---editor}" > "$ud/engine.log" 2>&1
fi
