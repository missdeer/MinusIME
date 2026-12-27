#pragma once

#include "cell_dictionary.h"
#include "engine.h"

#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <memory>

namespace ime
{
inline std::filesystem::path userDirectory()
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)))
    {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> local(raw, CoTaskMemFree);
    return std::filesystem::path(local.get()) / L"MinusIME";
}

inline BaseDictionarySource selectedSource(Scheme scheme, const std::filesystem::path& merged)
{
    const auto source = merged.empty() ? BaseDictionarySource::Rime
                                       : selectedBaseDictionary(merged).value_or(BaseDictionarySource::Rime);
    return baseDictionaries[static_cast<size_t>(scheme)][static_cast<size_t>(source)].file ? source
                                                                                           : BaseDictionarySource::Rime;
}

inline std::filesystem::path dictionaryPath(const std::filesystem::path& data, const wchar_t* name)
{
    if (!name)
    {
        return {};
    }
    if (data.parent_path().filename() == L"x86")
    {
        // Both DLLs in the dual-architecture package map the native package's files.
        const auto shared = data.parent_path().parent_path() / L"x64" / L"data" / name;
        std::error_code error;
        if (std::filesystem::is_regular_file(shared, error))
        {
            return shared;
        }
    }
    return data / name;
}

inline std::filesystem::path baseDictionaryPath(Scheme scheme, BaseDictionarySource source,
                                                const std::filesystem::path& data)
{
    return dictionaryPath(data, baseDictionaries[static_cast<size_t>(scheme)][static_cast<size_t>(source)].file);
}

#ifdef _WIN64
inline constexpr wchar_t browserExecutable[] = L"MinusOnline-x64.exe";
#else
inline constexpr wchar_t browserExecutable[] = L"MinusOnline-x86.exe";
#endif
} // namespace ime
