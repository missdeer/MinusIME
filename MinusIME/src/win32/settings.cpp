#include "settings.h"
#include "settings_ids.h"
#include <commctrl.h>
#include <algorithm>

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

enum class Control
{
    Check,
    Inverted,
    Radio,
    Spin,
    Combo
};

// Field order is the on-disk PinyinV2 format, independent of compiler layout and bitness.
constexpr void pinyinFields(InputSettings& s, auto field)
{
    field(IDC_SHORT_INITIALS, s.shortInitials, Control::Radio, 0, 1);
    field(IDC_FREQUENCY, s.frequency, Control::Radio, 0, 2);
    field(IDC_DICTIONARY_SIZE, s.dictionarySize, Control::Radio, 0, 2);
    field(IDC_CHARSET, s.charset, Control::Combo, 0, 2);
    field(IDC_CHINESE_PUNCTUATION, s.chinesePunctuation);
    field(IDC_FULL_WIDTH, s.fullWidth);
    field(IDC_CHINESE_NUMBERS, s.chineseNumbers);
    field(IDC_ARABIC_FIRST, s.arabicFirst);
    field(IDC_INITIAL_ENGLISH, s.initialEnglish);
    field(IDC_COMPOSE, s.compose);
    field(IDC_FORGET_SENTENCES, s.forgetSentences);
    field(IDC_PHRASE_FREQUENCY, s.phraseFrequency);
    field(IDC_SINGLE_FREQUENCY, s.singleFrequency);
    field(IDC_NO_USER_DICTIONARY, s.noUserDictionary);
    field(IDC_FUZZY_0, s.fuzzy[0]);
    field(IDC_FUZZY_1, s.fuzzy[1]);
    field(IDC_FUZZY_2, s.fuzzy[2]);
    field(IDC_FUZZY_3, s.fuzzy[3]);
    field(IDC_FUZZY_4, s.fuzzy[4]);
    field(IDC_FUZZY_5, s.fuzzy[5]);
    field(IDC_FUZZY_6, s.fuzzy[6]);
    field(IDC_FUZZY_7, s.fuzzy[7]);
    field(IDC_FUZZY_8, s.fuzzy[8]);
    field(IDC_FUZZY_9, s.fuzzy[9]);
    field(IDC_FUZZY_10, s.fuzzy[10]);
    field(IDC_SELECTION_KEY, s.selectionKey, Control::Radio, 0, 3);
    field(IDC_MINUS_EQUALS, s.minusEquals);
    field(IDC_BRACKETS, s.brackets);
    field(IDC_COMMA_PERIOD, s.commaPeriod);
    field(IDC_SWITCH_KEY, s.switchKey, Control::Radio, 0, 2);
    field(IDC_COMMIT_ON_SWITCH, s.commitOnSwitch);
    field(IDC_NO_DIGIT_SELECTION, s.noDigitSelection);
    field(IDC_STROKE_DIGITS, s.strokeDigits);
    field(IDC_FIRST_PAGE, s.candidatesPerPage, Control::Spin, 1, 9);
    field(IDC_OTHER_PAGE, s.otherPage, Control::Spin, 1, 9);
    field(IDC_LIMIT_PAGES, s.limitPages);
    field(IDC_PHRASE_PAGES, s.phrasePages, Control::Spin, 1, 99);
    field(IDC_PIN_WORDS, s.pinWords);
    field(IDC_SYMBOLS, s.symbols);
    field(IDC_SYMBOL_GROUPS, s.symbolGroups);
    field(IDC_AFTER_NUMBER, s.afterNumber, Control::Radio, 0, 2);
    field(IDC_LONG_MODE, s.longMode, Control::Radio, 0, 2);
    field(IDC_LONG_START, s.longStart, Control::Spin, 1, 16);
    field(IDC_LONG_POSITION, s.longPosition, Control::Spin, 1, 9);
    field(IDC_LONG_COUNT, s.longCount, Control::Spin, 0, 99);
    field(IDC_SEPARATE, s.separate);
    field(IDC_PUSH_PUNCTUATION, s.pushPunctuation);
    field(IDC_PAGE_AUX, s.pageAux);
    field(IDC_SELECT_AUX, s.selectAux);
    field(IDC_ZERO_AUX, s.zeroAux);
    field(IDC_TAB_SINGLE, s.tabSingle);
    field(IDC_V_ENGLISH, s.vEnglish);
    field(IDC_V_SPACES, s.vSpaces);
    field(IDC_INCOMPLETE, s.incomplete);
    field(IDC_AUTO_SPLIT, s.autoSplit);
    field(IDC_REPEAT_SYMBOLS, s.repeatSymbols);
    field(IDC_UNDO_WORD, s.undoWord);
    field(IDC_PUNCTUATION_SELECTION, s.punctuationSelection);
    field(IDC_NO_STROKES, s.noStrokes);
    field(IDC_AUX_SINGLE, s.auxSingle);
    field(IDC_CUSTOM_AUX, s.customAux);
    field(IDC_FOLLOW_CARET, s.followCaret);
    field(IDC_TOPMOST, s.topmost);
    field(IDC_HIDE_MARKER, s.hideMarker);
    field(IDC_HIDE_TIPS, s.hideTips);
    field(IDC_HORIZONTAL, s.horizontal);
    field(IDC_KEEP_FOCUS, s.keepFocus);
    field(IDC_MUTE_ERRORS, s.muteErrors);
}

constexpr void wubiFields(InputSettings& s, auto field)
{
    field(IDC_RANGE, s.charset, Control::Radio, 0, 4);
    field(IDC_PHRASES, s.phrases);
    field(IDC_SYMBOLS, s.symbols);
    field(IDC_FULL_PHRASES, s.fullPhrases);
    field(IDC_NO_USER_DICTIONARY, s.noUserDictionary);
    field(IDC_INCOMPLETE, s.incomplete);
    field(IDC_CODE_HINTS, s.codeHints);
    field(IDC_HIGHLIGHT_SHORT, s.highlightShort);
    field(IDC_DEMOTE_SHORT, s.demoteShort);
    field(IDC_TRIPLE, s.triple);
    field(IDC_MOVE_ONE, s.moveOne);
    field(IDC_FOUR_CODE_FREQUENCY, s.fourCodeFrequency);
    field(IDC_CUSTOM_FIRST, s.customFirst);
    field(IDC_COLLISION, s.collisionSound);
    field(IDC_MUTE_ERRORS, s.muteErrors, Control::Inverted);
    field(IDC_WAVE, s.wave);
    field(IDC_PUNCTUATION_SELECTION, s.punctuationSelection);
    field(IDC_COMMA_SELECTION, s.commaSelection);
    field(IDC_NO_SHIFT_SELECTION, s.noShiftSelection, Control::Inverted);
    field(IDC_COMMA_PERIOD, s.commaPeriod);
    field(IDC_BRACKETS, s.brackets);
    field(IDC_TAB_PAGES, s.tabPages);
    field(IDC_MINUS_EQUALS, s.minusEquals);
    field(IDC_SWITCH_KEY, s.switchKey, Control::Combo, 0, 6);
    field(IDC_NO_DIGIT_SELECTION, s.noDigitSelection);
    field(IDC_CHINESE_NUMBERS, s.chineseNumbers);
    field(IDC_ENTER_CODE, s.enterCode);
    field(IDC_QUICK_ENGLISH, s.quickEnglish);
    field(IDC_CAPITAL_ENGLISH, s.capitalEnglish);
    field(IDC_FOLLOW_CARET, s.followCaret);
    field(IDC_LAYOUT, s.layout, Control::Radio, 0, 2);
    field(IDC_FIRST_PAGE, s.candidatesPerPage, Control::Spin, 1, 9);
    field(IDC_FONT_SIZE, s.fontSize, Control::Combo, 0, 2);
    field(IDC_ORDER, s.order, Control::Radio, 0, 3);
    field(IDC_WANXIANG_EXTENSION, s.wanxiangExtension);
}

template <bool Pinyin> constexpr void fields(InputSettings& s, auto field)
{
    if constexpr (Pinyin)
    {
        pinyinFields(s, field);
    }
    else
    {
        wubiFields(s, field);
    }
}

template <bool Pinyin> struct Config
{
    static constexpr size_t fieldCount = []
    {
        InputSettings settings;
        size_t count = 0;
        fields<Pinyin>(settings,
                       [&](auto...)
                       {
                           ++count;
                       });
        return count;
    }();
    BYTE values[fieldCount]{};
};

struct PinyinConfig : Config<true>
{
    wchar_t file[MAX_PATH]{};
};

template <bool Pinyin> bool loadConfig(InputSettings& s)
{
    std::conditional_t<Pinyin, PinyinConfig, Config<false>> config;
    DWORD bytes = sizeof(config);
    if (RegGetValueW(HKEY_CURRENT_USER, settingsKey, Pinyin ? L"PinyinV2" : L"WubiV2", RRF_RT_REG_BINARY, nullptr,
                     &config, &bytes) != ERROR_SUCCESS ||
        // Older WubiV2 records lack the final, opt-in extension checkbox.
        (bytes != sizeof(config) && (Pinyin || bytes != sizeof(config) - 1)))
    {
        return false;
    }
    size_t i = 0;
    fields<Pinyin>(s,
                   [&](int, auto& value, Control = Control::Check, int low = 0, int high = 1)
                   {
                       const int saved = config.values[i++];
                       if (saved >= low && saved <= high)
                       {
                           value = static_cast<std::remove_reference_t<decltype(value)>>(saved);
                       }
                   });
    if constexpr (!Pinyin)
    {
        s.otherPage = static_cast<uint8_t>(s.candidatesPerPage);
        return true;
    }
    else
    {
        config.file[MAX_PATH - 1] = 0;
        std::wstring_view name(config.file);
        if (name.ends_with(L".txt") && name.find_first_of(L"\\/:") == name.npos)
        {
            s.auxFile = name;
        }
        else
        {
            s.customAux = false;
        }
        return true;
    }
}

template <bool Pinyin> bool saveConfig(InputSettings& settings)
{
    std::conditional_t<Pinyin, PinyinConfig, Config<false>> config;
    size_t i = 0;
    fields<Pinyin>(settings,
                   [&](int, auto value, auto...)
                   {
                       config.values[i++] = static_cast<BYTE>(value);
                   });
    if constexpr (Pinyin)
    {
        wcscpy_s(config.file, settings.auxFile.c_str());
    }
    return RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, Pinyin ? L"PinyinV2" : L"WubiV2", REG_BINARY, &config,
                           sizeof(config)) == ERROR_SUCCESS;
}

struct SettingsDialog
{
    InputSettings settings;
    const std::filesystem::path& auxiliary;
    WubiDialog wubi;
};

void enableOptions(HWND page)
{
    const auto checked = [page](int id)
    {
        return IsDlgButtonChecked(page, id) == BST_CHECKED;
    };
    const auto enable = [page](int id, bool enabled)
    {
        if (auto control = GetDlgItem(page, id))
        {
            EnableWindow(control, enabled);
        }
    };
    enable(IDC_ARABIC_FIRST, checked(IDC_CHINESE_NUMBERS));
    enable(IDC_FORGET_SENTENCES, checked(IDC_COMPOSE));
    enable(IDC_V_SPACES, checked(IDC_V_ENGLISH));
    enable(IDC_AUX_FILE, checked(IDC_CUSTOM_AUX));
    for (auto id :
         {IDC_FIRST_PAGE, IDC_OTHER_PAGE, IDC_PHRASE_PAGES, IDC_LONG_START, IDC_LONG_POSITION, IDC_LONG_COUNT})
    {
        bool enabled = id == IDC_PHRASE_PAGES ? checked(IDC_LIMIT_PAGES)
                       : id >= IDC_LONG_START ? !checked(IDC_LONG_MODE + 2)
                                              : !checked(IDC_NO_DIGIT_SELECTION);
        enable(id, enabled);
        enable(id + 1, enabled);
    }
    if (GetDlgItem(page, IDC_SELECTION_KEY))
    {
        bool shift = checked(IDC_SELECTION_KEY);
        bool ctrl = checked(IDC_SELECTION_KEY + 1);
        bool both = checked(IDC_SELECTION_KEY + 3);
        if (both || (shift && checked(IDC_SWITCH_KEY)) || (ctrl && checked(IDC_SWITCH_KEY + 1)))
        {
            CheckRadioButton(page, IDC_SWITCH_KEY, IDC_SWITCH_KEY + 2, IDC_SWITCH_KEY + (both ? 0 : 2));
        }
        enable(IDC_SWITCH_KEY, !shift && !both);
        enable(IDC_SWITCH_KEY + 1, !ctrl && !both);
        enable(IDC_SWITCH_KEY + 2, !both);
        enable(IDC_COMMIT_ON_SWITCH, !checked(IDC_SWITCH_KEY + 2));
    }
}

template <bool Pinyin> INT_PTR CALLBACK settingsEvents(HWND page, UINT message, WPARAM key, LPARAM data)
try
{
    const bool init = message == WM_INITDIALOG;
    if (init)
    {
        SetWindowLongPtrW(page, DWLP_USER, reinterpret_cast<PROPSHEETPAGEW*>(data)->lParam);
    }
    auto* state = reinterpret_cast<SettingsDialog*>(GetWindowLongPtrW(page, DWLP_USER));
    if (!state)
    {
        return FALSE;
    }
    if constexpr (!Pinyin)
    {
        if (wubiCommand(page, message, key, data, state->wubi))
        {
            return TRUE;
        }
        if (message == WM_COMMAND && HIWORD(key) == BN_CLICKED)
        {
            if (LOWORD(key) == IDC_COMMA_PERIOD || LOWORD(key) == IDC_COMMA_SELECTION)
            {
                CheckDlgButton(page, LOWORD(key) == IDC_COMMA_PERIOD ? IDC_COMMA_SELECTION : IDC_COMMA_PERIOD,
                               BST_UNCHECKED);
            }
        }
        if (message == WM_NOTIFY && reinterpret_cast<NMHDR*>(data)->code == PSN_SETACTIVE &&
            GetDlgItem(page, IDC_FIRST_PAGE))
        {
            auto& s = state->settings;
            SetDlgItemInt(page, IDC_FIRST_PAGE, s.noDigitSelection ? 3 : static_cast<UINT>(s.candidatesPerPage), FALSE);
            EnableWindow(GetDlgItem(page, IDC_FIRST_PAGE), !s.noDigitSelection);
            EnableWindow(GetDlgItem(page, IDC_FIRST_PAGE + 1), !s.noDigitSelection);
        }
    }
    if (!init && message == WM_COMMAND && HIWORD(key) == BN_CLICKED)
    {
        if constexpr (Pinyin)
        {
            enableOptions(page);
        }
        else if (GetDlgItem(page, IDC_PHRASES))
        {
            EnableWindow(GetDlgItem(page, IDC_FULL_PHRASES), IsDlgButtonChecked(page, IDC_PHRASES));
        }
        return TRUE;
    }
    else if (!init && (message != WM_NOTIFY || reinterpret_cast<NMHDR*>(data)->code != PSN_KILLACTIVE))
    {
        return FALSE;
    }
    auto& settings = state->settings;
    fields<Pinyin>(
        settings,
        [&](int id, auto& value, Control type = Control::Check, int low = 0, int high = 1)
        {
            HWND control = GetDlgItem(page, id);
            if (!control || (!Pinyin && !init && id == IDC_FIRST_PAGE && settings.noDigitSelection))
            {
                return;
            }
            int v = static_cast<int>(value);
            if (init)
            {
                switch (type)
                {
                case Control::Inverted:
                    v = !v;
                    [[fallthrough]];
                case Control::Check:
                    CheckDlgButton(page, id, v);
                    break;
                case Control::Radio:
                    CheckRadioButton(page, id, id + high, id + v);
                    break;
                case Control::Spin:
                    SendDlgItemMessageW(page, id + 1, UDM_SETRANGE32, low, high);
                    SendDlgItemMessageW(page, id + 1, UDM_SETPOS32, 0, v);
                    break;
                case Control::Combo:
                    constexpr const wchar_t* switches[]{L"左右 Shift", L"左右 Ctrl", L"禁用",   L"左 Shift",
                                                        L"右 Shift",   L"左 Ctrl",   L"右 Ctrl"};
                    constexpr const wchar_t* sizes[]{L"小", L"中", L"大"};
                    const auto labels = id == IDC_SWITCH_KEY ? switches : id == IDC_FONT_SIZE ? sizes : charsets;
                    for (int i = 0; i <= high; ++i)
                    {
                        SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(labels[i]));
                    }
                    SendMessageW(control, CB_SETCURSEL, v, 0);
                    break;
                }
                return;
            }
            switch (type)
            {
            case Control::Inverted:
                v = !IsDlgButtonChecked(page, id);
                break;
            case Control::Check:
                v = IsDlgButtonChecked(page, id);
                break;
            case Control::Radio:
                for (int i = 0; i <= high; ++i)
                {
                    if (IsDlgButtonChecked(page, id + i) == BST_CHECKED)
                    {
                        v = i;
                    }
                }
                break;
            case Control::Spin:
                v = static_cast<int>(GetDlgItemInt(page, id, nullptr, FALSE));
                v = std::clamp(v, low, high);
                SetDlgItemInt(page, id, v, FALSE);
                break;
            case Control::Combo:
                v = static_cast<int>(SendMessageW(control, CB_GETCURSEL, 0, 0));
                break;
            }
            value = static_cast<std::remove_reference_t<decltype(value)>>(std::clamp(v, low, high));
        });
    if (auto files = GetDlgItem(page, IDC_AUX_FILE))
    {
        if (init)
        {
            std::error_code error;
            if (!state->auxiliary.empty())
            {
                std::filesystem::create_directories(state->auxiliary, error);
                for (std::filesystem::directory_iterator it(state->auxiliary, error);
                     !error && it != std::filesystem::directory_iterator{}; it.increment(error))
                {
                    auto file = it->path().filename();
                    if (file.extension() == L".txt" && file.native().size() < MAX_PATH && it->is_regular_file(error))
                    {
                        SendMessageW(files, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(file.c_str()));
                    }
                }
            }
            auto index = SendMessageW(files, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1),
                                      reinterpret_cast<LPARAM>(settings.auxFile.c_str()));
            SendMessageW(files, CB_SETCURSEL, index == CB_ERR ? 0 : index, 0);
            if (SendMessageW(files, CB_GETCOUNT, 0, 0) == 0)
            {
                CheckDlgButton(page, IDC_CUSTOM_AUX, BST_UNCHECKED);
                EnableWindow(GetDlgItem(page, IDC_CUSTOM_AUX), FALSE);
            }
        }
        else
        {
            wchar_t file[MAX_PATH]{};
            GetWindowTextW(files, file, MAX_PATH);
            settings.auxFile = file;
        }
    }
    if (init)
    {
        if constexpr (Pinyin)
        {
            enableOptions(page);
        }
        else if (GetDlgItem(page, IDC_PHRASES))
        {
            EnableWindow(GetDlgItem(page, IDC_FULL_PHRASES), IsDlgButtonChecked(page, IDC_PHRASES));
        }
    }
    else
    {
        SetWindowLongPtrW(page, DWLP_MSGRESULT, FALSE);
    }
    return TRUE;
}

catch (...)
{
    MessageBoxW(page, L"无法处理设置，请检查文件和访问权限。", L"减减输入法", MB_ICONERROR);
    return FALSE;
}

const wchar_t* valueName(Scheme scheme)
{
    return scheme == Scheme::Pinyin ? L"Pinyin" : L"Wubi";
}

} // namespace

InputSettings loadSettings(Scheme scheme)
{
    InputSettings settings;
    if (scheme == Scheme::Wubi)
    {
        settings.switchKey = 0;
    }
    if (scheme == Scheme::Pinyin ? loadConfig<true>(settings) : loadConfig<false>(settings))
    {
        return settings;
    }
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
    settings.selectionKey = settings.noShiftSelection ? 2 : 0;
    settings.otherPage = static_cast<uint8_t>(settings.candidatesPerPage);
    return settings;
}

bool saveCandidateLayout(Scheme scheme, bool horizontal, InputSettings& current)
{
    auto settings = loadSettings(scheme);
    const bool pinyin = scheme == Scheme::Pinyin;
    if (pinyin)
    {
        settings.horizontal = horizontal;
    }
    else if (!horizontal || settings.layout == 2)
    {
        settings.layout = horizontal ? 1 : 2;
    }
    if (!(pinyin ? saveConfig<true>(settings) : saveConfig<false>(settings)))
    {
        return false;
    }
    current.horizontal = settings.horizontal;
    current.layout = settings.layout;
    return true;
}

void showSettings(HWND owner, const std::filesystem::path& auxiliary, CellDictionaryPage& dictionaries,
                  WubiTable* table)
{
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_UPDOWN_CLASS | ICC_TAB_CLASSES};
    InitCommonControlsEx(&controls);
    const bool pinyin = dictionaries.scheme == Scheme::Pinyin;
    SettingsDialog state{loadSettings(dictionaries.scheme),
                         auxiliary,
                         {table, auxiliary.empty() ? std::filesystem::path{} : auxiliary.parent_path() / L"skins"}};
    constexpr int ids[]{IDD_GENERAL, IDD_FUZZY, IDD_KEYS, IDD_DISPLAY, IDD_HABITS, IDD_AUX, IDD_OTHER};
    PROPSHEETPAGEW pages[std::size(ids) + 1]{};
    UINT count = 0;
    auto addPage = [&](int id, DLGPROC events, auto& data)
    {
        auto& page = pages[count++];
        page.dwSize = sizeof(page);
        page.hInstance = module;
        page.pszTemplate = MAKEINTRESOURCEW(id);
        page.pfnDlgProc = events;
        page.lParam = reinterpret_cast<LPARAM>(&data);
    };
    if (pinyin)
    {
        for (int id : ids)
        {
            addPage(id, settingsEvents<true>, state);
        }
    }
    else
    {
        for (int id : {IDD_SETTINGS, IDD_WUBI_KEYS, IDD_WUBI_UI, IDD_WUBI_TABLE})
        {
            addPage(id, settingsEvents<false>, state);
        }
    }
    if (!dictionaries.merged.empty())
    {
        addPage(IDD_CELL_DICTIONARIES, manageDictionaries, dictionaries);
    }
    PROPSHEETHEADERW sheet{};
    sheet.dwSize = sizeof(sheet);
    sheet.dwFlags = PSH_PROPSHEETPAGE | PSH_NOAPPLYNOW | PSH_NOCONTEXTHELP;
    sheet.hwndParent = owner;
    sheet.hInstance = module;
    sheet.pszCaption = pinyin ? L"拼音减减设置" : L"五笔减减设置";
    sheet.nPages = count;
    sheet.ppsp = pages;
    const auto result = PropertySheetW(&sheet);
    if (result == IDOK)
    {
        if (!(pinyin ? saveConfig<true>(state.settings) : saveConfig<false>(state.settings)))
        {
            MessageBoxW(owner, pinyin ? L"无法保存拼音设置。" : L"无法保存五笔设置。", sheet.pszCaption, MB_ICONERROR);
        }
        else if (!pinyin && !applySkin(state.wubi))
        {
            MessageBoxW(owner, L"无法切换皮肤。", sheet.pszCaption, MB_ICONERROR);
        }
    }
    else if (result < 0)
    {
        MessageBoxW(owner, L"无法打开输入法设置。", sheet.pszCaption, MB_ICONERROR);
    }
}

} // namespace ime
