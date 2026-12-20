# Platform layer

Everything Wayland-specific lives in `src/platform/`. The app above it only
sees `Host` (window operations) and `Events` (input callbacks).

## Wayland globals

`Connection` binds the registry globals it needs:

| Global | Purpose | Required |
| --- | --- | --- |
| `wl_compositor` | surfaces | yes |
| `wl_shm` | shared-memory buffers for the CPU path | yes |
| `wl_seat` | pointer/keyboard | for input |
| `wl_data_device_manager` | drag & drop | for dnd |
| `xdg_wm_base` | toplevel windows | yes |
| `zwp_pointer_gestures_v1` | pinch gestures | optional |
| `wp_fractional_scale_manager_v1` + `wp_viewporter` | fractional HiDPI | optional |
| `wl_output` | output scale/geometry | optional |

Protocol XMLs are processed at build time with `wayland-scanner`: xdg-shell,
pointer-gestures-unstable-v1, fractional-scale-v1 and viewporter.

## Window

`Window` (`src/platform/window.cpp`) owns the `wl_surface`, `xdg_surface` and
`xdg_toplevel` (app id and title `aether`, minimum size 320x240). It:

- Tracks configure events and buffer scale / preferred transform.
- Uses `wp_viewporter` to set the logical destination when fractional scaling
  is active, or `wl_surface.set_buffer_scale` otherwise.
- Presents each `Frame` through the GL renderer when built in and healthy, or
  through a double/triple-buffered `wl_shm` pool otherwise (`ShmPool` uses
  `WL_SHM_FORMAT_ARGB8888` with alpha forced to 0xFF, valid as XRGB too).
- Falls back to the shm path on any EGL/surface/context/swap failure and
  reports the reason once on stderr.

## Input

`Input` (`src/platform/input.cpp`) binds `wl_seat` pointer and keyboard:

- Pointer motion/buttons/axis (including axis frame, discrete and value120 for
  smooth wheel handling), pinch gesture begin/update/end, cursor shape updates.
- Keyboard keymap via xkbcommon, translated into Aether's neutral `Key` enum
  and `Mods` bitmask (`src/platform/events.hpp`), so no XKB types leak upward.
- Key repeat is driven by a timer integrated into the main poll timeout.

## Drag & drop and cursors

`Dnd` accepts dropped image paths through `wl_data_device`; `Cursors` provides
pointer cursor shapes through `wl_cursor_theme`/`wl_shm`.

## GL backend

`GlRenderer` creates an EGL display, GLES2 context and `wl_egl_window` over the
app surface. See [rendering.md](rendering.md) for details. `AETHER_GL=OFF`
builds the CPU-only binary; missing EGL headers at configure time do the same
automatically.

## Compositor compatibility

Aether targets standard xdg-shell + wl_shm Wayland compositors. It also uses
optional protocols when present and degrades gracefully when not.

Live-tested on **Umbriel 1.1.0** (the Noctalia project's compositor), which
exposes xdg-shell v6, wl_shm, wl_seat v9, fractional-scale/viewporter, pointer
gestures, virtual keyboard/pointer, wlr-screencopy, ext image-copy capture and
headless virtual outputs. The GPU path presented correctly there. Other
compositors (sway, Hyprland, GNOME, KDE, Weston) should work through the same
standard protocols; the app only relies on the optional ones when advertised.

## Headless testing recipe

If the compositor supports virtual outputs (Umbriel does):

```sh
umbriel output-create aether-test 800x600@60
umbriel msg output-focus-next          # focus the new output
./build/aether image.png &
umbriel msg window-toggle-fullscreen   # optional
grim -o aether-test -t ppm shot.ppm    # if grim is installed
umbriel output-destroy aether-test
```

Input injection can use `zwp_virtual_keyboard_manager_v1` /
`zwlr_virtual_pointer_manager_v1` where the compositor exposes them, or a
compositor-specific tool (`wtype` on wlroots-style compositors).
