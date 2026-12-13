#include "skin.h"
#include "skin_text.h"
#include "server.h"

#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <windowsx.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <format>
#include <optional>
#include <type_traits>
#include <vector>

namespace ime::skin
{
using Microsoft::WRL::ComPtr;

namespace
{
class OutlineRenderer final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IDWriteTextRenderer>
{
  public:
    OutlineRenderer(ID2D1Factory& factory, ID2D1RenderTarget& target, ID2D1Brush& brush)
        : factory_(factory), target_(target), brush_(brush)
    {
    }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override
    {
        *disabled = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override
    {
        *transform = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* scale) override
    {
        *scale = 1;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
                                           const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*,
                                           IUnknown*) override
    {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(factory_.CreatePathGeometry(&path)) || FAILED(path->Open(&sink)) ||
            FAILED(run->fontFace->GetGlyphRunOutline(run->fontEmSize, run->glyphIndices, run->glyphAdvances,
                                                     run->glyphOffsets, run->glyphCount, run->isSideways,
                                                     run->bidiLevel & 1, sink.Get())) ||
            FAILED(sink->Close()))
        {
            target_.DrawGlyphRun({x, y}, run, &brush_, mode);
            return S_OK;
        }
        // Fill the original outlines so horizontal strokes retain fractional pixel coverage.
        target_.SetTransform(D2D1::Matrix3x2F::Translation(x, y));
        target_.FillGeometry(path.Get(), &brush_);
        target_.SetTransform(D2D1::Matrix3x2F::Identity());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawInlineObject(void* context, FLOAT x, FLOAT y, IDWriteInlineObject* object,
                                               BOOL sideways, BOOL rtl, IUnknown* effect) override
    {
        return object->Draw(context, this, x, y, sideways, rtl, effect);
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override
    {
        return E_NOTIMPL;
    }

  private:
    ID2D1Factory& factory_;
    ID2D1RenderTarget& target_;
    ID2D1Brush& brush_;
};
} // namespace

TextRenderer::TextRenderer()
{
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(write_.GetAddressOf()));
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf());
}

ComPtr<IDWriteTextFormat> TextRenderer::format(const wchar_t* family, float pixels) const
{
    ComPtr<IDWriteFontCollection> fonts;
    UINT32 index{};
    BOOL found{};
    if (!write_ || FAILED(write_->GetSystemFontCollection(&fonts)))
    {
        return {};
    }
    if (FAILED(fonts->FindFamilyName(family, &index, &found)) || !found)
    {
        family = L"Microsoft YaHei UI";
    }
    ComPtr<IDWriteTextFormat> result;
    ComPtr<IDWriteInlineObject> ellipsis;
    const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER};
    if (FAILED(write_->CreateTextFormat(family, fonts.Get(), DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, pixels, L"zh-CN", &result)) ||
        FAILED(result->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP)) ||
        FAILED(write_->CreateEllipsisTrimmingSign(result.Get(), &ellipsis)) ||
        FAILED(result->SetTrimming(&trim, ellipsis.Get())))
    {
        return {};
    }
    return result;
}

ComPtr<IDWriteTextLayout> TextRenderer::layout(IDWriteTextFormat* format, std::wstring_view text, float width,
                                               float height) const
{
    ComPtr<IDWriteTextLayout> result;
    if (!format ||
        FAILED(write_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, width, height, &result)))
    {
        return {};
    }
    return result;
}

bool TextRenderer::draw(HDC dc, SIZE size, std::span<const TextRun> runs) const
{
    if (runs.empty())
    {
        return true;
    }
    // Layout coordinates already include the host DPI. Keep one Direct2D unit per DIB pixel.
    const auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96, 96);
    const RECT bounds{0, 0, size.cx, size.cy};
    ComPtr<ID2D1DCRenderTarget> target;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (!d2d_ || FAILED(d2d_->CreateDCRenderTarget(&props, &target)) || FAILED(target->BindDC(dc, &bounds)) ||
        FAILED(target->CreateSolidColorBrush(D2D1::ColorF(0u), &brush)))
    {
        return false;
    }
    auto renderer = Microsoft::WRL::Make<OutlineRenderer>(*d2d_.Get(), *target.Get(), *brush.Get());
    if (!renderer)
    {
        return false;
    }
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    target->BeginDraw();
    for (const auto& run : runs)
    {
        brush->SetColor(D2D1::ColorF(run.rgb));
        const auto [x, y] = run.origin;
        const auto clip = D2D1::RectF(x, y, x + run.layout->GetMaxWidth(), y + run.layout->GetMaxHeight());
        target->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        const HRESULT hr = run.layout->Draw(nullptr, renderer.Get(), x, y);
        target->PopAxisAlignedClip();
        if (FAILED(hr))
        {
            target->EndDraw();
            return false;
        }
    }
    return SUCCEEDED(target->EndDraw());
}
} // namespace ime::skin

namespace ime
{
namespace
{

using namespace Gdiplus;

struct Style
{
    struct Overlay
    {
        std::unique_ptr<Bitmap> image;
        int align, x, y, width, height;
        RECT ink;
    };

    struct StatusIcon
    {
        std::unique_ptr<Bitmap> image;
        RECT ink{};
    };

    std::unique_ptr<Bitmap> image;
    std::array<int, 4> slices{};
    bool tileX{};
    bool tileY{};
    std::array<int, 4> margins{12, 7, 12, 7};
    std::optional<std::array<int, 4>> codeMargins;
    int candidateGap{};
    std::wstring font = L"Microsoft YaHei UI";
    int size = 15;
    Color text{255, 27, 37, 51};
    Color selected{255, 23, 80, 168};
    Color code{255, 73, 86, 106};
    RECT artwork{};
    std::vector<Overlay> overlays;
    bool compact{};
    bool baiduCandidate{};
    std::array<std::array<int, 4>, 4> statusButtons{};
    std::array<std::array<StatusIcon, 2>, 4> statusIcons{};
};

std::wstring setting(const wchar_t* section, const wchar_t* key, const std::filesystem::path& ini)
{
    wchar_t value[128]{};
    const auto length = GetPrivateProfileStringW(section, key, L"", value, ARRAYSIZE(value), ini.c_str());
    return length < ARRAYSIZE(value) - 1 ? std::wstring(value, length) : std::wstring{};
}

std::array<int, 4> insets(const std::wstring& value, std::array<int, 4> fallback, int maximum)
{
    std::array<int, 4> result{};
    wchar_t next = 0;
    if (swscanf_s(value.c_str(), L"%d,%d,%d,%d%lc", &result[0], &result[1], &result[2], &result[3], &next, 1u) != 4)
    {
        return fallback;
    }
    for (auto& side : result)
    {
        side = std::clamp(side, 0, maximum);
    }
    return result;
}

Color readColor(const std::wstring& value, Color fallback)
{
    if (value.size() != 6 || value.find_first_not_of(L"0123456789abcdefABCDEF") != value.npos)
    {
        return fallback;
    }
    return Color(static_cast<ARGB>(0xff000000 | wcstoul(value.c_str(), nullptr, 16)));
}

RECT artworkBounds(Bitmap& image, bool allowEmpty = false)
{
    const auto width = static_cast<int>(image.GetWidth());
    const auto height = static_cast<int>(image.GetHeight());
    RECT bounds{0, 0, width, height};
    BitmapData pixels{};
    const Rect area(0, 0, width, height);
    if (image.LockBits(&area, ImageLockModeRead, PixelFormat32bppARGB, &pixels) != Ok)
    {
        return bounds;
    }
    RECT visible{width, height, 0, 0};
    for (int y = 0; y < height; ++y)
    {
        const auto* row = reinterpret_cast<const BYTE*>(pixels.Scan0) + ptrdiff_t(y) * pixels.Stride;
        for (int x = 0; x < width; ++x)
        {
            if (row[x * 4 + 3] < 32)
            {
                continue;
            }
            visible.left = std::min(visible.left, LONG(x));
            visible.top = std::min(visible.top, LONG(y));
            visible.right = std::max(visible.right, LONG(x + 1));
            visible.bottom = std::max(visible.bottom, LONG(y + 1));
        }
    }
    image.UnlockBits(&pixels);
    return !allowEmpty && IsRectEmpty(&visible) ? bounds : visible;
}

std::unique_ptr<Bitmap> loadPng(const std::filesystem::path& path)
{
    std::error_code error;
    const auto bytes = std::filesystem::file_size(path, error);
    if (!error && bytes >= 24 && bytes <= 16 * 1024 * 1024)
    {
        // Read the PNG dimensions before handing the file to GDI+.
        std::ifstream file(path, std::ios::binary);
        std::array<unsigned char, 24> header{};
        const auto dimension = [&](int i)
        {
            return (unsigned(header[i]) << 24) | (unsigned(header[i + 1]) << 16) | (unsigned(header[i + 2]) << 8) |
                   unsigned(header[i + 3]);
        };
        constexpr std::array<unsigned char, 8> png{137, 80, 78, 71, 13, 10, 26, 10};
        if (file.read(reinterpret_cast<char*>(header.data()), header.size()) &&
            std::equal(png.begin(), png.end(), header.begin()) && dimension(12) == 0x49484452 && dimension(16) > 0 &&
            dimension(16) <= 2048 && dimension(20) > 0 && dimension(20) <= 2048)
        {
            auto image = std::make_unique<Bitmap>(path.c_str());
            const auto width = image->GetWidth();
            const auto height = image->GetHeight();
            if (image->GetLastStatus() == Ok && width == dimension(16) && height == dimension(20))
            {
                return image;
            }
        }
    }
    return {};
}

Style loadStyle(const std::filesystem::path& folder, const wchar_t* name)
{
    Style style;
    const auto ini = folder / L"skin.ini";
    const auto slice = setting(name, L"slice", ini);
    style.slices = insets(slice, {}, 2048);
    style.tileX = setting(name, L"tile_x", ini) == L"1";
    style.tileY = setting(name, L"tile_y", ini) == L"1";
    const auto margin = setting(name, L"margin", ini);
    style.margins = insets(margin, style.margins, 2048);
    if (const auto codeMargin = setting(name, L"code_margin", ini); !codeMargin.empty())
    {
        style.codeMargins = insets(codeMargin, style.margins, 2048);
    }
    else if (!margin.empty() && setting(L"skin", L"source", ini) == L"ssf")
    {
        // Older imports wrote the SSF left and right margins in reverse order.
        std::swap(style.margins[0], style.margins[2]);
    }
    style.candidateGap =
        static_cast<int>(std::clamp(wcstol(setting(name, L"candidate_gap", ini).c_str(), nullptr, 10), 0L, 2048L));
    if (auto font = setting(name, L"font", ini); !font.empty())
    {
        style.font = std::move(font);
    }
    if (const auto size = setting(name, L"size", ini); !size.empty())
    {
        const auto pixels = wcstol(size.c_str(), nullptr, 10);
        if (pixels >= 9 && pixels <= 32)
        {
            style.size = static_cast<int>(pixels);
        }
    }
    style.text = readColor(setting(name, L"text", ini), style.text);
    style.selected = readColor(setting(name, L"selected", ini), style.selected);
    style.code = readColor(setting(name, L"code", ini), style.code);
    style.image = loadPng(folder / (std::wstring(name) + L".png"));
    style.compact = setting(name, L"compact", ini) == L"1";
    const bool statusWindow = std::wstring_view(name) == L"status";
    style.baiduCandidate = !statusWindow && setting(L"skin", L"source", ini) == L"bps";
    if (style.image && style.baiduCandidate && !slice.empty())
    {
        // The Baidu editor insets its stretch rectangle by one pixel and keeps a one-pixel strip for reversed cuts.
        const auto toInsets = [](int& first, int& last, int size)
        {
            first = std::min(first + 1, size - 1);
            last = size - std::clamp(last - 1, first + 1, size);
        };
        auto& [left, top, right, bottom] = style.slices;
        toInsets(left, right, static_cast<int>(style.image->GetWidth()));
        toInsets(top, bottom, static_cast<int>(style.image->GetHeight()));
    }
    if (style.image && (style.compact || statusWindow))
    {
        int rightMargin = 0;
        for (size_t index = 0; index < maxCandidateOverlays; ++index)
        {
            const auto key = std::format(L"overlay{}", index);
            const auto value = setting(name, key.c_str(), ini);
            if (value.empty())
            {
                break;
            }
            int align = 0, x = 0, y = 0, width = 0, height = 0;
            if (swscanf_s(value.c_str(), L"%d,%d,%d,%d,%d", &align, &x, &y, &width, &height) != 5 || align < 0 ||
                align > 8 || std::abs(static_cast<long long>(x)) > 2048 || std::abs(static_cast<long long>(y)) > 2048 ||
                width < 0 || width > 2048 || height < 0 || height > 2048)
            {
                continue;
            }
            auto image = loadPng(folder / std::format(L"{}-{}.png", name, key));
            if (!image)
            {
                continue;
            }
            const auto bounds = artworkBounds(*image, true);
            if (IsRectEmpty(&bounds))
            {
                continue;
            }
            width = width ? width : static_cast<int>(image->GetWidth());
            height = height ? height : static_cast<int>(image->GetHeight());
            // A window-sized picture may contain only a right-side illustration.
            if (align % 3 == 0 && x == 0 && width == static_cast<int>(style.image->GetWidth()) &&
                bounds.left + bounds.right > static_cast<LONG>(image->GetWidth()))
            {
                align += 2;
            }
            else if (statusWindow && align % 3 == 0 && x > 0 && x + width == static_cast<int>(style.image->GetWidth()))
            {
                align += 2;
                x = 0;
            }
            if (align % 3 == 2)
            {
                rightMargin = std::max(rightMargin, x + width - MulDiv(bounds.left, width, image->GetWidth()) + 5);
            }
            const RECT ink{
                MulDiv(bounds.left, width, image->GetWidth()), MulDiv(bounds.top, height, image->GetHeight()),
                MulDiv(bounds.right, width, image->GetWidth()), MulDiv(bounds.bottom, height, image->GetHeight())};
            style.overlays.push_back({std::move(image), align, x, y, width, height, ink});
        }
        if (rightMargin)
        {
            style.margins[2] = rightMargin;
        }
    }
    if (statusWindow)
    {
        if (style.image)
        {
            style.artwork = artworkBounds(*style.image);
        }
        for (size_t i = 0; i < statusButtonPositions.size(); ++i)
        {
            style.statusButtons[i] = insets(setting(name, statusButtonPositions[i], ini), {}, 2048);
            for (size_t state = 0; state < statusButtonImages[i].size(); ++state)
            {
                if (const auto filename = statusButtonImages[i][state])
                {
                    auto icon = loadPng(folder / filename);
                    const RECT bounds = icon ? artworkBounds(*icon, true) : RECT{};
                    if (!IsRectEmpty(&bounds))
                    {
                        style.statusIcons[i][state] = {std::move(icon), bounds};
                    }
                }
            }
        }
    }
    return style;
}

struct Popup
{
    HWND window{};
    HWND owner{};

    Popup() = default;
    Popup(const Popup&) = delete;
    Popup& operator=(const Popup&) = delete;
    Popup(Popup&&) = delete;
    Popup& operator=(Popup&&) = delete;

    ~Popup()
    {
        if (window)
        {
            DestroyWindow(window);
        }
    }

    HWND ensure(HWND parent, bool clickable)
    {
        if (window && !IsWindow(window))
        {
            window = nullptr;
        }
        if (window && owner != parent)
        {
            DestroyWindow(window);
            window = nullptr;
        }
        if (!window)
        {
            owner = parent;
            const DWORD mouse = clickable ? 0 : WS_EX_TRANSPARENT;
            window = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | mouse,
                                     L"STATIC", L"", WS_POPUP | SS_NOPREFIX | (clickable ? SS_NOTIFY : 0), 0, 0, 0, 0,
                                     owner, nullptr, module, nullptr);
        }
        return window;
    }

    void hide()
    {
        if (window)
        {
            ShowWindow(window, SW_HIDE);
        }
    }
};

RECT workArea(RECT anchor)
{
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor))
    {
        return monitor.rcWork;
    }
    return {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
}

POINT keepOnScreen(POINT location, SIZE size, RECT area)
{
    return {std::clamp(location.x, area.left, std::max(area.left, area.right - size.cx)),
            std::clamp(location.y, area.top, std::max(area.top, area.bottom - size.cy))};
}

std::array<int, 4> frameCuts(int size, int first, int last)
{
    // Some skins specify cuts that overlap after the source image was cropped.
    first = std::min(first, size - 1);
    last = std::min(last, size - first - 1);
    return {0, first, size - last, size};
}

std::array<int, 4> scaledCuts(int size, const std::array<int, 4>& source, float scale)
{
    int first = std::lround(source[1] * scale);
    int last = std::lround((source[3] - source[2]) * scale);
    if (first + last >= size)
    {
        first = (size - 1) * first / (first + last);
        last = size - 1 - first;
    }
    return {0, first, size - last, size};
}

std::array<int, 4> verticalCuts(const Style& style, int imageHeight, int firstCandidate)
{
    const auto cuts = frameCuts(imageHeight, style.slices[1], style.slices[3]);
    if (style.codeMargins && !style.baiduCandidate && !style.tileY && firstCandidate >= cuts[2])
    {
        // Split SSF code and candidate margins can put the divider below the stretch strip.
        const int top = std::min(firstCandidate, imageHeight - 1);
        const int center = cuts[2] - cuts[1];
        const int bottom = std::clamp(imageHeight - top - center, std::min(style.margins[3], imageHeight - top - 1),
                                      imageHeight - top - 1);
        return frameCuts(imageHeight, top, std::min(bottom, imageHeight - cuts[2]));
    }
    return cuts;
}

void drawFrame(Graphics& graphics, const Style& style, int width, int height, float scale, int firstCandidate = 0)
{
    if (!style.image)
    {
        SolidBrush fill(Color(252, 250, 252, 255));
        Pen border(Color(255, 172, 187, 205));
        graphics.FillRectangle(&fill, 0, 0, width, height);
        graphics.DrawRectangle(&border, 0, 0, width - 1, height - 1);
        return;
    }
    const auto x = frameCuts(static_cast<int>(style.image->GetWidth()), style.slices[0], style.slices[2]);
    const auto y = verticalCuts(style, static_cast<int>(style.image->GetHeight()), firstCandidate);
    const auto dx = scaledCuts(width, x, scale);
    const auto dy = scaledCuts(height, y, scale);
    // Isolate the frame's sampling settings so its half-pixel offset does not blur subsequent text.
    const auto saved = graphics.Save();
    graphics.SetInterpolationMode(InterpolationModeNearestNeighbor);
    graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
    for (int row = 0; row < 3; ++row)
    {
        for (int col = 0; col < 3; ++col)
        {
            const Rect source(x[col], y[row], x[col + 1] - x[col], y[row + 1] - y[row]);
            const Rect dest(dx[col], dy[row], dx[col + 1] - dx[col], dy[row + 1] - dy[row]);
            if (source.IsEmptyArea() || dest.IsEmptyArea())
            {
                continue;
            }
            const bool tileX = col == 1 && style.tileX && dest.Width > std::lround(source.Width * scale);
            const bool tileY = row == 1 && style.tileY && dest.Height > std::lround(source.Height * scale);
            if (tileX || tileY)
            {
                TextureBrush tile(style.image.get(), WrapModeTile, source);
                Matrix transform(tileX ? scale : float(dest.Width) / source.Width, 0, 0,
                                 tileY ? scale : float(dest.Height) / source.Height, float(dest.X), float(dest.Y));
                if (tile.SetTransform(&transform) == Ok && graphics.FillRectangle(&tile, dest) == Ok)
                {
                    continue;
                }
            }
            graphics.DrawImage(style.image.get(), dest, source.X, source.Y, source.Width, source.Height, UnitPixel);
        }
    }
    graphics.Restore(saved);
}

void drawOverlays(Graphics& graphics, const Style& style, LONG width, LONG height, float scale)
{
    const auto offset = [](int anchor, float remaining, float inset)
    {
        return anchor == 2 ? remaining - inset : remaining * (anchor * 0.5f) + inset;
    };
    for (const auto& art : style.overlays)
    {
        const float w = art.width * scale;
        const float h = art.height * scale;
        const float x = offset(art.align % 3, width - w, art.x * scale);
        const float y = offset(art.align / 3, height - h, art.y * scale);
        graphics.DrawImage(art.image.get(), RectF(x, y, w, h));
    }
}

template <typename Draw>
bool showLayer(Popup& popup, POINT location, SIZE size, const std::wstring& label, const skin::TextRenderer& renderer,
               std::span<const skin::TextRun> runs, Draw draw)
{
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size.cx;
    info.bmiHeader.biHeight = -size.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    const std::unique_ptr<std::remove_pointer_t<HDC>, decltype(&DeleteDC)> dc(CreateCompatibleDC(nullptr), DeleteDC);
    if (!dc)
    {
        return false;
    }
    const std::unique_ptr<std::remove_pointer_t<HBITMAP>, decltype(&DeleteObject)> mapping(
        CreateDIBSection(dc.get(), &info, DIB_RGB_COLORS, &pixels, nullptr, 0), DeleteObject);
    if (!mapping)
    {
        return false;
    }
    {
        Bitmap bitmap(size.cx, size.cy, size.cx * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels));
        Graphics graphics(&bitmap);
        graphics.Clear(Color(0, 0, 0, 0));
        draw(graphics);
    }
    const HGDIOBJ old = SelectObject(dc.get(), mapping.get());
    if (!old || old == HGDI_ERROR)
    {
        return false;
    }
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    const bool shown =
        renderer.draw(dc.get(), size, runs) &&
        UpdateLayeredWindow(popup.window, nullptr, &location, &size, dc.get(), &origin, 0, &blend, ULW_ALPHA);
    SelectObject(dc.get(), old);
    if (shown)
    {
        SetWindowTextW(popup.window, label.c_str());
        if (!IsWindowVisible(popup.window))
        {
            ShowWindow(popup.window, SW_SHOWNOACTIVATE);
        }
    }
    return shown;
}

float windowScale(HWND window)
{
    const auto dpi = GetDpiForWindow(window);
    return std::clamp(float(dpi) / 96.0f, 1.0f, 3.0f);
}

const Color statusIconColor(255, 0, 113, 196);

RectF statusIconBox(Bitmap& icon, RECT button, float scale)
{
    const float w = float(button.right - button.left);
    const float h = float(button.bottom - button.top);
    const float fit = std::min({w / icon.GetWidth(), h / icon.GetHeight(), scale});
    const float width = icon.GetWidth() * fit;
    const float height = icon.GetHeight() * fit;
    return {button.left + (w - width) / 2, button.top + (h - height) / 2, width, height};
}

void drawStatusIcon(Graphics& graphics, StatusButton button, bool alternate, RectF box, float scale)
{
    const float size = std::min({16 * scale, box.Width, box.Height});
    const auto saved = graphics.Save();
    graphics.TranslateTransform(box.X + (box.Width - size) / 2, box.Y + (box.Height - size) / 2);
    graphics.ScaleTransform(size / 16, size / 16);
    graphics.SetSmoothingMode(SmoothingModeAntiAlias);
    SolidBrush blue(statusIconColor);
    switch (button)
    {
    case StatusButton::Width:
        if (alternate)
        {
            graphics.FillEllipse(&blue, 2, 2, 12, 12);
        }
        else
        {
            GraphicsPath moon;
            moon.AddBezier(PointF(11.5f, 1.5f), PointF(18.5f, 8.5f), PointF(9.5f, 19), PointF(2, 12));
            moon.AddBezier(PointF(2, 12), PointF(8, 12), PointF(11, 8.5f), PointF(11.5f, 1.5f));
            graphics.FillPath(&blue, &moon);
        }
        break;
    case StatusButton::Punctuation:
    {
        Pen outline(statusIconColor, 1.4f);
        if (alternate)
        {
            graphics.DrawEllipse(&outline, 2, 4, 3, 3);
        }
        else
        {
            graphics.FillEllipse(&blue, 2, 4, 3, 3);
        }
        graphics.FillEllipse(&blue, 9, 6, 4, 4);
        graphics.DrawBezier(&outline, PointF(12, 8), PointF(12.5f, 10), PointF(11.5f, 12), PointF(10, 13));
        break;
    }
    case StatusButton::Skin:
    {
        const Point shirt[]{{5, 2}, {8, 4}, {11, 2}, {15, 6}, {12, 9}, {12, 14}, {4, 14}, {4, 9}, {1, 6}};
        graphics.FillPolygon(&blue, shirt, ARRAYSIZE(shirt));
        break;
    }
    default:
        break;
    }
    graphics.Restore(saved);
}

} // namespace

struct SkinWindows::State
{
    ULONG_PTR gdiplus{};
    skin::TextRenderer renderer;
    Popup candidates;
    Popup status;
    Style horizontal;
    Style vertical;
    Style bar;
    std::filesystem::path folder;
    std::array<RECT, 4> buttonRects{};
    struct Drag
    {
        POINT start;
        RECT window;
        size_t button;
        bool moved{};
    };
    std::optional<Drag> drag;
    std::optional<POINT> statusPosition;
    bool horizontalCandidates{};
    BaseDictionaryMenu (*dictionaryMenu)(void*) noexcept {};
    void (*click)(void*, StatusButton, HWND){};
    void* context{};

    State()
    {
        GdiplusStartupInput input;
        if (GdiplusStartup(&gdiplus, &input, nullptr) != Ok)
        {
            gdiplus = 0;
        }
    }

    ~State()
    {
        cancelDrag(status.window);
        if (status.window)
        {
            RemoveWindowSubclass(status.window, statusEvents, 1);
        }
        horizontal.image.reset();
        horizontal.overlays.clear();
        vertical.image.reset();
        vertical.overlays.clear();
        bar.image.reset();
        bar.overlays.clear();
        bar.statusIcons = {};
        if (gdiplus)
        {
            GdiplusShutdown(gdiplus);
        }
    }

    size_t buttonAt(POINT point) const
    {
        const auto button = std::ranges::find_if(buttonRects,
                                                 [point](const RECT& rect)
                                                 {
                                                     return PtInRect(&rect, point) != FALSE;
                                                 });
        return static_cast<size_t>(button - buttonRects.begin());
    }

    void cancelDrag(HWND window)
    {
        drag.reset();
        if (window && GetCapture() == window)
        {
            ReleaseCapture();
        }
    }

    void moveDrag(HWND window, POINT pointer)
    {
        if (!drag || !ClientToScreen(window, &pointer))
        {
            return;
        }
        const LONG dx = pointer.x - drag->start.x;
        const LONG dy = pointer.y - drag->start.y;
        const auto dpi = GetDpiForWindow(window);
        if (!drag->moved && std::abs(dx) < GetSystemMetricsForDpi(SM_CXDRAG, dpi) &&
            std::abs(dy) < GetSystemMetricsForDpi(SM_CYDRAG, dpi))
        {
            return;
        }
        drag->moved = true;
        const auto& initial = drag->window;
        const auto area = workArea({pointer.x, pointer.y, pointer.x + 1, pointer.y + 1});
        const auto next = keepOnScreen({initial.left + dx, initial.top + dy},
                                       {initial.right - initial.left, initial.bottom - initial.top}, area);
        if (SetWindowPos(window, nullptr, next.x, next.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
        {
            statusPosition = next;
        }
    }

    static LRESULT CALLBACK statusEvents(HWND window, UINT message, WPARAM key, LPARAM position, UINT_PTR id,
                                         DWORD_PTR data)
    {
        auto& state = *reinterpret_cast<State*>(data);
        switch (message)
        {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTCLIENT;
        case WM_LBUTTONDOWN:
        {
            POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            const auto button = state.buttonAt(point);
            RECT initial{};
            if (GetWindowRect(window, &initial) && ClientToScreen(window, &point))
            {
                state.drag = Drag{point, initial, button};
                SetCapture(window);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
            if (key & MK_LBUTTON)
            {
                state.moveDrag(window, {GET_X_LPARAM(position), GET_Y_LPARAM(position)});
            }
            return 0;
        case WM_LBUTTONUP:
        {
            const POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            state.moveDrag(window, point);
            const auto button = state.buttonAt(point);
            const bool clicked =
                state.drag && !state.drag->moved && button == state.drag->button && button < state.buttonRects.size();
            state.cancelDrag(window);
            if (clicked)
            {
                SendMessageW(window, WM_COMMAND, statusCommandFirst + button, 0);
            }
            return 0;
        }
        case WM_CANCELMODE:
            state.cancelDrag(window);
            return 0;
        case WM_CAPTURECHANGED:
            state.drag.reset();
            return 0;
        case WM_RBUTTONUP:
        {
            POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            if (ClientToScreen(window, &point))
            {
                SendMessageW(window, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(window), MAKELPARAM(point.x, point.y));
            }
            return 0;
        }
        case WM_CONTEXTMENU:
        {
            POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            if (position == -1)
            {
                RECT rect{};
                GetWindowRect(window, &rect);
                point = {rect.left, rect.bottom};
            }
            constexpr UINT horizontal = statusCommandFirst + static_cast<UINT>(StatusButton::Horizontal);
            constexpr UINT vertical = statusCommandFirst + static_cast<UINT>(StatusButton::Vertical);
            constexpr UINT settings = statusCommandFirst + static_cast<UINT>(StatusButton::Settings);
            if (const HMENU menu = CreatePopupMenu())
            {
                UINT command = 0;
                if (AppendMenuW(menu, MF_STRING, horizontal, L"候选窗口横版") &&
                    AppendMenuW(menu, MF_STRING, vertical, L"候选窗口竖版") &&
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) && AppendMenuW(menu, MF_STRING, settings, L"设置"))
                {
                    CheckMenuRadioItem(menu, horizontal, vertical, state.horizontalCandidates ? horizontal : vertical,
                                       MF_BYCOMMAND);
                    if (state.dictionaryMenu)
                    {
                        const auto sources = state.dictionaryMenu(state.context);
                        if (std::ranges::any_of(sources.available,
                                                [](bool available)
                                                {
                                                    return available;
                                                }))
                        {
                            if (const HMENU submenu = CreatePopupMenu())
                            {
                                constexpr UINT first =
                                    statusCommandFirst + static_cast<UINT>(StatusButton::RimeDictionary);
                                constexpr std::array labels{L"Rime", L"QQ", L"搜狗", L"百度"};
                                static_assert(labels.size() == sources.available.size());
                                for (UINT i = 0; i < labels.size(); ++i)
                                {
                                    if (sources.available[i])
                                    {
                                        AppendMenuW(submenu, MF_STRING, first + i, labels[i]);
                                    }
                                }
                                CheckMenuRadioItem(submenu, first, first + static_cast<UINT>(labels.size()) - 1,
                                                   first + static_cast<UINT>(sources.selected), MF_BYCOMMAND);
                                if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(submenu), L"基础码表"))
                                {
                                    DestroyMenu(submenu);
                                }
                            }
                        }
                    }
                    command =
                        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, window, nullptr);
                }
                DestroyMenu(menu);
                if (command)
                {
                    SendMessageW(window, WM_COMMAND, command, 0);
                }
            }
            return 0;
        }
        case WM_COMMAND:
            if (key >= statusCommandFirst &&
                key <= statusCommandFirst + static_cast<UINT>(state.dictionaryMenu ? StatusButton::BaiduDictionary
                                                                                   : StatusButton::Settings) &&
                state.click)
            {
                state.click(state.context, static_cast<StatusButton>(key - statusCommandFirst), window);
            }
            return 0;
        case WM_NCDESTROY:
            state.cancelDrag(window);
            RemoveWindowSubclass(window, statusEvents, id);
            break;
        }
        return DefSubclassProc(window, message, key, position);
    }
};

SkinWindows::SkinWindows() = default;
SkinWindows::~SkinWindows() = default;

void SkinWindows::load(const std::filesystem::path& root)
{
    if (!state_)
    {
        state_ = std::make_unique<State>();
    }
    if (!state_->gdiplus)
    {
        return;
    }
    std::array<char, 33> raw{};
    std::filesystem::path folder;
    if (!root.empty())
    {
        std::ifstream active(root / L"active.txt", std::ios::binary);
        active.read(raw.data(), raw.size());
        const std::string_view id(raw.data(), static_cast<size_t>(active.gcount()));
        if (id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos)
        {
            const auto selected = root / id;
            if (setting(L"skin", L"version", selected / L"skin.ini") == skinCacheVersion)
            {
                folder = selected;
            }
        }
    }
    if (folder == state_->folder)
    {
        return;
    }
    auto horizontal = folder.empty() ? Style{} : loadStyle(folder, L"horizontal");
    auto vertical = folder.empty() ? Style{} : loadStyle(folder, L"vertical");
    auto bar = folder.empty() ? Style{} : loadStyle(folder, L"status");
    state_->horizontal = std::move(horizontal);
    state_->vertical = std::move(vertical);
    state_->bar = std::move(bar);
    state_->folder = std::move(folder);
}

void SkinWindows::showCandidates(HWND owner, RECT caret, std::span<const SkinLine> lines, bool horizontal,
                                 bool followCaret, bool topmost)
{
    if (!state_ || !state_->gdiplus || !state_->candidates.ensure(owner, false))
    {
        return;
    }
    const auto& style = horizontal ? state_->horizontal : state_->vertical;
    const auto area = workArea(caret);
    const float scale = windowScale(owner);
    const int availableWidth = std::max(1L, area.right - area.left);
    const int availableHeight = std::max(1L, area.bottom - area.top);
    const auto& renderer = state_->renderer;
    const float pixels = style.size * scale;
    const auto format = renderer.format(style.font.c_str(), pixels);
    const int limit = std::clamp(int((horizontal ? 880 : 720) * scale), 1, availableWidth);
    // Preserve the side bearings previously added by GDI+ MeasureString.
    const float padding = pixels / 6;
    std::vector<skin::TextRun> runs;
    std::vector<float> widths;
    runs.reserve(lines.size());
    widths.reserve(lines.size());
    int lineHeight = 0;
    for (const auto& line : lines)
    {
        auto text = renderer.layout(format.Get(), line.text, float(limit), float(availableHeight));
        DWRITE_TEXT_METRICS metrics{};
        if (!text || FAILED(text->GetMetrics(&metrics)))
        {
            return;
        }
        lineHeight = std::max(lineHeight, int(std::ceil(metrics.height)) + int(4 * scale));
        widths.push_back(std::ceil(metrics.widthIncludingTrailingWhitespace + 2 * padding) + 2 * scale);
        Color color = style.text;
        if (line.role == SkinText::Selected)
        {
            color = style.selected;
        }
        else if (line.role == SkinText::Code)
        {
            color = style.code;
        }
        else if (line.role == SkinText::Prediction)
        {
            color = Color(255, 0, 90, 220);
        }
        runs.push_back({std::move(text), {}, color.GetValue() & 0xffffff});
    }
    const auto horizontalInsets = [&](const std::array<int, 4>& margins)
    {
        const int left = int(margins[0] * scale);
        const int right = int(margins[2] * scale);
        const int budget = std::max(0, limit - int(80 * scale));
        if (left + right <= budget)
        {
            return std::pair{left, right};
        }
        const int reducedLeft = left * budget / (left + right);
        return std::pair{reducedLeft, budget - reducedLeft};
    };
    const bool hasCode = !lines.empty() && lines.front().role == SkinText::Code;
    const float gap = 6 * scale;
    float widest = 0;
    int textBottom = 0;
    int firstCandidate = 0;
    const auto layout = [&](const Style& frame)
    {
        const auto candidateInsets = horizontalInsets(frame.margins);
        const auto codeInsets = frame.codeMargins ? horizontalInsets(*frame.codeMargins) : candidateInsets;
        const auto& codeMargins = frame.codeMargins ? *frame.codeMargins : frame.margins;
        const bool baiduWithoutCode = frame.baiduCandidate && !hasCode;
        const int topPadding = baiduWithoutCode ? frame.margins[1] : codeMargins[1];
        const int top = std::min(availableHeight / 5, int(topPadding * scale));
        const int candidateGap = baiduWithoutCode ? 0 : std::min(availableHeight / 5, int(frame.candidateGap * scale));
        float rowWidth = 0;
        widest = 0;
        int row = 0;
        textBottom = top;
        firstCandidate = 0;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const bool isCode = lines[i].role == SkinText::Code;
            const auto [left, right] = isCode ? codeInsets : candidateInsets;
            const float usableWidth = float(limit - left - right);
            const float width = std::min(usableWidth, widths[i]);
            if (i && (!horizontal || lines[i - 1].role == SkinText::Code || rowWidth + gap + width > usableWidth))
            {
                ++row;
                rowWidth = 0;
            }
            const float x = rowWidth ? rowWidth + gap : 0;
            const int y = top + row * lineHeight + (isCode ? 0 : candidateGap);
            if (!isCode && firstCandidate == 0)
            {
                firstCandidate = y;
            }
            runs[i].origin = {std::round(left + x + padding), float(y)};
            const float maxWidth = width < widths[i] ? std::max(1.0f, width - 2 * padding) : float(limit);
            if (runs[i].layout->GetMaxWidth() != maxWidth && FAILED(runs[i].layout->SetMaxWidth(maxWidth)))
            {
                return -1;
            }
            rowWidth = x + width;
            widest = std::max(widest, left + rowWidth + right);
            textBottom = y + lineHeight;
        }
        return row;
    };
    const int lastRow = layout(style);
    if (lastRow < 0)
    {
        return;
    }
    const auto bottomPadding = [&](int margin)
    {
        return std::min(availableHeight / 5, int(margin * scale));
    };
    const auto& vertical = state_->vertical;
    // The horizontal BPS artwork is designed for a single candidate row.
    const bool useVerticalFrame =
        horizontal && style.baiduCandidate && style.image && vertical.image && lastRow > int(hasCode) &&
        textBottom + bottomPadding(style.margins[3]) > std::lround(style.image->GetHeight() * scale);
    const auto& frame = useVerticalFrame ? vertical : style;
    if (useVerticalFrame && layout(frame) < 0)
    {
        return;
    }
    std::wstring text;
    for (const auto& line : lines)
    {
        if (!text.empty())
        {
            text += L"\r\n";
        }
        text += line.text;
    }
    int minWidth = frame.image ? static_cast<int>(frame.image->GetWidth()) : 136;
    const int imageHeight = frame.image ? static_cast<int>(frame.image->GetHeight()) : 0;
    int minHeight = useVerticalFrame ? std::max(imageHeight, static_cast<int>(style.image->GetHeight())) : imageHeight;
    const int header = int(std::ceil(firstCandidate / scale));
    int fixedBottom =
        imageHeight && !frame.baiduCandidate ? imageHeight - verticalCuts(frame, imageHeight, header)[2] : 0;
    if (frame.compact && frame.image)
    {
        const auto x = frameCuts(minWidth, frame.slices[0], frame.slices[2]);
        const auto y = frameCuts(minHeight, frame.slices[1], frame.slices[3]);
        minWidth = x[1] + x[3] - x[2] + 1;
        minHeight = y[1] + y[3] - y[2] + 1;
        fixedBottom = 0;
        for (const auto& art : frame.overlays)
        {
            const int imageSpaceX = art.align % 3 == 2 ? art.width - art.ink.left : art.ink.right;
            const int imageSpaceY = art.align / 3 == 2 ? art.height - art.ink.top : art.ink.bottom;
            minWidth = std::max(minWidth, imageSpaceX + std::abs(art.x));
            minHeight = std::max(minHeight, imageSpaceY + std::abs(art.y));
        }
    }
    const int bottom = bottomPadding(std::max(frame.margins[3], fixedBottom));
    const LONG width = std::clamp(std::max(std::lround(minWidth * scale), long(std::ceil(widest))), 1L, long(limit));
    const LONG height =
        std::clamp(std::max(std::lround(minHeight * scale), long(textBottom + bottom)), 1L, long(availableHeight));
    POINT location{std::clamp(caret.left, area.left, area.right - width), caret.bottom + 3};
    if (location.y + height > area.bottom)
    {
        location.y = caret.top - height - 3;
    }
    location.y = std::clamp(location.y, area.top, area.bottom - height);
    if (!followCaret)
    {
        location = {area.left + (area.right - area.left - width) / 2, area.bottom - height};
    }
    const HWND window = state_->candidates.window;
    if (((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) != topmost)
    {
        SetWindowPos(window, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
    }
    showLayer(state_->candidates, location, {width, height}, text, renderer, runs,
              [&](Graphics& graphics)
              {
                  drawFrame(graphics, frame, width, height, scale, header);
                  drawOverlays(graphics, frame, width, height, scale);
              });
}

void SkinWindows::showStatus(HWND owner, std::wstring_view name, bool chinese, bool fullWidth, bool chinesePunctuation,
                             bool horizontal, void (*click)(void*, StatusButton, HWND), void* context,
                             BaseDictionaryMenu (*dictionaryMenu)(void*) noexcept)
{
    if (!state_ || !state_->gdiplus || !owner || !state_->status.ensure(owner, true))
    {
        return;
    }
    const HWND window = state_->status.window;
    if (!SetWindowSubclass(window, State::statusEvents, 1, reinterpret_cast<DWORD_PTR>(state_.get())))
    {
        return;
    }
    state_->click = click;
    state_->context = context;
    state_->horizontalCandidates = horizontal;
    state_->dictionaryMenu = dictionaryMenu;
    RECT anchor{};
    GetWindowRect(owner, &anchor);
    if (const auto& saved = state_->statusPosition)
    {
        anchor = {saved->x, saved->y, saved->x + 1, saved->y + 1};
    }
    const auto area = workArea(anchor);
    const float scale = windowScale(owner);
    const auto& bar = state_->bar;
    const LONG available = std::max(1L, area.right - area.left);
    const auto artWidth = bar.artwork.right - bar.artwork.left;
    const auto artHeight = bar.artwork.bottom - bar.artwork.top;
    const bool compactArt = bar.image && std::ranges::any_of(bar.overlays,
                                                             [](const auto& art)
                                                             {
                                                                 return art.align % 3 == 2;
                                                             });
    const float artScale =
        compactArt  ? std::min(64 * scale / bar.image->GetHeight(), float(available) / bar.image->GetWidth())
        : bar.image ? std::min({std::max({scale, 84 * scale / artWidth, 20 * scale / artHeight}),
                                float(available) / bar.image->GetWidth(), 120 * scale / bar.image->GetHeight()})
                    : 0.0f;
    const auto px = [artScale](LONG value)
    {
        return std::lround(value * artScale);
    };
    std::optional<Style> fallback;
    if (bar.image &&
        (px(bar.artwork.right) - px(bar.artwork.left) < 4 || px(bar.artwork.bottom) <= px(bar.artwork.top)))
    {
        fallback.emplace();
    }
    const auto& style = fallback ? *fallback : bar;
    const bool useCompactArt = compactArt && style.image;
    const LONG width = useCompactArt ? std::min(available, std::lround(108 * scale) + px(style.margins[2]))
                       : style.image ? std::max(1L, px(style.image->GetWidth()))
                                     : std::min(available, std::lround(252 * scale));
    const LONG frameHeight = style.image ? std::max(1L, px(style.image->GetHeight())) : std::lround(29 * scale);
    const LONG height = frameHeight;
    std::array<RECT, 4> buttons{};
    std::array<RECT, 4> iconBoxes{};
    LONG titleWidth = 0;
    if (useCompactArt)
    {
        const LONG leftSpace = width - px(style.margins[2]);
        const LONG slotWidth = std::min(width / 4, std::max(1L, (leftSpace - std::lround(12 * scale)) / 4));
        const LONG start = std::max(0L, (leftSpace - 4 * slotWidth) / 2);
        const LONG top = std::clamp((px(style.artwork.top) + px(style.artwork.bottom) - std::lround(22 * scale)) / 2,
                                    0L, height - 1);
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const LONG left = start + static_cast<LONG>(i) * slotWidth;
            buttons[i] = {left, top, left + slotWidth, std::min(height, top + std::lround(22 * scale))};
        }
    }
    else if (style.image)
    {
        const RECT artwork{px(style.artwork.left), px(style.artwork.top), px(style.artwork.right),
                           px(style.artwork.bottom)};
        const auto fits = [&](const RECT& box)
        {
            return !IsRectEmpty(&box) && box.left >= artwork.left && box.top >= artwork.top &&
                   box.right <= artwork.right && box.bottom <= artwork.bottom &&
                   std::ranges::none_of(buttons,
                                        [&](const RECT& existing)
                                        {
                                            RECT overlap{};
                                            return IntersectRect(&overlap, &existing, &box) != FALSE;
                                        });
        };
        const auto slotWidth = std::clamp(std::lround(24 * scale), 1L, (artwork.right - artwork.left) / 4);
        const auto slotHeight = std::clamp(std::lround(22 * scale), 1L, std::max(1L, artwork.bottom - artwork.top));
        const LONG top = (artwork.top + artwork.bottom - slotHeight) / 2;
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const auto [left, y, w, h] = style.statusButtons[i];
            const RECT box{px(left), px(y), px(left + w), px(y + h)};
            if (IsRectEmpty(&box))
            {
                continue;
            }
            RECT hit = box;
            if (style.statusIcons[i][0].image &&
                (i == static_cast<size_t>(StatusButton::Skin) || style.statusIcons[i][1].image))
            {
                // Sprites can have overlapping transparent margins or share an entire canvas.
                hit = {};
                for (const auto& icon : style.statusIcons[i])
                {
                    if (!icon.image)
                    {
                        continue;
                    }
                    const auto dest = statusIconBox(*icon.image, box, scale);
                    const float fit = dest.Width / icon.image->GetWidth();
                    const RECT ink{LONG(std::floor(dest.X + icon.ink.left * fit)),
                                   LONG(std::floor(dest.Y + icon.ink.top * fit)),
                                   LONG(std::ceil(dest.X + icon.ink.right * fit)),
                                   LONG(std::ceil(dest.Y + icon.ink.bottom * fit))};
                    UnionRect(&hit, &hit, &ink);
                }
            }
            if (fits(hit))
            {
                buttons[i] = hit;
                iconBoxes[i] = box;
            }
        }
        for (size_t i = buttons.size(); i-- > 0;)
        {
            if (!IsRectEmpty(&buttons[i]))
            {
                continue;
            }
            // Reserve any remaining space on the background for controls without a usable skin position.
            for (LONG left = artwork.right - slotWidth; left >= artwork.left; --left)
            {
                const RECT box{left, top, left + slotWidth, top + slotHeight};
                if (fits(box))
                {
                    buttons[i] = iconBoxes[i] = box;
                    break;
                }
            }
        }
        if (std::ranges::any_of(buttons,
                                [](const RECT& box)
                                {
                                    return IsRectEmpty(&box);
                                }))
        {
            const LONG start = (artwork.left + artwork.right - 4 * slotWidth) / 2;
            for (size_t i = 0; i < buttons.size(); ++i)
            {
                const LONG left = start + static_cast<LONG>(i) * slotWidth;
                buttons[i] = iconBoxes[i] = {left, top, left + slotWidth, top + slotHeight};
            }
        }
    }
    else
    {
        const LONG w = std::min(width / 4, std::lround(40 * scale));
        titleWidth = width - 4 * w;
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const LONG x = titleWidth + static_cast<LONG>(i) * w;
            buttons[i] = {x, 0, x + w, height};
        }
    }
    const std::array<std::wstring_view, 4> labels{chinese ? L"中" : L"英", fullWidth ? L"全" : L"半",
                                                  chinesePunctuation ? L"。，" : L".,", L"皮"};
    const std::array iconStates{chinese, fullWidth, chinesePunctuation, false};
    std::wstring text(name);
    for (const auto label : labels)
    {
        text.append(L"  ").append(label);
    }
    const POINT docked{area.right - width - int(12 * scale), area.bottom - height - int(12 * scale)};
    const auto location = keepOnScreen(state_->statusPosition.value_or(docked), {width, height}, area);
    const auto& renderer = state_->renderer;
    std::vector<skin::TextRun> runs;
    if (titleWidth > 7 * scale)
    {
        const auto format = renderer.format(style.font.c_str(), 13 * scale);
        auto title = renderer.layout(format.Get(), name, titleWidth - 7 * scale, float(height));
        if (!title)
        {
            return;
        }
        runs.push_back({std::move(title), {7 * scale, 5 * scale}, style.text.GetValue() & 0xffffff});
    }
    constexpr auto language = static_cast<size_t>(StatusButton::Language);
    if (!bar.statusIcons[language][iconStates[language]].image)
    {
        const auto& box = buttons[language];
        const float w = float(box.right - box.left);
        const float h = float(box.bottom - box.top);
        const auto format = renderer.format(style.font.c_str(), std::min({16 * scale, w, h}));
        auto label = renderer.layout(format.Get(), labels[language], w, h);
        if (!label || FAILED(label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)) ||
            FAILED(label->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER)))
        {
            return;
        }
        runs.push_back({std::move(label), {float(box.left), float(box.top)}, statusIconColor.GetValue() & 0xffffff});
    }
    const bool shown =
        showLayer(state_->status, location, {width, height}, text, renderer, runs,
                  [&](Graphics& graphics)
                  {
                      drawFrame(graphics, style, width, frameHeight, style.image ? artScale : scale);
                      drawOverlays(graphics, style, width, frameHeight, artScale);
                      Pen border(Color(255, 172, 187, 205));
                      SolidBrush hitArea(Color(1, 0, 0, 0));
                      for (size_t i = 0; i < labels.size(); ++i)
                      {
                          const auto& box = buttons[i];
                          const float w = float(box.right - box.left);
                          const float h = float(box.bottom - box.top);
                          const RectF region(float(box.left), float(box.top), w, h);
                          graphics.FillRectangle(&hitArea, region);
                          if (const auto& icon = bar.statusIcons[i][iconStates[i]].image)
                          {
                              const auto& boxForIcon = IsRectEmpty(&iconBoxes[i]) ? box : iconBoxes[i];
                              graphics.DrawImage(icon.get(), statusIconBox(*icon, boxForIcon, scale));
                              continue;
                          }
                          if (!style.image)
                          {
                              graphics.DrawLine(&border, int(box.left), int(box.top), int(box.left), int(box.bottom));
                          }
                          if (i != language)
                          {
                              drawStatusIcon(graphics, static_cast<StatusButton>(i), iconStates[i], region, scale);
                          }
                      }
                  });
    if (shown)
    {
        state_->buttonRects = buttons;
    }
}

void SkinWindows::hideCandidates()
{
    if (state_)
    {
        state_->candidates.hide();
    }
}
void SkinWindows::hideStatus()
{
    if (!state_)
    {
        return;
    }
    state_->cancelDrag(state_->status.window);
    state_->status.hide();
}

} // namespace ime
