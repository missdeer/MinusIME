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
void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("invalid skin archive");
    }
}

} // namespace
std::wstring decode(ByteView bytes, UINT encoding)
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

std::wstring lower(std::wstring value)
{
    if (!value.empty())
    {
        CharLowerBuffW(value.data(), static_cast<DWORD>(value.size()));
    }
    return value;
}

Bytes decryptSsf(ByteView data, Bytes key, Bytes iv)
{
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
    require(BCryptGenerateSymmetricKey(cipher.provider, &cipher.key, nullptr, 0, key.data(),
                                       static_cast<ULONG>(key.size()), 0) >= 0);
    Bytes plain(data.size() - 8);
    const auto length = static_cast<ULONG>(plain.size());
    ULONG written = 0;
    require(BCryptDecrypt(cipher.key, const_cast<BYTE*>(data.data() + 8), length, nullptr, iv.data(),
                          static_cast<ULONG>(iv.size()), plain.data(), length, &written, BCRYPT_BLOCK_PADDING) >= 0);
    plain.resize(written);
    return plain;
}
Entries readCompound(ByteView cfb)
{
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

} // namespace ime::skin
