#pragma once

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <filesystem>
#include <memory>
#include <span>

namespace ime
{
inline std::filesystem::path chooseImportFile(HWND dialog, const wchar_t* title,
                                              std::span<const COMDLG_FILTERSPEC> formats)
{
    Microsoft::WRL::ComPtr<IFileOpenDialog> picker;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))))
    {
        MessageBoxW(dialog, L"无法打开文件选择窗口。", title, MB_OK | MB_ICONERROR);
        return {};
    }
    picker->SetFileTypes(static_cast<UINT>(formats.size()), formats.data());
    picker->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    picker->SetTitle(title);
    Microsoft::WRL::ComPtr<IShellItem> item;
    PWSTR raw = nullptr;
    if (FAILED(picker->Show(dialog)) || FAILED(picker->GetResult(&item)) ||
        FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
    {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    return path.get();
}

inline std::filesystem::path chooseCellDictionary(HWND dialog)
{
    constexpr COMDLG_FILTERSPEC formats[]{
        {L"细胞词库", L"*.scel;*.qcel;*.bdict;*.qpyd"},
        {L"搜狗 SCEL", L"*.scel"},
        {L"QQ QCEL", L"*.qcel"},
        {L"QQ QPYD", L"*.qpyd"},
        {L"百度 BDICT", L"*.bdict"},
    };
    return chooseImportFile(dialog, L"选择要导入的细胞词库", formats);
}
} // namespace ime
