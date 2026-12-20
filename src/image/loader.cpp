#include "image/loader.hpp"

#include "image/codecs.hpp"

#include <new>
#include <stdexcept>

namespace aether {

size_t LoadedImage::bytes() const {
    size_t n = still.px.size();
    n += anim_data.capacity();
    if (anim)
        n += anim->memory_bytes();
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
    Image img;
    std::unique_ptr<AnimationSource> anim;
    AnimationFrame first;
    bool opened = false;
    std::string anim_err;
    bool ok = false;
    try {
        // Try the streaming animation path first. A still PNG/WebP simply
        // yields no source and falls through to the regular codec registry.
        opened = open_animation_source(bytes.data(), bytes.size(), &anim, &anim_err);
        if (opened) {
            if (!anim->next(&first, &anim_err) || first.img.empty()) {
                anim.reset();
                opened = false;
            } else if (anim->frame_count() <= 1) {
                img = std::move(first.img);
                anim.reset();
                opened = false;
                ok = !img.empty();
            } else {
                ok = true;
            }
        }
        if (!ok) {
            local_err = anim_err;
            if (!decode_image(bytes.data(), bytes.size(), &img, &local_err) ||
                img.empty()) {
                ok = false;
            } else {
                ok = true;
            }
        }
    } catch (const std::bad_alloc&) {
        anim.reset();
        img = Image{};
        local_err = "not enough memory to decode image";
        ok = false;
    } catch (const std::length_error&) {
        anim.reset();
        img = Image{};
        local_err = "image is too large to decode";
        ok = false;
    }

    if (!ok) {
        if (err)
            *err = local_err.empty() ? "could not decode image" : local_err;
        return false;
    }

    if (opened && anim) {
        out->still = std::move(first.img);
        out->anim_delay_ms = first.delay_ms;
        out->anim = std::move(anim);
        out->anim_data = std::move(bytes);
        out->svg.clear();
        return true;
    }

    out->still = std::move(img);
    out->anim.reset();
    out->anim_data.clear();
    if (svg_source)
        out->svg = std::move(bytes);
    return true;
}

} // namespace aether
