#include "image/trash.hpp"

#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1
#endif

namespace aether {

namespace {

std::string home_dir() {
    if (const char* h = std::getenv("HOME"); h && *h)
        return h;
    if (const passwd* pw = ::getpwuid(::getuid()); pw && pw->pw_dir)
        return pw->pw_dir;
    return {};
}

// Ensure `p` is a real directory owned by the current user with private
// permissions. Existing directories are tightened when the owner is correct
// and refused otherwise, so another user's symlink or directory is never
// used for trash storage.
bool ensure_owned_dir(const fs::path& p, bool create_parents, std::string* err) {
    const auto fail = [&](const std::string& why) {
        if (err)
            *err = why;
        return false;
    };

    struct stat st {};
    if (::lstat(p.c_str(), &st) != 0) {
        if (errno != ENOENT)
            return fail("cannot access " + p.string() + ": " + std::strerror(errno));
        if (create_parents) {
            const fs::path parent = p.parent_path();
            if (!parent.empty()) {
                std::error_code ec;
                fs::create_directories(parent, ec);
                if (ec)
                    return fail("cannot create " + parent.string() + ": " + ec.message());
            }
        }
        if (::mkdir(p.c_str(), 0700) != 0 && errno != EEXIST)
            return fail("cannot create " + p.string() + ": " + std::strerror(errno));
        if (::lstat(p.c_str(), &st) != 0)
            return fail("cannot access " + p.string() + ": " + std::strerror(errno));
    }
    if (S_ISLNK(st.st_mode))
        return fail(p.string() + " is a symbolic link");
    if (!S_ISDIR(st.st_mode))
        return fail(p.string() + " is not a directory");
    if (st.st_uid != ::geteuid())
        return fail(p.string() + " is not owned by the current user");

    // Validate and tighten permissions through the opened directory
    // descriptor, never through a path that could have been swapped for a
    // symlink between lstat() and chmod().
    const int fd = ::open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return fail("cannot open " + p.string() + ": " + std::strerror(errno));
    struct stat verified {};
    if (::fstat(fd, &verified) != 0) {
        const int saved = errno;
        ::close(fd);
        return fail("cannot access " + p.string() + ": " + std::strerror(saved));
    }
    if (!S_ISDIR(verified.st_mode) || verified.st_uid != ::geteuid()) {
        ::close(fd);
        return fail(p.string() + " is not a private directory owned by the current user");
    }
    if ((verified.st_mode & 07777) != 0700) {
        if (::fchmod(fd, 0700) != 0) {
            const int saved = errno;
            ::close(fd);
            return fail("cannot secure permissions on " + p.string() + ": " +
                        std::strerror(saved));
        }
        if (::fstat(fd, &verified) != 0) {
            const int saved = errno;
            ::close(fd);
            return fail("cannot verify permissions on " + p.string() + ": " +
                        std::strerror(saved));
        }
    }
    const bool ok = S_ISDIR(verified.st_mode) && verified.st_uid == ::geteuid() &&
                    (verified.st_mode & 07777) == 0700;
    ::close(fd);
    if (!ok)
        return fail("trash directory " + p.string() + " changed while validating");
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
    fs::path root;
    fs::path files;
    fs::path info;
};

// Directory on the same mount as `src` per the freedesktop trash spec:
// $topdir/.Trash/$uid if an existing sticky world-writable .Trash exists,
// otherwise $topdir/.Trash-$uid. `top` is the mount point discovered by
// walking up while st_dev stays the same.
TrashDir topdir_trash(const fs::path& top) {
    const std::string uid = std::to_string(::getuid());
    fs::path root = top / (".Trash-" + uid);
    struct stat st {};
    if (::lstat((top / ".Trash").c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
        (st.st_mode & S_ISVTX) != 0 && (st.st_mode & S_IWOTH) != 0) {
        root = top / ".Trash" / uid;
    }
    return {root, root / "files", root / "info"};
}

bool ensure_trash_dirs(const TrashDir& trash, bool create_parents, std::string* err) {
    if (!ensure_owned_dir(trash.root, create_parents, err))
        return false;
    if (!ensure_owned_dir(trash.files, false, err))
        return false;
    return ensure_owned_dir(trash.info, false, err);
}

// Move without ever replacing an existing destination (the name check above
// can race with another process). Uses renameat2(RENAME_NOREPLACE) where
// available, otherwise an atomic link-then-unlink.
bool rename_no_replace(const fs::path& src, const fs::path& dst, int* out_errno) {
#ifdef SYS_renameat2
    if (::syscall(SYS_renameat2, AT_FDCWD, src.c_str(), AT_FDCWD, dst.c_str(),
                  RENAME_NOREPLACE) == 0)
        return true;
    const int e = errno;
    if (e != ENOSYS && e != EINVAL && e != ENOTSUP && e != EOPNOTSUPP) {
        *out_errno = e;
        return false;
    }
#endif
    if (::link(src.c_str(), dst.c_str()) == 0) {
        if (::unlink(src.c_str()) == 0)
            return true;
        const int saved = errno;
        ::unlink(dst.c_str());
        *out_errno = saved;
        return false;
    }
    const int link_err = errno;
    if (link_err == EEXIST) {
        *out_errno = EEXIST;
        return false;
    }
    // Some filesystems do not support hard links. Fall back to a final
    // existence check plus rename there; the destination name was already
    // chosen to be unused and must not exist.
    if (link_err != EPERM && link_err != EOPNOTSUPP && link_err != ENOTSUP) {
        *out_errno = link_err;
        return false;
    }
    struct stat st {};
    if (::lstat(dst.c_str(), &st) == 0) {
        *out_errno = EEXIST;
        return false;
    }
    if (errno != ENOENT) {
        *out_errno = errno;
        return false;
    }
    if (::rename(src.c_str(), dst.c_str()) != 0) {
        *out_errno = errno;
        return false;
    }
    return true;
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

    const fs::path xdg_trash = fs::path(data_home) / "Trash";
    TrashDir trash{xdg_trash, xdg_trash / "files", xdg_trash / "info"};
    if (!ensure_trash_dirs(trash, true, err))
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
        std::string td_err;
        if (!ensure_trash_dirs(td, false, &td_err) || !same_device(src, td.files)) {
            if (err)
                *err = "no writable trash on this filesystem" +
                       (td_err.empty() ? std::string() : ": " + td_err);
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
    int write_errno = 0;
    size_t written = 0;
    while (written < info.size()) {
        const ssize_t n = ::write(fd, info.data() + written, info.size() - written);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            write_errno = n < 0 ? errno : EIO;
            write_ok = false;
            break;
        }
        written += static_cast<size_t>(n);
    }
    if (::close(fd) != 0 && write_ok) {
        write_errno = errno;
        write_ok = false;
    }
    if (!write_ok) {
        ::unlink(info_path.c_str());
        if (err)
            *err = "cannot write trash info: " + std::string(std::strerror(write_errno));
        return false;
    }

    int move_errno = 0;
    if (!rename_no_replace(src, dest, &move_errno)) {
        ::unlink(info_path.c_str());
        if (err)
            *err = std::string("cannot move to trash: ") + std::strerror(move_errno);
        return false;
    }
    return true;
}

} // namespace aether
