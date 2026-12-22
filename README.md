<div align="center">

# hypr-canvas

**An infinite canvas for Hyprland.**

Turn any workspace into an endless, zoomable surface for your windows, with a whiteboard,
smart snapping and region actions built in.

![Hyprland](https://img.shields.io/badge/Hyprland-0.57-58E1FF?logo=hyprland&logoColor=white)
![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus&logoColor=white)
![License](https://img.shields.io/badge/license-MIT-green)

[Features](#features) •
[Installation](#installation) •
[Usage](#usage) •
[Configuration](#configuration) •
[Scripting](#scripting) •
[Uninstalling](#uninstalling) •
[Credits](#credits)

<img src="assets/hero.webp" alt="Switching a workspace to the infinite canvas, zooming, panning and flying to a window" width="100%">

</div>

---

## Features

- **Infinite mode.** Windows float on an endless field of dots. The pointer works as a light
  source: nearby dots brighten and catch a soft highlight.
- **Seamless switching.** Move between tiling and infinite mode with a holographic scan
  wave. Windows keep their places, and switching back returns them to their tiles.
- **Fluid navigation.** Zoom around the pointer, pan with inertia, fly to any window, or zoom
  out to see everything at once.
- **Smart snapping.** Dragged windows snap to the edges and centres of their neighbours, with
  glowing guides and a consistent gap. Hold <kbd>Shift</kbd> to place freely.
- **Whiteboard.** Smoothed, anti-aliased ink with shape recognition, plus shapes, arrows,
  text, sticky notes and images.
- **Region actions.** Select an area of the screen to send it to Claude Code, tile the
  windows inside it, close them, or copy it to the clipboard.
- **Killing mode.** Close every window (or a selection) in style: a comet streaks from
  window to window and burns each one away to ash.
- **Theme aware.** Follows your [Omarchy](https://omarchy.org) theme colours live when
  available, and uses a built-in dark palette otherwise.

## Demo

**Snapping.** Windows line up with their neighbours, with glowing guides.

<img src="assets/snapping.webp" alt="Dragging windows until they snap to the edges of their neighbours" width="100%">

**Region actions.** Select an area, then tile the windows inside it.

<img src="assets/region.webp" alt="Selecting a region and tiling the windows inside it" width="100%">

**Whiteboard.** Draw a rough shape and hold still to snap it.

<img src="assets/whiteboard.webp" alt="Drawing shapes, an arrow and text on the whiteboard" width="100%">

**Killing mode.** Closes every window, one comet at a time.

<img src="assets/killing.webp" alt="Killing mode locking onto every window and burning them away" width="100%">

## Requirements

| | |
| --- | --- |
| **Hyprland** | 0.57.x with the Lua config (`hyprland.lua`) |
| **Build tools** | `make`, `pkg-config`, a C++23 compiler (GCC 13+ or Clang 17+) |
| **Libraries** | Hyprland headers, `pango`/`cairo`, `libinput`, `libudev`, `wayland-server`, `xkbcommon`, `pixman`, `libdrm`, `lua` |

Optional, for specific features:

| Tool | Used for |
| --- | --- |
| `grim` | region screenshots (Send to Claude, Copy) |
| `wl-clipboard` | copying regions and pasting into the whiteboard |
| `pipewire` (`pw-play`), `paplay` or `aplay` | sound effects |
| `libnotify` (`notify-send`) | load errors at login |
| [Claude Code](https://claude.com/claude-code) | the *Send to Claude* action |

On Arch Linux:

```sh
sudo pacman -S --needed base-devel pkgconf hyprland pango libinput lua grim wl-clipboard libnotify
```

## Installation

### Install script (recommended)

```sh
git clone https://github.com/abdallah7absa/hypr-canvas.git ~/.local/share/hypr-canvas
cd ~/.local/share/hypr-canvas
./install.sh
```

The installer:

1. checks your Hyprland version and the build dependencies,
2. builds the plugin and loads it into the running session,
3. offers to add autostart and the [default key bindings](#key-bindings) to
   `~/.config/hypr/hyprland.lua` (a backup of the file is made first).

Pass `--yes` to add the config without asking, or `--no-config` to only print what to add.

Autostart runs `load.sh`, which rebuilds the plugin automatically after a Hyprland update.
If a session ever ends while the plugin is loading, the next login skips it once and shows
a notification instead of crashing again; run `./load.sh` to try again.

### hyprpm

```sh
hyprpm update
hyprpm add https://github.com/abdallah7absa/hypr-canvas
hyprpm enable hypr-canvas
```

Then add `hyprpm reload` to your autostart and the [key bindings](#key-bindings) to your
config.

### Manual

```sh
make
hyprctl plugin load "$PWD/hypr-canvas.so"
```

## Usage

### Key bindings

The plugin does not bind any keys by itself. `install.sh` can add these defaults for you,
or you can add them to `hyprland.lua` yourself and change them freely:

```lua
-- The plugin loads after the config is read, so each key looks it up when pressed.
local function hypr_canvas(fn)
  return function()
    local api = hl.plugin and hl.plugin.canvas
    if api and api[fn] then api[fn]() end
  end
end

hl.bind("SUPER + E",            hypr_canvas("toggle"))
hl.bind("SUPER + Z",            hypr_canvas("fit"))
hl.bind("SUPER + SHIFT + Z",    hypr_canvas("zoom_reset"))
hl.bind("SUPER + bracketright", hypr_canvas("zoom_in"))
hl.bind("SUPER + bracketleft",  hypr_canvas("zoom_out"))
hl.bind("SUPER + D",            hypr_canvas("whiteboard"))
hl.bind("SUPER + R",            hypr_canvas("select"))
hl.bind("SUPER + DELETE",       hypr_canvas("terminate"))
```

| Keys | Action |
| --- | --- |
| <kbd>Super</kbd>+<kbd>E</kbd> | Switch the workspace between tiling and infinite mode |
| <kbd>Super</kbd>+<kbd>Z</kbd> | Show all windows (press again to return) |
| <kbd>Super</kbd>+<kbd>Shift</kbd>+<kbd>Z</kbd> | Zoom to 100% |
| <kbd>Super</kbd>+<kbd>]</kbd> / <kbd>Super</kbd>+<kbd>[</kbd> | Zoom in / out |
| <kbd>Super</kbd>+<kbd>D</kbd> | Toggle the whiteboard |
| <kbd>Super</kbd>+<kbd>R</kbd> | Select a region |
| <kbd>Super</kbd>+<kbd>Delete</kbd> | Killing mode: targets every window; press again to fire, <kbd>Esc</kbd> cancels |

### On the canvas

| Input | Action |
| --- | --- |
| Scroll on empty space, or <kbd>Super</kbd>+scroll anywhere | Zoom around the pointer |
| Pinch | Zoom |
| Drag empty space, or middle-drag | Pan (flick to glide) |
| Three-finger swipe | Pan while zoomed out |
| Double-click empty space | Show all / zoom back |
| <kbd>Super</kbd>+drag | Move a window (snaps; hold <kbd>Shift</kbd> to place freely) |
| Click a window while zoomed out | Fly to it at 100% |
| Drag a window while zoomed out | Move it |
| Right-click while zoomed out | Zoom to 100% at the pointer |
| <kbd>Esc</kbd> | Leave the overview |

### Region selection

Press <kbd>Super</kbd>+<kbd>R</kbd>, then drag a rectangle or click a window to pick it.
A tooltip offers:

| Key | Action |
| --- | --- |
| <kbd>Enter</kbd> | **Send to Claude**: screenshots the region, asks what to do with it, and opens Claude Code in a new terminal next to the selection with the picture attached |
| <kbd>T</kbd> | **Tile**: packs the selected windows into the selected area |
| <kbd>X</kbd> | **Close**: killing mode for the selected windows only |
| <kbd>C</kbd> | **Copy**: copies the region to the clipboard as a PNG |

Screenshots sent to Claude and images pasted into the whiteboard are kept in
`~/Pictures/canvas`.

### Whiteboard

Press <kbd>Super</kbd>+<kbd>D</kbd> on a canvas workspace.

| Key | Tool | Key | Tool |
| --- | --- | --- | --- |
| <kbd>V</kbd> | Select / move / resize | <kbd>R</kbd> | Rectangle |
| <kbd>Space</kbd> (hold) | Pan | <kbd>O</kbd> | Ellipse |
| <kbd>P</kbd> | Pen | <kbd>D</kbd> | Diamond |
| <kbd>H</kbd> | Highlighter | <kbd>T</kbd> | Text |
| <kbd>K</kbd> | Laser pointer | <kbd>N</kbd> | Sticky note |
| <kbd>E</kbd> | Eraser (right-drag erases with any tool) | <kbd>I</kbd> | Image from a file |
| <kbd>L</kbd> | Line | <kbd>Ctrl</kbd>+<kbd>V</kbd> | Paste an image or text |
| <kbd>A</kbd> | Arrow | <kbd>F</kbd> | Fill shapes |
| <kbd>1</kbd>–<kbd>8</kbd> | Colour | <kbd>[</kbd> / <kbd>]</kbd> | Thinner / bolder |
| <kbd>Ctrl</kbd>+<kbd>Z</kbd> | Undo | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>Z</kbd> | Redo |
| <kbd>Ctrl</kbd>+<kbd>D</kbd> | Duplicate | <kbd>Del</kbd> | Delete the selection |
| <kbd>Ctrl</kbd>+<kbd>A</kbd> | Select all | <kbd>Ctrl</kbd>+<kbd>L</kbd> | Keep ink above windows |
| <kbd>Esc</kbd> | Finish (or deselect) | | |

Ink is filtered while you draw (One-Euro filter), then simplified and refitted to a smooth
spline when you lift the pen. Hold still at the end of a stroke to snap it to the shape it
resembles: a line, circle, ellipse, rectangle, diamond or triangle. Hold <kbd>Shift</kbd> to
keep lines at 15° steps and shapes square. When you finish, ink goes under the windows unless
<kbd>Ctrl</kbd>+<kbd>L</kbd> (or the layers button) keeps it on top.

## Configuration

All settings are optional. Add them to `hyprland.lua`; the `pcall` keeps your config valid
before the plugin has loaded:

```lua
pcall(function()
  hl.config({ plugin = { canvas = {
    grid_spacing = 26,
    light_radius = 300,
    sound = true,
    volume = 0.55,
  } } })
end)
```

| Option | Default | Description |
| --- | --- | --- |
| `grid_spacing` | `26` | Dot spacing in px at 100% zoom |
| `dot_radius` | `1.15` | Dot radius in px |
| `light_radius` | `300` | Radius of the pointer light in px |
| `light_strength` | `1.0` | Strength of the pointer light |
| `min_zoom` | `0.04` | Smallest zoom level |
| `max_zoom` | `3.0` | Largest zoom level |
| `snap_distance` | `12` | Snap distance in screen px |
| `snap_gap` | `16` | Gap kept between snapped windows |
| `sound` | `true` | Play sound effects |
| `volume` | `0.55` | Sound volume, `0`–`1` |
| `terminate_confirm` | `true` | Killing mode fires on the second press |
| `fly_on_click` | `true` | Clicking a window while zoomed out flies to it |
| `follow_focus` | `true` | Pan to windows focused from the keyboard |
| `swipe_pan` | `true` | Three-finger swipe pans while zoomed out |
| `claude_command` | `"claude"` | Command used to start Claude Code |

## Scripting

Everything can be driven from scripts with `hyprctl canvas <command>`:

| Command | Description |
| --- | --- |
| `toggle`, `on`, `off` | Switch the current workspace's mode |
| `fit` | Show all windows |
| `zoom_in`, `zoom_out`, `zoom_reset`, `zoom <z>` | Change the zoom |
| `fly <x> <y> <zoom>` | Fly to a point on the canvas |
| `pan <dx> <dy>` | Pan by an offset |
| `whiteboard` | Toggle the whiteboard |
| `select` | Start a region selection |
| `terminate` | Arm killing mode |
| `sound on\|off\|toggle` | Control sound effects |
| `theme` | Reload the theme colours |
| `state` | Print the current state as JSON |

From Lua, the same actions are available as `hl.plugin.canvas.<name>()`: `toggle`, `fit`,
`zoom_in`, `zoom_out`, `zoom_reset`, `whiteboard`, `select` and `terminate`, plus
`hl.plugin.canvas.cmd("<command>")` for any command above.

## Updating

```sh
cd ~/.local/share/hypr-canvas
git pull
./unload.sh && ./load.sh
```

After a Hyprland update there is nothing to do: `load.sh` rebuilds the plugin at the next
login. hyprpm users run `hyprpm update`.

## Uninstalling

| Script | What it does |
| --- | --- |
| `./unload.sh` | Unloads the plugin for the current session. Canvas workspaces return to tiling first. It loads again at the next login if autostart is set up. |
| `./uninstall.sh` | Unloads the plugin, removes the autostart and key bindings that `install.sh` added (backing up your config first), and deletes the build output, logs and cache. Pass `--purge` to also delete `~/Pictures/canvas`. |

Then delete the cloned folder. hyprpm users run `hyprpm remove hypr-canvas`.

## Troubleshooting

- **"built for a different Hyprland version"**: the plugin must be rebuilt for every
  Hyprland release. Run `./load.sh` (or `hyprpm update`). If you just updated Hyprland, log
  out and back in first.
- **The build fails**: check that the Hyprland headers match your running version
  (`pkg-config --modversion hyprland` and `hyprctl version`). The full log of the last
  autostart build is in `~/.local/state/hypr-canvas/build.log`.
- **The plugin was skipped at login**: a previous session ended while it was loading. Run
  `./load.sh` to load it again.
- **Logs**: `$XDG_RUNTIME_DIR/hypr-canvas/hypr-canvas.log`.

## Credits

- **[Seungheon Oh](https://github.com/SeungheonOh)**: the background, the pointer light, the
  region selection and the whiteboard are inspired by
  [Proscenium](https://github.com/SeungheonOh/proscenium/tree/webremote), a Wayland compositor
  whose scene is a React program, and by
  [this post on X](https://x.com/SeungheonO/status/2129703314170458282).
- **[Hyprland](https://github.com/hyprwm/Hyprland)**: the compositor and plugin API this is
  built on.
- **[Omarchy](https://omarchy.org)**: the theme colours the canvas follows.
- **[1€ Filter](https://gery.casiez.net/1euro/)** by Géry Casiez, Nicolas Roussel and Daniel
  Vogel: smooths the whiteboard ink while you draw.
- **[Abdallah-Ehab](https://github.com/Abdallah-Ehab)**: fixed the config check in the install
  and uninstall scripts ([#1](https://github.com/abdallah7absa/hypr-canvas/pull/1)).

## License

Released under the [MIT License](LICENSE).
