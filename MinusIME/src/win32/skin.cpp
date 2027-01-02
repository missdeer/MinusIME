#include "skin.h"
#include "skin_convert.h"
#include "skin_text.h"
#include "server.h"
#include "settings_ids.h"

#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wrl/implements.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <format>
#include <functional>
#include <optional>
#include <span>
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

void TextRenderer::refreshFonts() const
{
    if (write_)
    {
        ComPtr<IDWriteFontCollection> fonts;
        write_->GetSystemFontCollection(&fonts, TRUE);
    }
}

ComPtr<IDWriteTextFormat> TextRenderer::format(const wchar_t* family, float pixels, bool bold,
                                               DWRITE_FONT_METRICS* metrics) const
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
        if (metrics && FAILED(fonts->FindFamilyName(family, &index, &found)))
        {
            found = FALSE;
        }
    }
    ComPtr<IDWriteTextFormat> result;
    ComPtr<IDWriteInlineObject> ellipsis;
    const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER};
    const auto weight = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (metrics && found)
    {
        ComPtr<IDWriteFontFamily> group;
        ComPtr<IDWriteFont> font;
        if (SUCCEEDED(fonts->GetFontFamily(index, &group)) &&
            SUCCEEDED(group->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)))
        {
            font->GetMetrics(metrics);
        }
    }
    if (FAILED(write_->CreateTextFormat(family, fonts.Get(), weight, DWRITE_FONT_STYLE_NORMAL,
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
                                               float height, IDWriteTextFormat* latin) const
{
    ComPtr<IDWriteTextLayout> result;
    if (!format ||
        FAILED(write_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format, width, height, &result)))
    {
        return {};
    }
    if (latin)
    {
        wchar_t family[128]{};
        if (FAILED(latin->GetFontFamilyName(family, ARRAYSIZE(family))))
        {
            return {};
        }
        for (UINT32 i = 0; i < text.size();)
        {
            if (text[i] > 0x7f)
            {
                ++i;
                continue;
            }
            const auto start = i;
            while (i < text.size() && text[i] <= 0x7f)
            {
                ++i;
            }
            const DWRITE_TEXT_RANGE range{start, i - start};
            if (FAILED(result->SetFontFamilyName(family, range)) ||
                FAILED(result->SetFontSize(latin->GetFontSize(), range)) ||
                FAILED(result->SetFontWeight(latin->GetFontWeight(), range)))
            {
                return {};
            }
        }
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
    struct Animation
    {
        std::unique_ptr<Bitmap> sheet;
        UINT count{}, delay{};

        Point offset(Bitmap& image, ULONGLONG started) const
        {
            if (!sheet || !started)
            {
                return {};
            }
            const auto frame = static_cast<UINT>(((GetTickCount64() - started) / delay) % count);
            const auto w = image.GetWidth(), h = image.GetHeight();
            const auto columns = sheet->GetWidth() / w;
            return Point(frame % columns * w, frame / columns * h);
        }
    };

    struct Overlay
    {
        std::unique_ptr<Bitmap> image;
        int anchorX, anchorY, x, y, width, height;
        RECT ink;
        Animation animation;
    };

    struct StatusIcon
    {
        std::array<std::unique_ptr<Bitmap>, statusFramePrefixes.size()> frames;
        RECT ink{};
    };

    std::unique_ptr<Bitmap> image;
    Animation background;
    std::array<int, 4> slices{};
    bool tileX{};
    bool tileY{};
    std::array<int, 4> margins{12, 7, 12, 7};
    std::optional<std::array<int, 4>> codeMargins;
    int candidateGap{};
    int spaceX = -1, spaceY = 4;
    struct Font
    {
        std::wstring name = L"Microsoft YaHei UI";
        float size = 15;
        bool bold{};
        bool operator==(const Font&) const = default;
    };
    Font font, codeFont;
    std::optional<Font> latin, codeLatin;
    Color text{255, 27, 37, 51};
    Color selected{255, 23, 80, 168};
    Color code{255, 73, 86, 106};
    SIZE statusSize{};
    BYTE opacity = 255;
    bool sogou{};
    bool duckling{};
    Color sequence, prompt, caret;
    std::unique_ptr<Bitmap> fill, separator, buttons;
    std::array<int, 4> fillInsets{};
    bool qqStatus{};
    std::vector<Overlay> overlays;
    UINT interval{};
    bool compact{};
    bool baiduCandidate{};
    std::array<int, 4> statusLogo{};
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

RECT artworkBounds(Bitmap& image)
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
    return visible;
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
    const auto source = setting(L"skin", L"source", ini);
    style.sogou = source == L"ssf";
    const auto readFont = [&](const std::wstring& prefix, Style::Font fallback) -> std::optional<Style::Font>
    {
        auto family = setting(name, (prefix + L"font").c_str(), ini);
        const auto size = GetPrivateProfileIntW(name, (prefix + L"size").c_str(), 0, ini.c_str());
        const auto bold = setting(name, (prefix + L"bold").c_str(), ini);
        if (family.empty() && !size && bold.empty())
        {
            return {};
        }
        if (!family.empty())
        {
            fallback.name = std::move(family);
        }
        if (source == L"bps" && size)
        {
            fallback.size = float(std::clamp(size, 12u, 48u));
        }
        else if (size >= (source == L"qpys" ? 6u : 9u) && size <= 32)
        {
            fallback.size = source == L"qpys" ? size * (96.f / 72) : float(size);
        }
        if (!bold.empty())
        {
            fallback.bold = bold == L"1";
        }
        return fallback;
    };
    style.font = readFont(L"", {}).value_or(Style::Font{});
    style.codeFont = readFont(L"code_", style.font).value_or(style.font);
    if (source == L"qpys" || source == L"ssf")
    {
        style.latin = readFont(L"latin_", style.font);
        style.codeLatin = readFont(L"code_latin_", style.codeFont);
        if (!style.codeLatin)
        {
            style.codeLatin = style.latin;
        }
    }
    style.text = readColor(setting(name, L"text", ini), style.text);
    style.selected = readColor(setting(name, L"selected", ini), style.selected);
    style.code = readColor(setting(name, L"code", ini), style.code);
    style.image = loadPng(folder / (std::wstring(name) + L".png"));
    style.compact = setting(name, L"compact", ini) == L"1";
    const bool statusWindow = std::wstring_view(name) == L"status";
    style.duckling = !statusWindow && source == L"skn";
    if (style.duckling)
    {
        style.font = style.codeFont = {L"SimSun", 32.f, false};
        style.sequence = readColor(setting(name, L"sequence", ini), style.text);
        style.prompt = readColor(setting(name, L"prompt", ini), style.code);
        style.caret = readColor(setting(name, L"caret", ini), style.text);
        const auto shadow = insets(setting(name, L"shadow", ini), {}, 64);
        for (size_t i = 0; i < shadow.size(); ++i)
        {
            style.margins[i] += shadow[i];
        }
        style.fillInsets = insets(setting(name, L"fill_insets", ini), {}, 2048);
        if (std::wstring_view(name) == L"vertical")
        {
            style.fill = loadPng(folder / L"candidate-fill.png");
        }
        style.separator =
            loadPng(folder / (std::wstring_view(name) == L"vertical" ? L"separator-h.png" : L"separator-v.png"));
        style.buttons = loadPng(folder / L"buttons.png");
    }
    style.baiduCandidate = !statusWindow && source == L"bps";
    if (style.baiduCandidate)
    {
        const auto space = setting(name, L"candidate_space", ini);
        int x{}, y{};
        if (swscanf_s(space.c_str(), L"%d,%d", &x, &y) == 2)
        {
            style.spaceX = std::clamp(x, -1, 30);
            style.spaceY = y < 0 ? 5 : std::min(y, 30);
        }
    }
    if (statusWindow && source != L"bps")
    {
        style.slices = {};
    }
    if (statusWindow && source == L"bps" && style.image && !slice.empty())
    {
        auto& [left, top, right, bottom] = style.slices;
        right = std::max(0, static_cast<int>(style.image->GetWidth()) - right);
        bottom = std::max(0, static_cast<int>(style.image->GetHeight()) - bottom);
    }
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
    UINT remaining = animationSheetLimit * animationSheetLimit;
    const auto loadAnimation = [&](const wchar_t* key, Bitmap& image, Style::Animation& animation)
    {
        const auto info = setting(name, key, ini);
        UINT count{}, delay{};
        if (swscanf_s(info.c_str(), L"%u,%u", &count, &delay) != 2 || count < 2 || count > maxAnimationFrames ||
            delay < 20 || delay > 60000)
        {
            return;
        }
        const auto w = image.GetWidth(), h = image.GetHeight();
        const auto columns = std::min(count, animationSheetLimit / w);
        const auto sheetWidth = columns * w;
        const auto sheetHeight = ((count + columns - 1) / columns) * h;
        if (sheetHeight > animationSheetLimit || sheetWidth * sheetHeight > remaining)
        {
            return;
        }
        auto sheet = loadPng(folder / std::format(L"{}-{}.png", name, key));
        if (sheet && sheet->GetWidth() == sheetWidth && sheet->GetHeight() == sheetHeight)
        {
            animation = {std::move(sheet), count, delay};
            remaining -= sheetWidth * sheetHeight;
            style.interval = style.interval ? std::min(style.interval, delay) : delay;
        }
    };
    if (style.image && (source == L"bps" || source == L"ssf"))
    {
        loadAnimation(L"animation", *style.image, style.background);
    }
    if (style.image && (style.sogou || style.compact || statusWindow))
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
            width = width ? width : static_cast<int>(image->GetWidth());
            height = height ? height : static_cast<int>(image->GetHeight());
            Style::Animation animation;
            loadAnimation(std::format(L"animation{}", index).c_str(), *image, animation);
            // Keep SSF text margins intact and allow a fully transparent first frame.
            if (style.sogou)
            {
                if (statusWindow || animation.sheet)
                {
                    style.overlays.push_back(
                        {std::move(image), align / 3, align % 3, x, y, width, height, {}, std::move(animation)});
                }
                continue;
            }
            const auto bounds = artworkBounds(*image);
            if (IsRectEmpty(&bounds))
            {
                continue;
            }
            // QPYS stores Location.Align by column, from top to bottom.
            const int anchorX = align / 3, anchorY = align % 3;
            if (anchorX == 2)
            {
                rightMargin = std::max(rightMargin, x + width - MulDiv(bounds.left, width, image->GetWidth()) + 5);
            }
            const RECT ink{
                MulDiv(bounds.left, width, image->GetWidth()), MulDiv(bounds.top, height, image->GetHeight()),
                MulDiv(bounds.right, width, image->GetWidth()), MulDiv(bounds.bottom, height, image->GetHeight())};
            style.overlays.push_back(
                {std::move(image), anchorX, anchorY, x, y, width, height, ink, std::move(animation)});
        }
        if (rightMargin)
        {
            style.margins[2] = rightMargin;
        }
    }
    if (statusWindow && style.image)
    {
        style.qqStatus = source == L"qpys";
        const auto dimension = [&](const wchar_t* key, UINT fallback)
        {
            const auto value = GetPrivateProfileIntW(name, key, fallback, ini.c_str());
            return static_cast<LONG>(value && value <= 2048 ? value : fallback);
        };
        style.statusSize = {dimension(L"width", style.image->GetWidth()),
                            dimension(L"height", style.image->GetHeight())};
        style.opacity =
            static_cast<BYTE>(std::clamp(GetPrivateProfileIntW(name, L"opacity", 255, ini.c_str()), 1u, 255u));
        for (size_t i = 0; i < statusButtonPositions.size(); ++i)
        {
            style.statusButtons[i] = insets(setting(name, statusButtonPositions[i], ini), {}, 2048);
            // Disabled SSF widgets often carry opaque editor placeholders.
            if (style.sogou && !style.statusButtons[i][2])
            {
                continue;
            }
            for (size_t state = 0; state < statusButtonImages[i].size(); ++state)
            {
                if (const auto filename = statusButtonImages[i][state])
                {
                    auto icon = loadPng(folder / filename);
                    const RECT bounds = icon ? artworkBounds(*icon) : RECT{};
                    if (!IsRectEmpty(&bounds))
                    {
                        auto& target = style.statusIcons[i][state];
                        target.ink = bounds;
                        target.frames[0] = std::move(icon);
                        for (size_t frame = 1; frame < target.frames.size(); ++frame)
                        {
                            target.frames[frame] =
                                loadPng(folder / (std::wstring(statusFramePrefixes[frame]) + filename));
                        }
                    }
                }
            }
        }
        const auto logo = setting(name, L"logo", ini);
        style.statusLogo = insets(logo, {}, 2048);
        // Older caches lack BtnLogo. Restore only the verified single-row BPS template used by 纯白.
        if (source == L"bps" && logo.empty() && style.statusSize.cy == 28 &&
            style.statusButtons[0] == std::array{27, 2, 26, 26})
        {
            style.statusLogo = {2, 1, 26, 26};
        }
    }
    return style;
}

struct Popup
{
    HWND window{};
    HWND owner{};
    ULONGLONG started{};
    UINT period{};
    std::function<void()> repaint;

    Popup() = default;
    Popup(const Popup&) = delete;
    Popup& operator=(const Popup&) = delete;
    Popup(Popup&&) = delete;
    Popup& operator=(Popup&&) = delete;

    ~Popup()
    {
        stop();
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

    static LRESULT CALLBACK animationEvents(HWND hwnd, UINT message, WPARAM key, LPARAM param, UINT_PTR id,
                                            DWORD_PTR data)
    {
        auto& popup = *reinterpret_cast<Popup*>(data);
        if (message == WM_TIMER && key == id)
        {
            if (IsWindowVisible(hwnd) && popup.repaint)
            {
                try
                {
                    popup.repaint();
                }
                catch (...)
                {
                    popup.stop();
                }
            }
            return 0;
        }
        if (message == WM_NCDESTROY)
        {
            popup.stop();
        }
        return DefSubclassProc(hwnd, message, key, param);
    }

    void stop()
    {
        if (repaint)
        {
            KillTimer(window, 1);
            RemoveWindowSubclass(window, animationEvents, 1);
            repaint = {};
            started = 0;
            period = 0;
        }
    }

    void animate(UINT interval, std::function<void()> draw)
    {
        repaint = std::move(draw);
        if (period != interval)
        {
            period = interval;
            started = GetTickCount64();
            if (!SetWindowSubclass(window, animationEvents, 1, reinterpret_cast<DWORD_PTR>(this)) ||
                !SetTimer(window, 1, interval, nullptr))
            {
                stop();
            }
        }
    }

    void hide()
    {
        stop();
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

void drawFrame(Graphics& graphics, const Style& style, int width, int height, float scale, ULONGLONG started,
               int firstCandidate = 0)
{
    if (!style.image)
    {
        SolidBrush fill(Color(252, 250, 252, 255));
        Pen border(Color(255, 172, 187, 205));
        graphics.FillRectangle(&fill, 0, 0, width, height);
        graphics.DrawRectangle(&border, 0, 0, width - 1, height - 1);
        return;
    }
    const auto offset = style.background.offset(*style.image, started);
    auto* image = style.background.sheet ? style.background.sheet.get() : style.image.get();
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
            const Rect source(offset.X + x[col], offset.Y + y[row], x[col + 1] - x[col], y[row + 1] - y[row]);
            const Rect dest(dx[col], dy[row], dx[col + 1] - dx[col], dy[row + 1] - dy[row]);
            if (source.IsEmptyArea() || dest.IsEmptyArea())
            {
                continue;
            }
            const bool tileX = col == 1 && style.tileX && dest.Width > std::lround(source.Width * scale);
            const bool tileY = row == 1 && style.tileY && dest.Height > std::lround(source.Height * scale);
            if (tileX || tileY)
            {
                TextureBrush tile(image, WrapModeTile, source);
                Matrix transform(tileX ? scale : float(dest.Width) / source.Width, 0, 0,
                                 tileY ? scale : float(dest.Height) / source.Height, float(dest.X), float(dest.Y));
                if (tile.SetTransform(&transform) == Ok && graphics.FillRectangle(&tile, dest) == Ok)
                {
                    continue;
                }
            }
            graphics.DrawImage(image, dest, source.X, source.Y, source.Width, source.Height, UnitPixel);
        }
    }
    graphics.Restore(saved);
}

void drawDuckling(Graphics& graphics, const Style& style, int width, int height, float scale, int cursor,
                  int lineHeight, int gap, bool single, CandidateIndicators modes)
{
    const auto saved = graphics.Save();
    graphics.SetInterpolationMode(InterpolationModeNearestNeighbor);
    graphics.SetPixelOffsetMode(PixelOffsetModeHalf);
    const auto px = [scale](int value)
    {
        return int(std::round(value * scale));
    };
    const auto [l, t, r, b] = style.fillInsets;
    if (style.fill && width > px(l + r) && height > px(t + b))
    {
        graphics.SetCompositingMode(CompositingModeSourceCopy);
        graphics.DrawImage(style.fill.get(), px(l), px(t), width - px(l + r), height - px(t + b));
        graphics.SetCompositingMode(CompositingModeSourceOver);
    }
    const int top = px(style.margins[1]);
    const int right = width - px(style.margins[2]);
    const int left = px(style.margins[0]) / 2;
    SolidBrush caret(style.caret);
    graphics.FillRectangle(&caret, cursor, top, px(1), lineHeight);
    if (single && style.separator)
    {
        graphics.DrawImage(style.separator.get(), cursor + gap, top, px(1), lineHeight);
    }
    if (!single && style.separator && style.separator->GetHeight() == 1 && right > left)
    {
        graphics.DrawImage(style.separator.get(), left, top + lineHeight + gap / 2 - px(1), right - left, px(1));
    }
    if (!single && style.buttons)
    {
        const int side = int(style.buttons->GetHeight());
        const int cell = int(style.buttons->GetWidth()) / 8;
        const std::array frames{modes.fullWidth ? 0 : 1, modes.punctuation ? 2 : 3, modes.previous ? 4 : 5,
                                modes.next ? 6 : 7};
        for (int i = 0; i < 4; ++i)
        {
            const Rect box(right - (4 - i) * px(side), top + (lineHeight - px(side)) / 2, px(side), px(side));
            graphics.DrawImage(style.buttons.get(), box, frames[i] * cell, 0, cell, side, UnitPixel);
        }
    }
    graphics.Restore(saved);
}

void drawOverlays(Graphics& graphics, const Style& style, LONG width, LONG height, float scale, ULONGLONG started)
{
    const auto offset = [](int anchor, float remaining, float inset)
    {
        return anchor == 2 ? remaining - inset : remaining * (anchor * 0.5f) + inset;
    };
    for (const auto& art : style.overlays)
    {
        const float w = art.width * scale;
        const float h = art.height * scale;
        const float x = offset(art.anchorX, width - w, art.x * scale);
        const float y = offset(art.anchorY, height - h, art.y * scale);
        if (art.animation.sheet && started)
        {
            const auto origin = art.animation.offset(*art.image, started);
            graphics.DrawImage(art.animation.sheet.get(), RectF(x, y, w, h), float(origin.X), float(origin.Y),
                               float(art.image->GetWidth()), float(art.image->GetHeight()), UnitPixel);
        }
        else
        {
            graphics.DrawImage(art.image.get(), RectF(x, y, w, h));
        }
    }
}

struct StatusLogo
{
    int x{}, y{}, size{};
    HICON icon{};
};

template <typename Draw>
bool showLayer(Popup& popup, POINT location, SIZE size, const std::wstring* label, const skin::TextRenderer& renderer,
               std::span<const skin::TextRun> runs, Draw draw, BYTE opacity = 255, StatusLogo logo = {})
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
    if (logo.icon)
    {
        DrawIconEx(dc.get(), logo.x, logo.y, logo.icon, logo.size, logo.size, 0, nullptr, DI_NORMAL);
    }
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
    const bool shown =
        renderer.draw(dc.get(), size, runs) &&
        UpdateLayeredWindow(popup.window, nullptr, &location, &size, dc.get(), &origin, 0, &blend, ULW_ALPHA);
#ifdef MINUSIME_SKIN_TEST
    if (shown && inspectLayer)
    {
        GdiFlush();
        inspectLayer(dc.get(), {static_cast<const DWORD*>(pixels), static_cast<size_t>(size.cx) * size.cy}, logo.icon);
    }
#endif
    SelectObject(dc.get(), old);
    if (shown && label)
    {
        SetWindowTextW(popup.window, label->c_str());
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

// Match the BPS editor's font substitution and TEXTMETRIC measurements before drawing with DirectWrite.
struct BaiduFont
{
    TEXTMETRICW metrics{};
    wchar_t family[LF_FACESIZE]{};
};

BaiduFont measureBaiduFont(const Style::Font& font, int pixels)
{
    BaiduFont result;
    const auto dc = CreateCompatibleDC(nullptr);
    if (!dc)
    {
        return result;
    }
    LOGFONTW request{};
    request.lfHeight = -pixels;
    request.lfWeight = font.bold ? FW_BOLD : FW_NORMAL;
    request.lfCharSet = DEFAULT_CHARSET;
    wcsncpy_s(request.lfFaceName, font.name.c_str(), _TRUNCATE);
    const auto handle = CreateFontIndirectW(&request);
    if (handle)
    {
        if (const auto old = SelectObject(dc, handle))
        {
            GetTextMetricsW(dc, &result.metrics);
            GetTextFaceW(dc, LF_FACESIZE, result.family);
            SelectObject(dc, old);
        }
        DeleteObject(handle);
    }
    DeleteDC(dc);
    return result;
}

const Color statusIconColor(255, 0, 113, 196);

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
    Style composition;
    Style bar;
    std::filesystem::path folder;
    std::array<RECT, 4> buttonRects{};
    std::wstring statusName;
    Scheme scheme{};
    std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&DestroyIcon)> logoIcon{nullptr, DestroyIcon};
    int logoResource{};
    int logoSize{};
    std::array<bool, 4> iconStates{};
    size_t hotButton = buttonRects.size();
    size_t hotFrame{};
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
        horizontal = {};
        vertical = {};
        composition = {};
        bar = {};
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

    HICON loadLogo(int size)
    {
        const int resource = scheme == Scheme::Pinyin ? IDI_STATUS_PINYIN : IDI_STATUS_WUBI;
        if (resource == logoResource && size == logoSize)
        {
            return logoIcon.get();
        }
        const auto icon =
            static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(resource), IMAGE_ICON, size, size, LR_DEFAULTCOLOR));
        if (icon)
        {
            logoIcon.reset(icon);
            logoResource = resource;
            logoSize = size;
        }
        return icon;
    }

    void drawStatus(bool tick = false);

    void highlight(size_t button, size_t frame)
    {
        if (button >= buttonRects.size())
        {
            frame = 0;
        }
        if (button == hotButton && frame == hotFrame)
        {
            return;
        }
        const auto hasFrame = [&](size_t index, size_t which)
        {
            return which && bar.statusIcons[index][iconStates[index]].frames[which];
        };
        const bool redraw = hasFrame(hotButton, hotFrame) || hasFrame(button, frame);
        hotButton = button;
        hotFrame = frame;
        if (redraw && IsWindowVisible(status.window))
        {
            try
            {
                drawStatus();
            }
            catch (...)
            {
                // Keep the previous layer if rendering fails in the window procedure.
            }
        }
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
        case WM_FONTCHANGE:
            if (!state.folder.empty())
            {
                state.renderer.refreshFonts();
            }
            break;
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
                state.highlight(button, 2);
            }
            return 0;
        }
        case WM_MOUSEMOVE:
        {
            const POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            if (key & MK_LBUTTON)
            {
                state.moveDrag(window, point);
                if (state.drag && state.drag->moved)
                {
                    state.highlight(state.buttonRects.size(), 0);
                }
            }
            else
            {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window};
                TrackMouseEvent(&track);
                state.highlight(state.buttonAt(point), 1);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            state.highlight(state.buttonRects.size(), 0);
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
            state.highlight(state.buttonRects.size(), 0);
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
            constexpr UINT resetSkin = statusCommandFirst + static_cast<UINT>(StatusButton::ResetSkin);
            constexpr UINT loadSkin = statusCommandFirst + static_cast<UINT>(StatusButton::Skin);
            constexpr UINT loadDictionary = statusCommandFirst + static_cast<UINT>(StatusButton::CellDictionary);
            constexpr UINT firstFont =
                statusCommandFirst + static_cast<UINT>(dictionaryButton(BaseDictionarySource::Count));
            const auto missing = skin::missingFonts(state.folder);
            if (const HMENU menu = CreatePopupMenu())
            {
                UINT command = 0;
                if (AppendMenuW(menu, MF_STRING, horizontal, L"候选窗口横版") &&
                    AppendMenuW(menu, MF_STRING, vertical, L"候选窗口竖版") &&
                    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) && AppendMenuW(menu, MF_STRING, settings, L"设置") &&
                    AppendMenuW(menu, MF_STRING, resetSkin, L"恢复默认皮肤") &&
                    AppendMenuW(menu, MF_STRING, loadSkin, L"加载皮肤") &&
                    AppendMenuW(menu, MF_STRING, loadDictionary, L"加载细胞词库"))
                {
                    CheckMenuRadioItem(menu, horizontal, vertical, state.horizontalCandidates ? horizontal : vertical,
                                       MF_BYCOMMAND);

                    if (!missing.empty())
                    {
                        if (const HMENU fonts = CreatePopupMenu())
                        {
                            for (UINT i = 0; i < missing.size(); ++i)
                            {
                                auto label = missing[i];
                                std::ranges::replace(label, L'&', L'＆');
                                std::ranges::replace(label, L'\t', L' ');
                                label += skin::fontSource(missing[i]) ? L"\t字体官网" : L"\tWindows 字体设置";
                                AppendMenuW(fonts, MF_STRING, firstFont + i, label.c_str());
                            }
                            if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fonts), L"补全皮肤字体"))
                            {
                                DestroyMenu(fonts);
                            }
                        }
                    }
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
                                    statusCommandFirst + static_cast<UINT>(StatusButton::FirstDictionary);
                                const auto& dictionaries = baseDictionaries[static_cast<size_t>(state.scheme)];
                                for (UINT i = 0; i < sources.available.size(); ++i)
                                {
                                    if (sources.available[i] && dictionaries[i].label)
                                    {
                                        AppendMenuW(submenu, MF_STRING, first + i, dictionaries[i].label);
                                    }
                                }
                                CheckMenuRadioItem(submenu, first,
                                                   first + static_cast<UINT>(sources.available.size()) - 1,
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
                if (command >= firstFont && command - firstFont < missing.size())
                {
                    const auto url = skin::fontSource(missing[command - firstFont]);
                    if (reinterpret_cast<INT_PTR>(ShellExecuteW(window, L"open", url ? url : L"ms-settings:fonts",
                                                                nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                    {
                        MessageBoxW(window, L"无法打开字体页面，请检查默认浏览器或系统设置。", L"补全皮肤字体",
                                    MB_ICONERROR);
                    }
                }
                else if (command)
                {
                    SendMessageW(window, WM_COMMAND, command, 0);
                }
            }
            return 0;
        }
        case WM_COMMAND:
            if (key >= statusCommandFirst &&
                key < statusCommandFirst + static_cast<UINT>(state.dictionaryMenu
                                                                 ? dictionaryButton(BaseDictionarySource::Count)
                                                                 : StatusButton::FirstDictionary) &&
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

void drawSkinPreview(const DRAWITEMSTRUCT& item, const std::filesystem::path& folder)
{
    auto rect = item.rcItem;
    FillRect(item.hDC, &rect, GetSysColorBrush(COLOR_WINDOW));
    COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
    if (!folder.empty())
    {
        for (auto name : {L"status.png", L"horizontal.png", L"vertical.png"})
        {
            if (auto image = loadPng(folder / name))
            {
                const float scale =
                    std::min(float(rect.right) / image->GetWidth(), float(rect.bottom) / image->GetHeight());
                const auto width = int(image->GetWidth() * scale);
                const auto height = int(image->GetHeight() * scale);
                Gdiplus::Graphics graphics(item.hDC);
                graphics.DrawImage(image.get(), int(rect.right - width) / 2, int(rect.bottom - height) / 2, width,
                                   height);
                // Cached backgrounds do not contain the status buttons.
                Gdiplus::Color center;
                if (image->GetPixel(int(image->GetWidth() / 2), int(image->GetHeight() / 2), &center) == Gdiplus::Ok &&
                    center.GetAlpha() > 128 && 3 * center.GetR() + 6 * center.GetG() + center.GetB() < 1280)
                {
                    text = RGB(255, 255, 255);
                }
                break;
            }
        }
    }
    const auto background = SetBkMode(item.hDC, TRANSPARENT);
    const auto previous = SetTextColor(item.hDC, text);
    DrawTextW(item.hDC, L"中　半　。，　皮", -1, &rect, DT_SINGLELINE | DT_CENTER | DT_VCENTER);
    SetTextColor(item.hDC, previous);
    SetBkMode(item.hDC, background);
}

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
    auto folder = skin::activeFolder(root);
    if (folder == state_->folder)
    {
        return;
    }
    auto horizontal = folder.empty() ? Style{} : loadStyle(folder, L"horizontal");
    auto vertical = folder.empty() ? Style{} : loadStyle(folder, L"vertical");
    auto composition =
        vertical.compact && vertical.image && !vertical.slices[1] ? loadStyle(folder, L"composition") : Style{};
    auto bar = folder.empty() ? Style{} : loadStyle(folder, L"status");
    state_->candidates.stop();
    state_->status.stop();
    state_->horizontal = std::move(horizontal);
    state_->vertical = std::move(vertical);
    state_->composition = std::move(composition);
    state_->bar = std::move(bar);
    state_->folder = std::move(folder);
}

bool SkinWindows::duckling() const
{
    return state_ && state_->vertical.duckling;
}

void SkinWindows::showCandidates(HWND owner, RECT caret, std::span<const SkinLine> lines, bool horizontal,
                                 bool followCaret, bool topmost, bool singleLine, uint8_t fontSize,
                                 CandidateIndicators indicators)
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
    const float fontScale = scale * (fontSize == 0 ? 0.8f : fontSize == 2 ? 1.25f : 1.f);
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format, code;
    int lineHeight = 0;
    int candidateFontHeight = 0;
    float baseline = 0;
    const auto makeFormat = [&](const Style::Font& font)
    {
        const float pixels = font.size * fontScale;
        DWRITE_FONT_METRICS metrics{};
        auto result = renderer.format(font.name.c_str(), pixels, font.bold, style.sogou ? &metrics : nullptr);
        if (metrics.designUnitsPerEm)
        {
            // SSF truncates height and ascent separately, before fallback glyphs can expand the line.
            const float unit = pixels / metrics.designUnitsPerEm;
            lineHeight = std::max(lineHeight, int((metrics.ascent + metrics.descent) * unit));
            baseline = std::max(baseline, std::floor(metrics.ascent * unit));
        }
        return result;
    };
    if (style.baiduCandidate)
    {
        const int pixels = int(std::round(style.font.size * fontScale));
        const auto cand = measureBaiduFont(style.font, pixels);
        const auto comp = style.codeFont == style.font ? cand : measureBaiduFont(style.codeFont, pixels);
        if (cand.metrics.tmHeight && comp.metrics.tmHeight)
        {
            candidateFontHeight = cand.metrics.tmHeight;
            lineHeight = std::max(cand.metrics.tmHeight, comp.metrics.tmHeight);
            baseline = float(std::max(cand.metrics.tmAscent, comp.metrics.tmAscent));
            format = renderer.format(cand.family, float(pixels), style.font.bold);
            code = style.codeFont == style.font ? format
                                                : renderer.format(comp.family, float(pixels), style.codeFont.bold);
        }
    }
    if (!candidateFontHeight)
    {
        format = makeFormat(style.font);
        code = style.codeFont == style.font ? format : makeFormat(style.codeFont);
    }
    const auto latin = style.latin ? makeFormat(*style.latin) : nullptr;
    const auto codeLatin = style.codeLatin == style.latin ? latin
                           : style.codeLatin              ? makeFormat(*style.codeLatin)
                                                          : nullptr;
    const int em = int(std::round(style.font.size * fontScale));
    const int ducklingGap = std::max(6, int(std::round(em * 0.375f)));
    if (style.duckling)
    {
        lineHeight = em + 1;
        baseline = std::round(em * 0.85f);
    }
    const bool uniform = lineHeight > 0;
    if (uniform && (!format || !code ||
                    FAILED(format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, float(lineHeight), baseline)) ||
                    FAILED(code->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, float(lineHeight), baseline))))
    {
        return;
    }
    const int limit = std::clamp(int((horizontal ? 880 : 720) * scale), 1, availableWidth);
    // Preserve the side bearings previously added by GDI+ MeasureString.
    const float padding = style.baiduCandidate || style.duckling ? 0 : style.font.size * fontScale / 6;
    const bool hasCode = !singleLine && !lines.empty() && lines.front().role == SkinText::Code;
    std::vector<skin::TextRun> runs;
    std::vector<float> widths;
    runs.reserve(lines.size());
    widths.reserve(lines.size());
    for (const auto& line : lines)
    {
        const bool isCode = line.role == SkinText::Code;
        const auto label = line.sequence + line.text + line.hint;
        auto text = renderer.layout(isCode ? code.Get() : format.Get(), label, float(limit), float(availableHeight),
                                    isCode ? codeLatin.Get() : latin.Get());
        DWRITE_TEXT_METRICS metrics{};
        if (!text || FAILED(text->GetMetrics(&metrics)))
        {
            return;
        }
        if (!uniform)
        {
            lineHeight = std::max(lineHeight, int(std::ceil(metrics.height)) + int(4 * scale));
        }
        widths.push_back(std::ceil(metrics.widthIncludingTrailingWhitespace + 2 * padding) +
                         (style.baiduCandidate || style.duckling ? 0 : 2 * scale));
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
    const int rowStep = lineHeight + (style.baiduCandidate ? int(std::round(style.spaceY * scale)) : 0);
    float gap = style.duckling ? float(ducklingGap) : 6 * scale;
    if (style.baiduCandidate)
    {
        gap = style.spaceX < 0 ? std::min(30.f, std::floor(candidateFontHeight * 0.7f)) : style.spaceX * scale;
    }
    float widest = 0;
    int textBottom = 0;
    int firstCandidate = 0;
    const auto& composition = state_->composition;
    const bool split = !horizontal && hasCode && composition.image;
    int compositionHeight = 0;
    const auto layout = [&](const Style& frame)
    {
        const auto candidateInsets = horizontalInsets(frame.margins);
        const auto& codeMargins = split ? composition.margins : frame.codeMargins ? *frame.codeMargins : frame.margins;
        const auto codeInsets = horizontalInsets(codeMargins);
        const int top = std::min(availableHeight / 5, int(codeMargins[1] * scale));
        const int candidateGap = frame.duckling ? (hasCode ? ducklingGap : 0)
                                                : std::min(availableHeight / 5, int(frame.candidateGap * scale));
        int candidateTop = top + candidateGap + (hasCode ? lineHeight : 0);
        if (split)
        {
            compositionHeight = std::min(availableHeight - 1, top + lineHeight + int(codeMargins[3] * scale));
            candidateTop = compositionHeight + std::min(availableHeight / 5, int(frame.margins[1] * scale));
        }
        else if (frame.baiduCandidate && frame.codeMargins && !hasCode)
        {
            // Center MinusIME's single row between the two BPS text rows.
            candidateTop = top + (lineHeight + candidateGap) / 2;
        }
        float rowWidth = 0;
        widest = 0;
        int row = 0;
        textBottom = top;
        firstCandidate = 0;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const bool isCode = hasCode && lines[i].role == SkinText::Code;
            const auto [left, right] = isCode ? codeInsets : candidateInsets;
            const float reserve =
                frame.duckling && isCode && frame.buttons ? 4 * frame.buttons->GetHeight() * scale + gap : 0;
            const float usableWidth = std::max(1.f, float(limit - left - right) - reserve);
            const float width = std::min(usableWidth, widths[i]);
            if (i && (!horizontal || (hasCode && lines[i - 1].role == SkinText::Code) ||
                      rowWidth + gap + width > usableWidth))
            {
                ++row;
                rowWidth = 0;
            }
            const float x = rowWidth ? rowWidth + gap : 0;
            const int y = isCode ? top : candidateTop + (row - int(hasCode)) * rowStep;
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
            rowWidth = x + width + reserve;
            if (frame.duckling && singleLine && !i)
            {
                rowWidth += gap;
            }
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
    // BPS and SSF horizontal artwork is designed for a single candidate row.
    const bool useVerticalFrame =
        horizontal && (style.baiduCandidate || style.codeMargins) && style.image && vertical.image &&
        lastRow > int(hasCode) &&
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
        text += line.sequence + line.text + line.hint;
    }
    int minWidth = frame.image ? static_cast<int>(frame.image->GetWidth()) : 136;
    const int imageHeight = frame.image ? static_cast<int>(frame.image->GetHeight()) : 0;
    int minHeight = useVerticalFrame ? std::max(imageHeight, static_cast<int>(style.image->GetHeight())) : imageHeight;
    const int header = int(std::ceil(firstCandidate / scale));
    if (frame.compact && frame.image)
    {
        const auto x = frameCuts(minWidth, frame.slices[0], frame.slices[2]);
        const auto y = frameCuts(minHeight, frame.slices[1], frame.slices[3]);
        minWidth = x[1] + x[3] - x[2] + 1;
        minHeight = y[1] + y[3] - y[2] + 1;
        for (const auto& art : frame.overlays)
        {
            const int imageSpaceX = art.anchorX == 2 ? art.width - art.ink.left : art.ink.right;
            const int imageSpaceY = art.anchorY == 2 ? art.height - art.ink.top : art.ink.bottom;
            minWidth = std::max(minWidth, imageSpaceX + std::abs(art.x));
            minHeight = std::max(minHeight, imageSpaceY + std::abs(art.y));
        }
    }
    // The fixed bottom slice can contain text as well as artwork.
    const int bottom = bottomPadding(frame.margins[3]) + (frame.duckling ? 4 : 0);
    int cursor = 0;
    if (frame.duckling && !runs.empty())
    {
        if (!horizontal)
        {
            widest = std::max(widest, (frame.margins[0] + frame.margins[2]) * scale + 9 * em + 2);
        }
        cursor = int(runs[0].origin.x + std::min(widths[0], runs[0].layout->GetMaxWidth())) + 1;
        // Measure each row as a whole, then render the three ink colors on one baseline.
        std::vector<skin::TextRun> colored;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const auto& line = lines[i];
            if (line.sequence.empty() && line.hint.empty())
            {
                colored.push_back(std::move(runs[i]));
                continue;
            }
            auto origin = runs[i].origin;
            float remaining = runs[i].layout->GetMaxWidth();
            const auto append = [&](const std::wstring& part, UINT32 rgb)
            {
                if (part.empty() || remaining < 1)
                {
                    return;
                }
                auto ink = renderer.layout(format.Get(), part, remaining, float(lineHeight));
                DWRITE_TEXT_METRICS metrics{};
                if (ink && SUCCEEDED(ink->GetMetrics(&metrics)))
                {
                    colored.push_back({std::move(ink), origin, rgb & 0xffffff});
                    origin.x += metrics.widthIncludingTrailingWhitespace;
                    remaining -= metrics.widthIncludingTrailingWhitespace;
                }
            };
            append(line.sequence, frame.sequence.GetValue());
            append(line.text, runs[i].rgb);
            append(line.hint, frame.prompt.GetValue());
        }
        runs = std::move(colored);
    }
    const LONG width = std::clamp(std::max(std::lround(minWidth * scale), long(std::ceil(widest))), 1L, long(limit));
    const LONG height =
        std::clamp(std::max(compositionHeight + std::lround(minHeight * scale), long(textBottom + bottom)), 1L,
                   long(availableHeight));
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
    auto& popup = state_->candidates;
    const auto paint =
        [=, &popup, &frame, &composition, &renderer](const std::wstring* label, std::span<const skin::TextRun> content)
    {
        return showLayer(popup, location, {width, height}, label, renderer, content,
                         [&](Graphics& graphics)
                         {
                             if (compositionHeight)
                             {
                                 drawFrame(graphics, composition, width, compositionHeight, scale, popup.started);
                                 graphics.TranslateTransform(0, float(compositionHeight));
                             }
                             drawFrame(graphics, frame, width, height - compositionHeight, scale, popup.started,
                                       header);
                             if (frame.duckling && cursor)
                             {
                                 drawDuckling(graphics, frame, width, height, scale, cursor, lineHeight, ducklingGap,
                                              singleLine, indicators);
                             }
                             drawOverlays(graphics, frame, width, height - compositionHeight, scale, popup.started);
                         });
    };
    if (paint(&text, runs) && frame.interval)
    {
        popup.animate(frame.interval,
                      [paint, runs = std::move(runs)]
                      {
                          paint(nullptr, runs);
                      });
    }
    else
    {
        popup.stop();
    }
}

void SkinWindows::showStatus(HWND owner, Scheme scheme, std::wstring_view name, bool chinese, bool fullWidth,
                             bool chinesePunctuation, bool horizontal, void (*click)(void*, StatusButton, HWND),
                             void* context, BaseDictionaryMenu (*dictionaryMenu)(void*) noexcept)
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
    state_->statusName = name;
    state_->scheme = scheme;
    state_->iconStates = {chinese, fullWidth, chinesePunctuation, false};
    state_->drawStatus();
    if (state_->bar.interval && IsWindowVisible(window))
    {
        state_->status.animate(state_->bar.interval,
                               [state = state_.get()]
                               {
                                   state->drawStatus(true);
                               });
    }
}

void SkinWindows::State::drawStatus(bool tick)
{
    const auto owner = status.owner;
    const auto window = status.window;
    RECT anchor{};
    GetWindowRect(owner, &anchor);
    if (const auto& saved = statusPosition)
    {
        anchor = {saved->x, saved->y, saved->x + 1, saved->y + 1};
    }
    const auto area = workArea(anchor);
    const auto dpi = GetDpiForWindow(statusPosition ? window : owner);
    float scale = std::clamp(float(dpi) / 96, 1.0f, 4.0f);
    if (bar.sogou)
    {
        scale = 1;
    }
    else if (bar.qqStatus && scale >= 2)
    {
        scale = std::floor(scale);
    }
    const LONG available = std::max(1L, area.right - area.left);
    if (bar.image)
    {
        scale = std::min({scale, float(available) / bar.statusSize.cx,
                          float(std::max(1L, area.bottom - area.top)) / bar.statusSize.cy});
    }
    const auto px = [&scale](LONG value)
    {
        return std::lround(value * scale);
    };
    std::array<RECT, 4> buttons{};
    std::array<RECT, 4> iconBoxes{};
    LONG width = px(bar.statusSize.cx);
    LONG height = px(bar.statusSize.cy);
    std::optional<Style> fallback;
    if (bar.image && width >= 4 && height > 0)
    {
        const RECT canvas{0, 0, width, height};
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const auto [x, y, w, h] = bar.statusButtons[i];
            const RECT box{px(x), px(y), px(x + w), px(y + h)};
            if (IntersectRect(&buttons[i], &box, &canvas))
            {
                iconBoxes[i] = box;
            }
        }
        // Some sprites share the whole canvas. Restrict only overlapping hit targets to their visible pixels.
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const auto& box = iconBoxes[i];
            const auto& icon = bar.statusIcons[i][iconStates[i]];
            if (!icon.frames[0] || IsRectEmpty(&box) ||
                std::ranges::none_of(iconBoxes,
                                     [&](const RECT& other)
                                     {
                                         RECT overlap{};
                                         return &other != &box && IntersectRect(&overlap, &other, &box);
                                     }))
            {
                continue;
            }
            const auto x = [&](LONG edge)
            {
                return box.left + MulDiv(edge, box.right - box.left, icon.frames[0]->GetWidth());
            };
            const auto y = [&](LONG edge)
            {
                return box.top + MulDiv(edge, box.bottom - box.top, icon.frames[0]->GetHeight());
            };
            const RECT ink{x(icon.ink.left), y(icon.ink.top), x(icon.ink.right), y(icon.ink.bottom)};
            IntersectRect(&buttons[i], &ink, &canvas);
        }
        // A skin can omit controls or give several of them the same position.
        RECT occupied{};
        LONG missing = 0;
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const auto& box = buttons[i];
            const POINT center{(box.left + box.right) / 2, (box.top + box.bottom) / 2};
            if (IsRectEmpty(&buttons[i]) || std::any_of(buttons.begin(), buttons.begin() + i,
                                                        [&](const RECT& other)
                                                        {
                                                            return PtInRect(&other, center);
                                                        }))
            {
                buttons[i] = {};
                ++missing;
            }
            else
            {
                UnionRect(&occupied, &occupied, &buttons[i]);
            }
        }
        if (missing)
        {
            const LONG side = std::min({std::max(1L, px(24)), height, width / 4});
            const LONG span = missing * side;
            LONG x = occupied.right;
            LONG y = std::clamp((occupied.top + occupied.bottom - side) / 2, 0L, height - side);
            const LONG center = std::clamp((occupied.left + occupied.right - span) / 2, 0L, width - span);
            const bool illustrated = height >= 4 * side || bar.qqStatus;
            if (IsRectEmpty(&occupied))
            {
                x = (width - span) / 2;
                y = (height - side) / 2;
            }
            else if (illustrated && occupied.bottom <= height - side)
            {
                x = center;
                y = height - side;
            }
            else if (bar.qqStatus && occupied.top >= side)
            {
                x = center;
                y = 0;
            }
            else if (illustrated && occupied.bottom - occupied.top > side && x + span <= width)
            {
                x = width - span;
            }
            else if (x + span > width && occupied.left >= span)
            {
                x = occupied.left - span;
            }
            else if (x + span > width && (occupied.bottom + side <= height || occupied.top >= side))
            {
                x = center;
                y = occupied.bottom + side <= height ? height - side : 0;
            }
            else if (x + span > width)
            {
                buttons = {};
                x = (width - 4 * side) / 2;
            }
            for (size_t i = 0; i < buttons.size(); ++i)
            {
                if (IsRectEmpty(&buttons[i]))
                {
                    buttons[i] = iconBoxes[i] = {x, y, x + side, y + side};
                    x += side;
                }
            }
        }
    }
    else
    {
        constexpr int column = 28;
        fallback.emplace();
        fallback->statusSize = {5 * column, 29};
        fallback->statusLogo = {0, 0, column, 29};
        scale = windowScale(owner);
        width = std::min(available, px(fallback->statusSize.cx));
        height = px(fallback->statusSize.cy);
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const auto cell = static_cast<int>(i) + 1;
            buttons[i] = {MulDiv(cell, width, 5), 0, MulDiv(cell + 1, width, 5), height};
        }
    }
    const auto& style = fallback ? *fallback : bar;
    constexpr auto language = static_cast<size_t>(StatusButton::Language);
    StatusLogo logo;
    const auto [lx, ly, lw, lh] = style.statusLogo;
    if (lw && lh && lx + lw <= style.statusSize.cx && ly + lh <= style.statusSize.cy)
    {
        const auto side = px(std::min({16, lw, lh}));
        const auto x = (px(lx) + px(lx + lw) - side) / 2;
        const auto top = px(ly);
        const auto bottom = px(ly + lh);
        const auto aligned = (buttons[language].top + buttons[language].bottom - side) / 2;
        const auto y = aligned >= top && aligned + side <= bottom ? aligned : (top + bottom - side) / 2;
        const RECT bounds{x, y, x + side, y + side};
        if (side > 0 && std::ranges::none_of(buttons,
                                             [&](const RECT& button)
                                             {
                                                 RECT overlap{};
                                                 return IntersectRect(&overlap, &bounds, &button);
                                             }))
        {
            logo = {x, y, side, loadLogo(side)};
        }
    }
    const std::array<std::wstring_view, 4> labels{iconStates[0] ? L"中" : L"英", iconStates[1] ? L"全" : L"半",
                                                  iconStates[2] ? L"。，" : L".,", L"皮"};
    std::wstring text(statusName);
    for (const auto label : labels)
    {
        text.append(L"  ").append(label);
    }
    const POINT docked{area.right - width - int(12 * scale), area.bottom - height - int(12 * scale)};
    const auto location = keepOnScreen(statusPosition.value_or(docked), {width, height}, area);
    std::vector<skin::TextRun> runs;
    if (!style.statusIcons[language][iconStates[language]].frames[0])
    {
        const auto& box = buttons[language];
        const float w = float(box.right - box.left);
        const float h = float(box.bottom - box.top);
        const auto format = renderer.format(style.font.name.c_str(), std::min({16 * scale, w, h}));
        auto label = renderer.layout(format.Get(), labels[language], w, h);
        if (!label || FAILED(label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER)) ||
            FAILED(label->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER)))
        {
            return;
        }
        runs.push_back({std::move(label), {float(box.left), float(box.top)}, statusIconColor.GetValue() & 0xffffff});
    }
    const bool shown =
        showLayer(status, location, {width, height}, tick ? nullptr : &text, renderer, runs,
                  [&](Graphics& graphics)
                  {
                      drawFrame(graphics, style, width, height, scale, status.started);
                      drawOverlays(graphics, style, width, height, scale, status.started);
                      Pen border(Color(255, 172, 187, 205));
                      SolidBrush hitArea(Color(1, 0, 0, 0));
                      for (size_t i = 0; i < labels.size(); ++i)
                      {
                          const auto& box = buttons[i];
                          const float w = float(box.right - box.left);
                          const float h = float(box.bottom - box.top);
                          const RectF region(float(box.left), float(box.top), w, h);
                          graphics.FillRectangle(&hitArea, region);
                          const auto& frames = style.statusIcons[i][iconStates[i]].frames;
                          if (const auto& icon = i == hotButton && frames[hotFrame] ? frames[hotFrame] : frames[0])
                          {
                              const auto& dest = iconBoxes[i];
                              graphics.DrawImage(icon.get(), Rect(dest.left, dest.top, dest.right - dest.left,
                                                                  dest.bottom - dest.top));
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
                  },
                  style.opacity, logo);
    if (shown)
    {
        buttonRects = buttons;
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
    state_->hotButton = state_->buttonRects.size();
    state_->hotFrame = 0;
    state_->status.hide();
}

} // namespace ime
