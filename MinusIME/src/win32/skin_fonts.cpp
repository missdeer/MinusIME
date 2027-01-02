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
                std::ranges::none_of(
                    missing,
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

} // namespace ime::skin
