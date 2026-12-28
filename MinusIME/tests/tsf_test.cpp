#include "server.h"
#include "online.h"
#include "settings_ids.h"
#include "skin.h"

#include <textstor.h>
#include <commctrl.h>
#include <ctffunc.h>
#include <shlobj.h>

#include <algorithm>
#include <bit>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

void check(HRESULT hr, const char* operation) {
    if (FAILED(hr)) {
        std::cerr << operation << " returned 0x" << std::hex << hr << '\n';
        throw std::runtime_error(operation);
    }
}

void require(bool condition, const char* operation) {
    if (!condition) throw std::runtime_error(operation);
}

void checkOnlineResources()
{
    using namespace ime::online;
    constexpr DWORD limit = 64U * 1024 * 1024;
    require(downloadPercent(512, 0) == -1 && downloadPercent(0, limit) == 0 &&
                downloadPercent(limit - 1, limit) == 99 && downloadPercent(limit, limit) == 100,
            "show indeterminate progress or exact percentage up to the dictionary size limit");
    const auto page = [](View url, bool dict) { return site(url, dict) >= 0; };
    for (bool dict : {false, true})
    {
        for (int vendor = 0; vendor < static_cast<int>(std::size(home[dict])); ++vendor)
        {
            const auto* url = home[dict][vendor];
            require(site(url, dict) == vendor && !page(url, !dict), "each home opens in its own vendor slot");
        }
    }
    require(page(L"https://skin.qq.pinyin.cn/skin_detail?skin_id=2685789779", false) &&
                page(L"https://pinyin.sogou.com/dict/search/search_list/%B1%B1/normal", true) &&
                page(L"https://shurufa.baidu.com/dict_list?cid=157&page=2", true), "allow catalog navigation");
    const auto checkFile = [&](View url, bool dict, View name)
    {
        const auto item = package(url, dict);
        require(item && item->url == url && item->name == name && !package(url, !dict) && !page(url, dict),
                "intercept only matching resource with a stable name");
    };
    checkFile(L"https://dl.qqpy.sogou.com/skin//160/21/2685789779.qpys", false, L"qq-2685789779.qpys");
    checkFile(L"https://cdict.qq.pinyin.cn/download?dict_id=s332", true, L"qq-s332.qcel");
    checkFile(L"https://cdict.qq.pinyin.cn/download?dict_id=q676", true, L"qq-q676.qcel");
    checkFile(L"https://pinyin.sogou.com/d/skins/download.php?skin_id=636332&rf=detail", false, L"sogou-636332.ssf");
    checkFile(L"https://pinyin.sogou.com/d/dict/download_cell.php?id=6&name=%E8%82%A1&f=detail", true, L"sogou-6.scel");
    checkFile(L"https://shurufa.baidu.com/skin_download?id=42921", false, L"baidu-42921.bps");
    checkFile(L"https://shurufa.baidu.com/dict_innerid_download?innerid=4206107664", true, L"baidu-4206107664.bdict");
    auto skin = package(L"https://dl.qqpy.sogou.com/skin//187/131/3145926533.qpys", false).value_or(Package{});
    require(skin.label() == L"qq-3145926533.qpys", "fall back to the generated filename without a title");
    skin.title = L"霜降";
    require(skin.label() == L"「霜降」" && skin.name == L"qq-3145926533.qpys",
            "show the skin title without changing the download path");
    for (const auto& title : {std::wstring(L"霜\n降"), std::wstring(L"霜\u202e降"), std::wstring(101, L'霜')})
    {
        skin.title = title;
        require(skin.label() == skin.name, "reject misleading or oversized titles");
    }
    require(qqRedirect(L"http://dl.qqpy.sogou.com/dict/package/74/%E6%88%90%E8%AF%AD.qcel") ==
                L"https://dl.qqpy.sogou.com/dict/package/74/%E6%88%90%E8%AF%AD.qcel", "upgrade QQ dictionary to HTTPS");
    for (View url : {L"http://dl.qqpy.sogou.com:8080/dict/package/74/a.qcel",
                     L"http://dl.qqpy.sogou.com/dict/package/74/../a.qcel",
                     L"http://dl.qqpy.sogou.com/dict/package/74/%2e%2e%2fa.qcel",
                     L"https://shurufa.baidu.com.evil.example/skin_download?id=12",
                     L"https://pinyin.sogou.com/d/dict/download_cell.php?id=1&id=2",
                     L"https://cdict.qq.pinyin.cn/download?dict_id=q../test",
                     L"https://dl.qqpy.sogou.com/tools/SkinEditor.exe", L"file:///C:/a.ssf", L"imeconfig:install"})
    {
        require(!page(url, true) && !page(url, false) && !package(url, true) && !package(url, false) &&
                    qqRedirect(url).empty(), "block unrelated or malformed downloads");
    }
}

class TextStore final : public ITextStoreACP {
  public:
    explicit TextStore(HWND window) : window_(window) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
        *result = nullptr;
        if (id != IID_IUnknown && id != __uuidof(ITextStoreACP)) return E_NOINTERFACE;
        *result = static_cast<ITextStoreACP*>(this);
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE AdviseSink(REFIID id, IUnknown* unknown, DWORD) override {
        if (id != __uuidof(ITextStoreACPSink)) return E_INVALIDARG;
        return unknown->QueryInterface(IID_PPV_ARGS(&sink_));
    }
    HRESULT STDMETHODCALLTYPE UnadviseSink(IUnknown*) override {
        sink_.Reset();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RequestLock(DWORD flags, HRESULT* result) override {
        *result = sink_->OnLockGranted(flags);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStatus(TS_STATUS* status) override {
        *status = {0, TS_SS_NOHIDDENTEXT};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInsert(LONG start, LONG, ULONG count, LONG* first, LONG* last) override {
        *first = start;
        *last = start + static_cast<LONG>(count);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSelection(ULONG, ULONG count, TS_SELECTION_ACP* selected, ULONG* fetched) override {
        *fetched = count ? 1 : 0;
        if (count) *selected = selection_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSelection(ULONG count, const TS_SELECTION_ACP* selected) override {
        if (count != 1) return E_INVALIDARG;
        selection_ = *selected;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetText(LONG start, LONG end, WCHAR* buffer, ULONG capacity, ULONG* copied,
                                      TS_RUNINFO* runs, ULONG runCapacity, ULONG* runCount, LONG* next) override {
        if (end < 0) end = static_cast<LONG>(text.size());
        const ULONG count = static_cast<ULONG>(end - start);
        *copied = std::min(count, capacity);
        *runCount = runCapacity && count ? 1 : 0;
        if (*copied) text.copy(buffer, *copied, start);
        if (*runCount) runs[0] = {capacity ? *copied : count, TS_RT_PLAIN};
        *next = start + static_cast<LONG>(capacity ? *copied : count);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetText(DWORD, LONG start, LONG end, const WCHAR* input, ULONG count,
                                      TS_TEXTCHANGE* change) override {
        if (rejectWrites)
        {
            return E_FAIL;
        }
        if (start < 0 || end < start || static_cast<size_t>(end) > text.size()) return TS_E_INVALIDPOS;
        text.replace(start, end - start, input, count);
        const LONG newEnd = start + static_cast<LONG>(count);
        const auto adjust = [=](LONG position)
        {
            return position >= end ? position - end + newEnd : std::min(position, newEnd);
        };
        selection_.acpStart = adjust(selection_.acpStart);
        selection_.acpEnd = adjust(selection_.acpEnd);
        if (change)
        {
            *change = {start, end, newEnd};
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertTextAtSelection(DWORD flags, const WCHAR* input, ULONG count, LONG* start,
                                                    LONG* end, TS_TEXTCHANGE* change) override
    {
        const LONG first = selection_.acpStart;
        const LONG last = selection_.acpEnd;
        if (start)
        {
            *start = first;
        }
        if (end)
        {
            *end = first + static_cast<LONG>(count);
        }
        if (flags & TS_IAS_QUERYONLY)
        {
            return S_OK;
        }
        return SetText(0, first, last, input, count, change);
    }
    HRESULT STDMETHODCALLTYPE GetEndACP(LONG* end) override {
        *end = static_cast<LONG>(text.size());
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetActiveView(TsViewCookie* view) override {
        *view = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextExt(TsViewCookie, LONG, LONG, RECT* rect, BOOL* clipped) override {
        *rect = {50, 50, 51, 70};
        *clipped = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetScreenExt(TsViewCookie, RECT* rect) override {
        *rect = {0, 0, 400, 300};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetWnd(TsViewCookie, HWND* window) override {
        *window = window_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFormattedText(LONG, LONG, IDataObject**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetEmbedded(LONG, REFGUID, REFIID, IUnknown**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryInsertEmbedded(const GUID*, const FORMATETC*, BOOL* supported) override {
        *supported = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbedded(DWORD, LONG, LONG, IDataObject*, TS_TEXTCHANGE*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE InsertEmbeddedAtSelection(DWORD, IDataObject*, LONG*, LONG*, TS_TEXTCHANGE*) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetACPFromPoint(TsViewCookie, const POINT*, DWORD, LONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE RequestSupportedAttrs(DWORD, ULONG, const TS_ATTRID*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RequestAttrsAtPosition(LONG, ULONG, const TS_ATTRID*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE RequestAttrsTransitioningAtPosition(LONG, ULONG, const TS_ATTRID*, DWORD) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE FindNextAttrTransition(LONG, LONG halt, ULONG, const TS_ATTRID*, DWORD, LONG* next,
                                                     BOOL* found, LONG* offset) override {
        *next = halt;
        *found = FALSE;
        *offset = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE RetrieveRequestedAttrs(ULONG, TS_ATTRVAL*, ULONG* count) override {
        *count = 0;
        return S_OK;
    }

    std::wstring text;
    bool rejectWrites{};

  private:
    HWND window_;
    ComPtr<ITextStoreACPSink> sink_;
    TS_SELECTION_ACP selection_{0, 0, {TS_AE_NONE, FALSE}};
};

using GetFactory = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
using CanUnload = HRESULT(WINAPI*)();

// Capture the key sink in the test process and use native TSF edit sessions.
class TestThread final : public ITfThreadMgr, public ITfKeystrokeMgr, public ITfUIElementMgr
{
  public:
    explicit TestThread(ITfThreadMgr* thread) : thread_(thread) {}
    ComPtr<ITfCandidateListUIElement> candidates;
    bool drawInHost{};
    unsigned updates{};
    HRESULT STDMETHODCALLTYPE BeginUIElement(ITfUIElement* element, BOOL* show, DWORD* id) override
    {
        *show = FALSE;
        *id = 42;
        return element->QueryInterface(IID_PPV_ARGS(&candidates));
    }
    HRESULT STDMETHODCALLTYPE UpdateUIElement(DWORD id) override
    {
        if (id != 42 || !candidates)
        {
            return E_INVALIDARG;
        }
        ++updates;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndUIElement(DWORD id) override
    {
        if (id != 42)
        {
            return E_INVALIDARG;
        }
        candidates.Reset();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetUIElement(DWORD, ITfUIElement**) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE EnumUIElements(IEnumTfUIElements**) override
    {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override {
        if (drawInHost && id == __uuidof(ITfUIElementMgr))
        {
            *result = static_cast<ITfUIElementMgr*>(this);
            AddRef();
            return S_OK;
        }
        if (id == __uuidof(ITfKeystrokeMgr)) {
            *result = static_cast<ITfKeystrokeMgr*>(this);
            AddRef();
            return S_OK;
        }
        if (id == __uuidof(ITfThreadMgr) || id == IID_IUnknown) {
            *result = static_cast<ITfThreadMgr*>(this);
            AddRef();
            return S_OK;
        }
        return thread_->QueryInterface(id, result);
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE Activate(TfClientId*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Deactivate() override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE CreateDocumentMgr(ITfDocumentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumDocumentMgrs(IEnumTfDocumentMgrs**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFocus(ITfDocumentMgr** document) override { return thread_->GetFocus(document); }
    HRESULT STDMETHODCALLTYPE SetFocus(ITfDocumentMgr*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AssociateFocus(HWND, ITfDocumentMgr*, ITfDocumentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsThreadFocus(BOOL* focused) override {
        *focused = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFunctionProvider(REFCLSID, ITfFunctionProvider**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFunctionProviders(IEnumTfFunctionProviders**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetGlobalCompartment(ITfCompartmentMgr**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AdviseKeyEventSink(TfClientId, ITfKeyEventSink* sink, BOOL) override {
        keys = sink;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UnadviseKeyEventSink(TfClientId) override {
        keys.Reset();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetForeground(CLSID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TestKeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE TestKeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE KeyDown(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE KeyUp(WPARAM, LPARAM, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPreservedKey(ITfContext*, const TF_PRESERVEDKEY*, GUID*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE IsPreservedKey(REFGUID, const TF_PRESERVEDKEY*, BOOL*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE PreserveKey(TfClientId, REFGUID, const TF_PRESERVEDKEY*, const WCHAR*, ULONG) override {
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE UnpreserveKey(REFGUID, const TF_PRESERVEDKEY*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPreservedKeyDescription(REFGUID, const WCHAR*, ULONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPreservedKeyDescription(REFGUID, BSTR*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SimulatePreservedKey(ITfContext*, REFGUID, BOOL*) override { return E_NOTIMPL; }

    ComPtr<ITfKeyEventSink> keys;

  private:
    ITfThreadMgr* thread_;
};

HWND popupWithText(std::wstring_view text) {
    struct Search {
        std::wstring_view text;
        HWND result{};
    } search{text};
    EnumThreadWindows(
        GetCurrentThreadId(),
        [](HWND window, LPARAM state) -> BOOL {
            auto& search = *reinterpret_cast<Search*>(state);
            wchar_t label[1024]{};
            GetWindowTextW(window, label, static_cast<int>(std::size(label)));
            if (std::wstring_view(label).find(search.text) == search.text.npos) return TRUE;
            search.result = window;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    return search.result;
}

class SettingsRegistry
{
  public:
    SettingsRegistry() : path_(L"Software\\MinusIME-TSF-test-" + std::to_wstring(GetCurrentProcessId()))
    {
        require(RegCreateKeyExW(HKEY_CURRENT_USER, path_.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS,
                                nullptr, &key_, nullptr) == ERROR_SUCCESS, "create isolated settings hive");
        if (RegOverridePredefKey(HKEY_CURRENT_USER, key_) != ERROR_SUCCESS)
        {
            cleanup();
            throw std::runtime_error("redirect HKCU for settings test");
        }
    }

    ~SettingsRegistry()
    {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        cleanup();
        if (!profile_.empty())
        {
            std::error_code ignored;
            std::filesystem::remove_all(profile_, ignored);
        }
    }

    void isolateLearning()
    {
        auto root =
            std::filesystem::temp_directory_path() / (L"MinusIME-TSF-test-" + std::to_wstring(GetCurrentProcessId()));
        require(std::filesystem::create_directory(root), "create isolated test profile");
        profile_ = std::move(root);
        const auto local = profile_ / L"AppData\\Local";
        require(std::filesystem::create_directories(local) &&
                    SetEnvironmentVariableW(L"USERPROFILE", profile_.c_str()) &&
                    SetEnvironmentVariableW(L"LOCALAPPDATA", local.c_str()),
                "redirect test profile");
        PWSTR folder{};
        const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &folder);
        const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(folder, CoTaskMemFree);
        check(hr, "locate isolated learning directory");
        require(local == path.get(), "TSF tests must not read or write personal learning data");
    }

  private:
    void cleanup()
    {
        RegCloseKey(key_);
        RegDeleteTreeW(HKEY_CURRENT_USER, path_.c_str());
    }

    std::wstring path_;
    std::filesystem::path profile_;
    HKEY key_{};
};

void changeSettings(HWND host, bool wubi, bool apply, bool disableDigits = false)
{
    const auto status = popupWithText(L"中  半  .,  皮");
    require(status && GetWindow(status, GW_OWNER) == host,
            apply ? "find status after cancel" : "find status before cancel");
    struct Action
    {
        bool wubi;
        bool apply;
        bool disableDigits;
        bool observed{};
    } action{wubi, apply, disableDigits};
    require(SetPropW(host, L"MinusIME test settings", &action), "attach the settings test state");
    constexpr UINT_PTR timerId = 1;
    require(SetTimer(host, timerId, 10,
                     [](HWND host, UINT, UINT_PTR id, DWORD)
                     {
                         auto& action = *static_cast<Action*>(GetPropW(host, L"MinusIME test settings"));
                         const auto dialog = popupWithText(action.wubi ? L"五笔减减设置" : L"拼音减减设置");
                         if (!dialog)
                         {
                             return;
                         }
                         KillTimer(host, id);
                         if (!action.wubi)
                         {
                             const auto page = [dialog](int index)
                             {
                                 PropSheet_SetCurSel(dialog, nullptr, index);
                                 return PropSheet_GetCurrentPageHwnd(dialog);
                             };
                             auto general = page(0);
                             action.observed = IsDlgButtonChecked(general, IDC_COMPOSE) == BST_CHECKED &&
                                               !IsWindowEnabled(GetDlgItem(general, IDC_ARABIC_FIRST));
                             SendDlgItemMessageW(general, IDC_CHINESE_NUMBERS, BM_CLICK, 0, 0);
                             action.observed &= IsWindowEnabled(GetDlgItem(general, IDC_ARABIC_FIRST)) != 0;
                             CheckDlgButton(page(1), IDC_FUZZY_3, BST_CHECKED);
                             auto keys = page(2);
                             action.observed &= GetDlgItemInt(keys, IDC_FIRST_PAGE, nullptr, FALSE) == 6;
                             SendDlgItemMessageW(keys, IDC_SWITCH_KEY + 1, BM_CLICK, 0, 0);
                             SetDlgItemInt(keys, IDC_FIRST_PAGE, 5, FALSE);
                             SetDlgItemInt(keys, IDC_OTHER_PAGE, 4, FALSE);
                             for (int control : {IDC_MINUS_EQUALS, IDC_COMMA_PERIOD, IDC_BRACKETS})
                             {
                                 CheckDlgButton(keys, control, BST_CHECKED);
                             }
                             action.observed &= !IsWindowEnabled(GetDlgItem(page(3), IDC_PHRASE_PAGES));
                             auto habits = page(4);
                             CheckDlgButton(habits, IDC_PUNCTUATION_SELECTION, BST_CHECKED);
                             CheckDlgButton(habits, IDC_V_ENGLISH, BST_CHECKED);
                             CheckDlgButton(habits, IDC_V_SPACES, BST_CHECKED);
                             action.observed &= GetDlgItem(page(5), IDC_AUX_FILE) != nullptr;
                             CheckDlgButton(page(6), IDC_MUTE_ERRORS, BST_CHECKED);
                             PropSheet_PressButton(dialog, action.apply ? PSBTN_OK : PSBTN_CANCEL);
                             return;
                         }
                         auto general = PropSheet_GetCurrentPageHwnd(dialog);
                         action.observed =
                             IsWindowEnabled(GetDlgItem(general, IDC_FOUR_CODE_FREQUENCY)) &&
                             IsDlgButtonChecked(general, IDC_PHRASES) && IsDlgButtonChecked(general, IDC_SYMBOLS) &&
                             IsWindowEnabled(GetDlgItem(general, IDC_WANXIANG_EXTENSION)) &&
                             !!IsDlgButtonChecked(general, IDC_WANXIANG_EXTENSION) == action.disableDigits;
                         SendDlgItemMessageW(general, IDC_WANXIANG_EXTENSION, BM_CLICK, 0, 0);
                         CheckDlgButton(general, IDC_MUTE_ERRORS, BST_UNCHECKED);
                         PropSheet_SetCurSel(dialog, nullptr, 1);
                         auto keys = PropSheet_GetCurrentPageHwnd(dialog);
                         action.observed &= IsDlgButtonChecked(keys, IDC_NO_SHIFT_SELECTION) == BST_CHECKED;
                         SendDlgItemMessageW(keys, IDC_COMMA_SELECTION, BM_CLICK, 0, 0);
                         SendDlgItemMessageW(keys, IDC_COMMA_PERIOD, BM_CLICK, 0, 0);
                         action.observed &= !IsDlgButtonChecked(keys, IDC_COMMA_SELECTION);
                         if (!action.disableDigits)
                         {
                             SendDlgItemMessageW(keys, IDC_COMMA_SELECTION, BM_CLICK, 0, 0);
                         }
                         for (const auto control : {IDC_CHINESE_NUMBERS, IDC_MINUS_EQUALS, IDC_QUICK_ENGLISH,
                                                    IDC_PUNCTUATION_SELECTION, IDC_CAPITAL_ENGLISH})
                         {
                             CheckDlgButton(keys, control, BST_CHECKED);
                         }
                         if (action.disableDigits)
                         {
                             CheckDlgButton(keys, IDC_NO_DIGIT_SELECTION, BST_CHECKED);
                             CheckDlgButton(keys, IDC_NO_SHIFT_SELECTION, BST_UNCHECKED);
                         }
                         PropSheet_SetCurSel(dialog, nullptr, 2);
                         auto ui = PropSheet_GetCurrentPageHwnd(dialog);
                         action.observed &=
                             GetDlgItemInt(ui, IDC_FIRST_PAGE, nullptr, FALSE) == (action.disableDigits ? 3u : 6u) &&
                             !!IsWindowEnabled(GetDlgItem(ui, IDC_FIRST_PAGE)) != action.disableDigits &&
                             SendDlgItemMessageW(ui, IDC_STYLES, LB_GETCOUNT, 0, 0) > 0;
                         CheckRadioButton(ui, IDC_LAYOUT, IDC_LAYOUT2, IDC_LAYOUT);
                         PropSheet_SetCurSel(dialog, nullptr, 3);
                         auto table = PropSheet_GetCurrentPageHwnd(dialog);
                         action.observed &= GetDlgItem(table, IDC_ADVANCED) &&
                                            GetWindowTextLengthW(GetDlgItem(table, IDC_STATS)) > 0 &&
                                            IsDlgButtonChecked(table, IDC_ORDER);
                         bool advanced = false;
                         SUBCLASSPROC observe = [](HWND page, UINT message, WPARAM key, LPARAM param, UINT_PTR,
                                                   DWORD_PTR data) -> LRESULT
                         {
                             if (message == WM_INITMENUPOPUP)
                             {
                                 auto menu = reinterpret_cast<HMENU>(key);
                                 wchar_t label[32]{};
                                 GetMenuStringW(menu, 4, label, ARRAYSIZE(label), MF_BYPOSITION);
                                 *reinterpret_cast<bool*>(data) =
                                     GetMenuItemCount(menu) == 5 && std::wstring_view(label) == L"导入常用字表…";
                                 PostMessageW(page, WM_CANCELMODE, 0, 0);
                             }
                             if (message == WM_CANCELMODE)
                             {
                                 EndMenu();
                             }
                             return DefSubclassProc(page, message, key, param);
                         };
                         if (SetWindowSubclass(table, observe, 1, reinterpret_cast<DWORD_PTR>(&advanced)))
                         {
                             SendDlgItemMessageW(table, IDC_ADVANCED, BM_CLICK, 0, 0);
                             RemoveWindowSubclass(table, observe, 1);
                         }
                         action.observed &= advanced;
                         PropSheet_PressButton(dialog, action.apply ? PSBTN_OK : PSBTN_CANCEL);
                     }),
            "set timer to interact with modal settings");
    SendMessageW(status, WM_COMMAND, ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::Settings), 0);
    KillTimer(host, timerId);
    RemovePropW(host, L"MinusIME test settings");
    require(action.observed,
            "settings opens with the defaults and constrains candidate count when digits are disabled");
}

void exercise(const ime::Profile& profile, GetFactory getFactory, ITfThreadMgr* thread, TfClientId client, DWORD flags)
{
    const HWND host = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 300, nullptr, nullptr, nullptr, nullptr);
    require(host != nullptr, "create text store window");
    struct HostWindow
    {
        HWND host;
        ~HostWindow()
        {
            DestroyWindow(host);
        }
    } hostWindow{host};
    TextStore store(host);
    ComPtr<ITfDocumentMgr> document;
    check(thread->CreateDocumentMgr(&document), "CreateDocumentMgr");
    ComPtr<ITfContext> context;
    TfEditCookie cookie = 0;
    check(document->CreateContext(client, 0, &store, &context, &cookie), "CreateContext");
    check(document->Push(context.Get()), "Push");
    check(thread->SetFocus(document.Get()), "SetFocus");

    ComPtr<IClassFactory> factory;
    check(getFactory(profile.clsid, IID_PPV_ARGS(&factory)), "DllGetClassObject");
    ComPtr<ITfTextInputProcessorEx> tip;
    check(factory->CreateInstance(nullptr, IID_PPV_ARGS(&tip)), "CreateInstance");
    TestThread testThread(thread);
    testThread.drawInHost = (flags & TF_TMAE_UIELEMENTENABLEDONLY) != 0;
    require(tip->ActivateEx(&testThread, client, TF_TMAE_SECUREMODE) == E_NOTIMPL, "secure mode stays disabled");
    check(tip->ActivateEx(&testThread, client, flags), "activate TIP");
    struct Activation {
        ITfTextInputProcessorEx* tip;
        ~Activation() { tip->Deactivate(); }
    } activation{tip.Get()};
    const auto& keys = testThread.keys;
    require(keys != nullptr, "TIP advised a key event sink");
    check(keys->OnSetFocus(TRUE), "give keyboard sink focus");
    if (testThread.drawInHost)
    {
        BOOL eaten = FALSE;
        check(keys->OnKeyDown(context.Get(), 'A', 0, &eaten), "compose in UI-less mode");
        auto& list = testThread.candidates;
        require(eaten && list && testThread.updates, "host gets candidate UI updates");
        BOOL shown = TRUE;
        check(list->IsShown(&shown), "query UI-less visibility");
        require(!shown && !popupWithText(L"中  半") && !popupWithText(L"1. "), "host owns candidate rendering");
        UINT count{}, index{}, pages{};
        check(list->GetCount(&count), "count candidates");
        check(list->GetSelection(&index), "read selection");
        check(list->GetPageIndex(nullptr, 0, &pages), "count pages");
        require(count > 1 && pages > 0 && !index, "first candidate initially selected");
        UINT hostPages[]{0, 1};
        check(list->SetPageIndex(hostPages, 2), "host chooses page boundaries");
        BSTR first{};
        check(list->GetString(0, &first), "read first candidate");
        std::wstring expected(first);
        SysFreeString(first);
        check(keys->OnKeyDown(context.Get(), VK_DOWN, 0, &eaten), "move highlight");
        check(list->GetSelection(&index), "read moved selection");
        UINT page{};
        check(list->GetCurrentPage(&page), "read host page");
        require(page == 1, "host pagination survives a selection change");
        require(index == 1 && testThread.updates >= 2, "host tracks the keyboard selection");
        check(keys->OnKeyDown(context.Get(), VK_UP, 0, &eaten), "restore highlight");
        check(keys->OnKeyDown(context.Get(), VK_SPACE, 0, &eaten), "commit host selection");
        require(store.text == expected && !list, "commit ends UI and matches host text");
        check(document->Pop(TF_POPF_ALL), "Pop");
        return;
    }
    ComPtr<ITfDisplayAttributeProvider> provider;
    check(tip.As(&provider), "query display attribute provider");
    ComPtr<IEnumTfDisplayAttributeInfo> attributes;
    check(provider->EnumDisplayAttributeInfo(&attributes), "enumerate preedit style");
    ComPtr<ITfDisplayAttributeInfo> info;
    check(attributes->Next(1, &info, nullptr), "read preedit style");
    TF_DISPLAYATTRIBUTE style{};
    check(info->GetAttributeInfo(&style), "read underline");
    require(style.bAttr == TF_ATTR_INPUT && style.lsStyle == TF_LS_DOT, "mark unconverted input");
    ComPtr<ITfLangBarItemMgr> bar;
    check(thread->QueryInterface(IID_PPV_ARGS(&bar)), "query language bar");
    ComPtr<ITfLangBarItem> item;
    check(bar->GetItem(GUID_LBI_INPUTMODE, &item), "find input indicator");
    require(item != nullptr, "input indicator is installed");
    ComPtr<ITfLangBarItemButton> mode;
    check(item.As(&mode), "query mode button");
    HICON icon{};
    check(mode->GetIcon(&icon), "render mode icon");
    DestroyIcon(icon);
    ComPtr<ITfCompartmentMgr> compartments;
    check(thread->QueryInterface(IID_PPV_ARGS(&compartments)), "open thread compartments");
    ComPtr<ITfCompartment> open, conversion;
    check(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, &open), "open state");
    check(compartments->GetCompartment(GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, &conversion),
          "conversion state");
    check(mode->OnClick(TF_LBI_CLK_LEFT, {}, nullptr), "toggle English from input indicator");
    VARIANT value{};
    check(open->GetValue(&value), "read English mode");
    require(value.vt == VT_I4 && value.lVal == 0 && popupWithText(L"英  半"), "tray updates status and open state");
    value.lVal =
        TF_CONVERSIONMODE_NATIVE | TF_CONVERSIONMODE_FULLSHAPE | TF_CONVERSIONMODE_SYMBOL | TF_CONVERSIONMODE_ROMAN;
    check(conversion->SetValue(client, &value), "request full-width Chinese from host");
    require(popupWithText(L"中  全"), "host conversion state reaches the skin");
    value.lVal &= ~TF_CONVERSIONMODE_FULLSHAPE;
    check(conversion->SetValue(client, &value), "restore half-width");
    value.lVal = 0;
    check(open->SetValue(client, &value), "host closes Chinese input");
    check(conversion->GetValue(&value), "read synchronized conversion state");
    require(!(value.lVal & TF_CONVERSIONMODE_NATIVE) && (value.lVal & TF_CONVERSIONMODE_ROMAN),
            "closing clears native mode and preserves unrelated conversion bits");
    value.lVal = 1;
    check(open->SetValue(client, &value), "host restores Chinese input");
    HWND status = popupWithText(L"中  半  。，  皮");
    require(status && GetWindow(status, GW_OWNER) == host, "status shows four initial modes");
    {
        using Labels = std::vector<std::wstring>;
        Labels labels;
        SUBCLASSPROC observe = [](HWND window, UINT message, WPARAM key, LPARAM param, UINT_PTR,
                                  DWORD_PTR data) -> LRESULT
        {
            if (message == WM_INITMENUPOPUP)
            {
                const auto menu = reinterpret_cast<HMENU>(key);
                const auto submenu = GetSubMenu(menu, GetMenuItemCount(menu) - 1);
                for (int i = 0; i < GetMenuItemCount(submenu); ++i)
                {
                    wchar_t label[32]{};
                    GetMenuStringW(submenu, i, label, ARRAYSIZE(label), MF_BYPOSITION);
                    reinterpret_cast<Labels*>(data)->emplace_back(label);
                }
                PostMessageW(window, WM_CANCELMODE, 0, 0);
            }
            if (message == WM_CANCELMODE)
            {
                EndMenu();
            }
            return DefSubclassProc(window, message, key, param);
        };
        require(SetWindowSubclass(status, observe, 1, reinterpret_cast<DWORD_PTR>(&labels)), "observe dictionary menu");
        SendMessageW(status, WM_RBUTTONUP, 0, 0);
        RemoveWindowSubclass(status, observe, 1);
        const auto expected = profile.scheme == ime::Scheme::Pinyin
                                  ? Labels{L"Rime拼音", L"QQ拼音", L"搜狗拼音", L"百度拼音", L"万象拼音", L"雾凇拼音"}
                                  : Labels{L"Rime 86五笔",     L"QQ 86五笔",       L"搜狗 86五笔",     L"百度 86五笔",
                                           L"极点 86五笔",     L"Rime 98五笔",     L"QQ 98五笔",       L"搜狗 98五笔",
                                           L"百度 98五笔",     L"极点 98五笔",     L"Rime 新世纪五笔", L"QQ 新世纪五笔",
                                           L"搜狗 新世纪五笔", L"百度 新世纪五笔", L"极点 新世纪五笔"};
        require(labels == expected, "base dictionary menu shows full names for the active scheme");
    }
    ComPtr<ITfThreadFocusSink> threadFocus;
    check(tip.As(&threadFocus), "query TIP thread focus sink");
    const auto restoreFocus = [&]
    {
        check(thread->SetFocus(document.Get()), "restore document focus after a dialog");
        check(threadFocus->OnSetThreadFocus(), "restore thread focus after a dialog");
        check(keys->OnSetFocus(TRUE), "restore keyboard focus after a dialog");
    };
    {
        struct DictionaryDialog
        {
            std::wstring title;
            int index;
            bool observed{};
        } state{std::wstring(profile.chinese) + L"设置", profile.scheme == ime::Scheme::Pinyin ? 7 : 4};
        require(SetPropW(host, L"MinusIME test dictionaries", &state), "attach the dictionary dialog test state");
        constexpr UINT_PTR timer = 2;
        require(SetTimer(host, timer, 10,
                         [](HWND owner, UINT, UINT_PTR, DWORD)
                         {
                             auto& state =
                                 *static_cast<DictionaryDialog*>(GetPropW(owner, L"MinusIME test dictionaries"));
                             const auto dialog = popupWithText(state.title.c_str());
                             if (dialog)
                             {
                                 PropSheet_SetCurSel(dialog, nullptr, state.index);
                                 auto page = PropSheet_GetCurrentPageHwnd(dialog);
                                 state.observed =
                                     GetWindow(dialog, GW_OWNER) == owner && GetDlgItem(page, IDC_CELL_DICTIONARIES) &&
                                     GetDlgItem(page, IDC_CELL_IMPORT) && GetDlgItem(page, IDC_CELL_REMOVE) &&
                                     !IsWindowEnabled(GetDlgItem(page, IDC_CELL_REMOVE)) && !GetDlgItem(page, IDCANCEL);
                                 PropSheet_PressButton(dialog, PSBTN_CANCEL);
                             }
                         }),
                "set timer to inspect the dictionary tab");
        SendMessageW(status, WM_COMMAND, ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::Settings), 0);
        KillTimer(host, timer);
        RemovePropW(host, L"MinusIME test dictionaries");
        require(state.observed, "settings includes the dictionary tab for this scheme");
    }
    restoreFocus();
    status = popupWithText(L"中  半  。，  皮");
    require(status && GetWindow(status, GW_OWNER) == host, "status returns from dictionary management");
    RECT original{};
    RECT clientRect{};
    require(GetWindowRect(status, &original) && GetClientRect(status, &clientRect), "status rectangle");
    const int centerX = clientRect.right / 2;
    const int centerY = clientRect.bottom / 2;
    const int distance = MulDiv(40, GetDpiForWindow(status), 96);
    SendMessageW(status, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(centerX, centerY));
    SendMessageW(status, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(centerX - distance, centerY - distance));
    SendMessageW(status, WM_LBUTTONUP, 0, MAKELPARAM(centerX, centerY));
    RECT dragged{};
    require(GetWindowRect(status, &dragged) && dragged.left == original.left - distance &&
                dragged.top == original.top - distance,
            "left-button drag moves status");
    require(popupWithText(L"中  半  。，  皮") == status, "drag does not activate a button");
    check(keys->OnSetFocus(FALSE), "remove keyboard sink focus");
    check(keys->OnSetFocus(TRUE), "restore keyboard sink focus");
    const auto click = [&](ime::StatusButton button) {
        SendMessageW(status, WM_COMMAND, ime::statusCommandFirst + static_cast<UINT>(button), 0);
    };
    click(ime::StatusButton::Horizontal);
    require(popupWithText(L"中  半  。，  皮") == status, "horizontal layout leaves the four buttons in place");
    RECT updated{};
    require(GetWindowRect(status, &updated) && EqualRect(&dragged, &updated),
            "status keeps its dragged position after focus and button changes");
    click(ime::StatusButton::Language);
    require(popupWithText(L"英  半  。，  皮") == status, "status switches to English mode");
    BOOL eaten = TRUE;
    check(keys->OnTestKeyDown(context.Get(), 'A', 0, &eaten), "English OnTestKeyDown");
    require(!eaten, "English mode passes letters to the application");
    click(ime::StatusButton::Language);
    const auto key = [&](WPARAM vk) {
        BOOL eaten = FALSE;
        check(keys->OnTestKeyDown(context.Get(), vk, 0, &eaten), "OnTestKeyDown");
        require(eaten, "key should be offered to the TIP");
        check(keys->OnKeyDown(context.Get(), vk, 0, &eaten), "OnKeyDown");
        require(eaten, "TIP should consume the key");
    };
    const auto shortcut = [&](int modifier, WPARAM vk)
    {
        BYTE state[256]{};
        state[modifier] = 0x80;
        require(SetKeyboardState(state), "hold shortcut modifier");
        check(keys->OnKeyDown(context.Get(), modifier, 0, &eaten), "press shortcut modifier");
        key(vk);
        check(keys->OnKeyDown(context.Get(), vk, 1L << 30, &eaten), "repeat shortcut");
        require(eaten, "shortcut repeat is consumed");
        check(keys->OnKeyUp(context.Get(), vk, 0, &eaten), "release shortcut key");
        require(eaten, "shortcut key release is consumed");
        state[modifier] = 0;
        require(SetKeyboardState(state), "reset shortcut modifier");
        check(keys->OnKeyUp(context.Get(), modifier, 0, &eaten), "release shortcut modifier");
    };
    using Source = ime::BaseDictionarySource;
    const auto checkDictionary = [&](Source source, std::string_view code, std::wstring_view candidate)
    {
        click(ime::dictionaryButton(source));
        for (const char letter : code)
        {
            key(letter);
        }
        require(popupWithText(candidate), "select the base dictionary and display its first candidate");
        key(VK_ESCAPE);
    };
    if (profile.scheme == ime::Scheme::Pinyin)
    {
        checkDictionary(Source::Wanxiang, "XINZHISHENGCHANLI", L"1. 新质生产力");
        checkDictionary(Source::RimeIce, "BIANYIHUANJING", L"1. 编译环境");
        click(ime::dictionaryButton(Source::Rime));
        key('W');
        require(store.text == L"w", "pinyin preedit");
        key('O');
        require(store.text == L"wo", "pinyin updated preedit");
    }
    else
    {
        checkDictionary(Source::Rime98, "TRNY", L"1. 我");
        checkDictionary(Source::JidianXsj, "TRXY", L"1. 我");
        checkDictionary(Source::Jidian, "AAUJ", L"1. 工单");
        click(ime::dictionaryButton(Source::Rime));
        key('Q');
        require(store.text == L"q", "wubi preedit");
    }
    key(VK_SPACE);
    require(store.text == L"我", "Chinese text committed through TSF");
    key('A');
    require(store.text == L"我a", "new text preserves committed text");
    const HWND candidates = popupWithText(L"7. 想");
    require(candidates != nullptr, "horizontal layout shows a prediction after the normal candidates");
    require(!popupWithText(L"\r\n联想\r\n"), "predictions have no heading");
    constexpr auto settingsKey = L"Software\\MinusIME\\Settings";
    const auto settingsName = profile.scheme == ime::Scheme::Pinyin ? L"PinyinV2" : L"WubiV2";
    const auto savedSettings = [&]
    {
        DWORD size{};
        require(RegGetValueW(HKEY_CURRENT_USER, settingsKey, settingsName, RRF_RT_REG_BINARY, nullptr, nullptr,
                             &size) == ERROR_SUCCESS,
                "layout menu saves the scheme settings");
        std::vector<BYTE> data(size);
        require(RegGetValueW(HKEY_CURRENT_USER, settingsKey, settingsName, RRF_RT_REG_BINARY, nullptr, data.data(),
                             &size) == ERROR_SUCCESS,
                "read saved layout");
        return data;
    };
    const auto horizontal = savedSettings();
    RECT wide{}, tall{};
    require(GetClientRect(candidates, &wide), "measure horizontal candidates");
    click(ime::StatusButton::Vertical);
    require(savedSettings() != horizontal && GetClientRect(candidates, &tall) && tall.bottom > wide.bottom,
            "vertical layout is saved and immediately relayouts the active composition");
    require(popupWithText(L"中  半  。，  皮") == status && popupWithText(L"7. 想") == candidates &&
                !popupWithText(L"\r\n联想\r\n"),
            "vertical layout preserves the candidates and omits the heading");
    shortcut(VK_SHIFT, VK_SPACE);
    require(popupWithText(L"中  全  。，  皮") == status && store.text == L"我a" &&
                popupWithText(L"7. 想") == candidates,
            "Shift+Space toggles width once without selecting a candidate");
    key(VK_ESCAPE);
    require(store.text == L"我", "cancel removes only the preedit");
    require(RegSetKeyValueW(HKEY_CURRENT_USER, settingsKey, settingsName, REG_BINARY, horizontal.data(),
                            static_cast<DWORD>(horizontal.size() - (profile.scheme == ime::Scheme::Wubi ? 1 : 0))) ==
                ERROR_SUCCESS,
            "reload horizontal layout including the previous WubiV2 format");
    check(threadFocus->OnSetThreadFocus(), "reload layout on thread focus");
    require(popupWithText(L"中  全  。，  皮") == status, "reloading only the layout preserves temporary full width");
    shortcut(VK_SHIFT, VK_SPACE);
    require(popupWithText(L"中  半  。，  皮") == status, "Shift+Space restores half width");
    key('A');
    RECT restored{};
    require(GetClientRect(popupWithText(L"7. 想"), &restored) && EqualRect(&wide, &restored),
            "returning to this host picks up the saved horizontal layout");
    key(VK_ESCAPE);
    click(ime::StatusButton::Vertical);
    const char* overlap = profile.scheme == ime::Scheme::Pinyin ? "XIANG" : "SHN";
    for (const char* letter = overlap; *letter; ++letter)
    {
        key(*letter);
    }
    require(popupWithText(L". 想") && !popupWithText(L"7. 想"), "skip a prediction already in the main candidates");
    key(VK_ESCAPE);
    store.rejectWrites = true;
    BOOL rejected = TRUE;
    check(keys->OnKeyDown(context.Get(), 'A', 0, &rejected), "reject the first preedit write");
    require(!rejected && store.text == L"我", "failed first write leaves the document unchanged");
    store.rejectWrites = false;
    key('A');
    require(store.text == L"我a", "a new composition starts after a rejected first write");
    store.rejectWrites = true;
    check(keys->OnSetFocus(FALSE), "fail to clear preedit on focus loss");
    require(store.text == L"我a", "failed cleanup does not remove the preedit");
    store.rejectWrites = false;
    check(keys->OnSetFocus(TRUE), "restore focus after failed cleanup");
    check(keys->OnTestKeyDown(context.Get(), VK_SHIFT, 0, &rejected), "retry pending preedit cleanup");
    require(store.text == L"我", "pending preedit is removed once writes resume");
    if (profile.scheme == ime::Scheme::Pinyin) {
        for (const char* letter = "ZHD"; *letter; ++letter)
            key(*letter);
        require(popupWithText(L"知道") != nullptr, "abbreviated pinyin appears on the first page");
        key(VK_ESCAPE);
        for (const char* letter = "PINYINS"; *letter; ++letter)
            key(*letter);
        require(popupWithText(L"1. 拼音") != nullptr, "candidate menu stays visible at pinyins");
        key('H');
        require(popupWithText(L"1. 拼音") != nullptr, "candidate menu stays visible at pinyinsh");
        key('U');
        require(popupWithText(L"拼音书") != nullptr, "candidate menu shows the completed phrase");
        key(VK_ESCAPE);
    }
    const auto period = VkKeyScanW(L'.');
    require(period >= 0 && HIBYTE(period) == 0, "keyboard has an unmodified period key");
    check(keys->OnTestKeyDown(context.Get(), '2', 0, &eaten), "default half-width digit OnTestKeyDown");
    require(!eaten, "default half-width mode passes digits to the host");
    key(LOBYTE(period));
    require(store.text == L"我。", "default Chinese punctuation commits an ideographic period");
    click(ime::StatusButton::Width);
    require(popupWithText(L"中  全  。，  皮") == status, "status switches to full-width mode");
    key('2');
    require(store.text == L"我。２", "full-width number in Chinese mode");
    click(ime::StatusButton::Language);
    key('A');
    key(VK_SPACE);
    require(store.text == L"我。２ａ　", "full-width letter and space in English mode");
    click(ime::StatusButton::Width);
    eaten = TRUE;
    check(keys->OnTestKeyDown(context.Get(), 'A', 0, &eaten), "half-width English OnTestKeyDown");
    require(!eaten && popupWithText(L"英  半  。，  皮") == status, "half-width mode restores literal letters");
    click(ime::StatusButton::Punctuation);
    check(keys->OnTestKeyDown(context.Get(), LOBYTE(period), 0, &eaten), "English punctuation OnTestKeyDown");
    require(!eaten && popupWithText(L"英  半  .,  皮") == status, "English punctuation passes the period to the host");
    shortcut(VK_CONTROL, VK_OEM_PERIOD);
    require(popupWithText(L"英  半  。，  皮") == status && store.text == L"我。２ａ　",
            "Ctrl+period toggles punctuation once without inserting text in English mode");
    shortcut(VK_CONTROL, VK_OEM_PERIOD);
    require(popupWithText(L"英  半  .,  皮") == status, "Ctrl+period restores English punctuation");

    const bool wubi = profile.scheme == ime::Scheme::Wubi;
    click(ime::StatusButton::Language);
    changeSettings(host, wubi, false);
    restoreFocus();
    check(keys->OnTestKeyDown(context.Get(), '1', 0, &eaten), "cancel settings");
    require(!eaten, "cancel preserves disabled Chinese number conversion");
    if (!wubi)
    {
        const auto typePhrase = [&]
        {
            for (char ch : std::string_view("PINYINJIANJIAN"))
            {
                key(ch);
            }
        };
        typePhrase();
        require(popupWithText(L"1. 拼音渐渐") && popupWithText(L"2. 拼音"), "offer the sentence and its prefix");
        key(VK_NEXT);
        require(popupWithText(L". 拼音减减"), "offer the doubled character as a full sentence before learning");
        key(VK_PRIOR);
        key('2');
        require(store.text.ends_with(L"拼音jianjian") && popupWithText(L"拼音jianjian") && popupWithText(L"1. 渐渐"),
                "keep the selected prefix in the preedit and decode only the tail");
        key(VK_BACK);
        require(store.text.ends_with(L"pinyinjianjian"), "backspace restores the previous reading");
        key('2');
        key(VK_ESCAPE);
        require(store.text == L"我。２ａ　", "cancel the whole composition including selected words");

        typePhrase();
        key('2');
        const auto selectJian = [&]
        {
            for (int page = 0; page < 3; ++page)
            {
                for (int i = 1; i <= 6; ++i)
                {
                    if (popupWithText(std::to_wstring(i) + L". 减"))
                    {
                        key('0' + i);
                        return;
                    }
                }
                key(VK_NEXT);
            }
            require(false, "find the single character on the candidate pages");
        };
        selectJian();
        require(store.text.ends_with(L"拼音减jian") && popupWithText(L"拼音减jian"), "consume one repeated syllable");
        selectJian();
        require(store.text.ends_with(L"拼音减减"), "commit all three parts together");
        typePhrase();
        require(popupWithText(L"1. 拼音减减"), "pin the new phrase on the next full spelling");
        key(VK_ESCAPE);
    }
    for (const char* letter = wubi ? "TRSH" : "WOXIANG"; *letter; ++letter)
    {
        key(*letter);
    }
    key(VK_SPACE);
    require(store.text.ends_with(L"我想"), "commit a dictionary phrase as one candidate");
    for (const char* letter = wubi ? "ZZBD" : "A"; *letter; ++letter)
    {
        key(*letter);
    }
    require(popupWithText(L"7. 回家") && popupWithText(L"8. 学习"), "recall successors of a committed phrase");
    if (wubi)
    {
        require(popupWithText(L"1. “”"), "zzbd starts with double quotes");
        shortcut(VK_CONTROL, '7');
        require(popupWithText(L"1. “”"), "a prediction slot cannot promote a hidden exact match");
        shortcut(VK_CONTROL, '2');
        require(popupWithText(L"1. ‘’"), "promote the visible second exact match");
    }
    key(VK_ESCAPE);
    for (const char* letter = wubi ? "KHWX" : "ZHONGHUA"; *letter; ++letter)
    {
        key(*letter);
    }
    key(VK_SPACE);
    require(store.text.ends_with(L"中华"), "commit a wiki context");
    key('A');
    require(popupWithText(L"7. 人民"), "show the mapped bigram in the candidate window");
    key('7');
    key('A');
    require(popupWithText(L"7. 共和国"), "continue the mapped prediction after selection");
    key('7');
    require(store.text.ends_with(L"中华人民共和国"), "commit predicted words without the typed keys");
    const auto tapShift = [&](WPARAM side)
    {
        key(side);
        check(keys->OnKeyUp(context.Get(), side, 0, &eaten), "release Shift");
        require(eaten, "Shift release is consumed");
    };
    if (wubi)
    {
        tapShift(VK_LSHIFT);
        require(popupWithText(L"英  半  .,  皮") == status, "Wubi defaults to Shift for English");
        tapShift(VK_RSHIFT);
        require(popupWithText(L"中  半  .,  皮") == status, "right Shift restores Chinese");
        click(ime::StatusButton::Punctuation);
        tapShift(VK_RSHIFT);
        check(keys->OnTestKeyDown(context.Get(), LOBYTE(period), 0, &eaten), "test period in temporary English");
        check(conversion->GetValue(&value), "read temporary English mode");
        require(!eaten && !(value.lVal & TF_CONVERSIONMODE_SYMBOL) && popupWithText(L"英  半  .,  皮") == status,
                "Shift temporarily switches Chinese punctuation to English");
        tapShift(VK_LSHIFT);
        check(conversion->GetValue(&value), "read restored Chinese mode");
        require((value.lVal & TF_CONVERSIONMODE_SYMBOL) && popupWithText(L"中  半  。，  皮") == status,
                "Shift restores the original Chinese punctuation");
        key(LOBYTE(period));
        require(store.text.ends_with(L"。"), "restored Chinese punctuation commits an ideographic period");
        click(ime::StatusButton::Punctuation);
        click(ime::StatusButton::Language);
        tapShift(VK_LSHIFT);
        require(popupWithText(L"中  半  。，  皮") == status, "Shift from English uses Chinese punctuation");
        tapShift(VK_RSHIFT);
        require(popupWithText(L"英  半  .,  皮") == status, "Shift restores the original English punctuation");
        click(ime::StatusButton::Language);
        for (const auto side : {VK_LSHIFT, VK_RSHIFT})
        {
            const auto start = store.text.size();
            key('A');
            wchar_t rows[1024]{};
            require(GetWindowTextW(popupWithText(L"3. "), rows, ARRAYSIZE(rows)), "read Wubi candidates");
            tapShift(side);
            const auto label = (side == VK_LSHIFT ? L"2. " : L"3. ") + store.text.substr(start);
            require(std::wstring_view(rows).contains(label + L"\r\n") && popupWithText(L"中  半  .,  皮") == status,
                    "Wubi Shift selects the second or third candidate without switching language");
        }
        changeSettings(host, true, true);
        restoreFocus();
        for (const char letter : std::string_view("GYWJ"))
        {
            key(letter);
        }
        require(popupWithText(L"1. 平方公里"), "enable the Wanxiang extension through the Wubi settings page");
        key(VK_ESCAPE);
        checkDictionary(Source::Rime98, "RWLD", L"1. 白俄罗斯");
        checkDictionary(Source::JidianXsj, "RWLA", L"1. 白俄罗斯");
        checkDictionary(Source::Rime, "RWLA", L"1. 白俄罗斯");
        click(ime::StatusButton::Punctuation);
        for (auto mark : {L',', L'.'})
        {
            key('1');
            key('2');
            key('3');
            key(LOBYTE(VkKeyScanW(mark)));
            require(store.text.ends_with(mark == L',' ? L"123，" : L"123。"),
                    "comma selection leaves numbers and punctuation intact");
        }
        click(ime::StatusButton::Punctuation);
    }
    changeSettings(host, wubi, true, wubi);
    restoreFocus();
    const auto configured = savedSettings();
    click(ime::StatusButton::Horizontal);
    if (!wubi)
    {
        click(ime::StatusButton::Vertical);
    }
    require(savedSettings() == configured, "layout menu preserves custom settings and Wubi single-line mode");
    const auto beforeNumbers = store.text;
    for (const auto digit : {'1', '2', '3'})
    {
        key(digit);
    }
    require(popupWithText(L"一二三") && popupWithText(L"一百二十三") && popupWithText(L"壹佰贰拾叁"),
            "Chinese number composition shows conversion choices");
    if (!wubi)
    {
        key(VK_LSHIFT);
        require(store.text == beforeNumbers + L"123", "Shift waits for release before selecting");
        check(keys->OnKeyUp(context.Get(), VK_LSHIFT, 0, &eaten), "release Shift to select the second candidate");
        require(eaten && store.text == beforeNumbers + L"一百二十三", "left Shift chooses the second candidate");
    }
    else
    {
        tapShift(VK_LSHIFT);
        require(store.text == beforeNumbers + L"123" && popupWithText(L"英  半  .,  皮") == status,
                "disabling Wubi Shift selection keeps language switching and commits the raw code");
        tapShift(VK_RSHIFT);
    }
    key('A');
    require(popupWithText(wubi ? L"1/" : L"5. ") && !popupWithText(L"6. "), "configured candidate page size");
    key(VK_TAB);
    require(popupWithText(L"2/"), "Tab advances the candidate page");
    key(LOBYTE(VkKeyScanW(L'-')));
    require(popupWithText(L"1/"), "minus returns to the previous page");
    key(LOBYTE(period));
    require(popupWithText(L"2/"), "period advances the candidate page");
    BYTE shifted[256]{};
    shifted[VK_SHIFT] = 0x80;
    require(SetKeyboardState(shifted), "set Shift for reverse Tab");
    key(VK_TAB);
    shifted[VK_SHIFT] = 0;
    require(SetKeyboardState(shifted), "reset Shift after reverse Tab");
    require(popupWithText(L"1/"), "Shift+Tab goes back a candidate page");
    key(LOBYTE(VkKeyScanW(L';')));
    require(!store.text.ends_with(L"a") && !store.text.ends_with(L";"), "semicolon selects a composition candidate");
    if (wubi)
    {
        const auto before = store.text;
        key(LOBYTE(VkKeyScanW(L';')));
        key('A');
        key('B');
        key(VK_RETURN);
        require(store.text == before + L"ab", "semicolon starts quick English outside a composition");
        shifted[VK_SHIFT] = 0x80;
        require(SetKeyboardState(shifted), "uppercase English initial");
        key('H');
        shifted[VK_SHIFT] = 0;
        require(SetKeyboardState(shifted), "release uppercase initial");
        key('I');
        key(VK_SPACE);
        require(store.text == before + L"abHi", "uppercase starts quick English");
    }
    if (!wubi)
    {
        shortcut(VK_CONTROL, VK_OEM_PERIOD);
        require(popupWithText(L"中  半  .,  皮") == status, "Ctrl+period suppresses the Ctrl language switch");
        key(VK_LCONTROL);
        check(keys->OnKeyUp(context.Get(), VK_LCONTROL, 0, &eaten), "release Ctrl");
        check(keys->OnTestKeyDown(context.Get(), 'A', 0, &eaten), "test English after Ctrl");
        require(!eaten, "Ctrl toggles English");
        key(VK_RCONTROL);
        check(keys->OnKeyUp(context.Get(), VK_RCONTROL, 0, &eaten), "release right Ctrl");
        key('V');
        key('A');
        key(VK_SPACE);
        key('B');
        key(VK_RETURN);
        require(store.text.ends_with(L"a b"), "V input accepts spaces and drops the prefix");
        for (char ch : std::string_view("LIHAO"))
        {
            key(ch);
        }
        require(popupWithText(L"你好"), "the dialog enabled n/l fuzzy matching");
        key(VK_ESCAPE);
        key('N');
        key('I');
        key(VK_TAB);
        key('P');
        key('S');
        require(popupWithText(L"你") && !popupWithText(L"泥"), "filter ni by its first two strokes");
        key(VK_ESCAPE);
        for (char ch : std::string_view("OSZ"))
        {
            key(ch);
        }
        key('1');
        require(popupWithText(L"①") && store.text.ends_with(L"①osz"), "repeat a symbol group");
        key(VK_ESCAPE);
        key('A');
        key(LOBYTE(VkKeyScanW(L']')));
        require(popupWithText(L"2/") && popupWithText(L"4. ") && !popupWithText(L"5. "), "other-page capacity");
        key(VK_ESCAPE);
    }
    check(document->Pop(TF_POPF_ALL), "Pop");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 2 && argc != 3)
    {
        return 2;
    }
    try {
        checkOnlineResources();
        SettingsRegistry registry;
        registry.isolateLearning();
        check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "CoInitializeEx");
        struct Apartment {
            ~Apartment() { CoUninitialize(); }
        } apartment;
        const HMODULE dll = LoadLibraryW(argv[1]);
        require(dll != nullptr, "load the built DLL");
        const auto getFactory = std::bit_cast<GetFactory>(GetProcAddress(dll, "DllGetClassObject"));
        const auto canUnload = std::bit_cast<CanUnload>(GetProcAddress(dll, "DllCanUnloadNow"));
        require(getFactory && canUnload && GetProcAddress(dll, "DllRegisterServer") &&
                    GetProcAddress(dll, "DllUnregisterServer"),
                "COM exports");
        ComPtr<ITfThreadMgrEx> thread;
        check(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&thread)),
              "open TSF thread manager");
        TfClientId client = TF_CLIENTID_NULL;
        check(thread->ActivateEx(&client, TF_TMAE_NOACTIVATETIP), "activate TSF thread");
        BYTE neutral[256]{};
        require(SetKeyboardState(neutral), "neutral thread keyboard state");
        {
            for (const auto& profile : ime::profiles)
            {
                if (argc == 3 && std::wstring_view(argv[2]) != profile.english)
                {
                    ComPtr<IClassFactory> factory;
                    require(getFactory(profile.clsid, IID_PPV_ARGS(&factory)) == CLASS_E_CLASSNOTAVAILABLE && !factory,
                            "standalone DLL rejects the other input method");
                    continue;
                }
                for (int size : {16, 20, 24, 32, 40, 48})
                {
                    HICON icon{};
                    require(PrivateExtractIconsW(argv[1], static_cast<int>(profile.scheme), size, size, &icon, nullptr,
                                                 1, 0) == 1 &&
                                icon,
                            "extract the profile icon by its TSF index");
                    DestroyIcon(icon);
                }
                // Exercise both schemes in COM-less hosts as well as normal desktop hosts.
                exercise(profile, getFactory, thread.Get(), client, argc == 3 ? TF_TMAE_COMLESS : 0);
                exercise(profile, getFactory, thread.Get(), client,
                         TF_TMAE_UIELEMENTENABLEDONLY | TF_TMF_IMMERSIVEMODE);
            }
        }
        check(thread->Deactivate(), "deactivate TSF thread");
        require(canUnload() == S_OK, "all TIP objects released");
        FreeLibrary(dll);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
