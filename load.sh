#!/bin/sh
# Load hypr-canvas into the running Hyprland. Rebuilds it first when the sources or the
# Hyprland headers changed (after a Hyprland update the old build would be refused).
#
# Crash guard: a marker file exists while the plugin is being loaded. If a session ends
# during that window (the plugin took Hyprland down), the next start skips the plugin once
# and says so, instead of crashing again. Pass --force to load anyway.
#
# Usage: ./load.sh [--force]
DIR="$(cd "$(dirname "$0")" && pwd)"
STATE="${XDG_STATE_HOME:-$HOME/.local/state}/hypr-canvas"
mkdir -p "$STATE"

notify() {
    echo "hypr-canvas: $1" >&2
    command -v notify-send >/dev/null 2>&1 && notify-send -u critical "hypr-canvas" "$1"
}

if [ -e "$STATE/loading" ] && [ "$1" != "--force" ]; then
    rm -f "$STATE/loading"
    notify "Not loaded: the last session ended while it was loading. Run $DIR/load.sh to try again."
    exit 1
fi

if ! make -s -C "$DIR" >"$STATE/build.log" 2>&1; then
    notify "The build failed, see $STATE/build.log"
    exit 1
fi

if hyprctl plugin list 2>/dev/null | grep -q "Plugin hypr-canvas "; then
    echo "hypr-canvas is already loaded"
    exit 0
fi

touch "$STATE/loading"
hyprctl plugin load "$DIR/hypr-canvas.so"
# stay alive briefly: if Hyprland survives this long, the load was fine
sleep 8
rm -f "$STATE/loading"
