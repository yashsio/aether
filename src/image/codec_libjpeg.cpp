#include "image/codecs.hpp"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <jpeglib.h>
}

namespace aether {

namespace {

struct JpegError {
    jpeg_error_mgr pub;
    jmp_buf jump;
    char message[JMSG_LENGTH_MAX] = {};
};

void jpeg_error_exit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegError*>(cinfo->err);
    (*cinfo->err->format_message)(cinfo, err->message);
    longjmp(err->jump, 1);
}

void set_error(std::string* err, const char* msg) {
    if (err && err->empty())
        *err = msg ? msg : "jpeg decode failed";
}

struct ReadBuffers {
    unsigned char* rgba = nullptr;
    unsigned char* row = nullptr;
};

Image decode_jpeg(const uint8_t* data, size_t size, std::string* err) {
    if (size < 2 || data[0] != 0xFF || data[1] != 0xD8)
        return {};
    if (size > 0x7FFFFFFFul) {
        set_error(err, "file is too large");
        return {};
    }

    jpeg_decompress_struct cinfo{};
    JpegError jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit;
    auto* bufs = new (std::nothrow) ReadBuffers();
    if (!bufs) {
        set_error(err, "not enough memory to decode JPEG image");
        return {};
    }
    if (setjmp(jerr.jump)) {
        std::free(bufs->rgba);
        std::free(bufs->row);
        delete bufs;
        jpeg_destroy_decompress(&cinfo);
        set_error(err, jerr.message);
        return {};
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, static_cast<unsigned long>(size));
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        delete bufs;
        set_error(err, "jpeg header is invalid");
        return {};
    }

    if (cinfo.jpeg_color_space == JCS_CMYK || cinfo.jpeg_color_space == JCS_YCCK)
        cinfo.out_color_space = JCS_CMYK;
    else if (cinfo.num_components == 1)
        cinfo.out_color_space = JCS_GRAYSCALE;
    else
        cinfo.out_color_space = JCS_RGB;

    jpeg_start_decompress(&cinfo);
    const int w = static_cast<int>(cinfo.output_width);
    const int h = static_cast<int>(cinfo.output_height);
    const int comps = cinfo.output_components;
    {
        // Scoped so no non-trivial object is alive when libjpeg longjmps
        // from the scanline loop below.
        std::string reason;
        if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "JPEG image")) {
            jpeg_destroy_decompress(&cinfo);
            delete bufs;
            if (err)
                *err = reason;
            return {};
        }
    }
    if (comps != 1 && comps != 3 && comps != 4) {
        jpeg_destroy_decompress(&cinfo);
        delete bufs;
        set_error(err, "unsupported jpeg channel layout");
        return {};
    }

    bufs->rgba = static_cast<unsigned char*>(
        std::malloc(static_cast<size_t>(w) * h * 4));
    bufs->row = static_cast<unsigned char*>(std::malloc(static_cast<size_t>(w) * comps));
    if (!bufs->rgba || !bufs->row) {
        std::free(bufs->rgba);
        std::free(bufs->row);
        delete bufs;
        jpeg_destroy_decompress(&cinfo);
        set_error(err, "not enough memory to decode JPEG image");
        return {};
    }

    // NOLINTNEXTLINE(bugprone-infinite-loop): libjpeg advances output_scanline via cinfo
    while (cinfo.output_scanline < cinfo.output_height) {
        JSAMPROW row = bufs->row;
        if (jpeg_read_scanlines(&cinfo, &row, 1) != 1)
            jpeg_error_exit(reinterpret_cast<j_common_ptr>(&cinfo));
        const size_t y = cinfo.output_scanline - 1;
        unsigned char* dst = bufs->rgba + y * static_cast<size_t>(w) * 4;
        const unsigned char* src = bufs->row;
        for (int x = 0; x < w; ++x) {
            unsigned char r, g, b;
            if (comps == 1) {
                r = g = b = src[x];
            } else if (comps == 3) {
                r = src[x * 3];
                g = src[x * 3 + 1];
                b = src[x * 3 + 2];
            } else {
                // libjpeg's CMYK output is inverted: 0 means full ink.
                const unsigned c = src[x * 4];
                const unsigned m = src[x * 4 + 1];
                const unsigned yy = src[x * 4 + 2];
                const unsigned k = src[x * 4 + 3];
                r = static_cast<unsigned char>((c * k + 127) / 255);
                g = static_cast<unsigned char>((m * k + 127) / 255);
                b = static_cast<unsigned char>((yy * k + 127) / 255);
            }
            dst[x * 4] = r;
            dst[x * 4 + 1] = g;
            dst[x * 4 + 2] = b;
            dst[x * 4 + 3] = 255;
        }
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    std::free(bufs->row);
    try {
        Image img = Image::create(w, h);
        std::memcpy(img.px.data(), bufs->rgba, img.px.size());
        std::free(bufs->rgba);
        delete bufs;
        return img;
    } catch (const std::bad_alloc&) {
        std::free(bufs->rgba);
        delete bufs;
        set_error(err, "not enough memory to decode JPEG image");
        return {};
    } catch (const std::length_error&) {
        std::free(bufs->rgba);
        delete bufs;
        set_error(err, "JPEG image is too large to decode");
        return {};
    } catch (const std::exception& e) {
        std::free(bufs->rgba);
        delete bufs;
        set_error(err, e.what());
        return {};
    } catch (...) {
        std::free(bufs->rgba);
        delete bufs;
        set_error(err, "jpeg decode failed");
        return {};
    }
}

struct WriteBuffers {
    unsigned char* rgb = nullptr;
    unsigned char* row = nullptr;
    unsigned char* out = nullptr;
};

std::vector<uint8_t> encode_jpeg(const Image& img, std::string* err) {
    if (img.empty())
        return {};

    jpeg_compress_struct cinfo{};
    JpegError jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpeg_error_exit;
    auto* bufs = new (std::nothrow) WriteBuffers();
    if (!bufs) {
        set_error(err, "not enough memory to encode JPEG image");
        return {};
    }
    unsigned long outsize = 0;
    if (setjmp(jerr.jump)) {
        std::free(bufs->rgb);
        std::free(bufs->row);
        std::free(bufs->out);
        delete bufs;
        jpeg_destroy_compress(&cinfo);
        set_error(err, jerr.message);
        return {};
    }

    const size_t rgb_size = static_cast<size_t>(img.w) * img.h * 3;
    bufs->rgb = static_cast<unsigned char*>(std::malloc(rgb_size));
    bufs->row = static_cast<unsigned char*>(std::malloc(static_cast<size_t>(img.w) * 3));
    if (!bufs->rgb || !bufs->row) {
        std::free(bufs->rgb);
        std::free(bufs->row);
        delete bufs;
        set_error(err, "not enough memory to encode JPEG image");
        return {};
    }
    for (size_t y = 0; y < static_cast<size_t>(img.h); ++y) {
        const uint8_t* src = img.row(static_cast<int>(y));
        unsigned char* dst = bufs->rgb + y * static_cast<size_t>(img.w) * 3;
        for (int x = 0; x < img.w; ++x) {
            const unsigned a = src[x * 4 + 3];
            dst[x * 3] = static_cast<uint8_t>(src[x * 4] * a / 255);
            dst[x * 3 + 1] = static_cast<uint8_t>(src[x * 4 + 1] * a / 255);
            dst[x * 3 + 2] = static_cast<uint8_t>(src[x * 4 + 2] * a / 255);
        }
    }

    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &bufs->out, &outsize);
    cinfo.image_width = static_cast<JDIMENSION>(img.w);
    cinfo.image_height = static_cast<JDIMENSION>(img.h);
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, 92, TRUE);
    // 4:4:4 keeps sharp colour edges (and tiny test images) intact.
    cinfo.comp_info[0].h_samp_factor = 1;
    cinfo.comp_info[0].v_samp_factor = 1;
    cinfo.comp_info[1].h_samp_factor = 1;
    cinfo.comp_info[1].v_samp_factor = 1;
    cinfo.comp_info[2].h_samp_factor = 1;
    cinfo.comp_info[2].v_samp_factor = 1;
    jpeg_start_compress(&cinfo, TRUE);
    // NOLINTNEXTLINE(bugprone-infinite-loop): libjpeg advances next_scanline via cinfo
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = bufs->rgb + static_cast<size_t>(cinfo.next_scanline) *
                                          static_cast<size_t>(img.w) * 3;
        if (jpeg_write_scanlines(&cinfo, &row, 1) != 1)
            jpeg_error_exit(reinterpret_cast<j_common_ptr>(&cinfo));
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    std::free(bufs->rgb);
    std::free(bufs->row);

    std::vector<uint8_t> out;
    try {
        if (outsize > 0 && bufs->out)
            out.assign(bufs->out, bufs->out + outsize);
    } catch (const std::bad_alloc&) {
        std::free(bufs->out);
        delete bufs;
        set_error(err, "not enough memory to encode JPEG image");
        return {};
    } catch (const std::length_error&) {
        std::free(bufs->out);
        delete bufs;
        set_error(err, "JPEG image is too large to encode");
        return {};
    } catch (const std::exception& e) {
        std::free(bufs->out);
        delete bufs;
        set_error(err, e.what());
        return {};
    } catch (...) {
        std::free(bufs->out);
        delete bufs;
        set_error(err, "jpeg encode failed");
        return {};
    }
    std::free(bufs->out);
    delete bufs;
    return out;
}

} // namespace

void register_libjpeg_codec(std::vector<Codec>& v) {
    v.push_back({"jpeg", {"jpg", "jpeg", "jpe"}, decode_jpeg, encode_jpeg, nullptr});
}

} // namespace aether
