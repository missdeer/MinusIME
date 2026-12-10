#include "settings.h"
#include "settings_ids.h"

namespace ime
{
namespace
{

constexpr wchar_t settingsKey[] = L"Software\\MinusIME\\Settings";
constexpr size_t pageSizes[]{3, 5, pageSize};
constexpr const wchar_t* charsets[]{L"不限", L"GB2312", L"GBK"};

struct Checkbox
{
    int id;
    bool InputSettings::* enabled;
};
constexpr Checkbox checkboxes[]{
    {IDC_NO_DIGIT_SELECTION, &InputSettings::noDigitSelection},
    {IDC_MINUS_EQUALS, &InputSettings::minusEquals},
    {IDC_COMMA_PERIOD, &InputSettings::commaPeriod},
    {IDC_CHINESE_NUMBERS, &InputSettings::chineseNumbers},
    {IDC_FOUR_CODE_FREQUENCY, &InputSettings::fourCodeFrequency},
    {IDC_NO_USER_DICTIONARY, &InputSettings::noUserDictionary},
    {IDC_MUTE_ERRORS, &InputSettings::muteErrors},
    {IDC_PUNCTUATION_SELECTION, &InputSettings::punctuationSelection},
    {IDC_NO_SHIFT_SELECTION, &InputSettings::noShiftSelection},
};

const wchar_t* valueName(Scheme scheme)
{
    return scheme == Scheme::Pinyin ? L"Pinyin" : L"Wubi";
}

bool saveSettings(Scheme scheme, const InputSettings& settings)
{
    DWORD value = (static_cast<DWORD>(settings.charset) << 2);
    for (DWORD i = 0; i < std::size(pageSizes); ++i)
    {
        if (pageSizes[i] == settings.candidatesPerPage)
        {
            value |= i;
        }
    }
    for (DWORD i = 0; i < std::size(checkboxes); ++i)
    {
        if (settings.*checkboxes[i].enabled)
        {
            value |= DWORD{1} << (i + 4);
        }
    }
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, settingsKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
                        &key, nullptr) != ERROR_SUCCESS)
    {
        return false;
    }
    const auto saved =
        RegSetValueExW(key, valueName(scheme), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return saved == ERROR_SUCCESS;
}

void updatePageSizeControls(HWND dialog, size_t pageIndex)
{
    const bool useDigits = IsDlgButtonChecked(dialog, IDC_NO_DIGIT_SELECTION) == BST_UNCHECKED;
    CheckRadioButton(dialog, IDC_PAGE_3, IDC_PAGE_6, useDigits ? IDC_PAGE_3 + static_cast<int>(pageIndex) : IDC_PAGE_3);
    for (int id = IDC_PAGE_3; id <= IDC_PAGE_6; ++id)
    {
        EnableWindow(GetDlgItem(dialog, id), useDigits);
    }
}

struct SettingsDialog
{
    const Profile& profile;
    size_t pageIndex{2};
};

INT_PTR CALLBACK settingsEvents(HWND dialog, UINT message, WPARAM key, LPARAM data)
{
    if (message == WM_INITDIALOG)
    {
        auto& state = *reinterpret_cast<SettingsDialog*>(data);
        SetWindowLongPtrW(dialog, DWLP_USER, data);
        const auto settings = loadSettings(state.profile.scheme);
        for (const auto& [id, enabled] : checkboxes)
        {
            CheckDlgButton(dialog, id, settings.*enabled ? BST_CHECKED : BST_UNCHECKED);
        }
        const HWND charset = GetDlgItem(dialog, IDC_CHARSET);
        for (const auto label : charsets)
        {
            SendMessageW(charset, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        }
        SendMessageW(charset, CB_SETCURSEL, static_cast<WPARAM>(settings.charset), 0);
        EnableWindow(GetDlgItem(dialog, IDC_FOUR_CODE_FREQUENCY), state.profile.scheme == Scheme::Wubi);
        for (size_t i = 0; i < std::size(pageSizes); ++i)
        {
            if (pageSizes[i] == settings.candidatesPerPage)
            {
                state.pageIndex = i;
            }
        }
        updatePageSizeControls(dialog, state.pageIndex);
        return TRUE;
    }
    if (message != WM_COMMAND)
    {
        return FALSE;
    }
    auto& state = *reinterpret_cast<SettingsDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
    const auto id = LOWORD(key);
    switch (id)
    {
    case IDC_PAGE_3:
    case IDC_PAGE_5:
    case IDC_PAGE_6:
        state.pageIndex = id - IDC_PAGE_3;
        return TRUE;
    case IDC_NO_DIGIT_SELECTION:
        updatePageSizeControls(dialog, state.pageIndex);
        return TRUE;
    case IDOK:
    {
        InputSettings settings;
        settings.candidatesPerPage = pageSizes[state.pageIndex];
        const auto charset = SendDlgItemMessageW(dialog, IDC_CHARSET, CB_GETCURSEL, 0, 0);
        if (charset >= 0 && static_cast<size_t>(charset) < std::size(charsets))
        {
            settings.charset = static_cast<CharacterSet>(charset);
        }
        for (const auto& [control, enabled] : checkboxes)
        {
            settings.*enabled = IsDlgButtonChecked(dialog, control) == BST_CHECKED;
        }
        if (saveSettings(state.profile.scheme, settings))
        {
            EndDialog(dialog, IDOK);
        }
        else
        {
            MessageBoxW(dialog, L"无法保存输入法设置。", L"输入法设置", MB_OK | MB_ICONERROR);
        }
        return TRUE;
    }
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

} // namespace

InputSettings loadSettings(Scheme scheme)
{
    InputSettings settings;
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, settingsKey, valueName(scheme), RRF_RT_REG_DWORD, nullptr, &value, &bytes) !=
            ERROR_SUCCESS ||
        bytes != sizeof(value))
    {
        return settings;
    }
    const auto page = value & 3;
    if (page < std::size(pageSizes))
    {
        settings.candidatesPerPage = pageSizes[page];
    }
    const auto charset = (value >> 2) & 3;
    if (charset < std::size(charsets))
    {
        settings.charset = static_cast<CharacterSet>(charset);
    }
    for (DWORD i = 0; i < std::size(checkboxes); ++i)
    {
        settings.*checkboxes[i].enabled = (value & (DWORD{1} << (i + 4))) != 0;
    }
    return settings;
}

void showSettings(HWND owner, const Profile& profile)
{
    SettingsDialog state{profile};
    DialogBoxParamW(module, MAKEINTRESOURCEW(IDD_SETTINGS), owner, settingsEvents, reinterpret_cast<LPARAM>(&state));
}

} // namespace ime
