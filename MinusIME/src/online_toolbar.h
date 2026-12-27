#pragma once

#include <windows.h>
#include <commctrl.h>

namespace ime::online
{
enum class State
{
    Info,
    Download,
    Applying,
    Success,
    Error
};

struct Toolbar
{
    HWND window{};
    State state{};
    int percent{-1};
    int dpi{96};
    bool dark{};
    bool contrast{};
    RECT bar{};
    RECT notice{};

    int px(int value) const
    {
        return MulDiv(value, dpi, 96);
    }
    void init(HWND parent, int icon);
    void theme();
    void status(const wchar_t* text, State next = State::Info, int value = -1);
    void layout();
    void refreshLine() const;
    void paint(HDC dc) const;
    HBRUSH textColor(HDC dc) const;
    bool drawButton(const NMCUSTOMDRAW& draw) const;
};
} // namespace ime::online
