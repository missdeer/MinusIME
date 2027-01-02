#include "skin_convert.h"
#include "skin.h"
#include "skin_text.h"
#include "server.h"
#include "settings_ids.h"

#include <commctrl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace
{

void require(bool valid, const char* reason)
{
    if (!valid)
    {
        throw std::runtime_error(reason);
    }
}

std::string selected(const fs::path& root)
{
    std::string id;
    std::ifstream(root / L"active.txt") >> id;
    return id;
}

std::vector<DWORD> pngPixels(const fs::path& file)
{
    ComPtr<IWICImagingFactory> wic;
    require(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))),
            "WIC");
    ComPtr<IWICBitmapDecoder> decoder;
    require(SUCCEEDED(wic->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &decoder)),
            "read converted PNG");
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT width = 0, height = 0;
    require(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&width, &height)) &&
                SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                                nullptr, 0, WICBitmapPaletteTypeCustom)),
            "decode PNG pixels");
    std::vector<DWORD> pixels(static_cast<size_t>(width) * height);
    require(SUCCEEDED(
                converter->CopyPixels(nullptr, width * 4, width * height * 4, reinterpret_cast<BYTE*>(pixels.data()))),
            "PNG pixels");
    return pixels;
}

size_t transparentPixels(const fs::path& file)
{
    return std::ranges::count_if(pngPixels(file),
                                 [](DWORD pixel)
                                 {
                                     return (pixel >> 24) == 0;
                                 });
}

void checkGrayscaleText()
{
    ime::skin::TextRenderer renderer;
    const auto format = renderer.format(L"小米兰亭", 16);
    constexpr SIZE size{128, 32};
    const ime::skin::TextRun runs[]{{renderer.layout(format.Get(), L"五笔", 48, 32), {}, 0xffffff},
                                    {renderer.layout(format.Get(), L"▶ 1. 五笔输入法", 64, 32), {48, 0}, 0xffffff}};
    require(runs[0].layout && runs[1].layout, "skin font or system fallback");
    wchar_t family[LF_FACESIZE]{};
    require(SUCCEEDED(format->GetFontFamilyName(family, ARRAYSIZE(family))), "resolved skin font");
    const auto latin = renderer.format(L"Arial", 14, true);
    const auto mixed = renderer.layout(format.Get(), L"1. 五笔 wb", 128, 32, latin.Get());
    wchar_t name[LF_FACESIZE]{};
    DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_NORMAL;
    float sizePx{};
    require(mixed && SUCCEEDED(mixed->GetFontFamilyName(0, name, ARRAYSIZE(name))) &&
                std::wstring_view(name) == L"Arial" && SUCCEEDED(mixed->GetFontWeight(7, &weight)) &&
                weight == DWRITE_FONT_WEIGHT_BOLD && SUCCEEDED(mixed->GetFontSize(0, &sizePx)) && sizePx == 14 &&
                SUCCEEDED(mixed->GetFontFamilyName(3, name, ARRAYSIZE(name))) && std::wstring_view(name) == family &&
                SUCCEEDED(mixed->GetFontWeight(3, &weight)) && weight == DWRITE_FONT_WEIGHT_NORMAL,
            "QQ Latin labels and hints do not override Chinese candidates");

    BITMAPINFO info{{sizeof(BITMAPINFOHEADER), size.cx, -size.cy, 1, 32, BI_RGB}};
    void* bits{};
    const auto dc = CreateCompatibleDC(nullptr);
    const auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    require(dc && bitmap, "text test surface");
    const auto old = SelectObject(dc, bitmap);
    auto pixels = std::span(static_cast<DWORD*>(bits), size.cx * size.cy);
    std::ranges::fill(pixels, 0u);
    pixels.back() = 0x80402010;
    const bool drawn = renderer.draw(dc, size, runs);
    GdiFlush();
    bool smooth = false;
    bool grayscale = true;
    for (const auto pixel : pixels.first(pixels.size() - 1))
    {
        const auto alpha = pixel >> 24;
        smooth |= alpha > 0 && alpha < 255;
        grayscale &= pixel == alpha * 0x01010101u;
    }
    const bool preserved = pixels.back() == 0x80402010;
    // At 16 px the three horizontal strokes of 五 each cover about one pixel at column 9.
    unsigned coverage = 0;
    for (int y = 0; y < size.cy; ++y)
    {
        coverage += pixels[y * size.cx + 9] >> 24;
    }
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    require(drawn && smooth && grayscale && preserved, "grayscale coverage on a premultiplied skin");
    if (std::wstring_view(family) == L"小米兰亭")
    {
        require(coverage > 2.5 * 255 && coverage < 3.5 * 255, "avoid a double-thick bottom stroke in 五");
    }
}

struct Host
{
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 400, 300, nullptr, nullptr, nullptr, nullptr);
    ~Host()
    {
        DestroyWindow(window);
    }
};

void checkCandidateResize(const fs::path& source, const fs::path& root)
{
    require(ime::skin::importFile(source, root), "load stretchable candidate skin");
    const auto manifest = root / selected(root) / L"skin.ini";
    require(GetPrivateProfileIntW(L"horizontal", L"tile_x", 0, manifest.c_str()) == 1,
            "SSF horizontal tiling is preserved");
    require(GetPrivateProfileIntW(L"vertical", L"tile_y", 0, manifest.c_str()) == 1,
            "SSF vertical tiling is preserved");

    Host host;
    require(host.window, "candidate resize host");

    ime::SkinWindows skin;
    skin.load({});
    using ime::SkinText;
    const ime::SkinLine shortList[]{{L"nihao", SkinText::Code}, {L"1. 你好", SkinText::Selected}};
    const ime::SkinLine longList[]{{L"nihao", SkinText::Code},
                                   {L"1. 你好", SkinText::Selected},
                                   {L"2. 这是一个较长的候选词", SkinText::Normal},
                                   {L"3. 候选窗口应当在当前屏幕的可用范围内自动加宽", SkinText::Normal},
                                   {L"4. 横版候选词超过一行的宽度时会自动换行", SkinText::Normal},
                                   {L"5. 拉伸区域应当随内容一起扩展", SkinText::Normal},
                                   {L"6. 六个候选词", SkinText::Normal},
                                   {L"7. 联想候选", SkinText::Prediction}};
    const RECT anchor{20, 20, 22, 40};
    skin.showCandidates(host.window, anchor, shortList, true, true, true, true, 0);
    auto plain = FindWindowW(L"STATIC", L"nihao\r\n1. 你好");
    RECT one{}, two{}, large{};
    require(plain && GetClientRect(plain, &one), "single row candidate window");
    skin.showCandidates(host.window, anchor, shortList, true, true, true, false, 0);
    require(GetClientRect(plain, &two) && two.bottom > one.bottom, "double row places the code above candidates");
    skin.showCandidates(host.window, anchor, shortList, true, true, true, false, 2);
    require(GetClientRect(plain, &large) && large.bottom > two.bottom,
            "Wubi font size changes the rendered line height");
    skin.load(root);
    for (const bool horizontal : {true, false})
    {
        const RECT caret{20, 20, 22, 40};
        skin.showCandidates(host.window, caret, shortList, horizontal);
        const auto popup = FindWindowW(L"STATIC", L"nihao\r\n1. 你好");
        RECT shortWindow{}, longWindow{}, restored{};
        require(popup && GetWindow(popup, GW_OWNER) == host.window && GetClientRect(popup, &shortWindow),
                "short candidate window");
        skin.showCandidates(host.window, caret, longList, horizontal);
        require(GetClientRect(popup, &longWindow) && longWindow.right > shortWindow.right &&
                    longWindow.bottom > shortWindow.bottom,
                "candidate window grows to fit a longer list");
        skin.showCandidates(host.window, caret, shortList, horizontal);
        require(GetClientRect(popup, &restored) && EqualRect(&shortWindow, &restored),
                "candidate window contracts as the list shrinks");
    }
}

void checkAnimation(const fs::path& root, std::wstring_view expected, bool overlay = false)
{
    const auto folder = root / selected(root);
    const auto ini = folder / L"skin.ini";
    wchar_t value[64]{};
    GetPrivateProfileStringW(L"status", overlay ? L"animation0" : L"animation", L"", value, ARRAYSIZE(value),
                             ini.c_str());
    require(std::wstring_view(value) == expected, "preserve frame count and duration");
    Host host;
    ime::SkinWindows skin;
    skin.load(root);
    for (int window = 0; window < 3; ++window)
    {
        std::vector<DWORD> first;
        bool changed = false;
        ime::inspectLayer = [&](HDC, std::span<const DWORD> pixels, HICON)
        {
            if (first.empty())
            {
                first.assign_range(pixels);
            }
            else
            {
                changed = pixels.size() == first.size() && !std::ranges::equal(first, pixels);
            }
        };
        if (window == 0)
        {
            skin.showStatus(host.window, ime::Scheme::Pinyin, L"Animation", true, false, false, false, nullptr,
                            nullptr);
        }
        else
        {
            const ime::SkinLine lines[]{{L"ni", ime::SkinText::Code}, {L"1. 你", ime::SkinText::Selected}};
            skin.showCandidates(host.window, {20, 20, 22, 40}, lines, window == 1);
        }
        MSG msg{};
        const auto deadline = GetTickCount64() + 2000;
        while (!changed && GetTickCount64() < deadline)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 120, QS_TIMER);
            if (PeekMessageW(&msg, nullptr, WM_TIMER, WM_TIMER, PM_REMOVE))
            {
                DispatchMessageW(&msg);
            }
        }
        ime::inspectLayer = {};
        require(changed, "each animated window advances on a timer without input");
        skin.hideCandidates();
        skin.hideStatus();
    }
}

void checkSogouText(const fs::path& root)
{
    constexpr auto id = "22222222222222222222222222222222";
    const auto folder = root / id;
    fs::create_directory(folder);
    std::ofstream(root / L"active.txt", std::ios::binary) << id;
    // SSF 620864 places the selected row at y=81..101 on its 96 DPI canvas.
    std::ofstream(folder / L"skin.ini")
        << "[skin]\nversion=2\nsource=ssf\n[horizontal]\n"
           "font=Microsoft YaHei\nlatin_font=Microsoft YaHei\nsize=16\n"
           "margin=60,44,54,5\ncode_margin=60,44,30,6\ncandidate_gap=16\nselected=191919\n";
    Host host;
    ime::SkinWindows skin;
    skin.load(root);
    const ime::SkinLine lines[]{{L"dd  1/12", ime::SkinText::Code}, {L"▶ 1. 大 ◆", ime::SkinText::Selected}};
    int first = -1, last = -1;
    ime::inspectLayer = [&](HDC dc, std::span<const DWORD> pixels, HICON)
    {
        BITMAP bitmap{};
        require(GetObjectW(GetCurrentObject(dc, OBJ_BITMAP), sizeof(bitmap), &bitmap), "SSF candidate surface");
        for (int y = 73; y < bitmap.bmHeight; ++y)
        {
            const auto row = pixels.subspan(size_t(y) * bitmap.bmWidth, bitmap.bmWidth);
            if (std::ranges::any_of(row,
                                    [](DWORD pixel)
                                    {
                                        return (pixel & 255) < 170;
                                    }))
            {
                if (first < 0)
                {
                    first = y;
                }
                last = y;
            }
        }
    };
    skin.showCandidates(host.window, {20, 20, 22, 40}, lines, true);
    ime::inspectLayer = {};
    require(first == 84 && last == 98, "SSF candidate ink matches the preview with selection and short-code markers");
}

void checkBaiduText(const fs::path& root)
{
    Host host;
    ime::SkinWindows skin;
    skin.load(root);
    const ime::SkinLine lines[]{{L"五", ime::SkinText::Code}, {L"五", ime::SkinText::Selected}};
    const int dpi = GetDpiForWindow(host.window);
    for (const bool single : {false, true})
    {
        bool checked = false;
        ime::inspectLayer = [&](HDC dc, std::span<const DWORD> pixels, HICON)
        {
            BITMAP bitmap{};
            require(GetObjectW(GetCurrentObject(dc, OBJ_BITMAP), sizeof(bitmap), &bitmap), "BPS candidate surface");
            const auto firstRow = [&](bool blue)
            {
                const auto it = std::ranges::find_if(pixels,
                                                     [blue](DWORD pixel)
                                                     {
                                                         const int difference =
                                                             int(pixel & 255) - int((pixel >> 16) & 255);
                                                         return blue ? difference > 64 : difference < -64;
                                                     });
                require(it != pixels.end(), "BPS text is visible");
                return MulDiv(int(it - pixels.begin()) / bitmap.bmWidth, 96, dpi);
            };
            const int code = firstRow(true);
            const int candidate = firstRow(false);
            // 85 + 20 px measured height + 6 px below code + 6 px above candidates.
            require(single ? code >= 100 && code <= 107 && candidate == code
                           : code >= 84 && code <= 91 && std::abs(candidate - code - 32) <= 1,
                    "BPS uses the shared font height and places both layouts inside the text panel");
            checked = true;
        };
        skin.showCandidates(host.window, {20, 20, 22, 40}, lines, true, true, true, single);
        ime::inspectLayer = {};
        require(checked, "inspect BPS text placement");
    }
}

void checkSkinFonts(const fs::path& root)
{
    const auto folder = ime::skin::activeFolder(root);
    const auto ini = folder / L"skin.ini";
    for (const auto section : {L"horizontal", L"vertical"})
    {
        require(WritePrivateProfileStringW(section, L"font", L"Arial", ini.c_str()) &&
                    WritePrivateProfileStringW(section, L"code_font", L"Missing Test Family", ini.c_str()) &&
                    WritePrivateProfileStringW(section, L"latin_font", L"missing test family", ini.c_str()) &&
                    WritePrivateProfileStringW(section, L"code_latin_font", L"Test Latin Missing", ini.c_str()),
                "prepare missing skin fonts");
    }
    const auto missing = ime::skin::missingFonts(folder);
    require(missing == std::vector<std::wstring>{L"Missing Test Family", L"Test Latin Missing"},
            "skip installed fonts and report each missing family once across layouts");
    require(ime::skin::fontSource(L"851TegakiZatsu") && ime::skin::fontSource(L"汉仪细圆简") &&
                !ime::skin::fontSource(L"https://example.org/font.ttf"),
            "only trusted font sources are available");
}

void checkQQSplitFrame(const fs::path& source, const fs::path& root)
{
    require(ime::skin::importFile(source, root), "import split QQ background");
    Host host;
    ime::SkinWindows skin;
    skin.load(root);
    const ime::SkinLine lines[]{{L"sgg", ime::SkinText::Code}, {L"1. 杠", ime::SkinText::Selected}};
    bool checked = false;
    ime::inspectLayer = [&](HDC dc, std::span<const DWORD> pixels, HICON)
    {
        BITMAP bitmap{};
        require(GetObjectW(GetCurrentObject(dc, OBJ_BITMAP), sizeof(bitmap), &bitmap), "QQ split surface");
        const int width = bitmap.bmWidth;
        require(!pixels.front() && !pixels[width - 1] && pixels[width / 2] == 0xffff0000,
                "QQ composition supplies both rounded top corners");
        require(!pixels.back() && !pixels[pixels.size() - width] && pixels[pixels.size() - width / 2] == 0xff0000ff,
                "QQ candidates retain both rounded bottom corners");
        for (int y = 0; y < bitmap.bmHeight; ++y)
        {
            require((pixels[y * width + width / 2] >> 24) == 255, "no seam between QQ backgrounds");
        }
        checked = true;
    };
    skin.showCandidates(host.window, {20, 20, 22, 40}, lines, false);
    ime::inspectLayer = {};
    require(checked, "inspect split QQ background");
}

void checkQQAnchors(const fs::path& root)
{
    const auto manifest = root / selected(root) / L"skin.ini";
    Host host;
    const ime::SkinLine lines[]{{L"awx", ime::SkinText::Code}, {L"1. 花", ime::SkinText::Selected}};
    // Place a small illustration in the transparent corners of the horizontal frame.
    for (const auto position : {L"2,0,0,16,16", L"6,0,0,16,16"})
    {
        require(WritePrivateProfileStringW(L"horizontal", L"overlay1", position, manifest.c_str()), "set QQ anchor");
        ime::SkinWindows skin;
        skin.load(root);
        bool bottomLeft = false, topRight = false;
        ime::inspectLayer = [&](HDC dc, std::span<const DWORD> pixels, HICON)
        {
            BITMAP bitmap{};
            require(GetObjectW(GetCurrentObject(dc, OBJ_BITMAP), sizeof(bitmap), &bitmap), "QQ candidate surface");
            const int inset = MulDiv(8, std::clamp(GetDpiForWindow(host.window), 96u, 288u), 96);
            const auto width = bitmap.bmWidth;
            bottomLeft = (pixels[(bitmap.bmHeight - 1 - inset) * width + inset] >> 24) != 0;
            topRight = (pixels[inset * width + width - 1 - inset] >> 24) != 0;
        };
        skin.showCandidates(host.window, {20, 20, 22, 40}, lines, true);
        ime::inspectLayer = {};
        require(bottomLeft == (*position == L'2') && topRight == (*position == L'6'), "QQ anchors 2 and 6");
    }
}

void checkStatusLogo(const fs::path& source, const fs::path& root)
{
    require(ime::skin::importFile(source, root), "import the single-row BPS fixture");
    const auto manifest = root / selected(root) / L"skin.ini";
    wchar_t slot[32]{};
    GetPrivateProfileStringW(L"status", L"logo", L"", slot, ARRAYSIZE(slot), manifest.c_str());
    require(std::wstring_view(slot) == L"2,1,26,26", "preserve a hidden logo slot next to the language button");

    Host host;
    require(host.window, "logo host");
    ime::SkinWindows skin;
    skin.load(root);
    HICON observed{};
    const auto render = [&](ime::Scheme scheme, int reference = 0)
    {
        std::vector<DWORD> frame;
        ime::inspectLayer = [&](HDC dc, std::span<const DWORD> pixels, HICON logo)
        {
            observed = logo;
            // Paint the expected resource onto a logo-free frame after presentation.
            if (reference)
            {
                const auto dpi = GetDpiForWindow(host.window);
                const int side = MulDiv(16, dpi, 96);
                const int x = (MulDiv(2, dpi, 96) + MulDiv(28, dpi, 96) - side) / 2;
                const int y = (MulDiv(2, dpi, 96) + MulDiv(28, dpi, 96) - side) / 2;
                const auto icon = static_cast<HICON>(
                    LoadImageW(ime::module, MAKEINTRESOURCEW(reference), IMAGE_ICON, side, side, LR_DEFAULTCOLOR));
                if (!icon)
                {
                    return;
                }
                const bool drawn = DrawIconEx(dc, x, y, icon, side, side, 0, nullptr, DI_NORMAL);
                DestroyIcon(icon);
                if (!drawn)
                {
                    return;
                }
                GdiFlush();
            }
            frame.assign(pixels.begin(), pixels.end());
        };
        skin.showStatus(host.window, scheme, L"Logo test", true, false, false, false, nullptr, nullptr);
        ime::inspectLayer = {};
        require(!frame.empty(), "render the status layer with embedded icon resources");
        return frame;
    };
    const auto setSlot = [&](const wchar_t* value)
    {
        require(WritePrivateProfileStringW(L"status", L"logo", value, manifest.c_str()), "change logo test slot");
        skin.load({});
        skin.load(root);
    };
    using enum ime::Scheme;
    const auto pinyin = render(Pinyin);
    const auto first = observed;
    require(first && render(Pinyin) == pinyin && observed == first, "reuse the icon across status redraws");
    setSlot(L"9,8,12,12");
    require(render(Pinyin) != pinyin && observed && observed != first, "reload a smaller icon for a smaller slot");
    setSlot(L"2,2,26,26");
    require(render(Pinyin) == pinyin, "an already aligned logo stays level with the language button");
    setSlot(slot);
    const auto wubi = render(Wubi);
    require(pinyin != wubi && render(Pinyin) == pinyin, "switch schemes on the same status window");
    setSlot(L"0,0,0,0");
    const auto blank = render(Pinyin);
    require(!observed && blank != pinyin && blank != wubi, "an explicitly empty slot disables the cached logo");
    require(std::ranges::contains(pinyin, 0xff228ee6u) && std::ranges::contains(wubi, 0xff228ee6u),
            "both status logos use the light blue button color");
    require(render(Pinyin, IDI_STATUS_PINYIN) == pinyin && render(Pinyin, IDI_STATUS_WUBI) == wubi,
            "align both scheme icons with the language button");
    setSlot(L"27,2,26,26");
    require(render(Pinyin) == blank, "skip a logo over the language button");
    setSlot(L"53,2,24,24");
    require(render(Wubi) == blank, "skip a logo over an automatically placed button");
    setSlot(nullptr);
    require(render(Pinyin) == pinyin, "restore the single-row logo for old caches without a logo key");

    skin.load({});
    const auto defaultPinyin = render(Pinyin);
    require(observed, "show the Pinyin logo on the default status bar");
    const auto defaultWubi = render(Wubi);
    require(observed && defaultWubi != defaultPinyin, "switch the default status logo with the scheme");
    RECT client{};
    const auto popup = FindWindowW(L"STATIC", L"Logo test  中  半  .,  皮");
    const auto dpi = std::clamp(GetDpiForWindow(host.window), 96u, 288u);
    require(popup && GetClientRect(popup, &client) && client.right == MulDiv(5 * 28, dpi, 96) &&
                client.bottom == MulDiv(29, dpi, 96),
            "default status bar has five compact columns");
}

void checkNarrowStatus(const fs::path& root)
{
    constexpr auto id = "11111111111111111111111111111111";
    const auto folder = root / id;
    fs::create_directory(folder);
    std::ofstream(root / L"active.txt", std::ios::binary) << id;
    std::ofstream(folder / L"skin.ini") << "[skin]\nversion=2\n";
    // An opaque 1 by 2048 PNG.
    constexpr unsigned char png[]{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48,
                                  0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x00, 0x08, 0x06, 0x00, 0x00,
                                  0x00, 0xe7, 0xa6, 0x59, 0x4b, 0x00, 0x00, 0x00, 0x29, 0x49, 0x44, 0x41, 0x54, 0x78,
                                  0xda, 0xed, 0xc4, 0x41, 0x0d, 0x00, 0x00, 0x0c, 0x03, 0xa1, 0xf3, 0x6f, 0x7a, 0xd3,
                                  0xd1, 0x04, 0x1e, 0x54, 0x5d, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49,
                                  0x92, 0x24, 0x49, 0x92, 0x24, 0x69, 0xa9, 0x07, 0x8a, 0x73, 0xf8, 0x6a, 0x5d, 0xac,
                                  0x16, 0x40, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};
    std::ofstream(folder / L"status.png", std::ios::binary).write(reinterpret_cast<const char*>(png), sizeof(png));
    require(transparentPixels(folder / L"status.png") == 0, "narrow status fixture decodes");

    Host host;
    require(host.window, "narrow status host");
    ime::SkinWindows skin;
    skin.load(root);
    auto clicked = ime::StatusButton::Language;
    skin.showStatus(host.window, ime::Scheme::Pinyin, L"MinusIME narrow status test", true, false, false, false,
                    [](void* context, ime::StatusButton button, HWND)
                    {
                        *static_cast<ime::StatusButton*>(context) = button;
                    },
                    &clicked,
                    [](void*) noexcept -> ime::BaseDictionaryMenu
                    {
                        return {{true, false, false, true, true, true}, ime::BaseDictionarySource::RimeIce};
                    });
    const auto popup = FindWindowW(L"STATIC", L"MinusIME narrow status test  中  半  .,  皮");
    RECT client{};
    require(popup && GetWindow(popup, GW_OWNER) == host.window && GetClientRect(popup, &client) && client.right >= 4,
            "narrow status image falls back to a usable popup");
    const auto point = MAKELPARAM(client.right - 2, client.bottom / 2);
    SendMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, point);
    SendMessageW(popup, WM_LBUTTONUP, 0, point);
    require(clicked == ime::StatusButton::Skin, "last status button stays clickable");

    bool layoutMenu = false;
    require(SetWindowSubclass(
                popup,
                [](HWND window, UINT message, WPARAM key, LPARAM position, UINT_PTR, DWORD_PTR data) -> LRESULT
                {
                    if (message == WM_INITMENUPOPUP)
                    {
                        const auto menu = reinterpret_cast<HMENU>(key);
                        wchar_t horizontal[32]{}, vertical[32]{}, settings[32]{}, dictionary[32]{};
                        GetMenuStringW(menu, 0, horizontal, ARRAYSIZE(horizontal), MF_BYPOSITION);
                        GetMenuStringW(menu, 1, vertical, ARRAYSIZE(vertical), MF_BYPOSITION);
                        GetMenuStringW(menu, 3, settings, ARRAYSIZE(settings), MF_BYPOSITION);
                        wchar_t reset[32]{};
                        GetMenuStringW(menu, 4, reset, ARRAYSIZE(reset), MF_BYPOSITION);
                        wchar_t skins[32]{}, cells[32]{};
                        GetMenuStringW(menu, 5, skins, ARRAYSIZE(skins), MF_BYPOSITION);
                        GetMenuStringW(menu, 6, cells, ARRAYSIZE(cells), MF_BYPOSITION);
                        GetMenuStringW(menu, 7, dictionary, ARRAYSIZE(dictionary), MF_BYPOSITION);
                        const auto submenu = GetSubMenu(menu, 7);
                        wchar_t wanxiang[32]{}, ice[32]{};
                        GetMenuStringW(submenu, 2, wanxiang, ARRAYSIZE(wanxiang), MF_BYPOSITION);
                        GetMenuStringW(submenu, 3, ice, ARRAYSIZE(ice), MF_BYPOSITION);
                        MENUITEMINFOW selected{sizeof(selected)};
                        selected.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID;
                        *reinterpret_cast<bool*>(data) =
                            GetMenuItemCount(menu) == 8 && std::wstring_view(skins) == L"加载皮肤" &&
                            std::wstring_view(cells) == L"加载细胞词库" &&
                            GetMenuItemID(menu, 5) ==
                                ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::Skin) &&
                            GetMenuItemID(menu, 6) ==
                                ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::CellDictionary) &&
                            std::wstring_view(horizontal) == L"候选窗口横版" &&
                            std::wstring_view(reset) == L"恢复默认皮肤" &&
                            GetMenuItemID(menu, 4) ==
                                ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::ResetSkin) &&
                            std::wstring_view(vertical) == L"候选窗口竖版" && std::wstring_view(settings) == L"设置" &&
                            GetMenuItemID(menu, 3) ==
                                ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::Settings) &&
                            (GetMenuState(menu, 1, MF_BYPOSITION) & MF_CHECKED) &&
                            std::wstring_view(dictionary) == L"基础码表" && GetMenuItemCount(submenu) == 4 &&
                            std::wstring_view(wanxiang) == L"万象拼音" && std::wstring_view(ice) == L"雾凇拼音" &&
                            GetMenuItemInfoW(submenu, 3, TRUE, &selected) && (selected.fType & MFT_RADIOCHECK) &&
                            (selected.fState & MFS_CHECKED) &&
                            selected.wID ==
                                ime::statusCommandFirst +
                                    static_cast<UINT>(ime::dictionaryButton(ime::BaseDictionarySource::RimeIce));
                        PostMessageW(window, WM_CANCELMODE, 0, 0);
                    }
                    if (message == WM_CANCELMODE)
                    {
                        EndMenu();
                    }
                    return DefSubclassProc(window, message, key, position);
                },
                2, reinterpret_cast<DWORD_PTR>(&layoutMenu)),
            "observe status context menu");
    SendMessageW(popup, WM_RBUTTONUP, 0, point);
    require(layoutMenu && clicked == ime::StatusButton::Skin,
            "status menu lists and checks installed base dictionaries");
    SendMessageW(popup, WM_COMMAND, ime::statusCommandFirst + static_cast<UINT>(ime::StatusButton::ResetSkin), 0);
    require(clicked == ime::StatusButton::ResetSkin, "reset skin is independent of the skin picker");
    for (auto button : {ime::StatusButton::Skin, ime::StatusButton::CellDictionary})
    {
        SendMessageW(popup, WM_COMMAND, ime::statusCommandFirst + static_cast<UINT>(button), 0);
        require(clicked == button, "dispatch skin and dictionary dialog commands");
    }
}

void checkStatus(const fs::path& source, const fs::path& root, SIZE size, const std::array<POINT, 4>& points)
{
    require(ime::skin::importFile(source, root), "load status skin");
    Host host;
    require(host.window, "status host");
    ime::SkinWindows skin;
    skin.load(root);
    std::optional<ime::StatusButton> clicked;
    skin.showStatus(host.window, ime::Scheme::Pinyin, L"MinusIME status test", true, false, false, false,
                    [](void* context, ime::StatusButton button, HWND)
                    {
                        *static_cast<std::optional<ime::StatusButton>*>(context) = button;
                    },
                    &clicked);
    const auto popup = FindWindowW(L"STATIC", L"MinusIME status test  中  半  .,  皮");
    RECT client{};
    auto dpi = source.extension() == L".ssf" ? 96u : GetDpiForWindow(host.window);
    if (source.extension() == L".qpys" && dpi >= 192)
    {
        dpi = dpi / 96 * 96;
    }
    require(popup && GetWindow(popup, GW_OWNER) == host.window && GetClientRect(popup, &client) &&
                client.right == MulDiv(size.cx, dpi, 96) && client.bottom == MulDiv(size.cy, dpi, 96),
            "status window keeps the design canvas");
    for (size_t i = 0; i < points.size(); ++i)
    {
        const auto point = MAKELPARAM(MulDiv(points[i].x, dpi, 96), MulDiv(points[i].y, dpi, 96));
        clicked.reset();
        SendMessageW(popup, WM_MOUSEMOVE, 0, point);
        SendMessageW(popup, WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(popup, WM_LBUTTONUP, 0, point);
        SendMessageW(popup, WM_MOUSELEAVE, 0, 0);
        require(clicked == static_cast<ime::StatusButton>(i), "click status icon at its rendered position");
    }
}

void checkDuckling(const fs::path& dir, const fs::path& root)
{
    if (!fs::exists(dir))
    {
        return;
    }
    size_t imported = 0;
    for (const auto& sample : fs::directory_iterator(dir))
    {
        if (sample.path().extension() != L".skn")
        {
            continue;
        }
        require(ime::skin::importFile(sample.path(), root), "import Duckling Wubi skin");
        ++imported;
        const auto active = root / selected(root);
        const auto manifest = active / L"skin.ini";
        wchar_t source[16]{};
        GetPrivateProfileStringW(L"skin", L"source", L"", source, ARRAYSIZE(source), manifest.c_str());
        require(std::wstring_view(source) == L"skn", "Duckling source tag");
        for (const auto name : {L"horizontal.png", L"vertical.png", L"status.png"})
        {
            require(fs::exists(active / name), "Duckling windows converted");
        }
        const auto stem = sample.path().stem();
        for (const auto name : {L"horizontal.png", L"vertical.png"})
        {
            const auto pixels = pngPixels(active / name);
            require(std::ranges::none_of(pixels,
                                         [](DWORD p)
                                         {
                                             return (p >> 24) && (p & 0xffffff) == 0xff00ff;
                                         }),
                    "Duckling transparent pixels never render magenta");
            if (stem == L"Skin-A02" || stem == L"Skin-A03")
            {
                require(pixels.at(30 * 60 + 30) == 0xecffffff, "Duckling translucent white behind black text");
            }
            if (stem == L"Skin-B02")
            {
                require(pixels.front() == 0 && (pixels.at(20 * 60 + 5) >> 24) == 236,
                        "Duckling preserves the corner and fills the keyed border from the gradient");
            }
        }
        if (stem != L"Skin-A01")
        {
            continue;
        }
        wchar_t value[32]{};
        GetPrivateProfileStringW(L"vertical", L"slice", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"10,10,10,10", "Duckling border slices");
        GetPrivateProfileStringW(L"vertical", L"margin", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"12,8,12,8", "Duckling content margins");
        GetPrivateProfileStringW(L"horizontal", L"text", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"000000", "Duckling candidate color");
        GetPrivateProfileStringW(L"horizontal", L"selected", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"B42020", "Duckling selected color");
        GetPrivateProfileStringW(L"horizontal", L"code", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"0030D8", "Duckling code color");
        for (const auto* name : ime::skin::ducklingAssets)
        {
            require(fs::exists(active / (std::wstring(name) + L".png")), "Duckling candidate artwork");
        }
        GetPrivateProfileStringW(L"vertical", L"fill_insets", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"3,3,8,8", "Duckling inner frame excludes its shadow");
        GetPrivateProfileStringW(L"vertical", L"caret", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"2D3741", "Duckling caret color");
        require(GetPrivateProfileIntW(L"status", L"width", 0, manifest.c_str()) == 89 &&
                    GetPrivateProfileIntW(L"status", L"height", 0, manifest.c_str()) == 23,
                "Duckling status bar keeps its design size");
        GetPrivateProfileStringW(L"status", L"button_language", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"55,6,16,9", "Duckling language slot keeps its rectangle");
        GetPrivateProfileStringW(L"status", L"button_skin", L"", value, ARRAYSIZE(value), manifest.c_str());
        require(std::wstring_view(value) == L"6,4,13,15", "Duckling skin slot keeps its rectangle");

        Host host;
        require(host.window, "Duckling render host");
        ime::SkinWindows skin;
        skin.load(root);
        require(skin.duckling(), "Duckling uses its own candidate style");
        using ime::SkinText;
        const ime::SkinLine lines[]{{L"gg", SkinText::Code},
                                    {L"五", SkinText::Selected, L"1.", L"hg"},
                                    {L"王", SkinText::Normal, L"2.", L"gg"}};
        const auto dpi = GetDpiForWindow(host.window);
        for (const bool horizontal : {true, false})
        {
            skin.showCandidates(host.window, {20, 20, 22, 40}, lines, horizontal);
            const auto popup = FindWindowW(L"STATIC", L"gg\r\n1.五hg\r\n2.王gg");
            RECT client{};
            require(popup && GetWindow(popup, GW_OWNER) == host.window && GetClientRect(popup, &client) &&
                        client.right >= MulDiv(60, dpi, 96) && client.bottom >= MulDiv(90, dpi, 96),
                    "Duckling candidate window covers the artwork");
        }
        require(transparentPixels(active / L"status.png") > 0, "Duckling status corners keep BMP alpha");
        checkStatus(sample.path(), root, {89, 23}, {{{63, 10}, {30, 12}, {46, 11}, {12, 11}}});

        // Replace A01's optional final entry with an empty stored entry, then corrupt its CRC.
        std::ifstream input(sample.path(), std::ios::binary);
        std::string bytes(std::istreambuf_iterator<char>{input}, {});
        const auto last = bytes.rfind("ZC\x01\x02");
        require(last != bytes.npos, "Duckling central directory");
        bytes.replace(last + 10, 2, 2, '\0');
        bytes.replace(last + 16, 12, 12, '\0');
        const auto stored = root / L"stored.skn";
        std::ofstream(stored, std::ios::binary).write(bytes.data(), bytes.size());
        require(ime::skin::importFile(stored, root), "Duckling accepts valid stored entry");
        const auto before = selected(root);
        bytes[last + 16] = 1;
        std::ofstream(stored, std::ios::binary).write(bytes.data(), bytes.size());
        require(!ime::skin::importFile(stored, root) && selected(root) == before,
                "Duckling rejects wrong stored CRC without changing active skin");
    }
    require(imported >= 11, "Duckling fixtures");
}

void checkBaiduCandidateResize(const fs::path& source, const fs::path& root, SIZE horizontal, int verticalHeight)
{
    require(ime::skin::importFile(source, root), "load Baidu candidate skin");
    const auto manifest = root / selected(root) / L"skin.ini";
    wchar_t margin[32]{};
    GetPrivateProfileStringW(L"vertical", L"code_margin", L"", margin, ARRAYSIZE(margin), manifest.c_str());
    require(std::wstring_view(margin) == L"20,24,38,2", "Baidu code uses its own margins");
    require(GetPrivateProfileIntW(L"vertical", L"candidate_gap", 0, manifest.c_str()) == 8,
            "Baidu candidate gap includes the code bottom and candidate top margins");
    Host host;
    require(host.window, "Baidu candidate host");

    ime::SkinWindows skin;
    skin.load(root);
    using ime::SkinText;
    const ime::SkinLine lines[]{{L"gg  1/12", SkinText::Code}, {L"► 1. 五", SkinText::Selected},
                                {L"2. 珏", SkinText::Normal},  {L"3. 瑟", SkinText::Normal},
                                {L"4. 琴", SkinText::Normal},  {L"5. 琵", SkinText::Normal}};
    const RECT caret{20, 20, 22, 40};
    skin.showCandidates(host.window, caret, lines, true);
    const auto popup = FindWindowW(L"STATIC", L"gg  1/12\r\n► 1. 五\r\n2. 珏\r\n3. 瑟\r\n4. 琴\r\n5. 琵");
    RECT client{};
    const auto dpi = GetDpiForWindow(host.window);
    require(popup && GetWindow(popup, GW_OWNER) == host.window && GetClientRect(popup, &client) &&
                client.right > MulDiv(horizontal.cx, dpi, 96) && client.bottom == MulDiv(horizontal.cy, dpi, 96),
            "Baidu horizontal candidates widen at the original artwork height");
    skin.showCandidates(host.window, caret, lines, false);
    require(GetClientRect(popup, &client) && client.bottom > MulDiv(verticalHeight, dpi, 96),
            "Baidu vertical frame expands for additional candidates");

    std::vector<ime::SkinLine> wrapped(std::begin(lines), std::end(lines));
    wrapped.insert(wrapped.end(), 7, {L"一条用于验证候选窗口换行后的较长候选词", SkinText::Normal});
    skin.showCandidates(host.window, caret, wrapped, true);
    require(GetClientRect(popup, &client) && client.bottom > MulDiv(horizontal.cy, dpi, 96),
            "Baidu horizontal frame grows when candidates wrap");
    skin.showCandidates(host.window, caret, lines, true);
    require(GetClientRect(popup, &client) && client.bottom == MulDiv(horizontal.cy, dpi, 96),
            "Baidu restores the horizontal frame after the wrapped candidates are removed");
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3 || FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
    {
        return 2;
    }
    ime::module = GetModuleHandleW(nullptr);
    struct Apartment
    {
        ~Apartment()
        {
            CoUninitialize();
        }
    } apartment;
    try
    {
        const auto root = fs::temp_directory_path() / (L"MinusIME-skin-" + std::to_wstring(GetCurrentProcessId()));
        require(fs::create_directory(root), "temporary skin directory");
        struct Cleanup
        {
            const fs::path& root;
            ~Cleanup()
            {
                std::error_code error;
                fs::remove_all(root, error);
            }
        } cleanup{root};
        if (std::wstring_view(argv[1]) == L"--duckling")
        {
            checkDuckling(argv[2], root);
            return 0;
        }
        checkSogouText(root);
        checkQQSplitFrame(fs::path(argv[2]).parent_path() / L"split.qpys", root);
        checkStatusLogo(argv[2], root);
        require(ime::skin::importFile(fs::path(argv[2]).parent_path() / L"animated.bps", root), "animated BPS");
        checkAnimation(root, L"2,28");
        checkBaiduText(root);
        checkSkinFonts(root);
        require(ime::skin::importFile(fs::path(argv[2]).parent_path() / L"indexed.ssf", root), "indexed SSF");
        checkAnimation(root, L"2,40");
        require(transparentPixels(ime::skin::activeFolder(root) / L"horizontal-animation.png") == 2 * 8 * 72,
                "preserve the transparent palette entry in both APNG frames");
        require(ime::skin::importFile(fs::path(argv[2]).parent_path() / L"animated.ssf", root), "animated SSF");
        checkAnimation(root, L"2,100", true);
        const auto ssf = ime::skin::activeFolder(root) / L"skin.ini";
        wchar_t anchor[32]{};
        GetPrivateProfileStringW(L"horizontal", L"overlay0", L"", anchor, ARRAYSIZE(anchor), ssf.c_str());
        require(std::wstring_view(anchor) == L"8,7,3,0,0", "anchor the SSF menu animation to the bottom right");
        size_t imported = 0;
        for (const auto& sample : fs::directory_iterator(argv[1]))
        {
            const auto& path = sample.path();
            const auto extension = path.extension();
            if (extension != L".ssf" && extension != L".qpys" && extension != L".bps")
            {
                continue;
            }
            if (!ime::skin::importFile(path, root))
            {
                std::wcerr << path.filename().native() << L'\n';
                throw std::runtime_error("native import failed");
            }
            ++imported;
            const auto active = root / selected(root);
            require(fs::exists(active / L"skin.ini"), "skin manifest");
            wchar_t logo[32]{};
            GetPrivateProfileStringW(L"status", L"logo", L"", logo, ARRAYSIZE(logo), (active / L"skin.ini").c_str());
            if (path.stem() == L"纯白" || path.stem() == L"极简皮肤-手心风格")
            {
                require(std::wstring_view(logo) == L"2,1,26,26", "preserve the reserved BPS logo rectangle");
            }
            if (path.stem() == L"左然·你是我心动的唯一真相" || path.stem() == L"多肉-向阳")
            {
                require(std::wstring_view(logo) == L"0,0,0,0",
                        "ignore hidden BPS placeholders over artwork or buttons");
            }
            if (extension != L".bps")
            {
                require(!*logo, "do not infer a logo from an SSF or QPYS status background");
            }
            if (extension == L".qpys" || path.stem() == L"左然·你是我心动的唯一真相" || path.stem() == L"维尼熊")
            {
                require(fs::exists(active / L"hover-status-zh.png") && fs::exists(active / L"down-status-zh.png"),
                        "status hover and pressed frames are imported");
            }
            for (const auto name : {L"horizontal.png", L"vertical.png", L"status.png"})
            {
                require(fs::exists(active / name), "all sample windows converted");
            }
            if (path.stem() == L"维尼熊")
            {
                require(transparentPixels(active / L"horizontal.png") == 11286, "horizontal BMP color key");
                require(transparentPixels(active / L"vertical.png") == 0, "disabled vertical color key");
                require(transparentPixels(active / L"status-zh.png") == 0, "SSF button BMP is imported");
            }
            if (extension == L".qpys")
            {
                require(fs::exists(active / L"status-zh.png") && fs::exists(active / L"status-en-punctuation.png"),
                        "QQ status sprite frames are imported");
                require(fs::exists(active / L"horizontal-overlay1.png") &&
                            fs::exists(active / L"vertical-overlay0.png"),
                        "QQ candidate artwork is imported in both layouts");
                const auto manifest = active / L"skin.ini";
                require(GetPrivateProfileIntW(L"horizontal", L"compact", 0, manifest.c_str()) == 1 &&
                            GetPrivateProfileIntW(L"vertical", L"compact", 0, manifest.c_str()) == 1,
                        "QQ candidates fit the text and artwork");
                wchar_t horizontalSlice[32]{}, verticalSlice[32]{};
                GetPrivateProfileStringW(L"horizontal", L"slice", L"", horizontalSlice, ARRAYSIZE(horizontalSlice),
                                         manifest.c_str());
                GetPrivateProfileStringW(L"vertical", L"slice", L"", verticalSlice, ARRAYSIZE(verticalSlice),
                                         manifest.c_str());
                require(std::wstring_view(horizontalSlice) != verticalSlice, "QQ layouts keep their own background");
                if (path.stem() == L"1041976275")
                {
                    require(fs::exists(active / L"status-overlay0.png"), "QQ status illustration is imported");
                    wchar_t latin[64]{};
                    GetPrivateProfileStringW(L"vertical", L"code_latin_font", L"", latin, ARRAYSIZE(latin),
                                             manifest.c_str());
                    require(std::wstring_view(latin) == L"Arial" &&
                                GetPrivateProfileIntW(L"horizontal", L"latin_bold", 0, manifest.c_str()),
                            "import both composition and candidate fonts");
                    checkAnimation(root, L"46,100", true);
                    checkQQAnchors(root);
                }
            }
            if (path.stem() == L"像素青苹果喵")
            {
                checkAnimation(root, L"4,125");
                Host host;
                ime::SkinWindows skin;
                skin.load(root);
                const ime::SkinLine lines[]{{L"ni", ime::SkinText::Code},
                                            {L"1. 你", ime::SkinText::Selected},
                                            {L"2. 泥", ime::SkinText::Normal},
                                            {L"3. 拟", ime::SkinText::Normal}};
                skin.showCandidates(host.window, {20, 20, 22, 40}, lines, false);
                RECT rect{};
                const auto popup = FindWindowW(L"STATIC", L"ni\r\n1. 你\r\n2. 泥\r\n3. 拟");
                require(popup && GetClientRect(popup, &rect) &&
                            rect.bottom == MulDiv(230, GetDpiForWindow(host.window), 96),
                        "SSF candidates fit inside the fixed bottom slice without stretching the artwork");
            }
            if (extension == L".bps" || path.stem() == L"像素青苹果喵")
            {
                for (const auto& states : ime::statusButtonImages)
                {
                    for (const auto filename : states)
                    {
                        require(!filename || fs::exists(active / filename), "all status icon variants are imported");
                    }
                }
            }
            if (path.stem() == L"多肉-向阳" || path.stem() == L"【雨欣】蓝色海洋")
            {
                const auto manifest = active / L"skin.ini";
                const UINT tileY = path.stem() == L"多肉-向阳" ? 1 : 0;
                for (const auto layout : {L"horizontal", L"vertical"})
                {
                    require(GetPrivateProfileIntW(layout, L"tile_x", 0, manifest.c_str()) == 1 &&
                                GetPrivateProfileIntW(layout, L"tile_y", 0, manifest.c_str()) == tileY,
                            "Baidu draw style selects the tiling axes");
                }
            }
        }
        require(imported >= 8, "vendor fixtures");
        checkDuckling(fs::path(argv[1]) / L"DucklingWB_33_v3.3.0.0/Skins", root);
        auto illustrated = fs::path(argv[1]) / L"喵喵很坚强.ssf";
        if (!fs::exists(illustrated))
        {
            illustrated = fs::path(argv[1]).parent_path() / L"喵喵很坚强.ssf";
        }
        if (fs::exists(illustrated))
        {
            require(ime::skin::importFile(illustrated, root), "illustrated SSF");
            const auto manifest = root / selected(root) / L"skin.ini";
            wchar_t value[64]{};
            GetPrivateProfileStringW(L"horizontal", L"margin", L"", value, ARRAYSIZE(value), manifest.c_str());
            require(std::wstring_view(value) == L"57,88,160,3", "SSF candidate margins");
            GetPrivateProfileStringW(L"vertical", L"code_margin", L"", value, ARRAYSIZE(value), manifest.c_str());
            require(std::wstring_view(value) == L"26,17,30,3", "independent SSF code margins");
            GetPrivateProfileStringW(L"horizontal", L"candidate_gap", L"", value, ARRAYSIZE(value), manifest.c_str());
            require(std::wstring_view(value) == L"18", "space between the code and candidate rows");
            GetPrivateProfileStringW(L"status", L"button_language", L"", value, ARRAYSIZE(value), manifest.c_str());
            require(std::wstring_view(value) == L"112,61,26,26", "language button keeps its source position and size");
            GetPrivateProfileStringW(L"status", L"button_skin", L"", value, ARRAYSIZE(value), manifest.c_str());
            require(std::wstring_view(value) == L"112,87,26,26", "skin button keeps its source position and size");
        }
        const auto active = selected(root);
        require(!ime::skin::importFile(root / active / L"skin.ini", root) && selected(root) == active,
                "skin cache cannot be imported");
        const auto broken = root / L"broken.ssf";
        std::ofstream(broken) << "invalid";
        require(!ime::skin::importFile(broken, root) && selected(root) == active, "preserve active skin on error");
        checkGrayscaleText();
        checkCandidateResize(fs::path(argv[1]) / L"星语糯糯.ssf", root);
        checkBaiduCandidateResize(fs::path(argv[1]) / L"莫弈·你是我心动的唯一真相.bps", root, {255, 114}, 116);
        checkBaiduCandidateResize(fs::path(argv[1]) / L"左然·你是我心动的唯一真相.bps", root, {256, 114}, 118);
        checkStatus(fs::path(argv[1]) / L"左然·你是我心动的唯一真相.bps", root, {191, 82},
                    {{{9, 42}, {68, 53}, {44, 53}, {92, 53}}});
        checkStatus(fs::path(argv[1]) / L"1041976275.qpys", root, {170, 130},
                    {{{29, 83}, {17, 118}, {33, 48}, {41, 118}}});
        checkStatus(fs::path(argv[1]) / L"3994505827.qpys", root, {103, 73},
                    {{{91, 36}, {67, 12}, {83, 57}, {91, 12}}});
        checkStatus(fs::path(argv[1]) / L"星语糯糯.ssf", root, {200, 200},
                    {{{114, 179}, {164, 179}, {188, 179}, {139, 180}}});
        checkStatus(fs::path(argv[1]) / L"维尼熊.ssf", root, {102, 21}, {{{28, 10}, {44, 10}, {60, 10}, {78, 10}}});
        checkStatus(fs::path(argv[1]) / L"【初久】流星夜.ssf", root, {174, 111},
                    {{{157, 26}, {138, 99}, {157, 58}, {162, 99}}});
        checkStatus(fs::path(argv[1]) / L"艾因·时空中的绘旅人皮肤.ssf", root, {320, 200},
                    {{{27, 159}, {284, 168}, {308, 168}, {48, 180}}});
        require(fs::exists(root / selected(root) / L"status-overlay0.png"), "SSF illustration over transparent bar");
        const auto blue = fs::path(argv[1]) / L"【雨欣】魅惑蓝.bps";
        if (fs::exists(blue))
        {
            checkStatus(blue, root, {129, 52}, {{{48, 27}, {69, 27}, {86, 27}, {102, 26}}});
        }
        const auto white = fs::path(argv[1]) / L"纯白.bps";
        if (fs::exists(white))
        {
            checkStatus(white, root, {132, 28}, {{{40, 15}, {65, 15}, {89, 15}, {113, 15}}});
        }
        checkNarrowStatus(root);
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
