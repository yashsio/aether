# Usage

```
aether [options] <image> [image...]

-h, --help     show help and exit
-V, --version  print version and exit
-w, --window   open a window even without images
--             stop option parsing
```

With one image, Aether opens it inside its containing folder so the arrow keys
navigate the other images there (natural sort, wrapping). With several paths
they form the navigation list directly. Files can also be dropped onto a
running window.

`--window` (used by the desktop entry) opens the viewer with no image and
shows the help overlay; drop an image onto the window to load it.

## Keybinds

| Key | Action |
| --- | --- |
| `F` / double-click | Toggle fit-to-window and 1:1 |
| `0` / `1` (numpad too) | Reset to 1:1 |
| `+` / `-` (numpad too) | Zoom in / out |
| Arrow keys, `Space`, `PageUp` / `PageDown` | Navigate (wraps around) |
| `Delete` / `Backspace` | Move the current image to the XDG trash |
| `Ctrl+M` / `M` | Toggle the metadata overlay |
| `Ctrl+R` / `Ctrl+L` | Rotate right / left in 90° steps |
| `Ctrl+S` | Save the rotation to disk |
| `?` / `/` | Toggle the help overlay |
| `F11` | Toggle fullscreen |
| `Q` / `Esc` | Quit (`Esc` first closes the help overlay) |

Navigation keys auto-repeat while held.

## Pointer

- Drag to pan when the image is larger than the window.
- Double-click toggles fit / 1:1.
- Two quick clicks near each other count as a double-click even if the
  positions differ slightly.
- Touchpad pinch zooms around the point under your fingers.
- Wheel zooms around the image center; touchpad/two-finger scrolling pans.
  `Ctrl`+scroll (wheel or touchpad) zooms as well.

## Overlays

`M` shows file name, full path, size, resolution and modification time.
`?` shows the keybind help. A transient status line reports actions such as
saved rotations or decode failures for a few seconds.

## Rotation and saving

Rotation is a presentation transform: the decoded image and its mip levels are
never rewritten when you rotate. `Ctrl+S` bakes the rotation in and writes it
back through the codec for the file extension using a temporary file plus an
atomic rename, preserving the original file mode. PNG, WebP, TIFF, BMP and TGA
are written losslessly; JPEG is re-encoded at high quality, so a rotated JPEG
is not bit-identical. Animated images and multi-page TIFFs are never
overwritten: the rotated raster is written to `<name>.rotated.png` next to the
original. Because SVG is vector and has no encoder, saving a rotated SVG does
the same and leaves the original untouched.

## SVG

SVG is rasterized at its natural size, capped at 4096 px on the long edge, and
re-rasterized from the retained document when you zoom past the current raster
resolution. With librsvg available the full SVG feature set is used; otherwise
the built-in nanosvg renderer handles shapes, paths, transforms, gradients and
clip paths (but not text, filters or CSS selectors).
