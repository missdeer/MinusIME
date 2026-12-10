#include "skin.h"
#include "server.h"
#include "skin_convert.h"

#include <shobjidl.h>

using Microsoft::WRL::ComPtr;

namespace ime
{
void selectSkin(HWND window, const std::filesystem::path& root)
{
    if (root.empty())
    {
        return;
    }
    const HWND owner = GetAncestor(window, GA_ROOTOWNER);
    const HMENU menu = CreatePopupMenu();
    if (!menu)
    {
        return;
    }
    AppendMenuW(menu, MF_STRING, 1, L"选择皮肤文件…");
    AppendMenuW(menu, MF_STRING, 2, L"恢复默认皮肤");
    RECT area{};
    GetWindowRect(window, &area);
    const auto action = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_BOTTOMALIGN,
                                         area.right, area.top, window, nullptr);
    DestroyMenu(menu);
    if (action == 2)
    {
        if (!DeleteFileW((root / L"active.txt").c_str()))
        {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
            {
                MessageBoxW(owner, L"无法恢复默认皮肤。", L"减减输入法", MB_OK | MB_ICONERROR);
            }
        }
        return;
    }
    if (action != 1)
    {
        return;
    }
    ComPtr<IFileOpenDialog> picker;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))))
    {
        return;
    }
    constexpr COMDLG_FILTERSPEC formats[]{
        {L"输入法皮肤", L"*.ssf;*.qpys;*.bps"},
        {L"搜狗 SSF", L"*.ssf"},
        {L"QQ QPYS", L"*.qpys"},
        {L"百度 BPS", L"*.bps"},
    };
    picker->SetFileTypes(ARRAYSIZE(formats), formats);
    picker->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    picker->SetTitle(L"选择输入法皮肤");
    if (FAILED(picker->Show(owner)))
    {
        return;
    }
    ComPtr<IShellItem> item;
    if (FAILED(picker->GetResult(&item)))
    {
        return;
    }
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
    {
        return;
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> file(raw, CoTaskMemFree);
    if (!skin::importFile(file.get(), root))
    {
        MessageBoxW(owner, L"无法导入皮肤。请检查文件格式和内容。", L"减减输入法皮肤", MB_OK | MB_ICONERROR);
    }
}

} // namespace ime
