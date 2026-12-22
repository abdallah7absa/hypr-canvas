#!/usr/bin/env bash
# Install hypr-canvas: check the dependencies, build the plugin, load it into the running
# Hyprland, and optionally add autostart and the default key bindings to your config.
#
# Usage: ./install.sh [--yes] [--no-config]
#   -y, --yes      add autostart and key bindings to hyprland.lua without asking
#   --no-config    never touch the Hyprland config, only print what to add
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
CONF="${XDG_CONFIG_HOME:-$HOME/.config}/hypr/hyprland.lua"
BEGIN_MARK="-- >>> hypr-canvas >>>"
END_MARK="-- <<< hypr-canvas <<<"
REQUIRED_HYPRLAND="0.57"

ASSUME_YES=0
NO_CONFIG=0
for arg in "$@"; do
    case "$arg" in
        -y | --yes) ASSUME_YES=1 ;;
        --no-config) NO_CONFIG=1 ;;
        -h | --help)
            sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "unknown option: $arg (see --help)" >&2
            exit 2
            ;;
    esac
done

if [ -t 1 ]; then
    bold=$'\e[1m' red=$'\e[31m' yellow=$'\e[33m' green=$'\e[32m' dim=$'\e[2m' reset=$'\e[0m'
else
    bold="" red="" yellow="" green="" dim="" reset=""
fi
step() { printf '\n%s==>%s %s%s%s\n' "$green" "$reset" "$bold" "$1" "$reset"; }
info() { printf '    %s\n' "$1"; }
warn() { printf '    %swarning:%s %s\n' "$yellow" "$reset" "$1" >&2; }
die() {
    printf '\n%serror:%s %s\n' "$red" "$reset" "$1" >&2
    exit 1
}
have() { command -v "$1" >/dev/null 2>&1; }
loaded() { [[ "$(hyprctl plugin list 2>/dev/null)" == *"Plugin hypr-canvas "* ]]; }

# ---------------------------------------------------------------- 1. Hyprland
step "Checking Hyprland"
have hyprctl || die "hyprctl not found: is Hyprland installed?"
[ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ] || die "Hyprland is not running: run this from a terminal inside your Hyprland session"
version="$(hyprctl version 2>/dev/null | sed -n 's/^Hyprland \([0-9][0-9.]*\).*/\1/p' | head -n1)"
case "$version" in
    "$REQUIRED_HYPRLAND" | "$REQUIRED_HYPRLAND".*) info "Hyprland $version" ;;
    "") warn "could not read the Hyprland version" ;;
    *) warn "hypr-canvas is made for Hyprland $REQUIRED_HYPRLAND.x and you run $version: the build may fail" ;;
esac

# ---------------------------------------------------------------- 2. build dependencies
step "Checking build dependencies"
missing=()
for tool in make pkg-config "${CXX:-g++}"; do
    have "$tool" || missing+=("$tool")
done
if have pkg-config; then
    for pkg in hyprland pixman-1 libdrm pangocairo libinput libudev wayland-server xkbcommon lua; do
        pkg-config --exists "$pkg" || missing+=("$pkg (pkg-config)")
    done
fi
if [ ${#missing[@]} -gt 0 ]; then
    for m in "${missing[@]}"; do info "missing: $m"; done
    die "install the missing build dependencies first.
       Arch: sudo pacman -S --needed base-devel pkgconf hyprland pango libinput lua"
fi
headers="$(pkg-config --modversion hyprland 2>/dev/null || true)"
info "Hyprland headers $headers"
if [ -n "$version" ] && [ -n "$headers" ] && [ "$headers" != "$version" ]; then
    warn "the headers ($headers) don't match the running Hyprland ($version). If you just updated, log out and back in first."
fi

# ---------------------------------------------------------------- 3. optional tools
step "Checking optional tools"
opt() {
    local label="$1" what="$2"
    shift 2
    for cmd in "$@"; do
        if have "$cmd"; then
            printf '    %s✓%s %-12s %s\n' "$green" "$reset" "$cmd" "$what"
            return
        fi
    done
    printf '    %s✗ %-12s %s (not found)%s\n' "$dim" "$label" "$what" "$reset"
}
opt grim "region screenshots (Send to Claude, Copy)" grim
opt wl-clipboard "copy regions, paste into the whiteboard" wl-copy
opt sound "sound effects" pw-play paplay aplay
opt notify-send "notifications from load.sh" notify-send
opt claude "Send to Claude (Claude Code CLI)" claude

# ---------------------------------------------------------------- 4. build
step "Building"
make -s -C "$DIR" -j"$(nproc 2>/dev/null || echo 2)" || die "the build failed (see the output above)"
info "built $DIR/hypr-canvas.so"

# ---------------------------------------------------------------- 5. load
# Loaded before the config is touched: if loading ever took Hyprland down, the next login
# would not try again.
step "Loading into Hyprland"
if loaded; then
    info "already loaded: reloading the new build"
    hyprctl plugin unload "$DIR/hypr-canvas.so" >/dev/null 2>&1 || true
fi
out="$(hyprctl plugin load "$DIR/hypr-canvas.so" 2>&1 || true)"
loaded || die "Hyprland refused the plugin: $out"
info "loaded"

# ---------------------------------------------------------------- 6. config
lua_block() {
    cat <<LUA
$BEGIN_MARK
-- Added by hypr-canvas/install.sh and removed by uninstall.sh. Change the keys freely.
-- Load the plugin at login (it rebuilds itself after Hyprland updates).
hl.on("hyprland.start", function()
  hl.exec_cmd([[$1]])
end)

-- The plugin loads after this file is read, so each key looks it up when pressed.
local function hypr_canvas(fn)
  return function()
    local api = hl.plugin and hl.plugin.canvas
    if api and api[fn] then api[fn]() end
  end
end
hl.bind("SUPER + E", hypr_canvas("toggle"), { description = "Canvas: switch tiling / infinite" })
hl.bind("SUPER + Z", hypr_canvas("fit"), { description = "Canvas: show all windows" })
hl.bind("SUPER + SHIFT + Z", hypr_canvas("zoom_reset"), { description = "Canvas: zoom 100%" })
hl.bind("SUPER + bracketright", hypr_canvas("zoom_in"), { description = "Canvas: zoom in" })
hl.bind("SUPER + bracketleft", hypr_canvas("zoom_out"), { description = "Canvas: zoom out" })
hl.bind("SUPER + D", hypr_canvas("whiteboard"), { description = "Canvas: whiteboard" })
hl.bind("SUPER + R", hypr_canvas("select"), { description = "Canvas: select a region" })
hl.bind("SUPER + DELETE", hypr_canvas("terminate"), { description = "Canvas: killing mode (press twice)" })
$END_MARK
LUA
}

step "Autostart and key bindings"
case "$DIR" in
    *"'"* | *"]]"*)
        warn "the folder path contains quotes or ']]': add the config yourself"
        NO_CONFIG=1
        ;;
esac
block="$(lua_block "sh '$DIR/load.sh'")"

print_block() {
    info "Add this to your Hyprland config to load the plugin at login and bind its keys:"
    echo
    printf '%s\n' "$block" | sed 's/^/        /'
}

if [ -f "$CONF" ] && grep -qF -- "$BEGIN_MARK" "$CONF"; then
    info "already set up in $CONF"
elif [ "$NO_CONFIG" = 1 ] || [ ! -f "$CONF" ]; then
    [ -f "$CONF" ] || info "no $CONF found"
    print_block
else
    answer=n
    if [ "$ASSUME_YES" = 1 ]; then
        answer=y
    elif [ -t 0 ]; then
        info "This adds autostart and these keys to $CONF:"
        info "  Super+E canvas on/off   Super+Z show all   Super+Shift+Z zoom 100%"
        info "  Super+] / Super+[ zoom  Super+D whiteboard  Super+R select region"
        info "  Super+Delete killing mode"
        info "${dim}Keys you already use for something else will do both: edit the block afterwards.${reset}"
        printf '    Add them? [y/N] '
        read -r answer || answer=n
    fi
    case "$answer" in
        y | Y | yes | YES)
            backup="$CONF.hypr-canvas-backup-$(date +%Y%m%d-%H%M%S)"
            cp "$CONF" "$backup"
            printf '\n%s\n' "$block" >>"$CONF"
            hyprctl reload >/dev/null 2>&1 || true
            info "added to $CONF (backup: $backup)"
            ;;
        *) print_block ;;
    esac
fi

step "Done"
info "Press Super+E on any workspace to switch it to the infinite canvas."
info "Unload for this session: ./unload.sh    Remove everything: ./uninstall.sh"
