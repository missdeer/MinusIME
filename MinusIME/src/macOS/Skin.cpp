#include "Bridge.h"
#include "skin_format.h"
#include "online_links.h"
#include <CommonCrypto/CommonCryptor.h>
#include <CoreFoundation/CoreFoundation.h>
#include <libxml/xmlreader.h>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace ime::skin
{
namespace
{
void check(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("Invalid skin");
    }
}
std::wstring wide(const char* s)
{
    return std::filesystem::path(s).wstring();
}
std::string narrow(View s)
{
    return std::filesystem::path(s).string();
}
} // namespace
std::wstring lower(std::wstring value)
{
    std::ranges::transform(value, value.begin(),
                           [](wchar_t c)
                           {
                               return std::towlower(c);
                           });
    return value;
}
std::wstring decode(ByteView bytes, unsigned encoding)
{
    CFStringEncoding codec = kCFStringEncodingGB_18030_2000;
    if (encoding == 1200)
    {
        codec = kCFStringEncodingUTF16LE;
    }
    if (encoding == 65001)
    {
        codec = kCFStringEncodingUTF8;
    }
    if (encoding == 437)
    {
        codec = kCFStringEncodingDOSLatinUS;
    }
    auto str = CFStringCreateWithBytes(nullptr, bytes.data(), bytes.size(), codec, false);
    if (!str)
    {
        return {};
    }
    std::wstring text(CFStringGetLength(str), 0);
    CFIndex used = 0;
    CFStringGetBytes(str, CFRangeMake(0, text.size()), kCFStringEncodingUTF32LE, 0, false,
                     reinterpret_cast<UInt8*>(text.data()), text.size() * 4, &used);
    CFRelease(str);
    text.resize(used / 4);
    return text;
}
Bytes decryptSsf(ByteView data, Bytes key, Bytes iv)
{
    Bytes plain(data.size());
    size_t written = 0;
    check(CCCrypt(kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding, key.data(), key.size(), iv.data(),
                  data.data() + 8, data.size() - 8, plain.data(), plain.size(), &written) == kCCSuccess);
    plain.resize(written);
    return plain;
}

// QQ stores its resources in root streams of a Compound File Binary container.
Entries readCompound(ByteView bytes)
{
    constexpr size_t limit = 32 * 1024 * 1024;
    constexpr uint32_t end = 0xfffffffe;
    auto read = [](ByteView data, size_t off, size_t width = 4)
    {
        check(off <= data.size() && width <= data.size() - off);
        uint32_t v{};
        std::memcpy(&v, data.data() + off, width);
        return v;
    };
    check(bytes.size() >= 512 && read(bytes, 0) == 0xe011cfd0 && read(bytes, 4) == 0xe11ab1a1 &&
          read(bytes, 28, 2) == 0xfffe);
    const auto shift = read(bytes, 30, 2);
    check((shift == 9 || shift == 12) && read(bytes, 32, 2) == 6 && read(bytes, 56) == 4096);
    const size_t size = 1u << shift;
    auto sector = [&](uint32_t id)
    {
        check(size_t(id) + 2 <= bytes.size() / size);
        return bytes.subspan((size_t(id) + 1) * size, size);
    };
    Bytes fat;
    const auto count = read(bytes, 44);
    check(count && count <= bytes.size() / size);
    auto block = bytes.first(512);
    uint32_t next = read(bytes, 68);
    for (uint32_t i = 0, pos = 76; i < count; ++i, pos += 4)
    {
        if (pos == block.size() - 4)
        {
            block = sector(next);
            next = read(block, size - 4);
            pos = 0;
        }
        auto page = sector(read(block, pos));
        fat.insert(fat.end(), page.begin(), page.end());
    }
    Bytes pool, miniFat;
    auto stream = [&](uint32_t id, size_t length, bool small)
    {
        Bytes out;
        const auto step = small ? 64 : size;
        const auto& table = small ? miniFat : fat;
        check(length <= limit);
        while (id != end)
        {
            check(out.size() < length && out.size() < bytes.size());
            if (small)
            {
                check(size_t(id) < pool.size() / 64);
            }
            auto part = small ? ByteView(pool).subspan(size_t(id) * 64, 64) : sector(id);
            out.insert(out.end(), part.begin(), part.end());
            id = read(table, size_t(id) * 4);
        }
        if (length != limit)
        {
            check(out.size() >= length && out.size() - length < step);
            out.resize(length);
        }
        return out;
    };
    const auto directory = stream(read(bytes, 48), limit, false);
    check(directory.size() >= 128 && directory[66] == 5 && directory.size() <= 1024 * 128);
    miniFat = stream(read(bytes, 60), size_t(read(bytes, 64)) * size, false);
    pool = stream(read(directory, 116), read(directory, 120), false);
    Entries entries;
    size_t total = 0;
    for (size_t i = 128; i < directory.size(); i += 128)
    {
        if (directory[i + 66] != 2)
        {
            continue;
        }
        const auto n = read(directory, i + 64, 2);
        const auto len = read(directory, i + 120);
        check(n >= 4 && n <= 64 && n % 2 == 0 && len <= limit - total);
        total += len;
        auto name = decode(ByteView(directory).subspan(i, n - 2), 1200);
        add(entries, std::move(name), stream(read(directory, i + 116), len, len < 4096));
    }
    return entries;
}
Node parseXml(const Bytes& bytes)
{
    const std::unique_ptr<xmlTextReader, decltype(&xmlFreeTextReader)> reader(
        xmlReaderForMemory(reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), nullptr,
                           nullptr, XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING),
        xmlFreeTextReader);
    auto* r = reader.get();
    check(r);
    Node root;
    std::vector<Node*> parents{&root};
    int result = 0, count = 0;
    auto text = [](const xmlChar* value)
    {
        check(value);
        return wide(reinterpret_cast<const char*>(value));
    };
    while ((result = xmlTextReaderRead(r)) == 1)
    {
        auto type = xmlTextReaderNodeType(r);
        check(type != XML_READER_TYPE_DOCUMENT_TYPE && type != XML_READER_TYPE_ENTITY_REFERENCE);
        if (type == XML_READER_TYPE_END_ELEMENT)
        {
            check(parents.size() > 1);
            parents.pop_back();
        }
        if (type != XML_READER_TYPE_ELEMENT)
        {
            continue;
        }
        check(++count < 4096 && parents.size() <= 32);
        auto& node = parents.back()->children.emplace_back();
        node.tag = text(xmlTextReaderConstLocalName(r));
        if (!xmlTextReaderIsEmptyElement(r))
        {
            parents.push_back(&node);
        }
        while (xmlTextReaderMoveToNextAttribute(r) == 1)
        {
            node.attributes[text(xmlTextReaderConstLocalName(r))] = text(xmlTextReaderConstValue(r));
        }
        xmlTextReaderMoveToElement(r);
    }
    check(result == 0 && parents.size() == 1 && root.children.size() == 1);
    return std::move(root.children.front());
}
} // namespace ime::skin
const char* minusFontSource(const char* family)
try
{
    const auto* link = ime::skin::fontSource(ime::skin::wide(family));
    if (!link)
    {
        return nullptr;
    }
    thread_local std::string url;
    url = ime::skin::narrow(link);
    return url.c_str();
}
catch (...)
{
    return nullptr;
}
bool minusSkin(const char* source, const char* folder)
try
{
    using namespace ime::skin;
    const std::filesystem::path file(source);
    const auto entries = readArchive(file);
    auto skin = parseSkin(entries, lower(file.extension().wstring()));
    if (skin.name.empty())
    {
        skin.name = file.stem().wstring();
    }
    size_t total = 0;
    auto write = [&](const std::string& name, const Bytes* data)
    {
        if (!data)
        {
            return;
        }
        check(data->size() <= maxImage && (total += data->size()) <= 64 * 1024 * 1024);
        std::ofstream output(std::filesystem::path(folder) / name, std::ios::binary | std::ios::noreplace);
        output.write(reinterpret_cast<const char*>(data->data()), data->size());
        output.close();
        check(output.good());
    };
    const auto writeArtwork = [&](const std::string& prefix, const ime::skin::Style& style)
    {
        const auto bitmap = skin.source == L"skn" && style.image ? ducklingBitmap(style) : std::nullopt;
        if (bitmap)
        {
            write(prefix + ".bgra", &bitmap->bgra);
            const auto dimensions = std::format("{},{}", bitmap->width, bitmap->height);
            Bytes size(dimensions.begin(), dimensions.end());
            write(prefix + ".size", &size);
            if (prefix == "status")
            {
                skin.statusSize = {bitmap->width, bitmap->height};
            }
        }
        else
        {
            write(prefix, style.image);
        }
    };
    for (size_t i = 0; i < skin.duckling.size(); ++i)
    {
        if (skin.duckling[i] && !skin.duckling[i]->empty())
        {
            ime::skin::Style asset;
            asset.image = skin.duckling[i];
            writeArtwork(narrow(ducklingAssets[i]), asset);
        }
    }
    for (size_t i = 0; i < skin.windows.size(); ++i)
    {
        const auto& style = skin.windows[i];
        const auto prefix = narrow(names[i]);
        writeArtwork(prefix, style);
        for (size_t j = 0; j < style.overlays.size(); ++j)
        {
            write(prefix + "-overlay" + std::to_string(j), style.overlays[j].image);
        }
    }
    for (size_t i = 0; i < skin.icons.size(); ++i)
    {
        for (size_t j = 0; j < 2; ++j)
        {
            const auto& icon = skin.icons[i][j];
            const auto prefix = std::format("icon-{}-{}-", i, j);
            for (size_t k = 0; k < icon.frames.size(); ++k)
            {
                write(prefix + std::to_string(k), icon.frames[k]);
            }
            write(prefix + "strip", icon.strip);
        }
    }
    auto meta = narrow(manifest(skin, file.filename().wstring()));
    for (size_t i = 0; i < skin.windows.size(); ++i)
    {
        const auto& style = skin.windows[i];
        meta += std::format("\n[{}]\nkey={}\n", narrow(names[i]), narrow(style.key));
        if (style.fill)
        {
            meta += std::format("fill={:08X}\n", *style.fill);
        }
    }
    Bytes text(meta.begin(), meta.end());
    write("skin.ini", &text);
    return true;
}
catch (...)
{
    return false;
}

const char* minusSkinPage(const char* url, const char* title)
try
{
    thread_local std::string result;
    auto item = ime::online::package(ime::skin::wide(url), false);
    if (!item)
    {
        return nullptr;
    }
    if (title)
    {
        item->title = ime::skin::wide(title);
    }
    result = ime::skin::narrow(title ? item->label() : ime::online::skinTitleScript(*item));
    return result.c_str();
}
catch (...)
{
    return nullptr;
}

const char* minusBaiduScript()
{
    static const auto script = ime::skin::narrow(ime::online::baiduClicks);
    return script.c_str();
}
const char* minusLink(const char* url, bool dict, int kind)
try
{
    using namespace ime;
    thread_local std::string result;
    auto link = skin::wide(url);
    if (kind == 0)
    {
        return online::site(link, dict) >= 0 ? url : nullptr;
    }
    if (kind == 2)
    {
        result = skin::narrow(online::qqRedirect(link));
    }
    else if (auto item = online::package(link, dict))
    {
        result = skin::narrow(item->name);
    }
    else
    {
        return nullptr;
    }
    return result.empty() ? nullptr : result.c_str();
}
catch (...)
{
    return nullptr;
}
