// libFuzzer target for the still-image decode path. It feeds arbitrary bytes
// through the codec registry (baseline codecs plus whichever optional system
// codecs are compiled in) and, if the data is an animated container, drains a
// bounded number of streaming frames.
//
// Build with -DAETHER_FUZZ=ON and Clang, then run e.g.:
//   ./fuzz_decode -dict=tests/fuzz/aether.dict tests/fuzz/corpus

#include "image/codecs.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

using namespace aether;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    // Decoding is already bounded by the library limits; keeping inputs small
    // just avoids wasting fuzzer throughput on multi-megabyte buffers.
    if (size == 0 || size > 256 * 1024)
        return 0;

    std::string err;
    Image img;
    (void)decode_image(data, size, &img, &err);

    std::unique_ptr<AnimationSource> source;
    err.clear();
    if (open_animation_source(data, size, &source, &err) && source) {
        AnimationFrame frame;
        // Drain a few frames only: a hostile frame count must not make a
        // single input slow.
        for (int i = 0; i < 8 && source->next(&frame, &err); ++i) {
        }
        source->restart();
    }
    return 0;
}
