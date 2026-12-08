#pragma once

#include <span>

#include "microdns/static_files.hpp"

namespace microdns {

// The built web client, embedded by the build (cmake/ClientAssets.cmake).
std::span<const StaticFile> client_assets();

} // namespace microdns
