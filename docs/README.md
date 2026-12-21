# Aether documentation

Detailed reference documentation for Aether, a minimal Wayland-native image
viewer written in C++17.

| Document | Contents |
| --- | --- |
| [usage.md](usage.md) | Command line, navigation, keybinds, pointer gestures, overlays |
| [formats.md](formats.md) | Every supported format, which codecs are built in vs optional, encoders, animations |
| [build.md](build.md) | Requirements, CMake options, codec-less builds, the Nix flake, installation |
| [architecture.md](architecture.md) | Source layout, main loop, app state machine, async decoding, LRU cache, animation streaming |
| [rendering.md](rendering.md) | CPU `wl_shm` renderer, optional EGL/GLES2 renderer, mipmap strategy, tiling, rotation |
| [limits-and-safety.md](limits-and-safety.md) | Decode limits, EXIF orientation, atomic saves, allocation failure handling |
| [platform.md](platform.md) | Wayland protocols used, window/input/drag-and-drop layers, fractional scaling, compositor notes |
| [testing.md](testing.md) | Test suites, sanitizer builds, the local build matrix, live GPU validation |
| [releasing.md](releasing.md) | Versioning, hand-written changelog, release workflow, attestations, SBOMs, repository policy |

The top-level [README](../README.md) is the short overview. Source comments
remain the reference for individual functions; these documents describe the
system as a whole.
