#pragma once

#include "engine.h"

#include <windows.h>
#include <msctf.h>
#include <wrl/client.h>

#include <atomic>

namespace ime
{

struct Profile
{
    Scheme scheme;
    CLSID clsid;
    GUID id;
    const wchar_t* chinese;
    const wchar_t* english;
};

inline constexpr Profile profiles[]{{Scheme::Pinyin,
                                     {0x6abf480c, 0x89ef, 0x43b8, {0xa4, 0x90, 0xa3, 0xe2, 0x63, 0x8e, 0x0d, 0x12}},
                                     {0x1518f44c, 0x4644, 0x48df, {0x92, 0xee, 0x65, 0xbc, 0xcb, 0x28, 0xbe, 0x41}},
                                     L"拼音减减",
                                     L"Pinyin--"},
                                    {Scheme::Wubi,
                                     {0x1ab9173a, 0xa417, 0x4070, {0x99, 0x99, 0x77, 0x5f, 0xeb, 0xaa, 0xd2, 0xc8}},
                                     {0xf37e8adc, 0xfca6, 0x463d, {0x8d, 0x15, 0x27, 0xce, 0x2c, 0x99, 0x17, 0x06}},
                                     L"五笔减减",
                                     L"Wubi--"}};

inline constexpr LANGID chineseSimplified = 0x0804;
inline HINSTANCE module{};
inline std::atomic_long moduleReferences{};

struct ModuleReference
{
    ModuleReference()
    {
        ++moduleReferences;
    }
    ModuleReference(const ModuleReference&) = delete;
    ModuleReference& operator=(const ModuleReference&) = delete;
    ModuleReference(ModuleReference&&) = delete;
    ModuleReference& operator=(ModuleReference&&) = delete;
    ~ModuleReference()
    {
        --moduleReferences;
    }
};

inline std::filesystem::path modulePath()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size())
    {
        return {};
    }
    path.resize(length);
    return path;
}
HRESULT createService(const Profile& profile, REFIID iid, void** result);

} // namespace ime
