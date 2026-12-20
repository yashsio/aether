# Architecture

Aether is split into a platform layer, an application state machine, and pure
image/render/text libraries. Everything above `src/platform` is Wayland-free and
unit-testable.

## Source layout

| Path | Responsibility |
| --- | --- |
| `src/main.cpp` | Wayland event loop, timers, frame pacing, optional benchmark instrumentation |
| `src/app.cpp/.hpp` | Viewer state machine: navigation, zoom/pan, rotation, overlays, async decode workers, LRU cache, animation playback, SVG re-rasterization |
| `src/image/` | Image container, limits, codec registry, loader, animation interface, codecs, EXIF, mip/rotation/orientation ops, trash, directory listing |
| `src/render/` | `Frame` descriptor and the CPU `wl_shm` renderer (image resampling + overlays) |
| `src/text/` | Embedded subset font and glyph rasterizer (no Pango/Cairo) |
| `src/platform/` | Wayland connection, xdg-shell window, input, cursors, drag & drop, shm pool, optional EGL/GLES2 renderer |

## Main loop

`main()` connects to the compositor, creates the `Window` and `App`, attaches
input and drag-and-drop handlers, then loops:

1. Dispatch pending Wayland events.
2. Flush outgoing requests.
3. If the window is dirty, ask the app for a `Frame` and present it through
   `Window::render()` (GL when available, otherwise `wl_shm`), then process any
   events the commit produced.
4. Otherwise wait in `poll()` for display input, the wake eventfd, or the next
   timer deadline (animation frame, status expiry, key repeat).
5. On timeout, call `App::on_timer()` and `Input::on_timer()`; on wakeup call
   `App::on_wakeup()` to install a decoded image.

`AETHER_BENCH=1` prints the average render+commit time every 60 frames to
stderr.

## App state machine

`App` implements both `Events` (input) and owns a `Host` reference (window
operations). Its state includes:

- The navigation list (`mFiles`) and current index (`mCurrent`).
- View transform: `mScale`, `mOffX/mOffY`, `mFitMode`.
- Presentation rotation `mRotation` in degrees (clockwise).
- Overlay flags and a transient status message with a deadline.
- Animation state: current streamed frame, frame index, next deadline,
  failure flag.
- The decoded image (`mLoaded`), its unrotated mip levels, and the optional
  high-resolution SVG raster.

`App::frame(buf_w, buf_h)` assembles a `Frame` for one presentation; both the
CPU and GPU renderers consume the same descriptor.

## Asynchronous decoding and cache

Two worker threads decode files in the background:

- `load_file()` resolves the absolute path, checks the LRU cache, and either
  installs the cached image immediately or queues a decode request. Queued
  work for other paths (skipped images, prefetches) is dropped first, so the
  latest request is decoded next; in-flight decodes cannot be cancelled and
  still land in the cache.
- Workers call `load_image_file()` (safe off the main thread) and insert the
  result into the cache under `mAsyncMutex`.
- When the requested path finishes, the worker signals the main loop through
  the window's `eventfd`; `App::on_wakeup()` drains the result on the main
  thread.
- After a successful install, the neighbouring files (previous/next in the
  navigation list) are prefetched.

The cache is a byte-budgeted LRU (`kCacheBudget = 256 MiB`) keyed by absolute
path. Eviction walks the entries to find the oldest `use` counter, never
evicting the entry just inserted. `LoadedImage::bytes()` accounts for decoded
pixels, animation state, retained encoded animation bytes and the SVG source.

Locking rule: only `mAsyncMutex` is ever held across threads, and host wakeups
happen after it is released. Workers never touch Wayland objects.

## LoadedImage and streaming animation

`LoadedImage` holds:

- `still` - the decoded still image, or frame 0 of an animation.
- `anim` - a streaming `AnimationSource` positioned *after* frame 0.
- `anim_data` - encoded bytes retained because the source reads from them.
- `svg` - the original SVG document for later re-rasterization.

Sources are GIF, APNG, animated WebP, HEIF image sequences and JPEG XL
animations. HEIF/JXL do not expose a frame count up front, so `frame_count()`
returns 0 there; `LoadedImage::animated()` treats any count other than 1 as
animated and the app tracks the index without a modulus.

On each animation timer tick, `App::advance_animation()` pulls the next frame;
at the end it calls `restart()` and decodes frame 0 again. A decode failure
marks the animation failed and keeps the last good frame visible. Because only
one frame is materialized at a time, long animations stay bounded.

Animation mips are rebuilt per frame (`rebuild_display()`); rotation is not
baked into them.

## Rotation

Rotation is applied at presentation time:

- `Frame::rotation` carries quarter turns.
- The CPU renderer maps destination pixels back to source space for rotated
  views.
- The GPU renderer rotates each tile through texture-coordinate permutations.
- `mRotation` only affects layout math (`display_dimensions()`), not the
  decoded pixels or mips.

`Ctrl+S` re-decodes the original file, rotates the pixels, and saves them (see
[limits-and-safety.md](limits-and-safety.md)).

## SVG re-rasterization

The SVG document is kept in `LoadedImage::svg`. When the zoomed raster would be
more than 1.5x sharper than the current one, `maybe_reraster_svg()` rasterizes a
higher-resolution copy into `mSvgSharp`, capped at 4096 px on the long edge.
Failures record the attempted scale so it is not retried every tick.

## Renderers

See [rendering.md](rendering.md) for the CPU and GPU presentation paths.
