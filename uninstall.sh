#!/usr/bin/env bash
# Uninstall hypr-canvas: unload it, remove the block install.sh added to your Hyprland
# config, and delete the build output, logs and cached sounds. Screenshots and pasted
# images in ~/Pictures/canvas are kept unless you pass --purge.
#
# Usage: ./uninstall.sh [--purge] [--yes]
#   --purge      also delete ~/Pictures/canvas
#   -y, --yes    don't ask before deleting ~/Pictures/canvas
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
CONF="${XDG_CONFIG_HOME:-$HOME/.config}/hypr/hyprland.lua"
BEGIN_MARK="-- >>> hypr-canvas >>>"
END_MARK="-- <<< hypr-canvas <<<"
PICTURES="$HOME/Pictures/canvas"

PURGE=0
ASSUME_YES=0
for arg in "$@"; do
    case "$arg" in
        --purge) PURGE=1 ;;
        -y | --yes) ASSUME_YES=1 ;;
        -h | --help)
            sed -n '2,9p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "unknown option: $arg (see --help)" >&2
            exit 2
            ;;
    esac
done

if [ -t 1 ]; then
    bold=$'\e[1m' green=$'\e[32m' reset=$'\e[0m'
else
    bold="" green="" reset=""
fi
step() { printf '\n%s==>%s %s%s%s\n' "$green" "$reset" "$bold" "$1" "$reset"; }
info() { printf '    %s\n' "$1"; }
loaded() { [[ "$(hyprctl plugin list 2>/dev/null)" == *"Plugin hypr-canvas "* ]]; }

# ---------------------------------------------------------------- 1. unload
step "Unloading"
if command -v hyprctl >/dev/null 2>&1 && [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ] && loaded; then
    if hyprctl plugin unload "$DIR/hypr-canvas.so" >/dev/null 2>&1 && ! loaded; then
        info "unloaded (canvas workspaces are back to tiling)"
    else
        info "could not unload it from here (installed with hyprpm? run: hyprpm remove hypr-canvas)"
    fi
else
    info "not loaded"
fi

# ---------------------------------------------------------------- 2. config block
step "Removing autostart and key bindings"
if [ -f "$CONF" ] && grep -qF -- "$BEGIN_MARK" "$CONF"; then
    backup="$CONF.hypr-canvas-backup-$(date +%Y%m%d-%H%M%S)"
    cp "$CONF" "$backup"
    tmp="$(mktemp)"
    # drop the block and the blank line install.sh put before it
    awk -v b="$BEGIN_MARK" -v e="$END_MARK" '
        $0 == b  { skip = 1; held = 0; next }
        skip     { if ($0 == e) skip = 0; next }
        $0 == "" { if (held) print ""; held = 1; next }
                 { if (held) print ""; held = 0; print }
        END      { if (held) print "" }
    ' "$CONF" >"$tmp"
    cat "$tmp" >"$CONF" # keeps the file's permissions and links
    rm -f "$tmp"
    [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ] && hyprctl reload >/dev/null 2>&1 || true
    info "removed from $CONF (backup: $backup)"
else
    info "nothing to remove from $CONF"
fi

# ---------------------------------------------------------------- 3. files
step "Removing build output, logs and cache"
make -s -C "$DIR" clean
rm -rf "${XDG_STATE_HOME:-$HOME/.local/state}/hypr-canvas"
[ -n "${XDG_RUNTIME_DIR:-}" ] && rm -rf "$XDG_RUNTIME_DIR/hypr-canvas"
rm -rf "/tmp/hypr-canvas-$(id -u)"
info "done"

if [ -d "$PICTURES" ]; then
    if [ "$PURGE" = 1 ]; then
        answer=y
        if [ "$ASSUME_YES" != 1 ] && [ -t 0 ]; then
            printf '    Delete %s and every screenshot in it? [y/N] ' "$PICTURES"
            read -r answer || answer=n
        fi
        case "$answer" in
            y | Y | yes | YES) rm -rf "$PICTURES" && info "deleted $PICTURES" ;;
            *) info "kept $PICTURES" ;;
        esac
    else
        info "kept your screenshots in $PICTURES (--purge deletes them)"
    fi
fi

step "hypr-canvas is uninstalled"
info "You can now delete this folder: rm -rf '$DIR'"
