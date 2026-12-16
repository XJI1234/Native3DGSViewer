#include "reader.h"
#include "model-io/protection.h"
#include <algorithm>
#include <cstring>
#include <ncrypt.h>
#include <shlobj.h>
#include <string_view>

namespace gs::io::protected_io
{
namespace
{
namespace fs = std::filesystem;
using detail::UniqueHandle;
constexpr uint32_t block = 4194304;
void require(bool ok)
{
    if (!ok)
        throw Invalid{};
}
void allow(bool ok)
{
    if (!ok)
        throw Denied{};
}
bool equal(Bytes a, Bytes b)
{
    return std::ranges::equal(a, b);
}
Bytes text(std::string_view s)
{
    return {reinterpret_cast<const uint8_t *>(s.data()), s.size()};
}
PUCHAR ptr(Bytes bytes)
{
    return const_cast<PUCHAR>(bytes.data());
}
void read_exact(HANDLE file, std::span<uint8_t> bytes)
{
    DWORD n{};
    require(ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &n, nullptr) &&
            n == bytes.size());
}
Buffer load(const fs::path &path, size_t length)
{
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER size{};
    allow(file.valid() && GetFileSizeEx(file.get(), &size) &&
          size.QuadPart == static_cast<LONGLONG>(length));
    Buffer bytes(length);
    read_exact(file.get(), bytes);
    return bytes;
}
void save(const fs::path &path, Bytes data)
{
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    DWORD n{};
    allow(file.valid() &&
          WriteFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &n, nullptr) &&
          n == data.size());
}
fs::path deployed_path()
{
    std::wstring path(32768, 0);
    auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    allow(length && length < path.size());
    path.resize(length);
    return fs::path(path).parent_path() / L"publisher.gspub";
}
struct Algorithm
{
    BCRYPT_ALG_HANDLE handle{};
    explicit Algorithm(LPCWSTR name)
    {
        require(BCryptOpenAlgorithmProvider(&handle, name, nullptr, 0) == 0);
    }
    ~Algorithm()
    {
        BCryptCloseAlgorithmProvider(handle, 0);
    }
};
using Digest = std::array<uint8_t, 32>;
Digest sha(Bytes bytes)
{
    static Algorithm alg(BCRYPT_SHA256_ALGORITHM);
    Digest hash{};
    require(BCryptHash(alg.handle, nullptr, 0, ptr(bytes), static_cast<ULONG>(bytes.size()),
                       hash.data(), 32) == 0);
    return hash;
}
BCRYPT_KEY_HANDLE public_key(Bytes spki)
{
    constexpr uint8_t prefix[] = {0x30, 0x59, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48,
                                  0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48,
                                  0xce, 0x3d, 0x03, 0x01, 0x07, 0x03, 0x42, 0x00, 0x04};
    require(spki.size() == 91 && equal(spki.first(sizeof(prefix)), prefix));
    Algorithm alg(BCRYPT_ECDSA_P256_ALGORITHM);
    BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32};
    uint8_t blob[sizeof(header) + 64];
    memcpy(blob, &header, sizeof(header));
    memcpy(blob + sizeof(header), spki.last(64).data(), 64);
    BCRYPT_KEY_HANDLE key{};
    allow(BCryptImportKeyPair(alg.handle, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key, blob, sizeof(blob),
                              0) == 0);
    return key;
}
Digest verify(Bytes spki, Bytes id, std::string_view domain, Bytes body, Bytes signature)
{
    allow(equal(Bytes(sha(spki)).first(16), id));
    Buffer message(domain.begin(), domain.end());
    message.insert(message.end(), body.begin(), body.end());
    auto digest = sha(message);
    auto key = public_key(spki);
    auto result = BCryptVerifySignature(key, nullptr, digest.data(), 32, ptr(signature), 64, 0);
    BCryptDestroyKey(key);
    require(result == 0);
    return digest;
}
fs::path user_root()
{
    PWSTR raw{};
    allow(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)));
    fs::path folder(raw);
    CoTaskMemFree(raw);
    return folder / L"Native3DGS";
}
std::wstring hex_name(Bytes digest)
{
    std::wstring name;
    for (auto b : digest)
    {
        constexpr auto hex = L"0123456789abcdef";
        name += hex[b >> 4];
        name += hex[b & 15];
    }
    return name;
}
fs::path license_path(Bytes digest)
{
    return user_root() / L"Licenses" / (hex_name(digest) + L".gslic");
}
Buffer checked_publisher(const fs::path &path)
{
    auto data = load(path, 182);
    auto model = Bytes(data).first(91), license = Bytes(data).last(91);
    require(!equal(model, license));
    BCryptDestroyKey(public_key(model));
    BCryptDestroyKey(public_key(license));
    return data;
}
struct Entry
{
    PublisherInfo info;
    Buffer data;
};
std::vector<Entry> trusted()
{
    std::vector<Entry> entries;
    auto add = [&](const fs::path &path, bool deployed) {
        try
        {
            auto data = checked_publisher(path);
            auto fingerprint = hex_name(sha(data));
            if (!deployed && path.stem() != fingerprint)
                return;
            if (std::ranges::any_of(entries, [&](const auto &entry) {
                    return entry.info.fingerprint == fingerprint;
                }))
                return;
            entries.push_back({{fingerprint, deployed}, std::move(data)});
        }
        catch (const Invalid &)
        {
        }
        catch (const Denied &)
        {
        }
    };
    add(deployed_path(), true);
    auto folder = user_root() / L"Publishers";
    if (fs::exists(folder))
        for (const auto &entry : fs::directory_iterator(folder))
            if (entry.path().extension() == L".gspub" && !entry.is_symlink() &&
                entry.is_regular_file())
                add(entry.path(), false);
    return entries;
}
Buffer publisher(Bytes id, bool license)
{
    for (auto &entry : trusted())
        if (equal(Bytes(sha(Bytes(entry.data).subspan(license ? 91 : 0, 91))).first(16), id))
            return std::move(entry.data);
    throw Denied{};
}
struct Device
{
    NCRYPT_PROV_HANDLE provider{};
    NCRYPT_KEY_HANDLE key{};
    ~Device()
    {
        if (key)
            NCryptFreeObject(key);
        if (provider)
            NCryptFreeObject(provider);
    }
    bool open(bool software, bool create)
    {
        if (NCryptOpenStorageProvider(
                &provider, software ? MS_KEY_STORAGE_PROVIDER : MS_PLATFORM_CRYPTO_PROVIDER, 0) !=
            0)
            return false;
        constexpr auto name = L"Native3DGS.ModelDevice.v1";
        if (NCryptOpenKey(provider, &key, name, 0, NCRYPT_SILENT_FLAG) == 0)
            return true;
        if (!create ||
            NCryptCreatePersistedKey(provider, &key, NCRYPT_RSA_ALGORITHM, name, 0, 0) != 0)
            return false;
        DWORD bits = 2048;
        return NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits),
                                 sizeof(bits), 0) == 0 &&
               NCryptFinalizeKey(key, NCRYPT_SILENT_FLAG) == 0;
    }
    Buffer spki()
    {
        // DER SubjectPublicKeyInfo for a positive 2048-bit modulus and exponent 65537.
        uint8_t blob[sizeof(BCRYPT_RSAKEY_BLOB) + 3 + 256];
        DWORD n{};
        allow(NCryptExportKey(key, 0, BCRYPT_RSAPUBLIC_BLOB, nullptr, blob, sizeof(blob), &n, 0) ==
                  0 &&
              n == sizeof(blob));
        auto modulus = blob + sizeof(BCRYPT_RSAKEY_BLOB) + 3;
        allow(modulus[0] >= 128 && modulus[-3] == 1 && modulus[-2] == 0 && modulus[-1] == 1);
        Buffer der{0x30, 0x82, 1,    0x22, 0x30, 0x0d, 6, 9,    0x2a, 0x86, 0x48,
                   0x86, 0xf7, 0x0d, 1,    1,    1,    5, 0,    3,    0x82, 1,
                   0x0f, 0,    0x30, 0x82, 1,    0x0a, 2, 0x82, 1,    1,    0};
        der.insert(der.end(), modulus, modulus + 256);
        der.insert(der.end(), {2, 3, 1, 0, 1});
        return der;
    }
};
void unlock(Bytes license, Bytes trust, Secret &secret)
{
    allow(equal(license.first(8), text("GSLIC001")));
    verify(trust.last(91), license.subspan(8, 16), "GS-LICENSE-v1", license.first(360),
           license.last(64));
    for (bool software : {true, false})
    {
        Device device;
        if (!device.open(software, false) || !equal(sha(device.spki()), license.subspan(72, 32)))
            continue;
        BCRYPT_OAEP_PADDING_INFO padding{BCRYPT_SHA256_ALGORITHM, nullptr, 0};
        DWORD count{};
        Buffer result(256);
        Wipe wipe{result};
        allow(NCryptDecrypt(device.key, ptr(license.subspan(104, 256)), 256, &padding,
                            result.data(), 256, &count,
                            NCRYPT_PAD_OAEP_FLAG | NCRYPT_SILENT_FLAG) == 0 &&
              count == 32);
        memcpy(secret.data.data(), result.data(), 32);
        return;
    }
    throw Denied{};
}
} // namespace
detail::UniqueHandle pin_helper(const std::wstring &path, Bytes expected)
{
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER size{};
    allow(file.valid() && GetFileSizeEx(file.get(), &size) && size.QuadPart > 0 &&
          size.QuadPart <= 64 * 1024 * 1024);
    UniqueHandle map(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr));
    allow(map.valid());
    detail::UniqueView view(MapViewOfFile(map.get(), FILE_MAP_READ, 0, 0, 0));
    allow(view.get() && equal(expected, sha({static_cast<const uint8_t *>(view.get()),
                                             static_cast<size_t>(size.QuadPart)})));
    return file;
}
Reader::Reader(HANDLE input, Secret &secret, bool helper, const fs::path &source) : file(input)
{
    LARGE_INTEGER size{};
    require(GetFileSizeEx(file, &size) && SetFilePointerEx(file, {}, nullptr, FILE_BEGIN));
    read_exact(file, header);
    uint32_t n{}, chunk{};
    memcpy(&length, header.data() + 16, 8);
    memcpy(&n, header.data() + 24, 4);
    memcpy(&chunk, header.data() + 12, 4);
    require(equal(Bytes(header).first(8), text("GSENC001")) && header[8] == 1 && !header[9] &&
            (header[10] == 1 || header[10] == 2) && header[11] == 1 && chunk == block && length &&
            length <= (64ull << 30) && n == 1 + (length - 1) / block &&
            static_cast<uint64_t>(size.QuadPart) == 144 + length + 48ull * n &&
            equal(Bytes(header).last(12), std::array<uint8_t, 12>{}));
    ply = header[10] == 1;
    hashes.resize(32ull * n);
    read_exact(file, hashes);
    std::array<uint8_t, 64> signature{};
    read_exact(file, signature);
    Buffer body(header.begin(), header.end());
    body.insert(body.end(), hashes.begin(), hashes.end());
    auto trust = publisher(Bytes(header).subspan(44, 16), false);
    auto d = verify(Bytes(trust).first(91), Bytes(header).subspan(44, 16), "GS-MODEL-v1", body,
                    signature);
    if (helper)
        require(equal(Bytes(secret.data).last(32), d));
    else
    {
        auto try_license = [&](const fs::path &path) {
            try
            {
                auto license = load(path, 424);
                allow(equal(Bytes(license).subspan(40, 32), d));
                unlock(license, trust, secret);
                return true;
            }
            catch (const Invalid &)
            {
                return false;
            }
            catch (const Denied &)
            {
                return false;
            }
        };
        auto sibling = [&](const fs::path &path) {
            auto attrs = GetFileAttributesW(path.c_str());
            return attrs != INVALID_FILE_ATTRIBUTES &&
                   !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                   try_license(path);
        };
        auto full = source, stem = source;
        full += L".gslic";
        stem.replace_extension(L".gslic");
        allow((!source.empty() && (sibling(full) || sibling(stem))) ||
              try_license(license_path(d)));
        memcpy(secret.data.data() + 32, d.data(), 32);
    }
    Algorithm aes(BCRYPT_AES_ALGORITHM);
    require(
        BCryptSetProperty(aes.handle, BCRYPT_CHAINING_MODE,
                          reinterpret_cast<PUCHAR>(const_cast<wchar_t *>(BCRYPT_CHAIN_MODE_GCM)),
                          sizeof(BCRYPT_CHAIN_MODE_GCM), 0) == 0);
    require(BCryptGenerateSymmetricKey(aes.handle, &key, nullptr, 0, secret.data.data(), 32, 0) ==
            0);
}
Reader::~Reader()
{
    if (key)
        BCryptDestroyKey(key);
    if (!plain.empty())
        SecureZeroMemory(plain.data(), plain.size());
}
void Reader::advance()
{
    require(next < hashes.size() / 32);
    auto size = static_cast<ULONG>((std::min)(uint64_t(block), length - uint64_t(next) * block));
    cipher.resize(size + 16);
    read_exact(file, cipher);
    require(equal(sha(cipher), Bytes(hashes).subspan(next * 32, 32)));
    uint8_t nonce[12];
    memcpy(nonce, header.data() + 60, 8);
    memcpy(nonce + 8, &next, 4);
    uint8_t aad[99];
    memcpy(aad, "GS-BLOCK-v1", 11);
    memcpy(aad + 11, header.data(), 80);
    memcpy(aad + 91, &next, 4);
    memcpy(aad + 95, &size, 4);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = nonce;
    info.cbNonce = 12;
    info.pbAuthData = aad;
    info.cbAuthData = sizeof(aad);
    info.pbTag = cipher.data() + size;
    info.cbTag = 16;
    if (plain.size() > size)
        SecureZeroMemory(plain.data() + size, plain.size() - size);
    plain.resize(size);
    ULONG written{};
    require(BCryptDecrypt(key, cipher.data(), size, &info, nullptr, 0, plain.data(), size, &written,
                          0) == 0 &&
            written == size);
    ++next;
}
Bytes Reader::prefix()
{
    require(!next);
    advance();
    return Bytes(plain).first((std::min)(plain.size(), size_t{1} << 20));
}
void Reader::read(uint64_t offset, std::span<uint8_t> output)
{
    require(offset <= length && output.size() <= length - offset);
    while (!output.empty())
    {
        while (next <= offset / block)
            advance();
        require(next == offset / block + 1);
        auto part = Bytes(plain).subspan(offset % block);
        auto take = (std::min)(part.size(), output.size());
        memcpy(output.data(), part.data(), take);
        output = output.subspan(take);
        offset += take;
    }
}
void Reader::finish()
{
    while (next < hashes.size() / 32)
        advance();
}
} // namespace gs::io::protected_io
namespace gs::io
{
using namespace protected_io;
std::wstring publisher_fingerprint(const std::filesystem::path &source) noexcept
{
    try
    {
        return hex_name(sha(checked_publisher(source)));
    }
    catch (...)
    {
        return {};
    }
}
std::vector<PublisherInfo> list_publishers()
{
    std::vector<PublisherInfo> result;
    for (auto &entry : trusted())
        result.push_back(std::move(entry.info));
    return result;
}
bool import_publisher(const std::filesystem::path &source, const std::wstring &confirmed) noexcept
{
    try
    {
        auto data = checked_publisher(source);
        allow(hex_name(sha(data)) == confirmed);
        for (const auto &entry : trusted())
            allow(!equal(Bytes(data).first(91), Bytes(entry.data).first(91)) &&
                  !equal(Bytes(data).last(91), Bytes(entry.data).last(91)));
        auto folder = user_root() / L"Publishers";
        std::filesystem::create_directories(folder);
        save(folder / (confirmed + L".gspub"), data);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
bool remove_publisher(const std::wstring &fingerprint) noexcept
{
    try
    {
        for (const auto &item : list_publishers())
            if (!item.deployed && item.fingerprint == fingerprint)
                return std::filesystem::remove(user_root() / L"Publishers" /
                                               (fingerprint + L".gspub"));
    }
    catch (...)
    {
    }
    return false;
}
bool export_device_request(const std::filesystem::path &path, bool software) noexcept
{
    try
    {
        Device device;
        allow(device.open(software, true));
        auto der = device.spki();
        Buffer bytes(24);
        memcpy(bytes.data(), "GSREQ001", 8);
        require(BCryptGenRandom(nullptr, bytes.data() + 8, 16, BCRYPT_USE_SYSTEM_PREFERRED_RNG) ==
                0);
        bytes.insert(bytes.end(), der.begin(), der.end());
        save(path, bytes);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
bool import_license(const std::filesystem::path &path) noexcept
{
    try
    {
        auto bytes = load(path, 424);
        Secret secret;
        unlock(bytes, publisher(Bytes(bytes).subspan(8, 16), true), secret);
        auto target = license_path(Bytes(bytes).subspan(40, 32));
        std::filesystem::create_directories(target.parent_path());
        auto temp = target;
        temp += L".tmp-" + std::to_wstring(GetCurrentProcessId());
        save(temp, bytes);
        if (!MoveFileExW(temp.c_str(), target.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            DeleteFileW(temp.c_str());
            return false;
        }
        return true;
    }
    catch (...)
    {
        return false;
    }
}
} // namespace gs::io
