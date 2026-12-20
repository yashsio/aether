// libFuzzer target focused on the streaming animation decoders (in-house GIF
// and APNG, optional WebP). It opens a source, drains a bounded number of
// frames, restarts and drains one more to exercise the rewind path.
//
// Build with -DAETHER_FUZZ=ON and Clang, then run e.g.:
//   ./fuzz_animation -dict=tests/fuzz/aether.dict tests/fuzz/corpus

#include "image/animation.hpp"
#include "image/codecs.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

using namespace aether;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size == 0 || size > 1024 * 1024)
        return 0;

    std::string err;
    std::unique_ptr<AnimationSource> source;
    if (!open_animation_source(data, size, &source, &err) || !source)
        return 0;

    AnimationFrame frame;
    for (int i = 0; i < 16 && source->next(&frame, &err); ++i) {
    }
    if (source->restart())
        (void)source->next(&frame, &err);
    return 0;
}
