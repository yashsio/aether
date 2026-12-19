#include "image/trash.hpp"

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace aether {

namespace {

std::string home_dir() {
    if (const char* h = std::getenv("HOME"); h && *h)
        return h;
    if (const passwd* pw = ::getpwuid(::getuid()); pw && pw->pw_dir)
        return pw->pw_dir;
    return {};
}

bool ensure_dir(const fs::path& p, std::string* err) {
    std::error_code ec;
    if (fs::is_directory(p, ec))
        return true;
    fs::create_directories(p, ec);
    if (ec) {
        if (err)
            *err = "cannot create " + p.string() + ": " + ec.message();
        return false;
    }
    // Trash contents should stay private to the user even if the umask is lax.
    ::chmod(p.c_str(), 0700);
    return true;
}

// RFC 2396-style encoding for the .trashinfo Path= field. Slashes stay
// readable; everything outside the unreserved set is percent-encoded.
std::string percent_encode(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (const unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

bool same_device(const fs::path& a, const fs::path& b) {
    struct stat sa {};
    struct stat sb {};
    return ::stat(a.c_str(), &sa) == 0 && ::stat(b.c_str(), &sb) == 0 && sa.st_dev == sb.st_dev;
}

struct TrashDir {
    fs::path files;
    fs::path info;
};

// Directory on the same mount as `src` per the freedesktop trash spec:
// $topdir/.Trash/$uid if an existing sticky world-writable .Trash exists,
// otherwise $topdir/.Trash-$uid. `top` is the mount point discovered by
// walking up while st_dev stays the same.
TrashDir topdir_trash(const fs::path& top) {
    const std::string uid = std::to_string(::getuid());
    fs::path dir = top / (".Trash-" + uid);
    struct stat st {};
    if (::lstat((top / ".Trash").c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
        (st.st_mode & S_ISVTX) != 0 && (st.st_mode & S_IWOTH) != 0) {
        dir = top / ".Trash" / uid;
    }
    return {dir / "files", dir / "info"};
}

} // namespace

bool move_to_trash(const std::string& path, std::string* err) {
    std::error_code ec;
    fs::path src = fs::absolute(fs::path(path), ec);
    if (ec) {
        if (err)
            *err = "cannot resolve " + path + ": " + ec.message();
        return false;
    }
    src = src.lexically_normal();
    if (!fs::is_regular_file(src, ec)) {
        if (err)
            *err = "not a regular file: " + path;
        return false;
    }

    std::string data_home;
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x && fs::path(x).is_absolute()) {
        data_home = x;
    } else {
        const std::string home = home_dir();
        if (home.empty()) {
            if (err)
                *err = "cannot determine home directory";
            return false;
        }
        data_home = (fs::path(home) / ".local" / "share").string();
    }

    TrashDir trash{(fs::path(data_home) / "Trash" / "files"),
                   (fs::path(data_home) / "Trash" / "info")};
    if (!ensure_dir(trash.files, err) || !ensure_dir(trash.info, err))
        return false;

    if (!same_device(src, trash.files)) {
        // File lives on another filesystem: use that filesystem's topdir trash.
        const fs::path top = [&] {
            fs::path cur = src;
            struct stat st_cur {};
            if (::stat(src.c_str(), &st_cur) != 0)
                return src.parent_path();
            while (cur.has_parent_path() && cur != cur.root_path()) {
                const fs::path parent = cur.parent_path();
                struct stat st_parent {};
                if (::stat(parent.c_str(), &st_parent) != 0 || st_parent.st_dev != st_cur.st_dev)
                    break;
                cur = parent;
            }
            return cur;
        }();
        TrashDir td = topdir_trash(top);
        if (!ensure_dir(td.files, nullptr) || !ensure_dir(td.info, nullptr) ||
            !same_device(src, td.files)) {
            if (err)
                *err = "no writable trash on this filesystem";
            return false;
        }
        trash = td;
    }

    // Pick a name not used by either the payload or its .trashinfo metadata.
    const std::string base = src.filename().string().empty() ? "file" : src.filename().string();
    std::string chosen;
    for (int i = 0; i < 100000; ++i) {
        std::string candidate = i == 0 ? base : base + "." + std::to_string(i);
        std::error_code e1;
        std::error_code e2;
        if (!fs::exists(trash.files / candidate, e1) && !e1 &&
            !fs::exists(trash.info / (candidate + ".trashinfo"), e2) && !e2) {
            chosen = std::move(candidate);
            break;
        }
    }
    if (chosen.empty()) {
        if (err)
            *err = "could not pick a unique trash name";
        return false;
    }
    const fs::path dest = trash.files / chosen;
    const fs::path info_path = trash.info / (chosen + ".trashinfo");

    // Reserve the metadata entry exclusively; if anything below fails the
    // source file is still untouched.
    const int fd = ::open(info_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (err)
            *err = "cannot create trash info: " + std::string(std::strerror(errno));
        return false;
    }

    const std::time_t now = std::time(nullptr);
    std::tm tm {};
    localtime_r(&now, &tm);
    char date[32];
    if (std::strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &tm) == 0)
        date[0] = '\0';
    const std::string info = "[Trash Info]\nPath=" + percent_encode(src.string()) +
                             "\nDeletionDate=" + date + "\n";

    bool write_ok = true;
    size_t written = 0;
    while (written < info.size()) {
        const ssize_t n = ::write(fd, info.data() + written, info.size() - written);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            write_ok = false;
            break;
        }
        written += static_cast<size_t>(n);
    }
    if (::close(fd) != 0)
        write_ok = false;
    if (!write_ok) {
        ::unlink(info_path.c_str());
        if (err)
            *err = "cannot write trash info: " + std::string(std::strerror(errno));
        return false;
    }

    if (::rename(src.c_str(), dest.c_str()) != 0) {
        const int saved = errno;
        ::unlink(info_path.c_str());
        if (err)
            *err = std::string("cannot move to trash: ") + std::strerror(saved);
        return false;
    }
    return true;
}

} // namespace aether
