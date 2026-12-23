#include "image/loader.hpp"

#include "image/codecs.hpp"
#include "image/exif.hpp"
#include "image/ops.hpp"

#ifdef AETHER_LCMS2
#include "image/color.hpp"

#include <memory>
#endif

#include <exception>
#include <new>
#include <stdexcept>

namespace aether {

namespace {

// Streamed animation frames are decoded by the container's raw source, so
// the loader has to apply the container's EXIF orientation consistently to
// the first and all later frames. Still images already go through
// decode_image(), which owns the orientation transform.
class OrientedSource : public AnimationSource {
public:
    OrientedSource(std::unique_ptr<AnimationSource> inner, int orientation)
        : mInner(std::move(inner)), mOrientation(orientation) {}

    int frame_count() const override { return mInner->frame_count(); }
    bool next(AnimationFrame* out, std::string* err) override {
        try {
            if (!mInner->next(out, err))
                return false;
            if (out && !out->img.empty() && mOrientation > 1)
                out->img = orient_image(out->img, mOrientation);
            return true;
        } catch (const std::bad_alloc&) {
            if (err)
                *err = "not enough memory to orient animation frame";
            return false;
        } catch (const std::length_error&) {
            if (err)
                *err = "animation frame is too large to orient";
            return false;
        } catch (const std::exception& e) {
            if (err)
                *err = e.what();
            return false;
        } catch (...) {
            if (err)
                *err = "could not orient animation frame";
            return false;
        }
    }
    bool restart() override { return mInner->restart(); }
    size_t memory_bytes() const override { return mInner->memory_bytes(); }

private:
    std::unique_ptr<AnimationSource> mInner;
    int mOrientation = 1;
};

#ifdef AETHER_LCMS2
bool apply_color_safe(const std::vector<uint8_t>& icc, Image* img) {
    try {
        return color_manage_image(icc, img, nullptr);
    } catch (...) {
        // Color management is best-effort; never fail a decoded image.
        return false;
    }
}

// Applies the container's ICC profile to every streamed animation frame, so
// animated wide-gamut HEIF/JXL files match their still rendering.
class ColorManagedSource : public AnimationSource {
public:
    ColorManagedSource(std::unique_ptr<AnimationSource> inner, std::vector<uint8_t> icc)
        : mInner(std::move(inner)), mIcc(std::move(icc)) {}

    int frame_count() const override { return mInner->frame_count(); }
    bool next(AnimationFrame* out, std::string* err) override {
        try {
            if (!mInner->next(out, err))
                return false;
            if (out && !out->img.empty())
                apply_color_safe(mIcc, &out->img);
            return true;
        } catch (const std::bad_alloc&) {
            if (err)
                *err = "not enough memory to color manage animation frame";
            return false;
        } catch (const std::length_error&) {
            if (err)
                *err = "animation frame is too large to color manage";
            return false;
        } catch (const std::exception& e) {
            if (err)
                *err = e.what();
            return false;
        } catch (...) {
            if (err)
                *err = "could not color manage animation frame";
            return false;
        }
    }
    bool restart() override { return mInner->restart(); }
    size_t memory_bytes() const override { return mInner->memory_bytes() + mIcc.size(); }

private:
    std::unique_ptr<AnimationSource> mInner;
    std::vector<uint8_t> mIcc;
};
#endif

} // namespace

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
#ifdef AETHER_LCMS2
    // Extracted once for both the still path and streamed animation frames.
    std::vector<uint8_t> icc;
#endif
    Image img;
    std::unique_ptr<AnimationSource> anim;
    AnimationFrame first;
    bool opened = false;
    std::string anim_err;
    bool ok = false;
    int orientation = 1;
    try {
#ifdef AETHER_LCMS2
        icc = extract_icc_profile(bytes.data(), bytes.size());
#endif
        orientation = exif_orientation(bytes.data(), bytes.size());

        // Try the streaming animation path first. A still PNG/WebP simply
        // yields no source and falls through to the regular codec registry.
        opened = open_animation_source(bytes.data(), bytes.size(), &anim, &anim_err);
        if (opened) {
            if (!anim->next(&first, &anim_err) || first.img.empty()) {
                anim.reset();
                opened = false;
            } else {
                if (orientation > 1)
                    first.img = orient_image(first.img, orientation);
                if (anim->frame_count() == 1) {
                    img = std::move(first.img);
                    anim.reset();
                    opened = false;
                    ok = !img.empty();
                } else {
                    ok = true;
                }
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
    } catch (const std::exception& e) {
        anim.reset();
        img = Image{};
        local_err = e.what();
        ok = false;
    } catch (...) {
        anim.reset();
        img = Image{};
        local_err = "could not decode image";
        ok = false;
    }

    if (!ok) {
        if (err)
            *err = local_err.empty() ? "could not decode image" : local_err;
        return false;
    }

    try {
        if (opened && anim) {
            out->still = std::move(first.img);
            if (orientation > 1)
                anim = std::make_unique<OrientedSource>(std::move(anim), orientation);
#ifdef AETHER_LCMS2
            if (!icc.empty()) {
                apply_color_safe(icc, &out->still);
                anim = std::make_unique<ColorManagedSource>(std::move(anim),
                                                            std::move(icc));
            }
#endif
            out->anim_delay_ms = first.delay_ms;
            out->anim = std::move(anim);
            out->anim_data = std::move(bytes);
            out->svg.clear();
            return true;
        }

        out->still = std::move(img);
#ifdef AETHER_LCMS2
        // Best effort: an unreadable or unsupported profile leaves the pixels
        // as decoded rather than failing the image.
        if (!icc.empty())
            apply_color_safe(icc, &out->still);
#endif
        out->anim.reset();
        out->anim_data.clear();
        if (svg_source)
            out->svg = std::move(bytes);
        return true;
    } catch (const std::bad_alloc&) {
        *out = LoadedImage{};
        if (err)
            *err = "not enough memory to prepare decoded image";
        return false;
    } catch (const std::length_error&) {
        *out = LoadedImage{};
        if (err)
            *err = "image is too large to prepare";
        return false;
    } catch (const std::exception& e) {
        *out = LoadedImage{};
        if (err)
            *err = e.what();
        return false;
    } catch (...) {
        *out = LoadedImage{};
        if (err)
            *err = "could not prepare decoded image";
        return false;
    }
}

} // namespace aether
