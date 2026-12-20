#pragma once

#include "image/image.hpp"

#include <cstddef>
#include <memory>
#include <string>

namespace aether {

// One frame of an animation. `delay_ms` is how long to show it before the
// next frame (minimum 10 ms).
struct AnimationFrame {
    Image img;
    int delay_ms = 100;
};

// A stateful sequential decoder for an animated image. Implementations keep
// only their decoder state and compositing canvas; frames are produced on
// demand so long animations never materialize every frame in memory.
//
// The encoded input bytes must stay alive and immutable for the lifetime of
// the source. Callers that cache a source's file retain the bytes alongside
// it (see LoadedImage::anim_data).
class AnimationSource {
public:
    virtual ~AnimationSource() = default;

    // Number of frames in the animation, known from the header (capped by
    // limits::kMaxAnimFrames). Container formats that do not expose a frame
    // count (HEIF sequences, JPEG XL animations) return 0; such a source is
    // still an animation and is played until next() reports the end.
    virtual int frame_count() const = 0;

    // Decode the next sequential frame into *out. At the end of the animation
    // returns false with *err left empty; a decode failure returns false and
    // sets *err. After reaching the end, call restart() before next() again.
    virtual bool next(AnimationFrame* out, std::string* err) = 0;

    // Rewind to just before the first frame so next() yields frame 0 again.
    virtual bool restart() = 0;

    // Approximate resident bytes held by the decoder (canvas, palette,
    // metadata, and any per-source buffers). The encoded input bytes are
    // owned by the caller and accounted separately.
    virtual size_t memory_bytes() const { return 0; }
};

} // namespace aether
