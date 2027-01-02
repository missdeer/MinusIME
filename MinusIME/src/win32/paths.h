#pragma once

#include "dictionary_paths.h"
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

#ifdef _WIN64
inline constexpr wchar_t browserExecutable[] = L"MinusOnline-x64.exe";
#else
inline constexpr wchar_t browserExecutable[] = L"MinusOnline-x86.exe";
#endif
} // namespace ime
