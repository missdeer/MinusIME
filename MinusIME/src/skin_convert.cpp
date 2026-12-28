#include "skin_convert.h"
#include "skin.h"
#include "miniz.h"

#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <xmllite.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fstream>
#include <format>
#include <optional>
#include <stdexcept>
#include <string_view>

using Microsoft::WRL::ComPtr;

namespace ime::skin
{
namespace
{

constexpr size_t maxConfig = 512 * 1024;
constexpr size_t maxImage = 16 * 1024 * 1024;
constexpr std::array names{L"horizontal", L"vertical", L"status", L"composition"};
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
    std::optional<DWORD> fill;
    Insets noFill{};
    std::vector<Overlay> overlays;
    bool compact{};
};

struct Skin
{
    struct Icon
    {
        std::array<const Bytes*, statusFramePrefixes.size()> frames{};
        const Bytes* strip{};
    };

    std::wstring name, author, source;
    std::array<Style, names.size()> windows;
    SIZE statusSize{};
    int opacity = 255;
    Insets logo{};
    std::array<std::optional<Insets>, 4> buttons{};
    std::array<std::array<Icon, 2>, 4> icons{};
};

void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("invalid skin");
    }
}

View trim(View text)
{
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos)
    {
        return {};
    }
    return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

View get(const Properties& values, View key)
{
    const auto item = values.find(key);
    return item == values.end() ? View{} : item->second;
}

Entries::const_iterator findFile(const Entries& entries, View name, View parent = {})
{
    auto normalized = lower(std::wstring(trim(name)));
    std::ranges::replace(normalized, L'\\', L'/');
    auto key = View(normalized);
    while (key.starts_with(L'/'))
    {
        key.remove_prefix(1);
    }
    if (key.empty())
    {
        return entries.end();
    }
    if (!parent.empty())
    {
        const auto found = entries.find(std::wstring(parent).append(L"/").append(key));
        if (found != entries.end())
        {
            return found;
        }
    }
    if (const auto found = entries.find(key); found != entries.end())
    {
        return found;
    }
    const auto suffix = std::wstring(L"/").append(key);
    auto found = entries.end();
    for (auto item = entries.begin(); item != entries.end(); ++item)
    {
        if (!item->first.ends_with(suffix))
        {
            continue;
        }
        if (found != entries.end())
        {
            return entries.end();
        }
        found = item;
    }
    return found;
}

const Bytes* image(const Entries& entries, View name, View parent = {})
{
    const auto found = findFile(entries, name, parent);
    return found == entries.end() ? nullptr : &found->second;
}

std::optional<int> integer(View input, int base = 10)
{
    input = trim(input);
    if (input.empty() || input.size() > 12)
    {
        return {};
    }
    const std::wstring storage(input);
    wchar_t* end = nullptr;
    const auto value = wcstol(storage.c_str(), &end, base);
    if (end != storage.c_str() + storage.size() || value < -0xffffff || value > 0xffffff)
    {
        return {};
    }
    return static_cast<int>(value);
}

template <size_t Size> std::optional<std::array<int, Size>> numbers(View value)
{
    std::array<int, Size> result{};
    for (size_t i = 0; i < Size; ++i)
    {
        const auto separator = value.find(L',');
        if ((separator == value.npos) != (i + 1 == Size))
        {
            return {};
        }
        const auto number = integer(value.substr(0, separator));
        if (!number)
        {
            return {};
        }
        result[i] = *number;
        if (separator != value.npos)
        {
            value.remove_prefix(separator + 1);
        }
    }
    return result;
}

std::wstring color(View value, bool colorref = false, bool decimal = false)
{
    if (value.starts_with(L"0x") || value.starts_with(L"0X") || decimal)
    {
        auto parsed = integer(value, value.starts_with(L"0x") || value.starts_with(L"0X") ? 16 : 10);
        if (!parsed || *parsed < 0)
        {
            return {};
        }
        auto rgb = static_cast<unsigned>(*parsed);
        if (colorref)
        {
            rgb = ((rgb & 0xff) << 16) | (rgb & 0xff00) | (rgb >> 16);
        }
        return std::format(L"{:06X}", rgb);
    }
    const auto rgb = numbers<4>(value);
    if (!rgb || !std::all_of(rgb->begin(), rgb->begin() + 3,
                             [](int v)
                             {
                                 return 0 <= v && v <= 255;
                             }))
    {
        return {};
    }
    return std::format(L"{:02X}{:02X}{:02X}", (*rgb)[0], (*rgb)[1], (*rgb)[2]);
}

std::map<std::wstring, Properties> iniSections(const Entries& entries)
{
    const auto file = findFile(entries, L"skin.ini");
    require(file != entries.end() && file->second.size() <= maxConfig);
    std::map<std::wstring, Properties> sections;
    std::wstring section;
    const auto text = decodeText(file->second);
    View remaining(text);
    while (!remaining.empty())
    {
        const auto newline = remaining.find(L'\n');
        const auto line = trim(remaining.substr(0, newline));
        remaining.remove_prefix(newline == remaining.npos ? remaining.size() : newline + 1);
        if (line.starts_with(L'[') && line.ends_with(L']'))
        {
            section = lower(std::wstring(line.substr(1, line.size() - 2)));
        }
        else if (const auto equals = line.find(L'='); equals != line.npos && !section.empty())
        {
            const auto key = trim(line.substr(0, equals));
            if (!key.empty() && std::ranges::all_of(key,
                                                    [](wchar_t c)
                                                    {
                                                        return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                                                               (c >= L'0' && c <= L'9') || c == L'_';
                                                    }))
            {
                sections[section][lower(std::wstring(key))] = trim(line.substr(equals + 1));
            }
        }
    }
    return sections;
}

// Duckling writes plain "r,g,b" triples; color() expects four components or a single integer.
std::wstring rgbColor(View value)
{
    const auto rgb = numbers<3>(value);
    if (!rgb || !std::all_of(rgb->begin(), rgb->end(),
                             [](int v)
                             {
                                 return 0 <= v && v <= 255;
                             }))
    {
        return {};
    }
    return std::format(L"{:02X}{:02X}{:02X}", (*rgb)[0], (*rgb)[1], (*rgb)[2]);
}

Skin sogou(const Entries& entries)
{
    const auto file = findFile(entries, L"skin.ini");
    auto sections = iniSections(entries);
    const auto slash = file->first.rfind(L'/');
    const auto parent = slash == View::npos ? View{} : View(file->first).substr(0, slash);
    const auto colorKey = [](const Properties& props)
    {
        const auto enabled = props.find(L"transparent_color_enable");
        return enabled != props.end() && enabled->second != L"1" ? std::wstring{}
                                                                 : color(get(props, L"transparent_color"), true, true);
    };
    const auto& description = sections[L"general"];
    const auto& display = sections[L"display"];
    Skin skin{std::wstring(get(description, L"skin_name")), std::wstring(get(description, L"skin_author")), L"ssf", {}};
    for (size_t direction = 0; direction < 2; ++direction)
    {
        const auto prefix = direction == 0 ? L"scheme_h" : L"scheme_v";
        for (wchar_t option : {L'1', L'2'})
        {
            const auto& props = sections[std::wstring(prefix) + option];
            const bool united = !get(props, L"pic").empty();
            auto& style = skin.windows[direction];
            style.image = image(entries, get(props, united ? L"pic" : L"zhongwen_pic"), parent);
            if (!style.image)
            {
                continue;
            }
            const auto h = numbers<3>(get(props, united ? L"layout_horizontal" : L"zhongwen_layout_horizontal"))
                               .value_or(std::array<int, 3>{});
            const auto v = numbers<3>(get(props, united ? L"layout_vertical" : L"zhongwen_layout_vertical"))
                               .value_or(std::array<int, 3>{});
            const auto pin = numbers<4>(get(props, L"pinyin_marge")).value_or(Insets{6, 0, 10, 10});
            const auto words = numbers<4>(get(props, L"zhongwen_marge")).value_or(pin);
            style.slice = Insets{h[1], v[1], h[2], v[2]};
            style.tileX = h[0] == 1;
            style.tileY = v[0] == 1;
            style.margin = Insets{words[2], pin[0], words[3], words[1]};
            style.codeMargin = Insets{pin[2], pin[0], pin[3], pin[1]};
            style.candidateGap = std::max(0, pin[1]) + std::max(0, words[0]);
            style.font.name = get(display, L"font_ch");
            style.latin.name = get(display, L"font_en");
            style.font.size = get(display, L"font_size");
            style.text = color(get(display, L"zhongwen_color"));
            style.selected = color(get(display, L"zhongwen_first_color"));
            style.code = color(get(display, L"pinyin_color"));
            style.key = colorKey(props);
            // Some SSFs store the animated decoration in the menu button instead of the background.
            const std::wstring part = united ? L"" : L"cand_";
            const int count =
                std::clamp<int>(integer(get(props, part + L"custom_cnt")).value_or(0), 0, maxCandidateOverlays);
            for (int i = -1; i < count && style.overlays.size() < maxCandidateOverlays; ++i)
            {
                const auto key = part + (i < 0 ? L"menu" : std::format(L"custom{}", i));
                const auto align = numbers<10>(get(props, key + L"_align"));
                if (!align || get(props, key + L"_display") != L"1")
                {
                    continue;
                }
                const auto& [top, bottom, left, right, t, b, l, r, target, flags] = *align;
                const auto anchored = [](int start, int end)
                {
                    return (start == 1 && end == 0) || (start == 0 && end == 2);
                };
                if (!anchored(t, b) || !anchored(l, r))
                {
                    continue;
                }
                if (const auto* art = image(entries, get(props, key), parent))
                {
                    style.overlays.push_back({art, r * 3 + b, r ? right : left, b ? bottom : top, 0, 0});
                }
            }
            break;
        }
    }
    require(skin.windows[0].image || skin.windows[1].image);
    if (!skin.windows[0].image)
    {
        skin.windows[0] = skin.windows[1];
    }
    if (!skin.windows[1].image)
    {
        skin.windows[1] = skin.windows[0];
    }
    const auto& bar = sections[L"statusbar"];
    skin.windows[2].image = image(entries, get(bar, L"pic"), parent);
    skin.windows[2].key = colorKey(bar);
    const auto customCount = std::min<int>(integer(get(bar, L"custom_cnt")).value_or(0), maxCandidateOverlays);
    for (int i = 0; i < customCount; ++i)
    {
        const auto key = std::format(L"custom{}", i);
        const auto pos = numbers<2>(get(bar, key + L"_pos"));
        const auto* art = image(entries, get(bar, key), parent);
        if (art && pos && get(bar, key + L"_display") == L"1")
        {
            skin.windows[2].overlays.push_back({art, 0, (*pos)[0], (*pos)[1], 0, 0});
        }
    }
    const bool explicitDisplay = std::ranges::any_of(bar,
                                                     [](const auto& entry)
                                                     {
                                                         return entry.first.ends_with(L"_display");
                                                     });
    const std::array buttonKeys{L"cn_en", L"quan_ban", L"biaodian", L"skinmanager"};
    for (size_t i = 0; i < buttonKeys.size(); ++i)
    {
        const std::wstring key(buttonKeys[i]);
        constexpr std::array suffixes{L"", L"_hover", L"_down"};
        for (size_t frame = 0; frame < suffixes.size(); ++frame)
        {
            auto files = get(bar, key + suffixes[frame]);
            if (!frame && files.empty())
            {
                files = get(bar, key + L"_on");
            }
            // SSF lists Chinese, full-width and Chinese punctuation first.
            const auto separator = files.find(L',');
            skin.icons[i][i != 3].frames[frame] = image(entries, files.substr(0, separator), parent);
            if (i != 3 && separator != View::npos)
            {
                files.remove_prefix(separator + 1);
                skin.icons[i][0].frames[frame] = image(entries, files.substr(0, files.find(L',')), parent);
            }
        }
        if (explicitDisplay && get(bar, key + L"_display") != L"1")
        {
            continue;
        }
        if (const auto position = numbers<2>(get(bar, key + L"_pos")))
        {
            const auto [x, y] = *position;
            skin.buttons[i] = Insets{x, y, 20, 20};
        }
    }
    return skin;
}

Skin duckling(const Entries& entries)
{
    auto sections = iniSections(entries);
    const auto& info = sections[L"skininfo"];
    Skin skin{std::wstring(get(info, L"name")), std::wstring(get(info, L"author")), L"skn", {}};
    const auto& window = sections[L"candwindow"];
    const std::wstring text = rgbColor(get(window, L"clr_candstr"));
    const std::wstring selected = rgbColor(get(window, L"clr_candstr_sc"));
    const std::wstring code = rgbColor(get(window, L"clr_compstr"));
    const auto background = rgbColor(get(window, L"clr_bkground"));
    const auto alpha = std::clamp(integer(get(window, L"alpha_bkgroundclr")).value_or(255), 0, 255);
    for (size_t direction = 0; direction < 2; ++direction)
    {
        auto& style = skin.windows[direction];
        const auto& props = sections[direction == 0 ? L"candwindow_h1" : L"candwindow_vn"];
        style.image = image(entries, get(props, L"pvr_img_file"));
        if (!style.image)
        {
            continue;
        }
        style.slice = numbers<4>(get(props, L"pvr_bdr_size"));
        style.margin = numbers<4>(get(props, L"pvr_nonclient"));
        style.key = rgbColor(get(window, L"clr_image_trans"));
        if (!background.empty())
        {
            style.fill = (DWORD(alpha) << 24) | wcstoul(background.c_str(), nullptr, 16);
        }
        style.noFill = numbers<4>(get(props, L"pvr_nofill")).value_or(Insets{});
        const auto shadow = numbers<4>(get(props, L"pvr_shadow")).value_or(Insets{});
        for (size_t i = 0; i < shadow.size(); ++i)
        {
            style.noFill[i] += shadow[i];
        }
        style.text = text;
        style.selected = selected;
        style.code = code;
    }
    require(skin.windows[0].image || skin.windows[1].image);
    if (!skin.windows[0].image)
    {
        skin.windows[0] = skin.windows[1];
    }
    if (!skin.windows[1].image)
    {
        skin.windows[1] = skin.windows[0];
    }
    auto& status = skin.windows[2];
    const auto& bar = sections[L"statusbar"];
    status.image = image(entries, get(bar, L"img0"));
    constexpr std::array slots{L"pos_charset", L"pos_shape", L"pos_symbol", L"pos_icon"};
    for (size_t index = 0; index < slots.size(); ++index)
    {
        if (const auto rect = numbers<4>(get(bar, slots[index])))
        {
            skin.buttons[index] = Insets{(*rect)[0], (*rect)[1], (*rect)[2] - (*rect)[0], (*rect)[3] - (*rect)[1]};
        }
    }
    return skin;
}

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

Node xml(const Entries& entries, View name)
{
    const auto found = findFile(entries, name);
    Node root;
    if (found == entries.end())
    {
        return root;
    }
    const auto& bytes = found->second;
    require(!bytes.empty() && bytes.size() <= maxConfig);
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    ComPtr<IXmlReader> reader;
    require(stream && SUCCEEDED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr)) &&
            SUCCEEDED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) &&
            SUCCEEDED(reader->SetInput(stream.Get())));
    std::vector<Node*> parents{&root};
    size_t count = 0;
    XmlNodeType type{};
    HRESULT status;
    while ((status = reader->Read(&type)) == S_OK)
    {
        if (type == XmlNodeType_EndElement)
        {
            require(parents.size() > 1);
            parents.pop_back();
        }
        else if (type == XmlNodeType_Element)
        {
            require(++count < 4096 && parents.size() <= 32);
            const wchar_t* local = nullptr;
            require(SUCCEEDED(reader->GetLocalName(&local, nullptr)));
            auto& node = parents.back()->children.emplace_back();
            node.tag = local;
            const bool empty = reader->IsEmptyElement() != FALSE;
            HRESULT attribute = reader->MoveToFirstAttribute();
            for (; attribute == S_OK; attribute = reader->MoveToNextAttribute())
            {
                const wchar_t* key = nullptr;
                const wchar_t* value = nullptr;
                require(SUCCEEDED(reader->GetLocalName(&key, nullptr)));
                const std::wstring savedKey(key);
                require(SUCCEEDED(reader->GetValue(&value, nullptr)));
                node.attributes[savedKey] = value;
            }
            require(attribute == S_FALSE && SUCCEEDED(reader->MoveToElement()));
            if (!empty)
            {
                parents.push_back(&node);
            }
        }
    }
    require(status == S_FALSE && parents.size() == 1 && root.children.size() == 1);
    return std::move(root.children.front());
}

const Node* control(const Node& node, View kind)
{
    if (node.tag == L"CONTROL" && get(node.attributes, L"class") == kind)
    {
        return &node;
    }
    for (const auto& child : node.children)
    {
        if (const auto* result = control(child, kind))
        {
            return result;
        }
    }
    return nullptr;
}

Properties qqMember(const Node& node, View name)
{
    Properties props;
    for (const auto& group : node.child(L"CTRL_PROPE").children)
    {
        if (group.tag != L"MEMBER" || get(group.attributes, L"name") != name)
        {
            continue;
        }
        for (const auto& field : group.children)
        {
            if (field.tag == L"ATTRIBUTE")
            {
                props[std::wstring(get(field.attributes, L"name"))] = get(field.attributes, L"value");
            }
        }
    }
    return props;
}

Style::Font qqFont(const Properties& props, bool latin)
{
    return {std::wstring(trim(get(props, latin ? L"enfont_name" : L"chfont_name"))),
            std::wstring(get(props, latin ? L"enfont_size" : L"chfont_size")),
            std::wstring(get(props, latin ? L"enfont_bold" : L"chfont_bold"))};
}

Style qqStyle(const Entries& entries, const Node* node, const Node* composition = nullptr)
{
    if (!node)
    {
        return {};
    }
    const auto member = [node](View name)
    {
        return qqMember(*node, name);
    };
    const auto sides = [](const Properties& props) -> std::optional<Insets>
    {
        if (props.empty())
        {
            return {};
        }
        return Insets{integer(get(props, L"left")).value_or(0), integer(get(props, L"top")).value_or(0),
                      integer(get(props, L"right")).value_or(0), integer(get(props, L"bottom")).value_or(0)};
    };
    const auto candidate = member(L"CandFont");
    Style style;
    style.image = image(entries, get(member(L"PY_DIALOG_BKGROUND"), L"PYCS_NORMAL"));
    style.slice = sides(member(L"Stretch"));
    style.margin = sides(member(L"TextOutMargin"));
    style.font = qqFont(candidate, false);
    style.latin = qqFont(candidate, true);
    style.text = color(get(candidate, L"normal_color"), true);
    style.selected = color(get(candidate, L"hot_color"), true);
    if (composition)
    {
        const auto props = qqMember(*composition, L"CompFont");
        style.codeFont = qqFont(props, false);
        style.codeLatin = qqFont(props, true);
        style.code = color(get(props, L"english_color"), true);
    }
    for (const auto& child : node->child(L"CTRL_CHILD").children)
    {
        if (get(child.attributes, L"class") != L"ImageBox")
        {
            continue;
        }
        const auto assets = qqMember(child, L"PY_IMAGEBOX_BKGROUND");
        const auto* artwork = image(entries, get(assets, L"PYCS_NORMAL"));
        if (!artwork)
        {
            continue;
        }
        const auto location = qqMember(child, L"Location");
        const auto size = qqMember(child, L"Size");
        const int align = integer(get(location, L"Align")).value_or(0);
        const int x = integer(get(location, L"x")).value_or(0);
        const int y = integer(get(location, L"y")).value_or(0);
        const int width = integer(get(size, L"w")).value_or(0);
        const int height = integer(get(size, L"h")).value_or(0);
        if (align >= 0 && align <= 8 && std::abs(x) <= 2048 && std::abs(y) <= 2048 && width >= 0 && width <= 2048 &&
            height >= 0 && height <= 2048)
        {
            style.overlays.push_back({artwork, align, x, y, width, height});
            if (style.overlays.size() == maxCandidateOverlays)
            {
                break;
            }
        }
    }
    return style;
}

Skin qq(const Entries& entries)
{
    const auto metadata = xml(entries, L"skininfo-ver2.0.xml");
    const auto united = xml(entries, L"skinConfig-unite-ver2.0.xml");
    const auto divided = xml(entries, L"skinConfig-divide-ver2.0.xml");
    const auto* dialog = control(united, L"UniteDialog");
    auto horizontal = qqStyle(entries, dialog, dialog);
    const auto* composition = control(divided, L"CompDialog");
    auto vertical = qqStyle(entries, control(divided, L"CandDialog"), composition);
    // A zero top inset leaves the upper border to the adjoining composition bitmap.
    Style header;
    if (vertical.image && vertical.slice && (*vertical.slice)[1] == 0 && (*vertical.slice)[3] > 0)
    {
        header = qqStyle(entries, composition);
    }
    horizontal.compact = vertical.compact = true;
    if (!horizontal.image)
    {
        horizontal = vertical;
    }
    if (!vertical.image)
    {
        vertical = horizontal;
    }
    if (vertical.code.empty())
    {
        vertical.code = horizontal.code;
    }
    const auto bar = xml(entries, L"skinConfig-status-ver2.0.xml");
    const auto* status = control(bar, L"StatusDialog");
    Skin skin{std::wstring(get(metadata.child(L"FILE").attributes, L"name")),
              std::wstring(get(metadata.child(L"AUTHOR").attributes, L"author")),
              L"qpys",
              {std::move(horizontal), std::move(vertical), qqStyle(entries, status), std::move(header)}};
    if (status)
    {
        const auto dialogSize = qqMember(*status, L"Size");
        skin.statusSize = {integer(get(dialogSize, L"w")).value_or(0), integer(get(dialogSize, L"h")).value_or(0)};
        constexpr std::array primary{L"英文按钮", L"半角按钮", L"英文标点", L"皮肤按钮"};
        constexpr std::array alternate{L"中文按钮", L"全角按钮", L"中文标点"};
        for (const auto& button : status->child(L"CTRL_CHILD").children)
        {
            const auto name = qqMember(button, L"Name");
            const auto label = get(name, L"name");
            const auto first = std::ranges::find(primary, label);
            const auto second = std::ranges::find(alternate, label);
            if (first == primary.end() && second == alternate.end())
            {
                continue;
            }
            const bool other = second != alternate.end();
            const auto slot = other ? second - alternate.begin() : first - primary.begin();
            const auto assets = qqMember(button, L"PY_BTN_BKGROUND");
            auto& icon = skin.icons[slot][other];
            icon.frames = {image(entries, get(assets, L"PYCS_NORMAL")), image(entries, get(assets, L"PYCS_MOUSEOVER")),
                           image(entries, get(assets, L"PYCS_PRESSED"))};
            icon.strip = image(entries, get(assets, L"PYCS_UNDIFINE"));
            const auto position = qqMember(button, L"Location");
            const int align = integer(get(position, L"Align")).value_or(0);
            const auto x = integer(get(position, L"x"));
            const auto y = integer(get(position, L"y"));
            const auto size = qqMember(button, L"Size");
            if (x && y && align >= 0 && align <= 8 && (!skin.buttons[slot] || other))
            {
                const int w = integer(get(size, L"w")).value_or(20);
                const int h = integer(get(size, L"h")).value_or(20);
                const auto offset = [](int anchor, int remaining, int inset)
                {
                    return anchor == 2 ? remaining - inset : remaining * anchor / 2 + inset;
                };
                skin.buttons[slot] = Insets{offset(align / 3, skin.statusSize.cx - w, *x),
                                            offset(align % 3, skin.statusSize.cy - h, *y), w, h};
            }
        }
    }
    return skin;
}

Skin baidu(const Entries& entries)
{
    const auto metadata = xml(entries, L"Skin.xml");
    const auto candidates = xml(entries, L"Candidate.xml");
    const auto& candidate = candidates.child(L"CCandidateWin");
    require(!candidate.tag.empty());
    const auto status = xml(entries, L"Status.xml");
    const auto styleFor = [&](const Node& window, View type)
    {
        const auto& props = window.child(L"Properties");
        const auto& node = props.child(type).child(L"CBDImage");
        const auto& background = node.tag.empty() ? props.child(L"bkground").child(L"CBDImage") : node;
        Style style;
        style.image = image(entries, get(background.attributes, L"file"));
        style.slice = numbers<4>(get(background.attributes, L"stretchArea"));
        const auto drawStyle = get(background.attributes, L"drawStyle");
        // Status style 2 stretches the whole bitmap. Candidate style 2 tiles both axes.
        const bool statusBar = type == L"bkground";
        if (statusBar && drawStyle != L"1" && drawStyle != L"3" && drawStyle != L"4")
        {
            style.slice.reset();
        }
        style.tileX = drawStyle == L"3" || (!statusBar && drawStyle == L"2");
        style.tileY = drawStyle == L"4" || (!statusBar && drawStyle == L"2");
        return style;
    };
    Skin skin{std::wstring(get(metadata.child(L"name").attributes, L"value")),
              std::wstring(get(metadata.child(L"author").attributes, L"value")),
              L"bps",
              {}};
    for (size_t index = 0; index < 2; ++index)
    {
        const bool horizontal = index == 0;
        auto& style = skin.windows[index];
        style = styleFor(candidate, horizontal ? L"bkgroundH" : L"bkgroundV");
        const auto& props = candidate.attributes;
        const auto pad = numbers<4>(get(props, horizontal ? L"marginH" : L"marginV")).value_or(Insets{10, 6, 10, 8});
        const auto comp = numbers<4>(get(props, horizontal ? L"compMarginH" : L"compMarginV"));
        style.margin = pad;
        style.codeMargin = comp ? comp : numbers<4>(get(props, L"compMargin"));
        style.candidateSpace = numbers<2>(get(props, L"CandSpace"));
        if (style.codeMargin)
        {
            style.candidateGap = std::max(0, (*style.codeMargin)[3]) + std::max(0, pad[1]);
            for (const auto& child : candidate.child(L"Children").children)
            {
                if (get(child.attributes, L"name") == (horizontal ? L"H_BtnLine" : L"V_BtnLine") &&
                    get(child.attributes, L"unseen") != L"true")
                {
                    ++*style.candidateGap;
                    break;
                }
            }
        }
        const auto readFont = [](View value)
        {
            Style::Font font;
            const auto delimiter = value.find(L',');
            font.name = value.substr(0, delimiter);
            if (delimiter != value.npos)
            {
                const auto tail = value.substr(delimiter + 1);
                font.size = tail.substr(0, tail.find(L','));
            }
            return font;
        };
        style.font = readFont(get(props, L"fontCand"));
        style.codeFont = readFont(get(props, L"fontComp"));
        // The editor loads fontComp last and applies one pixel size to both faces.
        if (!style.codeFont.size.empty())
        {
            style.font.size = style.codeFont.size;
            style.codeFont.size.clear();
        }
        style.text = color(get(props, L"clrCand"));
        style.selected = color(get(props, L"clrHilightCand"));
        style.code = color(get(props, L"clrComp"));
    }
    const auto& statusWindow = status.child(L"CStatusWin");
    skin.windows[2] = styleFor(statusWindow, L"bkground");
    if (const auto size = numbers<2>(get(statusWindow.attributes, L"size")))
    {
        skin.statusSize = {(*size)[0], (*size)[1]};
    }
    else if (const auto rect = numbers<4>(get(statusWindow.attributes, L"rect")))
    {
        skin.statusSize = {(*rect)[2] - (*rect)[0], (*rect)[3] - (*rect)[1]};
    }
    skin.opacity = integer(get(statusWindow.attributes, L"alphaValue")).value_or(255);
    bool hiddenLogo = false;
    const std::array labels{L"BtnCn", L"BtnHalf", L"BtnSymbol", L"BtnSkinBox"};
    for (const auto& button : statusWindow.child(L"Children").children)
    {
        const auto name = get(button.attributes, L"name");
        const auto position = numbers<2>(get(button.attributes, L"position"));
        const auto size = numbers<2>(get(button.attributes, L"size"));
        const bool hidden = get(button.attributes, L"unseen") == L"true";
        if (name == L"BtnLogo" && position && size && (*position)[0] >= 0 && (*position)[1] >= 0)
        {
            skin.logo = Insets{(*position)[0], (*position)[1], (*size)[0], (*size)[1]};
            hiddenLogo = hidden;
            continue;
        }
        const auto slot = std::ranges::find(labels, name);
        if (slot == labels.end())
        {
            continue;
        }
        const auto index = slot - labels.begin();
        const auto& props = button.child(L"Properties");
        const auto asset = [&](View key)
        {
            return image(entries, get(props.child(key).child(L"CBDImage").attributes, L"file"));
        };
        skin.icons[index][index == 2].frames = {asset(L"normalImg"), asset(L"overImg"), asset(L"downImg")};
        if (index != 3)
        {
            skin.icons[index][index != 2].frames = {asset(L"normalImg2"), asset(L"overImg2"), asset(L"downImg2")};
        }
        if (position && size && !hidden)
        {
            skin.buttons[index] = Insets{(*position)[0], (*position)[1], (*size)[0], (*size)[1]};
        }
    }
    // Hidden editor placeholders are usable only when they line up immediately left of the language button.
    if (hiddenLogo)
    {
        const auto [x, y, w, h] = skin.logo;
        const auto& language = skin.buttons[0];
        if (!language || std::abs(x + w - (*language)[0]) > 2 || std::abs(y - (*language)[1]) > 2 ||
            std::abs(h - (*language)[3]) > 2)
        {
            skin.logo = {};
        }
    }
    return skin;
}

ComPtr<IWICFormatConverter> decodeImage(const Bytes& bytes, IWICImagingFactory* factory, GUID& format, UINT& width,
                                        UINT& height)
{
    require(!bytes.empty() && bytes.size() <= maxImage);
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(bytes.data(), static_cast<UINT>(bytes.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    require(stream && SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                                                 &decoder)));
    require(SUCCEEDED(decoder->GetContainerFormat(&format)) &&
            (format == GUID_ContainerFormatBmp || format == GUID_ContainerFormatPng ||
             format == GUID_ContainerFormatGif || format == GUID_ContainerFormatJpeg));
    ComPtr<IWICBitmapFrameDecode> frame;
    require(SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&width, &height)) && width && height &&
            width <= 2048 && height <= 2048);
    ComPtr<IWICFormatConverter> converter;
    require(SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr,
                                            0, WICBitmapPaletteTypeCustom)));
    return converter;
}

void encodePng(IWICImagingFactory* factory, const std::filesystem::path& target, UINT width, UINT height, Bytes& pixels)
{
    ComPtr<IWICStream> output;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> outputFrame;
    require(SUCCEEDED(factory->CreateStream(&output)) &&
            SUCCEEDED(output->InitializeFromFilename(target.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&outputFrame, nullptr)) && SUCCEEDED(outputFrame->Initialize(nullptr)) &&
            SUCCEEDED(outputFrame->SetSize(width, height)));
    auto pixelFormat = GUID_WICPixelFormat32bppBGRA;
    require(SUCCEEDED(outputFrame->SetPixelFormat(&pixelFormat)) && pixelFormat == GUID_WICPixelFormat32bppBGRA &&
            SUCCEEDED(outputFrame->WritePixels(height, width * 4, static_cast<UINT>(pixels.size()), pixels.data())) &&
            SUCCEEDED(outputFrame->Commit()) && SUCCEEDED(encoder->Commit()));
}

SIZE writePng(const Bytes& bytes, View colorKey, IWICImagingFactory* factory, const std::filesystem::path& target,
              int stripFrame = -1)
{
    GUID format{};
    UINT width{}, height{};
    const auto converter = decodeImage(bytes, factory, format, width, height);
    if (stripFrame >= 0)
    {
        require(width % 4 == 0);
        width /= 4;
    }
    const WICRect region{std::max(0, stripFrame) * static_cast<INT>(width), 0, static_cast<INT>(width),
                         static_cast<INT>(height)};
    const UINT stride = width * 4;
    const UINT pixelBytes = stride * height;
    Bytes pixels(pixelBytes);
    require(SUCCEEDED(converter->CopyPixels(&region, stride, pixelBytes, pixels.data())));
    if (format == GUID_ContainerFormatBmp && !colorKey.empty())
    {
        const auto rgb = static_cast<unsigned>(wcstoul(std::wstring(colorKey).c_str(), nullptr, 16));
        for (size_t i = 0; i < pixels.size(); i += 4)
        {
            const unsigned value = pixels[i] | (unsigned(pixels[i + 1]) << 8) | (unsigned(pixels[i + 2]) << 16);
            if (value == rgb)
            {
                pixels[i + 3] = 0;
            }
        }
    }
    encodePng(factory, target, width, height, pixels);
    return {static_cast<LONG>(width), static_cast<LONG>(height)};
}

SIZE writeDucklingPng(const Style& style, IWICImagingFactory* factory, const std::filesystem::path& target)
{
    // WIC discards the alpha byte that Duckling stores in 32-bit BI_RGB bitmaps.
    const auto& bytes = *style.image;
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    constexpr size_t header = sizeof(file) + sizeof(info);
    if (bytes.size() < header || bytes[0] != 'B' || bytes[1] != 'M')
    {
        return writePng(bytes, style.key, factory, target);
    }
    std::memcpy(&file, bytes.data(), sizeof(file));
    std::memcpy(&info, bytes.data() + sizeof(file), sizeof(info));
    if (info.biSize != sizeof(info) || info.biBitCount != 32 || info.biCompression != BI_RGB)
    {
        return writePng(bytes, style.key, factory, target);
    }
    require(bytes.size() <= maxImage && info.biPlanes == 1 && info.biWidth > 0 && info.biWidth <= 2048 &&
            info.biHeight != 0 && info.biHeight >= -2048 && info.biHeight <= 2048);
    const int width = info.biWidth, height = std::abs(info.biHeight);
    const size_t size = size_t(width) * height * 4;
    require(file.bfOffBits >= header && file.bfOffBits <= bytes.size() && size <= bytes.size() - file.bfOffBits);
    const auto pixel = [&](int x, int y)
    {
        DWORD value;
        const int row = info.biHeight > 0 ? height - 1 - y : y;
        std::memcpy(&value, bytes.data() + file.bfOffBits + (size_t(row) * width + x) * 4, sizeof(value));
        return value;
    };
    const DWORD key = style.key.empty() ? CLR_INVALID : wcstoul(style.key.c_str(), nullptr, 16);
    const auto [left, top, right, bottom] = style.slice.value_or(Insets{});
    require(left >= 0 && top >= 0 && right >= 0 && bottom >= 0 && left + right < width && top + bottom < height);
    const auto [dx, dy, dr, db] = style.noFill;
    Bytes pixels(size);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            DWORD value = pixel(x, y);
            const bool inside = x >= dx && x < width - dr && y >= dy && y < height - db;
            // Extend the center gradient through keyed holes in the B series border.
            if (inside && !style.fill && (value & 0xffffff) == key)
            {
                value = pixel(std::clamp(x, left, width - right - 1), std::clamp(y, top, height - bottom - 1));
            }
            if ((value & 0xffffff) == key || !(value >> 24))
            {
                value = inside ? style.fill.value_or(0) : 0;
            }
            std::memcpy(pixels.data() + (size_t(y) * width + x) * 4, &value, sizeof(value));
        }
    }
    encodePng(factory, target, width, height, pixels);
    return {width, height};
}

// WIC reads the default PNG only. Composite APNG source rectangles into one sheet.
std::wstring writeAnimation(const Bytes& bytes, SIZE size, IWICImagingFactory* factory,
                            const std::filesystem::path& target, size_t& budget)
{
    if (bytes.size() < 53 || std::memcmp(bytes.data(), "\x89PNG\r\n\x1a\n", 8) != 0)
    {
        return {};
    }
    const auto depth = bytes[24];
    const bool indexed = bytes[25] == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8);
    if (!indexed && (bytes[25] != 6 || depth != 8))
    {
        return {};
    }
    const auto read = [](const BYTE* p)
    {
        uint32_t value;
        std::memcpy(&value, p, sizeof(value));
        return std::byteswap(value);
    };
    const UINT w = size.cx, h = size.cy;
    require(w && h && w <= animationSheetLimit && h <= animationSheetLimit);
    const size_t canvasStride = size_t(w) * 4;
    UINT count{}, columns{}, width{}, height{}, delay{}, sequence{}, index{};
    Bytes sheet, frame, canvas;
    std::span<const BYTE> palette, transparency;
    UINT x{}, y{}, frameWidth{}, frameHeight{}, dispose{};
    std::span<const BYTE> chunks(bytes);
    chunks = chunks.subspan(33);
    while (chunks.size() >= 12)
    {
        const UINT length = read(chunks.data());
        require(length <= chunks.size() - 12);
        const std::string_view type(reinterpret_cast<const char*>(chunks.data() + 4), 4);
        const auto* data = chunks.data() + 8;
        if (type == "IDAT" && !count)
        {
            return {};
        }
        require(mz_crc32(0, data - 4, length + 4) == read(data + length));
        if (indexed && type == "PLTE")
        {
            require(palette.empty() && frame.size() <= 33 && length && length % 3 == 0 && length / 3 <= (1u << depth));
            palette = chunks.first(length + 12);
        }
        else if (indexed && type == "tRNS")
        {
            require(!palette.empty() && transparency.empty() && frame.size() <= 33 &&
                    length <= (palette.size() - 12) / 3);
            transparency = chunks.first(length + 12);
        }
        else if (type == "acTL")
        {
            require(!count && length == 8 && !read(data + 4));
            count = read(data);
            require(count >= 2 && count <= maxAnimationFrames);
            columns = std::min(count, animationSheetLimit / w);
            width = columns * w;
            height = ((count + columns - 1) / columns) * h;
            const auto sheetBytes = size_t(width) * height * 4;
            require(height <= animationSheetLimit && sheetBytes <= budget);
            sheet.resize(sheetBytes);
            canvas.resize(canvasStride * h);
        }
        else if (type == "fcTL" || type == "IEND")
        {
            require(columns != 0 && index < count);
            if (!frame.empty())
            {
                constexpr BYTE end[]{0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60, 0x82};
                frame.append_range(end);
                GUID format{};
                UINT fw{}, fh{};
                const auto decoder = decodeImage(frame, factory, format, fw, fh);
                const UINT offset = ((index / columns) * h * width + (index % columns) * w) * 4;
                for (size_t row = 0; row < h; ++row)
                {
                    std::memcpy(sheet.data() + offset + row * width * 4, canvas.data() + row * canvasStride,
                                canvasStride);
                }
                const UINT start = offset + (y * width + x) * 4;
                require(fw == frameWidth && fh == frameHeight &&
                        SUCCEEDED(decoder->CopyPixels(nullptr, width * 4, static_cast<UINT>(sheet.size()) - start,
                                                      sheet.data() + start)));
                // PREVIOUS leaves the canvas untouched. NONE keeps the patch and BACKGROUND clears it.
                const size_t patchStride = size_t(fw) * 4;
                for (size_t row = 0; dispose != 2 && row < fh; ++row)
                {
                    auto* patch = canvas.data() + (y + row) * canvasStride + size_t(x) * 4;
                    if (dispose == 0)
                    {
                        std::memcpy(patch, sheet.data() + start + row * width * 4, patchStride);
                    }
                    else
                    {
                        std::memset(patch, 0, patchStride);
                    }
                }
                ++index;
            }
            if (type == "IEND")
            {
                require(length == 0 && count && index == count);
                encodePng(factory, target, width, height, sheet);
                budget -= sheet.size();
                return std::format(L"{},{}", count, delay);
            }
            require(index < count && length == 26 && read(data) == sequence++ && data[24] <= 2 && !data[25]);
            frameWidth = read(data + 4);
            frameHeight = read(data + 8);
            x = read(data + 12);
            y = read(data + 16);
            dispose = data[24];
            require(frameWidth && frameWidth <= w && frameHeight && frameHeight <= h && x <= w - frameWidth &&
                    y <= h - frameHeight && (index || (frameWidth == w && frameHeight == h)));
            const auto timing = read(data + 20);
            const UINT divisor = timing & 0xffff;
            const UINT ms = std::clamp((timing >> 16) * 1000 / (divisor ? divisor : 100), 20u, 60000u);
            require(!delay || ms == delay);
            delay = ms;
            frame.assign(bytes.begin(), bytes.begin() + 33);
            // Each fdAT stream is a PNG of the patch size, not the canvas size.
            std::memcpy(frame.data() + 16, data + 4, 8);
            const auto crc = std::byteswap(static_cast<UINT>(mz_crc32(0, frame.data() + 12, 17)));
            std::memcpy(frame.data() + 29, &crc, 4);
        }
        else if (type == "IDAT" || type == "fdAT")
        {
            require(!frame.empty() && (index ? type == "fdAT" : type == "IDAT"));
            // Indexed APNG frames share the palette and optional alpha table before the first IDAT.
            if (indexed && frame.size() == 33)
            {
                require(!palette.empty());
                frame.append_range(palette);
                frame.append_range(transparency);
            }
            if (!index)
            {
                frame.append_range(chunks.first(length + 12));
            }
            else
            {
                require(length >= 4 && read(data) == sequence++);
                const auto start = frame.size();
                frame.resize(start + length + 8);
                auto* chunk = frame.data() + start;
                const auto n = std::byteswap(length - 4);
                std::memcpy(chunk, &n, 4);
                std::copy_n("IDAT", 4, chunk + 4);
                std::memcpy(chunk + 8, data + 4, length - 4);
                const auto crc = std::byteswap(static_cast<UINT>(mz_crc32(0, chunk + 4, length)));
                std::memcpy(chunk + length + 4, &crc, 4);
            }
        }
        chunks = chunks.subspan(length + 12);
    }
    return {};
}

std::wstring manifest(const Skin& skin, View file)
{
    std::wstring text = std::format(L"\ufeff[skin]\r\nversion={}\r\n", skinCacheVersion);
    const auto add = [&text](View key, View value)
    {
        if (!value.empty() && value.find_first_of(L"\r\n") == value.npos && value.find(L'\0') == value.npos)
        {
            text.append(key).append(L"=").append(value).append(L"\r\n");
        }
    };
    add(L"name", skin.name);
    add(L"file", file);
    add(L"author", skin.author);
    add(L"source", skin.source);
    for (size_t i = 0; i < names.size(); ++i)
    {
        const auto& style = skin.windows[i];
        if (i == 3 && !style.image)
        {
            continue;
        }
        text.append(L"\r\n[").append(names[i]).append(L"]\r\n");
        const auto addInsets = [&add](View key, const std::optional<Insets>& insets)
        {
            if (insets)
            {
                auto [left, top, right, bottom] = *insets;
                add(key, std::format(L"{},{},{},{}", std::max(0, left), std::max(0, top), std::max(0, right),
                                     std::max(0, bottom)));
            }
        };
        addInsets(L"slice", style.slice);
        add(L"animation", style.animation);
        if (style.compact)
        {
            add(L"compact", L"1");
        }
        for (size_t index = 0; index < style.overlays.size(); ++index)
        {
            const auto& art = style.overlays[index];
            add(std::format(L"overlay{}", index),
                std::format(L"{},{},{},{},{}", art.align, art.x, art.y, art.width, art.height));
            add(std::format(L"animation{}", index), art.animation);
        }
        if (style.tileX)
        {
            add(L"tile_x", L"1");
        }
        if (style.tileY)
        {
            add(L"tile_y", L"1");
        }
        addInsets(L"margin", style.margin);
        addInsets(L"code_margin", style.codeMargin);
        if (style.candidateGap)
        {
            add(L"candidate_gap", std::to_wstring(*style.candidateGap));
        }
        if (style.candidateSpace)
        {
            const auto [x, y] = *style.candidateSpace;
            add(L"candidate_space", std::format(L"{},{}", x, y));
        }
        const auto addFont = [&](const std::wstring& prefix, const Style::Font& font)
        {
            add(prefix + L"font", font.name);
            add(prefix + L"size", font.size);
            add(prefix + L"bold", font.bold);
        };
        addFont(L"", style.font);
        addFont(L"latin_", style.latin);
        addFont(L"code_", style.codeFont);
        addFont(L"code_latin_", style.codeLatin);
        add(L"text", style.text);
        add(L"selected", style.selected);
        add(L"code", style.code);
        if (i == 2)
        {
            if (skin.statusSize.cx > 0 && skin.statusSize.cx <= 2048 && skin.statusSize.cy > 0 &&
                skin.statusSize.cy <= 2048)
            {
                add(L"width", std::to_wstring(skin.statusSize.cx));
                add(L"height", std::to_wstring(skin.statusSize.cy));
            }
            if (skin.opacity > 0 && skin.opacity < 255)
            {
                add(L"opacity", std::to_wstring(skin.opacity));
            }
            if (skin.source == L"bps")
            {
                // An empty rectangle distinguishes no usable slot from an older cache without this key.
                addInsets(L"logo", skin.logo);
            }
            for (size_t button = 0; button < statusButtonPositions.size(); ++button)
            {
                addInsets(statusButtonPositions[button], skin.buttons[button]);
            }
        }
    }
    return text;
}

void outputFile(const std::filesystem::path& file, const char* data, size_t size)
{
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    output.write(data, static_cast<std::streamsize>(size));
    output.close();
    require(static_cast<bool>(output));
}

void convert(const std::filesystem::path& source, const std::filesystem::path& folder)
{
    const auto entries = readArchive(source);
    const auto extension = lower(source.extension().native());
    auto skin = extension == L".ssf"    ? sogou(entries)
                : extension == L".qpys" ? qq(entries)
                : extension == L".skn"  ? duckling(entries)
                                        : baidu(entries);
    require(std::ranges::any_of(skin.windows,
                                [](const Style& style)
                                {
                                    return style.image != nullptr;
                                }));
    if (skin.name.empty())
    {
        skin.name = source.stem().native();
    }
    ComPtr<IWICImagingFactory> factory;
    require(
        SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    for (size_t i = 0; i < names.size(); ++i)
    {
        auto& style = skin.windows[i];
        size_t budget = maxImage;
        const auto saveAnimation = [&](const Bytes& image, SIZE size, View key)
        {
            const auto target = folder / std::format(L"{}-{}.png", names[i], key);
            try
            {
                return writeAnimation(image, size, factory.Get(), target, budget);
            }
            catch (const std::runtime_error&)
            {
                DeleteFileW(target.c_str());
                return std::wstring{};
            }
        };
        if (style.image)
        {
            const auto target = folder / (std::wstring(names[i]) + L".png");
            const auto size = skin.source == L"skn" ? writeDucklingPng(style, factory.Get(), target)
                                                    : writePng(*style.image, style.key, factory.Get(), target);
            if (skin.source == L"skn" && i == 2)
            {
                skin.statusSize = size;
            }
            if (skin.source == L"bps" || skin.source == L"ssf")
            {
                style.animation = saveAnimation(*style.image, size, L"animation");
            }
        }
        for (size_t index = 0; index < style.overlays.size(); ++index)
        {
            const auto target = folder / std::format(L"{}-overlay{}.png", names[i], index);
            auto& overlay = style.overlays[index];
            SIZE size{};
            try
            {
                size = writePng(*overlay.image, style.key, factory.Get(), target);
            }
            catch (const std::runtime_error&)
            {
                DeleteFileW(target.c_str());
                continue;
            }
            overlay.animation = saveAnimation(*overlay.image, size, std::format(L"animation{}", index));
        }
    }
    for (size_t i = 0; i < skin.icons.size(); ++i)
    {
        SIZE size{};
        for (size_t state = 0; state < skin.icons[i].size(); ++state)
        {
            const auto& icon = skin.icons[i][state];
            for (size_t frame = 0; frame < icon.frames.size(); ++frame)
            {
                const auto* bytes = icon.frames[frame] ? icon.frames[frame] : icon.strip;
                if (!bytes || (frame && bytes == icon.frames[0]))
                {
                    continue;
                }
                const auto target = folder / (std::wstring(statusFramePrefixes[frame]) + statusButtonImages[i][state]);
                try
                {
                    const auto dimensions = writePng(*bytes, skin.windows[2].key, factory.Get(), target,
                                                     icon.frames[frame] ? -1 : static_cast<int>(frame));
                    if (!frame)
                    {
                        size.cx = std::max(size.cx, dimensions.cx);
                        size.cy = std::max(size.cy, dimensions.cy);
                    }
                }
                catch (const std::runtime_error&)
                {
                    DeleteFileW(target.c_str());
                }
            }
        }
        auto& button = skin.buttons[i];
        if (extension == L".ssf" && button && size.cx && size.cy)
        {
            (*button)[2] = size.cx;
            (*button)[3] = size.cy;
        }
    }
    const auto text = manifest(skin, source.filename().native());
    outputFile(folder / L"skin.ini", reinterpret_cast<const char*>(text.data()), text.size() * sizeof(wchar_t));
}

} // namespace

std::filesystem::path activeFolder(const std::filesystem::path& root)
{
    if (root.empty())
    {
        return {};
    }
    std::array<char, 33> raw{};
    std::ifstream active(root / L"active.txt", std::ios::binary);
    active.read(raw.data(), raw.size());
    const std::string_view id(raw.data(), static_cast<size_t>(active.gcount()));
    if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != id.npos)
    {
        return {};
    }
    const auto folder = root / id;
    wchar_t version[16]{};
    GetPrivateProfileStringW(L"skin", L"version", L"", version, ARRAYSIZE(version), (folder / L"skin.ini").c_str());
    return View(version) == skinCacheVersion ? folder : std::filesystem::path{};
}

bool importFile(const std::filesystem::path& source, const std::filesystem::path& root)
{
    try
    {
        const auto extension = lower(source.extension().native());
        require(!root.empty() &&
                (extension == L".ssf" || extension == L".qpys" || extension == L".bps" || extension == L".skn"));
        GUID guid{};
        wchar_t formatted[39]{};
        require(SUCCEEDED(CoCreateGuid(&guid)) && StringFromGUID2(guid, formatted, ARRAYSIZE(formatted)) == 39);
        std::wstring id = lower(std::wstring(formatted + 1, 36));
        std::erase(id, L'-');
        std::filesystem::create_directories(root);
        const auto folder = root / id;
        const auto pointer = root / (id + L".tmp");
        const auto active = root / L"active.txt";
        require(CreateDirectoryW(folder.c_str(), nullptr) != FALSE);
        struct PendingSkin
        {
            const std::filesystem::path& folder;
            const std::filesystem::path& pointer;
            bool active{};
            ~PendingSkin()
            {
                if (active)
                {
                    return;
                }
                DeleteFileW(pointer.c_str());
                try
                {
                    for (const auto& asset : std::filesystem::directory_iterator(folder))
                    {
                        DeleteFileW(asset.path().c_str());
                    }
                    RemoveDirectoryW(folder.c_str());
                }
                catch (...)
                {
                }
            }
        } pending{folder, pointer};
        convert(source, folder);
        std::string bytes(id.size(), '\0');
        std::ranges::transform(id, bytes.begin(),
                               [](wchar_t digit)
                               {
                                   return static_cast<char>(digit);
                               });
        outputFile(pointer, bytes.data(), bytes.size());
        require(MoveFileExW(pointer.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
                FALSE);
        pending.active = true;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

} // namespace ime::skin
