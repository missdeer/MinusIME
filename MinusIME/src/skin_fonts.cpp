#include "skin_convert.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>

using Microsoft::WRL::ComPtr;

namespace ime::skin
{
std::vector<std::wstring> missingFonts(const std::filesystem::path& folder)
{
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFontCollection> fonts;
    if (folder.empty() ||
        FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
        FAILED(factory->GetSystemFontCollection(&fonts, TRUE)))
    {
        return {};
    }
    const auto ini = folder / L"skin.ini";
    std::vector<std::wstring> missing;
    for (const auto section : {L"horizontal", L"vertical"})
    {
        for (const auto key : {L"font", L"code_font", L"latin_font", L"code_latin_font"})
        {
            wchar_t family[128]{};
            const auto length = GetPrivateProfileStringW(section, key, L"", family, ARRAYSIZE(family), ini.c_str());
            UINT32 index{};
            BOOL found{};
            if (length && length < ARRAYSIZE(family) - 1 && SUCCEEDED(fonts->FindFamilyName(family, &index, &found)) &&
                !found &&
                std::ranges::none_of(missing,
                                     [&](const auto& other)
                                     {
                                         return !_wcsicmp(family, other.c_str());
                                     }))
            {
                missing.emplace_back(family);
            }
        }
    }
    return missing;
}

const wchar_t* fontSource(const std::wstring& family)
{
    // Skin files can name fonts, but only built-in destinations may be opened.
    const auto name = lower(family);
    if (name == L"851tegakizatsu" || name == L"851手書き雑フォント")
    {
        return L"https://pm85122.onamae.jp/851fontpage.html";
    }
    if (name == L"汉仪丫丫体简")
    {
        return L"https://www.hanyi.com.cn/productdetail.php?id=531";
    }
    if (name == L"汉仪细圆简")
    {
        return L"https://www.hanyi.com.cn/productdetail.php?id=638";
    }
    if (name == L"汉仪中等线简")
    {
        return L"https://www.hanyi.com.cn/productdetail.php?id=498";
    }
    if (name == L"华康娃娃体w5(p)")
    {
        return L"https://www.dynacw.com.cn/product/product_download_detail.aspx?fid=9";
    }
    if (name.starts_with(L"汉仪"))
    {
        return L"https://www.hanyi.com.cn/";
    }
    if (name.starts_with(L"方正"))
    {
        return L"https://www.foundertype.com/";
    }
    if (name.starts_with(L"华康"))
    {
        return L"https://www.dynacw.com.cn/";
    }
    return nullptr;
}
} // namespace ime::skin
