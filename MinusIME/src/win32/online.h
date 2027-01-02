#pragma once

#include "engine.h"
#include "online_links.h"

#include <windows.h>
#include <algorithm>
#include <stop_token>

namespace ime::online
{
inline constexpr UINT applying = WM_APP + 1;
inline constexpr UINT finished = WM_APP + 2;
inline constexpr UINT progress = WM_APP + 4;

constexpr int downloadPercent(DWORD total, DWORD expected)
{
    return expected ? static_cast<int>(100ULL * total / expected) : -1;
}

struct DownloadResult
{
    const wchar_t* message{};
    bool success{};
};
DownloadResult applyDictionary(const std::filesystem::path& file, const std::filesystem::path& local, Scheme scheme);
DownloadResult download(const std::stop_token& stop, HWND window, const Package& item, Scheme scheme, bool dict);
} // namespace ime::online
