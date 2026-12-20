// Generates tests/fixtures/anim.jxl: a two-frame 8x8 animated JPEG XL.
// cjxl cannot encode animations, so this uses the libjxl encoder directly.
// Not part of the build; compile and run manually when the fixture needs
// regenerating (see tests/fixtures/README.md).
#include <jxl/encode.h>

#include <cstdint>
#include <cstdio>
#include <vector>

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "anim.jxl";
    constexpr int kW = 8, kH = 8;

    JxlEncoder* enc = JxlEncoderCreate(nullptr);
    if (!enc) {
        std::fprintf(stderr, "encoder creation failed\n");
        return 1;
    }
    JxlEncoderFrameSettings* fs = JxlEncoderFrameSettingsCreate(enc, nullptr);

    JxlBasicInfo info;
    JxlEncoderInitBasicInfo(&info);
    info.xsize = kW;
    info.ysize = kH;
    info.bits_per_sample = 8;
    info.num_color_channels = 3;
    info.uses_original_profile = JXL_TRUE;
    info.have_animation = JXL_TRUE;
    info.animation.tps_numerator = 1000; // ticks per second
    info.animation.tps_denominator = 1;
    info.animation.num_loops = 0; // forever
    if (JxlEncoderUseContainer(enc, JXL_TRUE) != JXL_ENC_SUCCESS ||
        JxlEncoderSetBasicInfo(enc, &info) != JXL_ENC_SUCCESS) {
        std::fprintf(stderr, "basic info failed\n");
        return 1;
    }
    JxlColorEncoding color;
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    if (JxlEncoderSetColorEncoding(enc, &color) != JXL_ENC_SUCCESS) {
        std::fprintf(stderr, "color encoding failed\n");
        return 1;
    }

    const JxlPixelFormat format{3, JXL_TYPE_UINT8, JXL_LITTLE_ENDIAN, 0};
    const uint8_t colors[2][3] = {{255, 0, 0}, {0, 0, 255}};
    for (int frame = 0; frame < 2; ++frame) {
        JxlFrameHeader fh;
        JxlEncoderInitFrameHeader(&fh);
        fh.duration = 100; // 100 ticks at 1000 tps = 100 ms
        fh.layer_info.have_crop = 0;
        if (JxlEncoderSetFrameHeader(fs, &fh) != JXL_ENC_SUCCESS) {
            std::fprintf(stderr, "frame header failed\n");
            return 1;
        }
        std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 3);
        for (int i = 0; i < kW * kH; ++i)
            for (int c = 0; c < 3; ++c)
                px[static_cast<size_t>(i) * 3 + c] = colors[frame][c];
        if (JxlEncoderAddImageFrame(fs, &format, px.data(), px.size()) !=
            JXL_ENC_SUCCESS) {
            std::fprintf(stderr, "add frame failed (error %d)\n",
                         static_cast<int>(JxlEncoderGetError(enc)));
            return 1;
        }
    }
    JxlEncoderCloseInput(enc);

    std::vector<uint8_t> out(4096);
    uint8_t* next = out.data();
    size_t avail = out.size();
    for (;;) {
        const JxlEncoderStatus st = JxlEncoderProcessOutput(enc, &next, &avail);
        if (st == JXL_ENC_ERROR) {
            std::fprintf(stderr, "encode failed\n");
            return 1;
        }
        if (st == JXL_ENC_SUCCESS)
            break;
    }
    out.resize(static_cast<size_t>(next - out.data()));

    FILE* f = std::fopen(path, "wb");
    if (!f) {
        std::perror(path);
        return 1;
    }
    std::fwrite(out.data(), 1, out.size(), f);
    std::fclose(f);
    std::printf("wrote %s (%zu bytes)\n", path, out.size());
    JxlEncoderDestroy(enc);
    return 0;
}
