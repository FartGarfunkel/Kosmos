#!/usr/bin/env bash
# Run Kosmos without a window (offscreen GPU rendering) with the live API on, for agents and tests.
#   tools/headless.sh [userdir] [extra kosmos args...]      e.g. tools/headless.sh /tmp/kud --editor
# Then drive it with tools/kctl (kctl wait-ready, kctl shot out.png, kctl quit). Log: <userdir>/engine.log
set -e
here="$(cd "$(dirname "$0")/.." && pwd)"
ud="${1:-${TMPDIR:-/tmp}/kosmos-headless}"; shift || true
mkdir -p "$ud"
# test runs never ask the home router to forward ports (net.host would otherwise do it by default)
export KOSMOS_NO_UPNP="${KOSMOS_NO_UPNP:-1}"
# the live API port asked for is that port or the run stops (never silently the next port: kctl would drive another instance)
export KOSMOS_STRICT_PORT="${KOSMOS_STRICT_PORT:-1}"
SDL_HINT_EGL_DEVICE=1 SDL_VIDEODRIVER=offscreen exec "$here/build/bin/kosmos" --userdir "$ud" --size 1600x900 "${@:---editor}" > "$ud/engine.log" 2>&1
