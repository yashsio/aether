#include "image/loader.hpp"

#include "image/codecs.hpp"

#include <new>
#include <stdexcept>

namespace aether {

size_t LoadedImage::bytes() const {
    size_t n = still.px.size();
    for (const AnimationFrame& f : frames)
        n += f.img.px.size();
    n += svg.size();
    return n;
}

bool load_image_file(const std::string& path, LoadedImage* out, std::string* err) {
    if (!out)
        return false;
    *out = LoadedImage{};
    std::string local_err;

    std::vector<uint8_t> bytes;
    if (!read_file(path, &bytes, &local_err)) {
        if (err)
            *err = local_err;
        return false;
    }

    const bool svg_source = is_svg_data(bytes.data(), bytes.size());
    std::vector<AnimationFrame> frames;
    Image img;
    bool ok = false;
    try {
        if (decode_anim_frames(bytes.data(), bytes.size(), &frames, &local_err) &&
            !frames.empty()) {
            if (frames.size() == 1) {
                img = std::move(frames[0].img);
                frames.clear();
                ok = !img.empty();
            } else {
                ok = !frames[0].img.empty();
            }
        } else {
            frames.clear();
            local_err.clear();
            ok = decode_image(bytes.data(), bytes.size(), &img, &local_err) && !img.empty();
        }
    } catch (const std::bad_alloc&) {
        frames.clear();
        img = Image{};
        local_err = "not enough memory to decode image";
        ok = false;
    } catch (const std::length_error&) {
        frames.clear();
        img = Image{};
        local_err = "image is too large to decode";
        ok = false;
    }

    if (frames.size() > 1) {
        if (!ok) {
            if (err)
                *err = local_err.empty() ? "could not decode image" : local_err;
            return false;
        }
        out->frames = std::move(frames);
        out->still = Image{};
        return true;
    }
    if (!ok || img.empty()) {
        if (err)
            *err = local_err.empty() ? "could not decode image" : local_err;
        return false;
    }
    out->still = std::move(img);
    out->frames.clear();
    if (svg_source)
        out->svg = std::move(bytes);
    return true;
}

} // namespace aether
