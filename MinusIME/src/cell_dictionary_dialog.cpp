#include "settings.h"
#include "cell_dictionary.h"
#include "settings_ids.h"

#include <commctrl.h>
#include <shobjidl.h>

namespace ime
{
namespace
{

void reloadList(HWND dialog, CellDictionaryPage& state)
{
    const auto names = listCellDictionaries(state.merged);
    state.names.clear();
    const auto list = GetDlgItem(dialog, IDC_CELL_DICTIONARIES);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    if (names)
    {
        state.names = *names;
        for (const auto& name : state.names)
        {
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        }
    }
    else
    {
        MessageBoxW(dialog, L"无法读取词库导入记录。", L"词库管理", MB_OK | MB_ICONERROR);
    }
    EnableWindow(GetDlgItem(dialog, IDC_CELL_IMPORT), names.has_value());
    EnableWindow(GetDlgItem(dialog, IDC_CELL_REMOVE), FALSE);
}

std::filesystem::path chooseSource(HWND dialog)
{
    Microsoft::WRL::ComPtr<IFileOpenDialog> picker;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker))))
    {
        MessageBoxW(dialog, L"无法打开文件选择窗口。", L"词库管理", MB_OK | MB_ICONERROR);
        return {};
    }
    constexpr COMDLG_FILTERSPEC formats[]{
        {L"细胞词库", L"*.scel;*.qcel;*.bdict;*.qpyd"},
        {L"搜狗 SCEL", L"*.scel"},
        {L"QQ QCEL", L"*.qcel"},
        {L"QQ QPYD", L"*.qpyd"},
        {L"百度 BDICT", L"*.bdict"},
    };
    picker->SetFileTypes(ARRAYSIZE(formats), formats);
    picker->SetOptions(FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
    picker->SetTitle(L"选择要导入的细胞词库");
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

} // namespace

INT_PTR CALLBACK manageDictionaries(HWND dialog, UINT message, WPARAM command, LPARAM param) noexcept
try
{
    if (message == WM_INITDIALOG)
    {
        const auto data = reinterpret_cast<PROPSHEETPAGEW*>(param)->lParam;
        SetWindowLongPtrW(dialog, DWLP_USER, data);
        auto& state = *reinterpret_cast<CellDictionaryPage*>(data);
        reloadList(dialog, state);
        return TRUE;
    }
    if (message != WM_COMMAND)
    {
        return FALSE;
    }
    auto& state = *reinterpret_cast<CellDictionaryPage*>(GetWindowLongPtrW(dialog, DWLP_USER));
    const auto selected = SendDlgItemMessageW(dialog, IDC_CELL_DICTIONARIES, LB_GETCURSEL, 0, 0);
    const bool hasSelection = static_cast<size_t>(selected) < state.names.size();
    CellDictionaryResult result;
    switch (LOWORD(command))
    {
    case IDC_CELL_DICTIONARIES:
        EnableWindow(GetDlgItem(dialog, IDC_CELL_REMOVE), hasSelection);
        return TRUE;
    case IDC_CELL_IMPORT:
        if (const auto path = chooseSource(dialog); !path.empty())
        {
            result = importCellDictionary(state.base, state.merged, state.scheme, path, state.selection);
            break;
        }
        return TRUE;
    case IDC_CELL_REMOVE:
        if (hasSelection)
        {
            result =
                removeCellDictionary(state.base, state.merged, state.scheme, state.names[selected], state.selection);
            break;
        }
        return TRUE;
    default:
        return FALSE;
    }
    if (result != CellDictionaryResult::Saved)
    {
        const wchar_t* error = L"无法保存词库。请关闭其他正在更新词库的窗口后重试。";
        if (result == CellDictionaryResult::InvalidSource)
        {
            error = L"无法导入该文件。请检查细胞词库格式和内容。";
        }
        else if (result == CellDictionaryResult::Duplicate)
        {
            error = L"已导入同名词库。请先移除原词库。";
        }
        MessageBoxW(dialog, error, L"词库管理", MB_OK | MB_ICONERROR);
    }
    else
    {
        state.changed = true;
    }
    reloadList(dialog, state);
    return TRUE;
}
catch (...)
{
    EnableWindow(GetDlgItem(dialog, IDC_CELL_REMOVE), FALSE);
    MessageBoxW(dialog, L"无法更新词库列表。", L"词库管理", MB_OK | MB_ICONERROR);
    return TRUE;
}

} // namespace ime
