#pragma once
#include <array>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ime
{
inline constexpr wchar_t skinCacheVersion[] = L"2";
inline constexpr size_t maxCandidateOverlays = 16;
inline constexpr unsigned maxAnimationFrames = 128;
inline constexpr unsigned animationSheetLimit = 2048;
inline constexpr std::array statusFramePrefixes{L"", L"hover-", L"down-"};
inline constexpr std::array statusButtonPositions{L"button_language", L"button_width", L"button_punctuation",
                                                  L"button_skin"};
inline constexpr std::array<std::array<const wchar_t*, 2>, 4> statusButtonImages{{
    {L"status-en.png", L"status-zh.png"},
    {L"status-half.png", L"status-full.png"},
    {L"status-en-punctuation.png", L"status-zh-punctuation.png"},
    {L"status-skin.png", nullptr},
}};

namespace skin
{
using Bytes = std::vector<uint8_t>;
using Entries = std::map<std::wstring, Bytes, std::less<>>;
using ByteView = std::span<const uint8_t>;
constexpr size_t maxConfig = 512 * 1024;
constexpr size_t maxImage = 16 * 1024 * 1024;
inline constexpr std::array names{L"horizontal", L"vertical", L"status", L"composition"};
using Properties = std::map<std::wstring, std::wstring, std::less<>>;
using Insets = std::array<int, 4>;
using View = std::wstring_view;

struct Style
{
    struct Overlay
    {
        const Bytes* image;
        int align, x, y, width, height;
        std::wstring animation;
    };

    const Bytes* image{};
    std::wstring animation;
    std::optional<Insets> slice;
    bool tileX{};
    bool tileY{};
    std::optional<Insets> margin;
    std::optional<Insets> codeMargin;
    std::optional<int> candidateGap;
    std::optional<std::array<int, 2>> candidateSpace;
    struct Font
    {
        std::wstring name, size, bold;
    };
    Font font, latin, codeFont, codeLatin;
    std::wstring text, selected, code, key;
    std::optional<uint32_t> fill;
    Insets noFill{}, shadow{};
    std::wstring sequence, prompt, caret;
    std::vector<Overlay> overlays;
    bool compact{};
};

inline constexpr std::array ducklingAssets{L"candidate-fill", L"separator-h", L"separator-v", L"buttons",
                                           L"buttons-hot"};

struct Skin
{
    struct Icon
    {
        std::array<const Bytes*, statusFramePrefixes.size()> frames{};
        const Bytes* strip{};
    };

    std::wstring name, author, source;
    std::array<Style, names.size()> windows;
    struct
    {
        int cx{}, cy{};
    } statusSize;
    int opacity = 255;
    Insets logo{};
    std::array<std::optional<Insets>, 4> buttons{};
    std::array<std::array<Icon, 2>, 4> icons{};
    std::array<const Bytes*, ducklingAssets.size()> duckling{};
};

struct Node
{
    std::wstring tag;
    Properties attributes;
    std::vector<Node> children;

    const Node& child(View name) const
    {
        const auto found = std::ranges::find(children, name, &Node::tag);
        static const Node empty;
        return found == children.end() ? empty : *found;
    }
};

struct BitmapPixels
{
    int width, height;
    Bytes bgra;
};
std::optional<BitmapPixels> ducklingBitmap(const Style& style);
const wchar_t* fontSource(const std::wstring& family);
std::wstring lower(std::wstring value);
std::wstring decodeText(ByteView bytes);
Entries readArchive(const std::filesystem::path& source);
Skin parseSkin(const Entries& entries, View extension);
std::wstring manifest(const Skin& skin, View file);
Node parseXml(const Bytes& bytes);
std::wstring decode(ByteView bytes, unsigned encoding);
Bytes decryptSsf(ByteView data, Bytes key, Bytes iv);
Entries readCompound(ByteView cfb);
void add(Entries& entries, std::wstring name, Bytes bytes);
} // namespace skin
} // namespace ime
