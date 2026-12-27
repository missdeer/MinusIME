#include "online.h"
#include "online_ids.h"
#include "online_toolbar.h"
#include "paths.h"
#include "server.h"

#include <WebView2.h>
#include <wrl/event.h>
#include <gdiplus.h>

#include <thread>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using namespace ime;
using namespace ime::online;

namespace
{
constexpr UINT confirm = WM_APP + 3;
constexpr wchar_t baiduClicks[] = LR"JS(
if (window === top && location.origin === 'https://shurufa.baidu.com') {
    window.addEventListener('click', event => {
        const a = event.target.closest('a[dict-innerid], a[href^="/skin_download?"]');
        if (!a || !event.isTrusted) return;
        event.preventDefault();
        event.stopImmediatePropagation();
        const id = a.getAttribute('dict-innerid');
        if (id === null) location.href = a.href;
        else if (/^[0-9]{1,10}$/.test(id)) location.href = '/dict_innerid_download?innerid=' + id;
    }, true);
}
)JS";

// Only interpolate the vendor and numeric ID from package()'s generated filename.
std::wstring skinTitleScript(const Package& item)
{
    return L"(() => { const [vendor, id] = '" + item.name + LR"JS('.split(/[.-]/);
    const find = selector => document.querySelector(selector);
    let title;
    if (vendor === 'qq' && location.origin === 'https://skin.qq.pinyin.cn') {
        const button = find(`.download-link-btn[skinid="${id}"]`);
        title = button?.closest('.skin-item, .skin-basic-info')
            ?.querySelector('.skin-name-link, .item-right-author, .sdb-title')?.textContent;
    } else if (vendor === 'sogou' && location.origin === 'https://pinyin.sogou.com') {
        const path = `/d/skins/download.php?skin_id=${id}`;
        const button = find(`a[href*="${path}&"], a[href$="${path}"]`);
        const link = button?.closest('.skin_dl, .skin_down')?.querySelector('.skindl1, .skin_name');
        title = link?.title || link?.textContent || (button?.closest('#skin_dl_btn') && find('#skin_title')?.textContent);
    } else if (vendor === 'baidu' && location.origin === 'https://shurufa.baidu.com') {
        title = find(`a[skinid="${id}"][skinname]`)?.getAttribute('skinname');
    }
    return title?.replace(/\s+/g, ' ').trim();
})()
)JS";
}

struct Browser
{
    Scheme scheme;
    bool dict;
    HWND window{};
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2_18> view;
    std::optional<Package> pending;
    Toolbar toolbar;
    std::wstring downloadText;
    std::atomic<DownloadResult> result{};
    std::jthread worker;
    bool closing{};

    void hint()
    {
        toolbar.status(dict ? L"在官网点击「下载」，确认后即可导入词库"
                            : L"在官网点击「下载」或「应用」，确认后即可换肤");
    }

    void resize()
    {
        toolbar.layout();
        RECT area{};
        GetClientRect(window, &area);
        area.top = toolbar.bar.bottom;
        if (controller)
        {
            controller->put_Bounds(area);
        }
    }

    void requestConfirmation(const Package& item)
    {
        ComPtr<ICoreWebView2_21> scripts;
        if (!dict && SUCCEEDED(view.As(&scripts)) &&
            SUCCEEDED(scripts->ExecuteScriptWithResult(
                skinTitleScript(item).c_str(),
                Callback<ICoreWebView2ExecuteScriptWithResultCompletedHandler>(
                    [this](HRESULT hr, ICoreWebView2ExecuteScriptResult* value) -> HRESULT
                    {
                        PWSTR title{};
                        BOOL isString{};
                        if (SUCCEEDED(hr) && value && SUCCEEDED(value->TryGetResultAsString(&title, &isString)) &&
                            isString && title && pending)
                        {
                            pending->title = title;
                        }
                        CoTaskMemFree(title);
                        PostMessageW(window, confirm, 0, 0);
                        return S_OK;
                    })
                    .Get())))
        {
            return;
        }
        PostMessageW(window, confirm, 0, 0);
    }

    bool navigate(const wchar_t* uri, bool popup)
    {
        if (!uri)
        {
            return false;
        }
        if (const int index = site(uri, dict); index >= 0)
        {
            if (!worker.joinable())
            {
                hint();
            }
            CheckRadioButton(window, IDC_QQ, IDC_BAIDU, IDC_QQ + index);
            if (popup)
            {
                view->Navigate(uri);
            }
            return true;
        }
        if (!pending && !worker.joinable())
        {
            pending = package(uri, dict);
            if (pending)
            {
                // Leave the WebView event before displaying a modal confirmation.
                requestConfirmation(*pending);
            }
            else
            {
                toolbar.status(L"仅支持当前类型的官网资源。", State::Error);
            }
        }
        return false;
    }

    HRESULT start(ICoreWebView2Controller* created)
    {
        controller = created;
        ComPtr<ICoreWebView2> core;
        ComPtr<ICoreWebView2Settings> settings;
        EventRegistrationToken token{};
        if (!created || FAILED(created->get_CoreWebView2(&core)) || FAILED(core.As(&view)) ||
            FAILED(view->get_Settings(&settings)) || FAILED(settings->put_IsWebMessageEnabled(FALSE)) ||
            FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
            FAILED(settings->put_AreDefaultContextMenusEnabled(FALSE)) ||
            FAILED(settings->put_AreDevToolsEnabled(FALSE)) ||
            FAILED(settings->put_AreDefaultScriptDialogsEnabled(FALSE)) ||
            FAILED(view->add_HistoryChanged(Callback<ICoreWebView2HistoryChangedEventHandler>(
                                                [this](ICoreWebView2* sender, IUnknown*) -> HRESULT
                                                {
                                                    BOOL back{};
                                                    sender->get_CanGoBack(&back);
                                                    EnableWindow(GetDlgItem(window, IDC_BACK), back);
                                                    return S_OK;
                                                })
                                                .Get(),
                                            &token)) ||
            FAILED(view->add_NavigationStarting(
                Callback<ICoreWebView2NavigationStartingEventHandler>(
                    [this](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT
                    {
                        PWSTR uri{};
                        args->get_Uri(&uri);
                        args->put_Cancel(!navigate(uri, false));
                        CoTaskMemFree(uri);
                        return S_OK;
                    })
                    .Get(),
                &token)) ||
            FAILED(view->add_NewWindowRequested(
                Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                    [this](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT
                    {
                        args->put_Handled(TRUE);
                        PWSTR uri{};
                        args->get_Uri(&uri);
                        navigate(uri, true);
                        CoTaskMemFree(uri);
                        return S_OK;
                    })
                    .Get(),
                &token)) ||
            FAILED(view->add_DownloadStarting(
                Callback<ICoreWebView2DownloadStartingEventHandler>(
                    [this](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT
                    {
                        args->put_Cancel(TRUE);
                        ComPtr<ICoreWebView2DownloadOperation> operation;
                        PWSTR uri{};
                        if (SUCCEEDED(args->get_DownloadOperation(&operation)) && SUCCEEDED(operation->get_Uri(&uri)))
                        {
                            navigate(uri, false);
                            CoTaskMemFree(uri);
                        }
                        return S_OK;
                    })
                    .Get(),
                &token)) ||
            FAILED(view->add_LaunchingExternalUriScheme(
                Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args)
                    {
                        return args->put_Cancel(TRUE);
                    })
                    .Get(),
                &token)) ||
            FAILED(view->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
                                                     [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args)
                                                     {
                                                         return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
                                                     })
                                                     .Get(),
                                                 &token)) ||
            FAILED(view->AddScriptToExecuteOnDocumentCreated(baiduClicks, nullptr)))
        {
            view.Reset();
            toolbar.status(L"无法初始化浏览器，请更新 Microsoft Edge WebView2 运行时。", State::Error);
            return E_FAIL;
        }
        resize();
        hint();
        const auto index = IsDlgButtonChecked(window, IDC_SOGOU) ? 1 : IsDlgButtonChecked(window, IDC_BAIDU) ? 2 : 0;
        return view->Navigate(home[dict][index]);
    }

    void open()
    {
        toolbar.init(window, scheme == Scheme::Pinyin ? 1 : 2);
        resize();
        const auto local = userDirectory();
        SetWindowTextW(window,
                       dict ? (scheme == Scheme::Pinyin ? L"在线细胞词库 - 拼音减减" : L"在线细胞词库 - 五笔减减")
                            : L"在线皮肤 - 减减输入法");
        CheckRadioButton(window, IDC_QQ, IDC_BAIDU, IDC_QQ);
        if (local.empty() ||
            FAILED(CreateCoreWebView2EnvironmentWithOptions(
                nullptr, (local / L"WebView2").c_str(), nullptr,
                Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                    [this](HRESULT, ICoreWebView2Environment* environment) -> HRESULT
                    {
                        if (!environment ||
                            FAILED(environment->CreateCoreWebView2Controller(
                                window, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                                            [this](HRESULT, ICoreWebView2Controller* created)
                                            {
                                                return start(created);
                                            })
                                            .Get())))
                        {
                            toolbar.status(L"无法打开 WebView2，请检查运行时和用户目录权限。", State::Error);
                        }
                        return S_OK;
                    })
                    .Get())))
        {
            toolbar.status(L"无法启动，请安装 Microsoft Edge WebView2 运行时。", State::Error);
        }
    }

    void begin(Package item)
    {
        downloadText = L"正在下载  " + item.label();
        worker = std::jthread(
            [this, item = std::move(item)](const std::stop_token& stop)
            {
                result = download(stop, window, item, scheme, dict);
                PostMessageW(window, finished, 0, 0);
            });
        toolbar.status(downloadText.c_str(), State::Download);
    }

    void cancel()
    {
        if (toolbar.state == State::Download)
        {
            worker.request_stop();
            toolbar.status(L"正在取消下载…");
        }
    }

    INT_PTR handle(UINT message, WPARAM command, LPARAM param)
    {
        switch (message)
        {
        case WM_INITDIALOG:
            open();
            return TRUE;
        case WM_SIZE:
            if (command != SIZE_MINIMIZED && toolbar.window)
            {
                resize();
            }
            return TRUE;
        case WM_GETMINMAXINFO:
            reinterpret_cast<MINMAXINFO*>(param)->ptMinTrackSize = {toolbar.px(480), toolbar.px(420)};
            return TRUE;
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            toolbar.theme();
            resize();
            break;
        case WM_NOTIFY:
            if (reinterpret_cast<NMHDR*>(param)->code == TTN_GETDISPINFOW)
            {
                auto* tip = reinterpret_cast<NMTTDISPINFOW*>(param);
                GetWindowTextW(reinterpret_cast<HWND>(tip->hdr.idFrom), tip->szText, ARRAYSIZE(tip->szText));
                return TRUE;
            }
            if (reinterpret_cast<NMHDR*>(param)->code == NM_CUSTOMDRAW &&
                toolbar.drawButton(*reinterpret_cast<NMCUSTOMDRAW*>(param)))
            {
                SetWindowLongPtrW(window, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
                return TRUE;
            }
            break;
        case WM_CTLCOLORSTATIC:
            if (!toolbar.contrast && reinterpret_cast<HWND>(param) == GetDlgItem(window, IDC_PROGRESS))
            {
                return reinterpret_cast<INT_PTR>(toolbar.textColor(reinterpret_cast<HDC>(command)));
            }
            break;
        case WM_PAINT:
        {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            toolbar.paint(dc);
            EndPaint(window, &paint);
            return TRUE;
        }
        case WM_TIMER:
            if (command == IDC_PROGRESS)
            {
                toolbar.refreshLine();
                return TRUE;
            }
            break;
        case WM_COMMAND:
            switch (LOWORD(command))
            {
            case IDC_QQ:
            case IDC_SOGOU:
            case IDC_BAIDU:
                if (view)
                {
                    view->Navigate(home[dict][LOWORD(command) - IDC_QQ]);
                }
                return TRUE;
            case IDC_BACK:
                if (view)
                {
                    view->GoBack();
                }
                return TRUE;
            case IDC_RELOAD:
                if (view)
                {
                    view->Reload();
                }
                return TRUE;
            case IDC_STOP:
                cancel();
                return TRUE;
            case IDCANCEL:
                PostMessageW(window, WM_CLOSE, 0, 0);
                return TRUE;
            }
            break;
        case confirm:
            if (pending)
            {
                const auto question = L"下载并应用 " + pending->label() + L"？";
                if (MessageBoxW(window, question.c_str(), dict ? L"在线细胞词库" : L"在线皮肤",
                                MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
                {
                    begin(std::move(*pending));
                }
                pending.reset();
            }
            return TRUE;
        case progress:
            if (toolbar.state == State::Download && command <= 100)
            {
                toolbar.status((downloadText + L"    " + std::to_wstring(command) + L"%").c_str(), State::Download,
                               static_cast<int>(command));
            }
            return TRUE;
        case applying:
            if (!worker.joinable() || worker.get_stop_token().stop_requested())
            {
                return TRUE;
            }
            toolbar.status(dict ? L"正在合并词库…" : L"正在应用皮肤…", State::Applying);
            SetWindowLongPtrW(window, DWLP_MSGRESULT, TRUE);
            return TRUE;
        case finished:
        {
            const auto outcome = result.exchange({});
            if (!outcome.message)
            {
                return TRUE;
            }
            const bool cancelled = worker.get_stop_token().stop_requested();
            worker.join();
            toolbar.status(outcome.message, cancelled ? State::Info : outcome.success ? State::Success : State::Error);
            if (closing)
            {
                EndDialog(window, 0);
            }
            return TRUE;
        }
        case WM_CLOSE:
            if (worker.joinable())
            {
                closing = true;
                cancel();
            }
            else
            {
                EndDialog(window, 0);
            }
            return TRUE;
        case WM_DESTROY:
            if (controller)
            {
                controller->Close();
            }
            break;
        }
        return FALSE;
    }
};

INT_PTR CALLBACK dialog(HWND window, UINT message, WPARAM command, LPARAM param) noexcept
try
{
    if (message == WM_INITDIALOG)
    {
        reinterpret_cast<Browser*>(param)->window = window;
        SetWindowLongPtrW(window, DWLP_USER, param);
    }
    auto* browser = reinterpret_cast<Browser*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!browser)
    {
        return FALSE;
    }
    return browser->handle(message, command, param);
}
catch (...)
{
    SetDlgItemTextW(window, IDC_PROGRESS, L"操作失败，请重试。");
    return TRUE;
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    if (__argc != 3 || (View(__wargv[1]) != L"pinyin" && View(__wargv[1]) != L"wubi") ||
        (View(__wargv[2]) != L"skin" && View(__wargv[2]) != L"dict") ||
        FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
        return 1;
    }
    ULONG_PTR token{};
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok)
    {
        CoUninitialize();
        return 1;
    }
    {
        Browser browser{View(__wargv[1]) == L"pinyin" ? Scheme::Pinyin : Scheme::Wubi, View(__wargv[2]) == L"dict"};
        DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_ONLINE), nullptr, dialog, reinterpret_cast<LPARAM>(&browser));
    }
    Gdiplus::GdiplusShutdown(token);
    CoUninitialize();
    return 0;
}
