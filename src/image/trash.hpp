#pragma once

#include <string>

namespace aether {

// Move `path` to the freedesktop.org trash (home trash when the file is on
// the same filesystem as $XDG_DATA_HOME, otherwise the mount's topdir trash)
// and write the matching .trashinfo entry so file managers can restore it.
// On failure returns false with *err set and leaves the source untouched.
bool move_to_trash(const std::string& path, std::string* err);

} // namespace aether
