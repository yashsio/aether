#include "image/ops.hpp"

#include "image/codecs.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace aether {

std::vector<Image> build_mips(const Image& src) {
    std::vector<Image> levels;
    if (src.empty())
        return levels;
    levels.push_back(src);
    while (true) {
        const Image& cur = levels.back();
        const int nw = std::max(1, cur.w / 2);
        const int nh = std::max(1, cur.h / 2);
        if (nw == cur.w && nh == cur.h)
            break;
        Image next = Image::create(nw, nh);
        for (int y = 0; y < nh; ++y) {
            const int sy0 = std::min(y * 2, cur.h - 1);
            const int sy1 = std::min(sy0 + 1, cur.h - 1);
            const uint8_t* r0 = cur.row(sy0);
            const uint8_t* r1 = cur.row(sy1);
            uint8_t* o = next.row(y);
            for (int x = 0; x < nw; ++x) {
                const int sx0 = std::min(x * 2, cur.w - 1);
                const int sx1 = std::min(sx0 + 1, cur.w - 1);
                for (int c = 0; c < 4; ++c)
                    o[x * 4 + c] = static_cast<uint8_t>(
                        (r0[sx0 * 4 + c] + r0[sx1 * 4 + c] + r1[sx0 * 4 + c] + r1[sx1 * 4 + c]) / 4);
            }
        }
        levels.push_back(std::move(next));
    }
    return levels;
}

Image rotate_quarters(const Image& src, int quarter_turns) {
    quarter_turns = ((quarter_turns % 4) + 4) % 4;
    if (quarter_turns == 0 || src.empty())
        return src;

    const int W = src.w, H = src.h;
    const bool swapped = quarter_turns == 1 || quarter_turns == 3;
    Image dst = Image::create(swapped ? H : W, swapped ? W : H);

    for (int y = 0; y < dst.h; ++y) {
        uint8_t* o = dst.row(y);
        for (int x = 0; x < dst.w; ++x) {
            int sx, sy;
            switch (quarter_turns) {
            case 1: sx = y; sy = H - 1 - x; break;      // 90 CW
            case 2: sx = W - 1 - x; sy = H - 1 - y; break; // 180
            default: sx = W - 1 - y; sy = x; break;     // 270 CW
            }
            const uint8_t* p = src.row(sy) + sx * 4;
            o[x * 4 + 0] = p[0];
            o[x * 4 + 1] = p[1];
            o[x * 4 + 2] = p[2];
            o[x * 4 + 3] = p[3];
        }
    }
    return dst;
}

Image orient_image(const Image& src, int orientation) {
    if (src.empty() || orientation <= 1 || orientation > 8)
        return src;
    const int W = src.w, H = src.h;
    const bool swapped = orientation >= 5;
    Image dst = Image::create(swapped ? H : W, swapped ? W : H);
    for (int y = 0; y < dst.h; ++y) {
        uint8_t* o = dst.row(y);
        for (int x = 0; x < dst.w; ++x) {
            int sx, sy;
            switch (orientation) {
            case 2: sx = W - 1 - x; sy = y; break;           // mirror horizontal
            case 3: sx = W - 1 - x; sy = H - 1 - y; break;   // rotate 180
            case 4: sx = x; sy = H - 1 - y; break;           // mirror vertical
            case 5: sx = y; sy = x; break;                   // transpose
            case 6: sx = y; sy = H - 1 - x; break;           // rotate 90 CW
            case 7: sx = W - 1 - y; sy = H - 1 - x; break;   // transverse
            case 8: sx = W - 1 - y; sy = x; break;           // rotate 270 CW
            default: sx = x; sy = y; break;
            }
            const uint8_t* p = src.row(sy) + sx * 4;
            o[x * 4 + 0] = p[0];
            o[x * 4 + 1] = p[1];
            o[x * 4 + 2] = p[2];
            o[x * 4 + 3] = p[3];
        }
    }
    return dst;
}

bool save_image(const std::string& path, const Image& img, std::string* err) {
    namespace fs = std::filesystem;
    const fs::path p(path);
    std::string ext = p.extension().string();
    if (!ext.empty())
        ext.erase(0, 1); // strip dot
    const Codec* codec = codec_for_extension(ext);
    if (!codec || !codec->encode) {
        if (err)
            *err = "cannot re-encode '." + ext + "'";
        return false;
    }
    std::vector<uint8_t> bytes = codec->encode(img, err);
    if (bytes.empty())
        return false;

    // Preserve the mode of an existing file; keep the umask default for new
    // files. Refuse to replace non-regular targets (e.g. directories/FIFOs).
    mode_t mode = 0;
    bool preserve_mode = false;
    struct stat st {};
    if (::stat(path.c_str(), &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            if (err)
                *err = "cannot replace non-regular file: " + path;
            return false;
        }
        mode = st.st_mode & 07777;
        preserve_mode = true;
    }

    // Write to a sibling temp file and atomically rename over the target so a
    // failed encode/write can never truncate or corrupt the user's original.
    static std::atomic<uint64_t> counter{0};
    const fs::path dir = p.parent_path().empty() ? fs::path(".") : p.parent_path();
    const std::string tmp_name = p.filename().string() + ".aether-tmp-" +
                                 std::to_string(static_cast<long long>(::getpid())) + "-" +
                                 std::to_string(counter.fetch_add(1));
    const fs::path tmp = dir / tmp_name;

    const auto fail = [&](const std::string& why) {
        if (err)
            *err = why;
        ::unlink(tmp.c_str());
        return false;
    };

    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                          preserve_mode ? mode : 0666);
    if (fd < 0)
        return fail("cannot create temporary file: " + std::string(std::strerror(errno)));

    if (preserve_mode && ::fchmod(fd, mode) != 0) {
        const int saved = errno;
        ::close(fd);
        return fail("cannot set file mode: " + std::string(std::strerror(saved)));
    }

    size_t written = 0;
    while (written < bytes.size()) {
        const ssize_t n =
            ::write(fd, bytes.data() + written, bytes.size() - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            const int saved = errno;
            ::close(fd);
            return fail("write failed: " + std::string(std::strerror(saved)));
        }
        if (n == 0) {
            ::close(fd);
            return fail("write failed: short write");
        }
        written += static_cast<size_t>(n);
    }
    if (::fsync(fd) != 0) {
        const int saved = errno;
        ::close(fd);
        return fail("write failed: " + std::string(std::strerror(saved)));
    }
    if (::close(fd) != 0)
        return fail("write failed: " + std::string(std::strerror(errno)));
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        const int saved = errno;
        ::unlink(tmp.c_str());
        if (err)
            *err = "cannot replace " + path + ": " + std::strerror(saved);
        return false;
    }
    // Best-effort directory durability so the rename survives a power loss.
    const int dfd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        ::fsync(dfd);
        ::close(dfd);
    }
    return true;
}

} // namespace aether
