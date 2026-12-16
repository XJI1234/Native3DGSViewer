#pragma once
#include <filesystem>

namespace gs::io
{
// Software enrollment must be explicitly selected. Never replaces an existing key.
bool export_device_request(const std::filesystem::path &destination,
                           bool software = false) noexcept;
bool import_license(const std::filesystem::path &source) noexcept;
} // namespace gs::io
