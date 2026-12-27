#include "skin.h"
#include "server.h"
#include "skin_convert.h"

#include <shobjidl.h>

using Microsoft::WRL::ComPtr;

namespace ime
{
void selectSkin(HWND window, const std::filesystem::path& root, StatusButton action)
{
    if (root.empty())
    {
        return;
    }
    const HWND owner = GetAncestor(window, GA_ROOTOWNER);
    if (action == StatusButton::ResetSkin)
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
        return;
    }
    const auto missing = skin::missingFonts(skin::activeFolder(root));
    if (!missing.empty())
    {
        std::wstring message = L"皮肤已应用，以下字体暂用替代字体显示。\n";
        for (const auto& family : missing)
        {
            message += L"\n" + family;
        }
        message += L"\n\n右键单击状态栏，选择「补全皮肤字体」查看获取方式。";
        MessageBoxW(owner, message.c_str(), L"减减输入法皮肤", MB_OK | MB_ICONINFORMATION);
    }
}

} // namespace ime
