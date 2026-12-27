#include "settings.h"
#include "settings_ids.h"
#include "skin.h"
#include "skin_convert.h"

#include <commctrl.h>
#include <commdlg.h>
#include <algorithm>
#include <format>
#include <fstream>

namespace ime
{
namespace
{
constexpr CharacterSet ranges[]{CharacterSet::Common, CharacterSet::GBK, CharacterSet::GB18030,
                                CharacterSet::Unrestricted};

void statistics(HWND page, const WubiTable& table)
{
    auto index = SendDlgItemMessageW(page, IDC_STATS_RANGE, CB_GETCURSEL, 0, 0);
    if (static_cast<size_t>(index) >= std::size(ranges))
    {
        return;
    }
    auto s = table.stats(ranges[index]);
    auto rate = [](size_t count, size_t codes)
    {
        return count ? 100.0 * (count - codes) / count : 0.0;
    };
    auto label = std::format(
        L"字数 {}　词数 {}\r\n字编码数 {}　词编码数 {}　总编码数 {}\r\n重码率　字 {:.1f}%　词 {:.1f}%　总 {:.1f}%",
        s.characters, s.phrases, s.characterCodes, s.phraseCodes, s.codes, rate(s.characters, s.characterCodes),
        rate(s.phrases, s.phraseCodes), rate(s.characters + s.phrases, s.codes));
    SetDlgItemTextW(page, IDC_STATS, label.c_str());
}

void manage(HWND page, WubiTable& table, int id)
{
    bool saved = false;
    if (id == IDC_DELETE_WORDS || id == IDC_DELETE_SYMBOLS)
    {
        const auto message = id == IDC_DELETE_WORDS ? L"删除当前码表所有导入词条并隐藏原表词组？"
                                                    : L"删除当前码表所有导入符号并隐藏原表符号？";
        if (MessageBoxW(page, (std::wstring(message) + L"\n导入内容无法恢复，请先导出备份。").c_str(), L"第一码表",
                        MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        {
            return;
        }
        saved = table.remove(id == IDC_DELETE_SYMBOLS);
    }
    else if (id == IDC_RESTORE)
    {
        saved = table.restore();
    }
    else
    {
        auto list = WubiList::Words;
        bool importing = id == IDC_IMPORT;
        if (id == IDC_ADVANCED)
        {
            HMENU menu = CreatePopupMenu();
            if (!menu)
            {
                return;
            }
            AppendMenuW(menu, MF_STRING, 1, L"导出三重简码…");
            AppendMenuW(menu, MF_STRING, 2, L"导入三重简码…");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, 3, L"导出常用字表…");
            AppendMenuW(menu, MF_STRING, 4, L"导入常用字表…");
            RECT rect{};
            GetWindowRect(GetDlgItem(page, id), &rect);
            int command = TrackPopupMenu(menu, TPM_RETURNCMD, rect.left, rect.bottom, 0, page, nullptr);
            DestroyMenu(menu);
            if (!command)
            {
                return;
            }
            list = command <= 2 ? WubiList::Triple : WubiList::Common;
            importing = command % 2 == 0;
        }
        wchar_t path[MAX_PATH]{};
        OPENFILENAMEW picker{sizeof(picker)};
        picker.hwndOwner = page;
        picker.lpstrFile = path;
        picker.nMaxFile = MAX_PATH;
        picker.lpstrFilter = L"UTF-8 文本 (*.txt)\0*.txt\0";
        picker.lpstrDefExt = L"txt";
        picker.lpstrTitle = importing ? L"导入 UTF-8 码表" : L"导出到新文件";
        picker.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_EXPLORER | (importing ? OFN_FILEMUSTEXIST : 0);
        if (!(importing ? GetOpenFileNameW(&picker) : GetSaveFileNameW(&picker)))
        {
            return;
        }
        if (importing && list != WubiList::Words &&
            MessageBoxW(page, L"替换当前自定义表？", L"高级管理", MB_YESNO | MB_DEFBUTTON2) != IDYES)
        {
            return;
        }
        saved = importing ? table.importList(list, path) : table.exportList(list, path);
    }
    if (!saved)
    {
        MessageBoxW(page, L"操作失败。请检查 UTF-8 格式和文件权限。导出需使用新文件，码表已更改时请重新打开设置。",
                    L"第一码表", MB_ICONERROR);
    }
    else
    {
        statistics(page, table);
    }
}

std::wstring metadata(const std::filesystem::path& folder, const wchar_t* key)
{
    wchar_t buffer[256]{};
    GetPrivateProfileStringW(L"skin", key, L"", buffer, 256, (folder / L"skin.ini").c_str());
    return buffer;
}

void preview(HWND page, WubiDialog& state)
{
    auto i = SendDlgItemMessageW(page, IDC_STYLES, LB_GETCURSEL, 0, 0);
    if (static_cast<size_t>(i) >= state.ids.size())
    {
        return;
    }
    state.selected = state.ids[i];
    const auto author = state.selected.empty() ? L"五笔减减" : metadata(state.skins / state.selected, L"author");
    auto caption = author.empty() ? std::wstring{} : L"制作：" + author;
    if (!state.selected.empty() && !skin::missingFonts(state.skins / state.selected).empty())
    {
        caption += L"\r\n缺字体，可右键状态栏补全";
    }
    SetDlgItemTextW(page, IDC_AUTHOR, caption.c_str());
    InvalidateRect(GetDlgItem(page, IDC_PREVIEW), nullptr, TRUE);
}

void styles(HWND page, WubiDialog& state)
{
    const HWND list = GetDlgItem(page, IDC_STYLES);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    int tab = 82;
    SendMessageW(list, LB_SETTABSTOPS, 1, reinterpret_cast<LPARAM>(&tab));
    SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"默认风格\t内置"));
    state.ids = {L""};
    if (!state.skins.empty())
    {
        std::ifstream active(state.skins / L"active.txt", std::ios::binary);
        char raw[33]{};
        active.read(raw, 33);
        state.initial.assign(raw, raw + active.gcount());
        std::error_code error;
        for (std::filesystem::directory_iterator it(state.skins, error);
             !error && it != std::filesystem::directory_iterator{}; it.increment(error))
        {
            auto id = it->path().filename().wstring();
            if (id.size() != 32 || id.find_first_not_of(L"0123456789abcdef") != id.npos ||
                metadata(it->path(), L"version") != skinCacheVersion)
            {
                continue;
            }
            const auto file = metadata(it->path(), L"file");
            const auto label =
                metadata(it->path(), L"name") + L"\t" + (file.empty() ? metadata(it->path(), L"source") : file);
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            state.ids.push_back(id);
        }
    }
    const auto current = std::ranges::find(state.ids, state.initial);
    SendMessageW(list, LB_SETCURSEL, current == state.ids.end() ? 0 : current - state.ids.begin(), 0);
    preview(page, state);
}
} // namespace

bool applySkin(const WubiDialog& state)
{
    if (state.ids.empty() || state.initial == state.selected)
    {
        return true;
    }
    auto active = state.skins / L"active.txt";
    if (state.selected.empty())
    {
        return DeleteFileW(active.c_str()) != FALSE;
    }
    auto temp = state.skins / (state.selected + L".tmp");
    const auto id = std::filesystem::path(state.selected).string();
    std::ofstream out(temp, std::ios::binary | std::ios::noreplace);
    if (!out)
    {
        return false;
    }
    out.write(id.data(), static_cast<std::streamsize>(id.size()));
    out.close();
    if (out && MoveFileExW(temp.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        return true;
    }
    DeleteFileW(temp.c_str());
    return false;
}

INT_PTR wubiCommand(HWND page, UINT message, WPARAM key, LPARAM data, WubiDialog& state)
{
    if (message == WM_DRAWITEM && key == IDC_PREVIEW)
    {
        drawSkinPreview(*reinterpret_cast<DRAWITEMSTRUCT*>(data),
                        state.selected.empty() ? std::filesystem::path{} : state.skins / state.selected);
        return TRUE;
    }
    if (message == WM_INITDIALOG)
    {
        if (GetDlgItem(page, IDC_STYLES))
        {
            styles(page, state);
        }
        if (auto range = GetDlgItem(page, IDC_STATS_RANGE))
        {
            for (auto label : {L"常用字", L"GBK", L"GB18030", L"全部"})
            {
                SendMessageW(range, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
            }
            SendMessageW(range, CB_SETCURSEL, 0, 0);
            if (state.table)
            {
                statistics(page, *state.table);
            }
        }
    }
    if (message != WM_COMMAND)
    {
        return FALSE;
    }
    int id = LOWORD(key);
    if (id == IDC_STYLES && HIWORD(key) == LBN_SELCHANGE)
    {
        preview(page, state);
    }
    else if (id == IDC_SKIN_IMPORT)
    {
        selectSkin(page, state.skins, StatusButton::Skin);
        styles(page, state);
    }
    else if (state.table && id == IDC_STATS_RANGE && HIWORD(key) == CBN_SELCHANGE)
    {
        statistics(page, *state.table);
    }
    else if (state.table && id >= IDC_ADVANCED && id <= IDC_RESTORE && HIWORD(key) == BN_CLICKED)
    {
        manage(page, *state.table, id);
    }
    else
    {
        return FALSE;
    }
    return TRUE;
}
} // namespace ime
