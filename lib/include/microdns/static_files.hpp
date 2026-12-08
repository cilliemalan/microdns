#pragma once

#include <span>
#include <string_view>

namespace microdns {

// One file of the web client.
struct StaticFile {
    std::string_view path;  // The request path, e.g. "/assets/index-3f2a.js".
    std::string_view content_type;
    std::string_view body;
};

// The web client's files, looked up by request path. The table is injected
// (the executable embeds the built client), so libmicrodns does not depend on
// the client build. The table and its strings must outlive this object.
class StaticFiles {
public:
    StaticFiles() = default;
    explicit StaticFiles(std::span<const StaticFile> files) : files_(files) {}

    bool empty() const { return files_.empty(); }

    // The file for a request path, or null. "/" is "/index.html"; anything
    // else must match exactly.
    const StaticFile* find(std::string_view path) const;

    // The Cache-Control value for a file. Files under /assets/ have
    // content-hashed names, so they never change.
    static std::string_view cache_control(std::string_view path);

private:
    std::span<const StaticFile> files_;
};

} // namespace microdns
