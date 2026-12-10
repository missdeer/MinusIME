#include "skin_convert.h"

#include <bcrypt.h>
#include <objbase.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string_view>

#include "miniz.h"

using Microsoft::WRL::ComPtr;

namespace ime::skin
{
namespace
{

constexpr size_t maxBytes = 32 * 1024 * 1024;
constexpr size_t maxEntries = 1024;
using View = std::span<const BYTE>;

void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("invalid skin archive");
    }
}

View slice(View data, size_t offset, size_t count)
{
    require(offset <= data.size() && count <= data.size() - offset);
    return data.subspan(offset, count);
}

uint32_t little32(View bytes, size_t offset)
{
    const auto value = slice(bytes, offset, 4);
    return uint32_t(value[0]) | uint32_t(value[1]) << 8 | uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

bool magic(View bytes, std::string_view signature)
{
    return bytes.size() >= signature.size() && std::memcmp(bytes.data(), signature.data(), signature.size()) == 0;
}

std::wstring decode(View bytes, UINT encoding)
{
    if (bytes.empty())
    {
        return {};
    }
    const auto length = static_cast<int>(bytes.size());
    const int size = MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(bytes.data()),
                                         length, nullptr, 0);
    if (!size)
    {
        return {};
    }
    std::wstring result(size, L'\0');
    MultiByteToWideChar(encoding, MB_ERR_INVALID_CHARS, reinterpret_cast<const char*>(bytes.data()), length,
                        result.data(), size);
    return result;
}

std::wstring utf16(View bytes, bool bigEndian = false)
{
    std::wstring text(bytes.size() / 2, L'\0');
    for (size_t i = 0; i < text.size(); ++i)
    {
        const auto low = bytes[2 * i + bigEndian];
        const auto high = bytes[2 * i + !bigEndian];
        text[i] = static_cast<wchar_t>(low | (high << 8));
    }
    return text;
}

void add(Entries& entries, std::wstring name, Bytes bytes)
{
    require(entries.size() < maxEntries && !name.empty() && name.find_first_of(L":\r\n") == name.npos &&
            name.find(L'\0') == name.npos);
    std::ranges::replace(name, L'\\', L'/');
    require(name.front() != L'/');
    for (size_t start = 0; start < name.size();)
    {
        const auto end = name.find(L'/', start);
        const auto part = std::wstring_view(name).substr(start, end - start);
        require(!part.empty() && part != L"." && part != L"..");
        if (end == name.npos)
        {
            break;
        }
        start = end + 1;
    }
    require(entries.emplace(lower(std::move(name)), std::move(bytes)).second);
}

Bytes inflate(View compressed, size_t size)
{
    require(size && size <= maxBytes);
    Bytes plain(size);
    mz_ulong actual = static_cast<mz_ulong>(size);
    require(mz_uncompress(plain.data(), &actual, compressed.data(), static_cast<mz_ulong>(compressed.size())) ==
                MZ_OK &&
            actual == size);
    return plain;
}

Entries unzip(View data)
{
    struct Archive
    {
        mz_zip_archive zip{};
        ~Archive()
        {
            if (zip.m_pState)
            {
                mz_zip_reader_end(&zip);
            }
        }
    } archive;
    auto& zip = archive.zip;
    require(mz_zip_reader_init_mem(&zip, data.data(), data.size(), 0) != 0);
    const auto count = mz_zip_reader_get_num_files(&zip);
    require(count <= maxEntries);
    Entries entries;
    size_t total = 0;
    for (mz_uint index = 0; index < count; ++index)
    {
        mz_zip_archive_file_stat info{};
        require(mz_zip_reader_file_stat(&zip, index, &info) != 0);
        if (info.m_is_directory)
        {
            continue;
        }
        require(info.m_uncomp_size <= maxBytes - total && !info.m_is_encrypted);
        total += static_cast<size_t>(info.m_uncomp_size);
        const auto length = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
        require(length > 1 && length <= 1024);
        Bytes filename(length);
        require(mz_zip_reader_get_filename(&zip, index, reinterpret_cast<char*>(filename.data()), length) == length);
        filename.pop_back();
        auto name = decode(filename, CP_UTF8);
        if (name.empty())
        {
            name = decode(filename, 437);
        }
        Bytes content(static_cast<size_t>(info.m_uncomp_size));
        BYTE empty{};
        require(mz_zip_reader_extract_to_mem(&zip, index, content.empty() ? &empty : content.data(), content.size(),
                                             0) != 0);
        add(entries, std::move(name), std::move(content));
    }
    return entries;
}

Entries encryptedSsf(View data)
{
    require(data.size() >= 24 && little32(data, 4) == 3 && (data.size() - 8) % 16 == 0);
    struct Cipher
    {
        BCRYPT_ALG_HANDLE provider{};
        BCRYPT_KEY_HANDLE key{};
        ~Cipher()
        {
            if (key)
            {
                BCryptDestroyKey(key);
            }
            if (provider)
            {
                BCryptCloseAlgorithmProvider(provider, 0);
            }
        }
    } cipher;
    require(BCryptOpenAlgorithmProvider(&cipher.provider, BCRYPT_AES_ALGORITHM, nullptr, 0) >= 0);
    wchar_t mode[] = BCRYPT_CHAIN_MODE_CBC;
    require(BCryptSetProperty(cipher.provider, BCRYPT_CHAINING_MODE, reinterpret_cast<BYTE*>(mode), sizeof(mode), 0) >=
            0);
    std::array<BYTE, 32> key{0x52, 0x36, 0x46, 0x1a, 0xd3, 0x85, 0x03, 0x66, 0x90, 0x45, 0x16,
                             0x28, 0x79, 0x03, 0x36, 0x23, 0xdd, 0xbe, 0x6f, 0x03, 0xff, 0x04,
                             0xe3, 0xca, 0xd5, 0x7f, 0xfc, 0xa3, 0x50, 0xe4, 0x9e, 0xd9};
    std::array<BYTE, 16> iv{0xe0, 0x7a, 0xad, 0x35, 0xe0, 0x90, 0xaa, 0x03,
                            0x8a, 0x51, 0xfd, 0x05, 0xdf, 0x8c, 0x5d, 0x0f};
    require(BCryptGenerateSymmetricKey(cipher.provider, &cipher.key, nullptr, 0, key.data(),
                                       static_cast<ULONG>(key.size()), 0) >= 0);
    Bytes plain(data.size() - 8);
    const auto length = static_cast<ULONG>(plain.size());
    ULONG written = 0;
    require(BCryptDecrypt(cipher.key, const_cast<BYTE*>(data.data() + 8), length, nullptr, iv.data(),
                          static_cast<ULONG>(iv.size()), plain.data(), length, &written, BCRYPT_BLOCK_PADDING) >= 0);
    plain.resize(written);
    require(plain.size() > 4);
    const auto blob = inflate(View(plain).subspan(4), little32(plain, 0));
    require(little32(blob, 0) == blob.size());
    const auto offsets = little32(blob, 4);
    require(offsets % 4 == 0 && offsets / 4 <= maxEntries && 8 + offsets <= blob.size());
    size_t cursor = 8 + offsets;
    Entries entries;
    for (size_t index = 8; index < 8 + offsets; index += 4)
    {
        require(cursor == little32(blob, index));
        const auto nameLength = little32(blob, cursor);
        require(nameLength && nameLength % 2 == 0 && nameLength <= 2048);
        auto name = utf16(slice(blob, cursor + 4, nameLength));
        cursor += 4 + nameLength;
        const auto size = little32(blob, cursor);
        const auto content = slice(blob, cursor + 4, size);
        add(entries, std::move(name), Bytes(content.begin(), content.end()));
        cursor += 4 + size;
    }
    require(cursor == blob.size());
    return entries;
}

Entries readQpys(View data)
{
    require(magic(data, "SYPQ") && data.size() > 12);
    const auto compressed = data.subspan(12);
    require(mz_crc32(0, compressed.data(), compressed.size()) == little32(data, 4));
    const auto blob = inflate(compressed, little32(data, 8));
    constexpr size_t headerSize = 0x114;
    require(magic(blob, "FSPQ") && blob.size() >= headerSize + 512 && little32(blob, 4) == 1 &&
            little32(blob, 12) == blob.size() - headerSize);
    const auto cfb = View(blob).subspan(headerSize);

    ComPtr<ILockBytes> buffer;
    require(SUCCEEDED(CreateILockBytesOnHGlobal(nullptr, TRUE, &buffer)));
    ULONG written = 0;
    const auto size = static_cast<ULONG>(cfb.size());
    require(SUCCEEDED(buffer->WriteAt({}, cfb.data(), size, &written)) && written == size);
    ComPtr<IStorage> storage;
    require(SUCCEEDED(
        StgOpenStorageOnILockBytes(buffer.Get(), nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, nullptr, 0, &storage)));
    ComPtr<IEnumSTATSTG> iterator;
    require(SUCCEEDED(storage->EnumElements(0, nullptr, 0, &iterator)));
    Entries entries;
    size_t total = 0;
    STATSTG stat{};
    HRESULT result;
    while ((result = iterator->Next(1, &stat, nullptr)) == S_OK)
    {
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> name(stat.pwcsName, CoTaskMemFree);
        if (stat.type != STGTY_STREAM)
        {
            continue;
        }
        require(name && stat.cbSize.QuadPart <= maxBytes - total);
        ComPtr<IStream> input;
        require(SUCCEEDED(storage->OpenStream(name.get(), nullptr, STGM_READ | STGM_SHARE_EXCLUSIVE, 0, &input)));
        Bytes content(static_cast<size_t>(stat.cbSize.QuadPart));
        total += content.size();
        ULONG read = 0;
        if (!content.empty())
        {
            require(SUCCEEDED(input->Read(content.data(), static_cast<ULONG>(content.size()), &read)) &&
                    read == content.size());
        }
        add(entries, name.get(), std::move(content));
    }
    require(result == S_FALSE);
    return entries;
}

} // namespace

std::wstring lower(std::wstring value)
{
    if (!value.empty())
    {
        CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    }
    return value;
}

std::wstring decodeText(View bytes)
{
    if (magic(bytes, "\xff\xfe"))
    {
        return utf16(bytes.subspan(2));
    }
    if (magic(bytes, "\xfe\xff"))
    {
        return utf16(bytes.subspan(2), true);
    }
    if (magic(bytes, "\xef\xbb\xbf"))
    {
        bytes = bytes.subspan(3);
    }
    auto utf8 = decode(bytes, CP_UTF8);
    return utf8.empty() ? decode(bytes, 54936) : utf8;
}

Entries readArchive(const std::filesystem::path& source)
{
    std::ifstream input(source, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    require(size > 0 && size <= static_cast<std::streamoff>(maxBytes));
    Bytes bytes(static_cast<size_t>(size));
    input.seekg(0);
    require(static_cast<bool>(input.read(reinterpret_cast<char*>(bytes.data()), size)));
    const auto extension = lower(source.extension().native());
    if (extension == L".qpys")
    {
        return readQpys(bytes);
    }
    if (extension == L".ssf" && magic(bytes, "Skin"))
    {
        return encryptedSsf(bytes);
    }
    if (extension == L".ssf" || extension == L".bps")
    {
        return unzip(bytes);
    }
    throw std::runtime_error("unsupported skin archive");
}

} // namespace ime::skin
