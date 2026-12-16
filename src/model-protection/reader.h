#pragma once
#include "../model-io/common/win_handle.h"
#include <array>
#include <bcrypt.h>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <vector>

namespace gs::io::protected_io
{
using Bytes = std::span<const uint8_t>;
using Buffer = std::vector<uint8_t>;
struct Denied : std::exception
{
};
struct Invalid : std::exception
{
};
struct Secret
{
    std::array<uint8_t, 64> data{};
    bool locked{};
    Secret()
    {
        locked = VirtualLock(data.data(), data.size()) != FALSE;
    }
    Secret(const Secret &) = delete;
    ~Secret()
    {
        clear();
        if (locked)
            VirtualUnlock(data.data(), data.size());
    }
    void clear()
    {
        SecureZeroMemory(data.data(), data.size());
    }
};
struct Wipe
{
    Buffer &bytes;
    ~Wipe()
    {
        if (!bytes.empty())
            SecureZeroMemory(bytes.data(), bytes.size());
    }
};
detail::UniqueHandle pin_helper(const std::wstring &path, Bytes expected);
class Reader
{
    HANDLE file;
    BCRYPT_KEY_HANDLE key{};
    std::array<uint8_t, 80> header{};
    Buffer hashes, cipher, plain;
    uint32_t next{};
    void advance();

  public:
    uint64_t length{};
    bool ply{};
    // Host resolves a license. Helper accepts only the authenticated host manifest.
    Reader(HANDLE input, Secret &secret, bool helper, const std::filesystem::path &source = {});
    Reader(const Reader &) = delete;
    ~Reader();
    Bytes prefix();
    void read(uint64_t offset, std::span<uint8_t> output);
    void finish();
};
} // namespace gs::io::protected_io
