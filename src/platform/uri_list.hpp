#pragma once

#include <cctype>
#include <string>
#include <vector>

namespace aether {

// Parse a text/uri-list payload into local filesystem paths. Only
// file:///path and file://localhost/path URIs are accepted; comments, blank
// lines, remote hosts and percent-decoded NUL bytes are rejected.
inline std::vector<std::string> parse_file_uri_list(const std::string& raw) {
    const auto percent_decode = [](const std::string& s, std::string* out) {
        out->clear();
        out->reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '%' && i + 2 < s.size() &&
                std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
                std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
                const auto hex = [](char ch) -> int {
                    if (ch >= '0' && ch <= '9')
                        return ch - '0';
                    if (ch >= 'a' && ch <= 'f')
                        return ch - 'a' + 10;
                    return ch - 'A' + 10;
                };
                c = static_cast<unsigned char>(hex(s[i + 1]) * 16 + hex(s[i + 2]));
                i += 2;
            }
            if (c == '\0')
                return false; // local paths cannot contain NUL
            out->push_back(static_cast<char>(c));
        }
        return true;
    };

    std::vector<std::string> paths;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t end = raw.find('\n', pos);
        if (end == std::string::npos)
            end = raw.size();
        std::string line = raw.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        if (line.rfind("file://", 0) != 0)
            continue; // only local file URIs are accepted
        std::string path = line.substr(7);
        if (path.empty())
            continue;
        if (path[0] != '/') {
            // file://localhost/path is accepted; any other host is remote and
            // cannot be opened as a local path.
            const size_t slash = path.find('/');
            if (slash == std::string::npos)
                continue;
            if (path.substr(0, slash) != "localhost")
                continue;
            path.erase(0, slash);
        }
        std::string decoded;
        if (!percent_decode(path, &decoded))
            continue;
        if (decoded.empty() || decoded[0] != '/')
            continue;
        paths.push_back(std::move(decoded));
        if (pos > raw.size())
            break;
    }
    return paths;
}

} // namespace aether
