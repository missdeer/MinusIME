#include "online_toolbar.h"
#include "online_ids.h"

#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>

namespace ime::online
{
namespace
{
constexpr COLORREF rgb(unsigned hex)
{
    return RGB(hex >> 16, hex >> 8, hex);
}

struct Style
{
    COLORREF fill;
    COLORREF ink;
    COLORREF edge;
    const wchar_t* icon;
};

Style style(State state, bool dark)
{
    switch (state)
    {
    case State::Download:
    case State::Applying:
        return {dark ? rgb(0x1b2d45) : rgb(0xeaf3ff), dark ? rgb(0x9aceff) : rgb(0x11599e),
                dark ? rgb(0x294870) : rgb(0xc9def6), state == State::Download ? L"\ue896" : L"\ue8b7"};
    case State::Success:
        return dark ? Style{rgb(0x1a3120), rgb(0x6ccb7f), rgb(0x2b5434), L"\ue73e"}
                    : Style{rgb(0xe7f6ed), rgb(0x186a40), rgb(0xc0e6cf), L"\ue73e"};
    case State::Error:
        return dark ? Style{rgb(0x3d1c1c), rgb(0xffa6a1), rgb(0x692d2d), L"\uea39"}
                    : Style{rgb(0xfff0ef), rgb(0xad3028), rgb(0xf6d2ce), L"\uea39"};
    default:
        return dark ? Style{rgb(0x202124), rgb(0xbec2c9), rgb(0x414449), L"\ue946"}
                    : Style{rgb(0xf6f7f9), rgb(0x535963), rgb(0xd9dde3), L"\ue946"};
    }
}

void fill(HDC dc, RECT rect, COLORREF color)
{
    SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void rounded(HDC dc, RECT rect, int radius, COLORREF color, COLORREF edge = CLR_NONE)
{
    using namespace Gdiplus;
    Graphics graphics(dc);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    GraphicsPath path;
    const int d = radius * 2;
    path.AddArc(rect.left, rect.top, d, d, 180, 90);
    path.AddArc(rect.right - d - 1, rect.top, d, d, 270, 90);
    path.AddArc(rect.right - d - 1, rect.bottom - d - 1, d, d, 0, 90);
    path.AddArc(rect.left, rect.bottom - d - 1, d, d, 90, 90);
    path.CloseFigure();
    Color tint;
    tint.SetFromCOLORREF(color);
    SolidBrush brush(tint);
    graphics.FillPath(&brush, &path);
    if (edge != CLR_NONE)
    {
        tint.SetFromCOLORREF(edge);
        Pen pen(tint);
        graphics.DrawPath(&pen, &path);
    }
}

void label(HDC dc, RECT rect, const wchar_t* text, COLORREF ink, int height, bool symbol = false, bool bold = false)
{
    static const auto* icons =
        Gdiplus::FontFamily(L"Segoe Fluent Icons").IsAvailable() ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    const auto font = CreateFontW(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                  symbol ? icons : L"Microsoft YaHei UI");
    const auto previous = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, text, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, previous);
    DeleteObject(font);
}
} // namespace

void Toolbar::init(HWND parent, int icon)
{
    window = parent;
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(window, GWLP_HINSTANCE));
    const auto image = LoadIconW(instance, MAKEINTRESOURCEW(icon));
    SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(image));
    SetDialogDpiChangeBehavior(window, DDC_DISABLE_CONTROL_RELAYOUT, DDC_DISABLE_CONTROL_RELAYOUT);
    const auto tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                      0, 0, 0, 0, window, nullptr, instance, nullptr);
    for (int id : {IDC_BACK, IDC_RELOAD, IDC_PROGRESS})
    {
        TOOLINFOW tool{sizeof(tool)};
        tool.hwnd = window;
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(window, id));
        tool.lpszText = LPSTR_TEXTCALLBACKW;
        SendMessageW(tips, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
    theme();
}

void Toolbar::theme()
{
    HIGHCONTRASTW hc{sizeof(hc)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0);
    contrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
    DWORD light = 1, size = sizeof(light);
    dark = !contrast &&
           RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS &&
           !light;
    const BOOL immersive = dark;
    const COLORREF caption = contrast ? DWMWA_COLOR_DEFAULT : style(State::Info, dark).fill;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof(immersive));
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void Toolbar::refreshLine() const
{
    auto line = bar;
    line.top = line.bottom - px(2);
    InvalidateRect(window, &line, FALSE);
}

void Toolbar::status(const wchar_t* text, State next, int value)
{
    const bool update = state == State::Download && next == state && percent >= 0;
    state = next;
    percent = value;
    SetDlgItemTextW(window, IDC_PROGRESS, text);
    if (update)
    {
        refreshLine();
        return;
    }
    const bool cancel = state == State::Download;
    const auto stop = GetDlgItem(window, IDC_STOP);
    if (!cancel && GetFocus() == stop)
    {
        SendMessageW(window, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(window, IDC_RELOAD)), TRUE);
    }
    EnableWindow(stop, cancel);
    layout();
    ShowWindow(stop, cancel ? SW_SHOWNA : SW_HIDE);
    if ((cancel && percent < 0) || state == State::Applying)
    {
        SetTimer(window, IDC_PROGRESS, 40, nullptr);
    }
    else
    {
        KillTimer(window, IDC_PROGRESS);
    }
}

void Toolbar::layout()
{
    dpi = static_cast<int>(GetDpiForWindow(window));
    GetClientRect(window, &bar);
    const int width = bar.right;
    const bool narrow = width < px(750);
    bar.bottom = px(narrow ? 82 : 50);
    const auto move = [&](int id, int left, int top, int w, int h)
    {
        SetWindowPos(GetDlgItem(window, id), nullptr, left, px(top), w, px(h), SWP_NOACTIVATE | SWP_NOZORDER);
    };
    for (int i = 0; i < 3; ++i)
    {
        move(IDC_QQ + i, px(17 + 68 * i), 10, px(66), 28);
    }
    const int button = px(contrast ? 48 : 32);
    const int nav = narrow ? width - px(130) - button * 2 : px(248);
    move(IDC_BACK, nav, 8, button, 32);
    move(IDC_RELOAD, nav + button + px(6), 8, button, 32);
    move(IDC_OPEN_LOCAL, nav + button * 2 + px(14), 10, px(102), 28);
    const auto status = GetDlgItem(window, IDC_PROGRESS);
    wchar_t text[160]{};
    const int count = GetWindowTextW(status, text, ARRAYSIZE(text));
    const auto dc = GetDC(status);
    const auto previous = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(status, WM_GETFONT, 0, 0)));
    SIZE extent{};
    GetTextExtentPoint32W(dc, text, count, &extent);
    // Reserve three digits so progress updates never shift the status or cancel button.
    if (state == State::Download && percent >= 0)
    {
        SIZE digits{};
        GetTextExtentPoint32W(dc, L"00", percent < 10 ? 2 : percent < 100 ? 1 : 0, &digits);
        extent.cx += digits.cx;
    }
    SelectObject(dc, previous);
    ReleaseDC(status, dc);
    const int top = narrow ? 44 : 9;
    const int right = width - px(14);
    const int end = right - px(state == State::Download ? 72 : 12);
    const int left = narrow ? px(14) : std::max(nav + button * 2 + px(132), end - static_cast<int>(extent.cx) - px(34));
    notice = {left, px(top), right, px(top + 30)};
    move(IDC_PROGRESS, left + px(32), top + 3, std::max(0, end - left - px(32)), 24);
    move(IDC_STOP, right - px(56), top + 4, px(51), 22);
    InvalidateRect(window, &bar, FALSE);
    InvalidateRect(status, nullptr, TRUE);
}

HBRUSH Toolbar::textColor(HDC dc) const
{
    const auto colors = style(state, dark);
    SetTextColor(dc, colors.ink);
    SetBkColor(dc, colors.fill);
    SetDCBrushColor(dc, colors.fill);
    return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

void Toolbar::paint(HDC dc) const
{
    const auto base = style(State::Info, dark);
    const auto colors = style(state, dark);
    fill(dc, bar, contrast ? GetSysColor(COLOR_BTNFACE) : base.fill);
    if (!contrast)
    {
        rounded(dc, {px(14), px(7), px(222), px(41)}, px(9), dark ? rgb(0x303236) : rgb(0xe9ebef));
        if (bar.bottom == px(50))
        {
            fill(dc, {px(236), px(15), px(237), px(33)}, base.edge);
        }
        if (state != State::Info)
        {
            rounded(dc, notice, px(7), colors.fill, colors.edge);
        }
        label(dc, {notice.left, notice.top, notice.left + px(32), notice.bottom}, colors.icon, colors.ink, px(14),
              true);
        fill(dc, {0, bar.bottom - 1, bar.right, bar.bottom}, base.edge);
    }
    if (state == State::Download || state == State::Applying)
    {
        const int width = bar.right;
        const int start = percent < 0 ? MulDiv(width, static_cast<int>(GetTickCount64() % 1600), 1280) - width / 4 : 0;
        const int end = percent < 0 ? start + width / 4 : MulDiv(width, percent, 100);
        fill(dc, {start, bar.bottom - px(2), end, bar.bottom},
             contrast ? GetSysColor(COLOR_HIGHLIGHT)
             : dark   ? rgb(0x6fb7ff)
                      : rgb(0x066bc4));
    }
}

bool Toolbar::drawButton(const NMCUSTOMDRAW& draw) const
{
    const auto id = draw.hdr.idFrom;
    if (contrast || draw.dwDrawStage != CDDS_PREPAINT ||
        !((id >= IDC_QQ && id <= IDC_RELOAD) || id == IDC_STOP || id == IDC_OPEN_LOCAL))
    {
        return false;
    }
    const auto dc = draw.hdc;
    auto box = draw.rc;
    const auto base = style(State::Info, dark);
    const auto ink = dark ? rgb(0xffffff) : rgb(0x1c2027);
    const bool hot = (draw.uItemState & (CDIS_HOT | CDIS_SELECTED)) != 0;
    const auto active = dark ? rgb(0x484b50) : rgb(0xffffff);
    const auto slot = dark ? rgb(0x303236) : rgb(0xe9ebef);
    if (id <= IDC_BAIDU)
    {
        const bool checked = IsDlgButtonChecked(window, static_cast<int>(id)) == BST_CHECKED;
        fill(dc, box, slot);
        if (checked || hot)
        {
            rounded(dc, box, px(6), checked ? active : base.fill, checked ? base.edge : CLR_NONE);
        }
        if (checked)
        {
            constexpr COLORREF dots[]{rgb(0x10a9e6), rgb(0xff691d), rgb(0x436dff)};
            rounded(dc, {px(13), px(11), px(19) + 1, px(17) + 1}, px(3), dots[id - IDC_QQ]);
            box.left += px(12);
        }
        wchar_t text[16]{};
        GetWindowTextW(draw.hdr.hwndFrom, text, ARRAYSIZE(text));
        label(dc, box, text, checked ? ink : base.ink, px(13), false, checked);
    }
    else if (id == IDC_OPEN_LOCAL)
    {
        fill(dc, box, base.fill);
        rounded(dc, box, px(6), hot ? slot : active, base.edge);
        wchar_t text[16]{};
        GetWindowTextW(draw.hdr.hwndFrom, text, ARRAYSIZE(text));
        label(dc, box, text, (draw.uItemState & CDIS_DISABLED) ? base.ink : ink, px(13));
    }
    else if (id == IDC_STOP)
    {
        const auto colors = style(hot ? State::Error : State::Download, dark);
        fill(dc, box, style(State::Download, dark).fill);
        rounded(dc, box, px(4), hot ? colors.fill : active, colors.edge);
        label(dc, box, L"取消", colors.ink, px(12));
    }
    else
    {
        fill(dc, box, base.fill);
        if (hot)
        {
            rounded(dc, box, px(6), slot);
        }
        label(dc, box, id == IDC_BACK ? L"\ue72b" : L"\ue72c",
              (draw.uItemState & CDIS_DISABLED) ? (dark ? rgb(0x72767b) : rgb(0xadb2ba)) : ink, px(16), true);
    }
    if ((draw.uItemState & CDIS_FOCUS) && !(SendMessageW(window, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
    {
        auto focus = draw.rc;
        InflateRect(&focus, -px(2), -px(2));
        DrawFocusRect(dc, &focus);
    }
    return true;
}
} // namespace ime::online
