#include "online.h"
#include "paths.h"
#include "server.h"
#include "skin_convert.h"

#include <winhttp.h>

#include <fstream>

namespace ime::online
{
namespace
{
using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

bool fetch(HINTERNET session, const std::wstring& url, const std::filesystem::path& file, DWORD limit,
           const std::stop_token& stop, bool redirect, HWND window)
{
    const auto slash = url.find(L'/', 8);
    const auto host = url.substr(8, slash - 8);
    Internet connection(WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0), WinHttpCloseHandle);
    if (!connection || stop.stop_requested())
    {
        return false;
    }
    Internet request(WinHttpOpenRequest(connection.get(), L"GET", url.c_str() + slash, nullptr, nullptr, nullptr,
                                        WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE),
                     WinHttpCloseHandle);
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    DWORD status{}, size = sizeof(status);
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
        !WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.get(), nullptr) || stop.stop_requested() ||
        !WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status,
                             &size, nullptr))
    {
        return false;
    }
    if (status == 302 && redirect)
    {
        wchar_t location[2048]{};
        size = sizeof(location);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, location, &size, nullptr))
        {
            return false;
        }
        const auto next = qqRedirect(location);
        return !next.empty() && fetch(session, next, file, limit, stop, false, window);
    }
    DWORD expected{};
    size = sizeof(expected);
    const bool known = WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                                           nullptr, &expected, &size, nullptr) != FALSE;
    if (status != 200 || (known && (expected == 0 || expected > limit)))
    {
        return false;
    }
    std::ofstream output(file, std::ios::binary);
    DWORD total{};
    int percent = -1;
    std::array<char, 32768> buffer;
    while (output && !stop.stop_requested())
    {
        DWORD count{};
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count) ||
            count > (known ? expected : limit) - total)
        {
            return false;
        }
        if (!count)
        {
            output.close();
            return output && total && (!known || total == expected);
        }
        total += count;
        output.write(buffer.data(), count);
        const int next = downloadPercent(total, known ? expected : 0);
        if (output && next > percent)
        {
            percent = next;
            PostMessageW(window, progress, percent, 0);
        }
    }
    return false;
}

} // namespace

DownloadResult applyDictionary(const std::filesystem::path& file, const std::filesystem::path& local, Scheme scheme)
try
{
    const auto merged = local / L"dictionaries" / baseDictionaries[static_cast<size_t>(scheme)][0].file;
    const auto source = selectedSource(scheme, merged);
    const auto base = baseDictionaryPath(scheme, source, modulePath().parent_path() / L"data");
    switch (importCellDictionary(base, merged, scheme, file, source))
    {
    case CellDictionaryResult::Saved:
        return {L"词库已应用，可在设置中管理。", true};
    case CellDictionaryResult::Duplicate:
        return {L"已导入同名词库，请先在设置中移除。"};
    case CellDictionaryResult::InvalidSource:
        return {L"无法导入词库，请检查文件格式和内容。"};
    default:
        return {L"无法保存词库，请检查基础码表或稍后重试。"};
    }
}
catch (...)
{
    return {L"无法保存词库，请检查磁盘空间和目录权限。"};
}

namespace
{
DownloadResult run(const std::stop_token& stop, HWND window, const Package& item, Scheme scheme, bool dict)
{
    const auto local = userDirectory();
    GUID guid{};
    wchar_t id[39]{};
    if (local.empty() || FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, id, ARRAYSIZE(id)))
    {
        return {L"无法创建下载目录。"};
    }
    const auto folder = local / L"Downloads" / id;
    const auto file = folder / item.name;
    if (!std::filesystem::create_directories(folder))
    {
        return {L"无法创建下载目录。"};
    }
    struct Cleanup
    {
        const std::filesystem::path& file;
        const std::filesystem::path& folder;
        ~Cleanup()
        {
            DeleteFileW(file.c_str());
            RemoveDirectoryW(folder.c_str());
        }
    } cleanup{file, folder};
    Internet session(WinHttpOpen(L"MinusIME", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0),
                     WinHttpCloseHandle);
    if (!session || !WinHttpSetTimeouts(session.get(), 10000, 10000, 15000, 15000) ||
        !fetch(session.get(), item.url, file, (dict ? 64u : 32u) * 1024 * 1024, stop, item.name.ends_with(L".qcel"),
               window))
    {
        return {L"下载失败，请检查网络或文件大小。"};
    }
    // Complete the cancel handshake on the UI thread before changing the user's files.
    if (!SendMessageW(window, applying, 0, 0))
    {
        return {L"已取消下载。"};
    }
    if (dict)
    {
        return applyDictionary(file, local, scheme);
    }
    const auto root = local / L"skins";
    if (!skin::importFile(file, root))
    {
        return {L"无法导入皮肤，请检查文件格式和内容。"};
    }
    if (!skin::missingFonts(skin::activeFolder(root)).empty())
    {
        return {L"皮肤已应用，缺少字体。请右键单击状态栏，选择「补全皮肤字体」。", true};
    }
    return {L"皮肤已应用，切回输入窗口即可查看。", true};
}
} // namespace

DownloadResult download(const std::stop_token& stop, HWND window, const Package& item, Scheme scheme, bool dict)
{
    DownloadResult result{L"下载或应用失败，请检查磁盘空间和目录权限。"};
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
    {
        try
        {
            result = run(stop, window, item, scheme, dict);
        }
        catch (...)
        {
        }
        CoUninitialize();
    }
    return stop.stop_requested() ? DownloadResult{L"已取消下载。"} : result;
}
} // namespace ime::online
