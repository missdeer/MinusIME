#pragma once
#include <string>
#include <string_view>

namespace ime
{
// MIMEDIC2, MIMENG01, cell dictionaries and SQLite all count UTF-16 code units.
#ifdef _WIN32
using Unit = wchar_t;
#define IME_TEXT(value) L##value
#else
using Unit = char16_t;
#define IME_TEXT(value) u##value
#endif
static_assert(sizeof(Unit) == 2);
using Text = std::basic_string<Unit>;
using TextView = std::basic_string_view<Unit>;

constexpr bool highSurrogate(Unit c)
{
    return c >= 0xd800 && c <= 0xdbff;
}
constexpr bool lowSurrogate(Unit c)
{
    return c >= 0xdc00 && c <= 0xdfff;
}
Text utf16(std::string_view bytes);
std::string utf8(TextView text);
bool sameName(TextView a, TextView b);
} // namespace ime
