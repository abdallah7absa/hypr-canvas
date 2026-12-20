#!/bin/sh
# Unload hypr-canvas from the running Hyprland, for this session only. Every canvas
# workspace goes back to tiling first. If autostart is set up, it loads again at the next
# login; run ./uninstall.sh to remove it for good.
DIR="$(cd "$(dirname "$0")" && pwd)"

if ! hyprctl plugin list 2>/dev/null | grep -q "Plugin hypr-canvas "; then
    echo "hypr-canvas is not loaded"
    exit 0
fi

hyprctl plugin unload "$DIR/hypr-canvas.so"
