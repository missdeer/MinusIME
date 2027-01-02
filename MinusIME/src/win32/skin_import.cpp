#include "skin.h"
#include "import_dialog.h"
#include "skin_convert.h"

namespace ime
{
void resetSkin(HWND window, const std::filesystem::path& root)
{
    if (!root.empty() && !DeleteFileW((root / L"active.txt").c_str()))
    {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        {
            MessageBoxW(GetAncestor(window, GA_ROOTOWNER), L"无法恢复默认皮肤。", L"减减输入法", MB_OK | MB_ICONERROR);
        }
    }
}

bool selectSkin(HWND window, const std::filesystem::path& root)
{
    if (root.empty())
    {
        return false;
    }
    const HWND owner = GetAncestor(window, GA_ROOTOWNER);
    constexpr COMDLG_FILTERSPEC formats[]{
        {L"输入法皮肤", L"*.ssf;*.qpys;*.bps;*.skn"},
        {L"搜狗 SSF", L"*.ssf"},
        {L"QQ QPYS", L"*.qpys"},
        {L"百度 BPS", L"*.bps"},
        {L"小鸭五笔", L"*.skn"},
    };
    const auto file = chooseImportFile(owner, L"选择输入法皮肤", formats);
    if (file.empty())
    {
        return false;
    }
    if (!skin::importFile(file, root))
    {
        MessageBoxW(owner, L"无法导入皮肤。请检查文件格式和内容。", L"减减输入法皮肤", MB_OK | MB_ICONERROR);
        return false;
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
    return true;
}

} // namespace ime
