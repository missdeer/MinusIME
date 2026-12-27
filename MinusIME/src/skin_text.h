#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <span>
#include <string_view>

namespace ime::skin
{

struct TextRun
{
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    D2D1_POINT_2F origin{};
    UINT32 rgb{};
};

class TextRenderer
{
  public:
    TextRenderer();
    void refreshFonts() const;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> format(const wchar_t* family, float pixels, bool bold = false,
                                                     DWRITE_FONT_METRICS* metrics = nullptr) const;
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout(IDWriteTextFormat* format, std::wstring_view text, float width,
                                                     float height, IDWriteTextFormat* latin = nullptr) const;
    bool draw(HDC dc, SIZE size, std::span<const TextRun> runs) const;

  private:
    Microsoft::WRL::ComPtr<IDWriteFactory> write_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
};

} // namespace ime::skin
