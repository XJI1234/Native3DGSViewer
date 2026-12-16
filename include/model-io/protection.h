#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace gs::io
{
struct PublisherInfo
{
    std::wstring fingerprint;
    bool deployed;
};
std::wstring publisher_fingerprint(const std::filesystem::path &source) noexcept;
std::vector<PublisherInfo> list_publishers();
bool import_publisher(const std::filesystem::path &source, const std::wstring &confirmed) noexcept;
bool remove_publisher(const std::wstring &fingerprint) noexcept;

// Software enrollment must be explicitly selected. Never replaces an existing key.
bool export_device_request(const std::filesystem::path &destination,
                           bool software = false) noexcept;
bool import_license(const std::filesystem::path &source) noexcept;
} // namespace gs::io
