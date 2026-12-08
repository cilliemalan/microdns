#include "microdns/static_files.hpp"

namespace microdns {

const StaticFile* StaticFiles::find(std::string_view path) const {
    if (path == "/") {
        path = "/index.html";
    }
    for (const auto& file : files_) {
        if (file.path == path) {
            return &file;
        }
    }
    return nullptr;
}

std::string_view StaticFiles::cache_control(std::string_view path) {
    if (path.starts_with("/assets/")) {
        return "public, max-age=31536000, immutable";
    }
    return "no-cache";
}

} // namespace microdns
