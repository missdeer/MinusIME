#include "skin_format.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string_view>

#include "miniz.h"

namespace ime::skin
{
namespace
{

constexpr size_t maxBytes = 32 * 1024 * 1024;
constexpr size_t maxEntries = 1024;

void require(bool valid)
{
    if (!valid)
    {
        throw std::runtime_error("invalid skin archive");
    }
}

ByteView slice(ByteView data, size_t offset, size_t count)
{
    require(offset <= data.size() && count <= data.size() - offset);
    return data.subspan(offset, count);
}

uint32_t little32(ByteView bytes, size_t offset)
{
    const auto value = slice(bytes, offset, 4);
    return uint32_t(value[0]) | uint32_t(value[1]) << 8 | uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
}

uint16_t little16(ByteView bytes, size_t offset)
{
    const auto value = slice(bytes, offset, 2);
    return uint16_t(value[0]) | uint16_t(value[1]) << 8;
}

bool magic(ByteView bytes, std::string_view signature)
{
    return bytes.size() >= signature.size() && std::memcmp(bytes.data(), signature.data(), signature.size()) == 0;
}

std::wstring utf16(ByteView bytes, bool bigEndian = false)
{
    std::wstring text(bytes.size() / 2, L'\0');
    for (size_t i = 0; i < text.size(); ++i)
    {
        const auto low = bytes[2 * i + bigEndian];
        const auto high = bytes[2 * i + !bigEndian];
        text[i] = static_cast<wchar_t>(low | (high << 8));
    }
    return text;
}

} // namespace
void add(Entries& entries, std::wstring name, Bytes bytes)
{
    require(entries.size() < maxEntries && !name.empty() && name.find_first_of(L":\r\n") == name.npos &&
            name.find(L'\0') == name.npos);
    std::ranges::replace(name, L'\\', L'/');
    require(name.front() != L'/');
    for (size_t start = 0; start < name.size();)
    {
        const auto end = name.find(L'/', start);
        const auto part = std::wstring_view(name).substr(start, end - start);
        require(!part.empty() && part != L"." && part != L"..");
        if (end == name.npos)
        {
            break;
        }
        start = end + 1;
    }
    require(entries.emplace(lower(std::move(name)), std::move(bytes)).second);
}

namespace
{
Bytes inflate(ByteView compressed, size_t size)
{
    require(size && size <= maxBytes);
    Bytes plain(size);
    mz_ulong actual = static_cast<mz_ulong>(size);
    require(mz_uncompress(plain.data(), &actual, compressed.data(), static_cast<mz_ulong>(compressed.size())) ==
                MZ_OK &&
            actual == size);
    return plain;
}

Entries unzip(ByteView data)
{
    struct Archive
    {
        mz_zip_archive zip{};
        ~Archive()
        {
            if (zip.m_pState)
            {
                mz_zip_reader_end(&zip);
            }
        }
    } archive;
    auto& zip = archive.zip;
    require(mz_zip_reader_init_mem(&zip, data.data(), data.size(), 0) != 0);
    const auto count = mz_zip_reader_get_num_files(&zip);
    require(count <= maxEntries);
    Entries entries;
    size_t total = 0;
    for (mz_uint index = 0; index < count; ++index)
    {
        mz_zip_archive_file_stat info{};
        require(mz_zip_reader_file_stat(&zip, index, &info) != 0);
        if (info.m_is_directory)
        {
            continue;
        }
        require(info.m_uncomp_size <= maxBytes - total && !info.m_is_encrypted);
        total += static_cast<size_t>(info.m_uncomp_size);
        const auto length = mz_zip_reader_get_filename(&zip, index, nullptr, 0);
        require(length > 1 && length <= 1024);
        Bytes filename(length);
        require(mz_zip_reader_get_filename(&zip, index, reinterpret_cast<char*>(filename.data()), length) == length);
        filename.pop_back();
        auto name = decode(filename, 65001);
        if (name.empty())
        {
            name = decode(filename, 437);
        }
        Bytes content(static_cast<size_t>(info.m_uncomp_size));
        uint8_t empty{};
        require(mz_zip_reader_extract_to_mem(&zip, index, content.empty() ? &empty : content.data(), content.size(),
                                             0) != 0);
        add(entries, std::move(name), std::move(content));
    }
    return entries;
}

Entries encryptedSsf(ByteView data)
{
    require(data.size() >= 24 && little32(data, 4) == 3 && (data.size() - 8) % 16 == 0);
    Bytes key{0x52, 0x36, 0x46, 0x1a, 0xd3, 0x85, 0x03, 0x66, 0x90, 0x45, 0x16, 0x28, 0x79, 0x03, 0x36, 0x23,
              0xdd, 0xbe, 0x6f, 0x03, 0xff, 0x04, 0xe3, 0xca, 0xd5, 0x7f, 0xfc, 0xa3, 0x50, 0xe4, 0x9e, 0xd9};
    Bytes iv{0xe0, 0x7a, 0xad, 0x35, 0xe0, 0x90, 0xaa, 0x03, 0x8a, 0x51, 0xfd, 0x05, 0xdf, 0x8c, 0x5d, 0x0f};
    auto plain = decryptSsf(data, std::move(key), std::move(iv));
    require(plain.size() > 4);
    const auto blob = inflate(ByteView(plain).subspan(4), little32(plain, 0));
    require(little32(blob, 0) == blob.size());
    const auto offsets = little32(blob, 4);
    require(offsets % 4 == 0 && offsets / 4 <= maxEntries && 8 + offsets <= blob.size());
    size_t cursor = 8 + offsets;
    Entries entries;
    for (size_t index = 8; index < 8 + offsets; index += 4)
    {
        require(cursor == little32(blob, index));
        const auto nameLength = little32(blob, cursor);
        require(nameLength && nameLength % 2 == 0 && nameLength <= 2048);
        auto name = utf16(slice(blob, cursor + 4, nameLength));
        cursor += 4 + nameLength;
        const auto size = little32(blob, cursor);
        const auto content = slice(blob, cursor + 4, size);
        add(entries, std::move(name), Bytes(content.begin(), content.end()));
        cursor += 4 + size;
    }
    require(cursor == blob.size());
    return entries;
}

// Duckling Wubi stores one 16-byte XOR key in the engine (Duckling64.dll .rdata 0x1800a9880)
// and applies it to the head of every deflate stream, to whole entry names, and to nothing else.
constexpr std::array<uint8_t, 16> sknKey{0x0f, 0x5c, 0x2d, 0x9e, 0x94, 0x4e, 0x14, 0x7b,
                                         0x13, 0x4e, 0x28, 0x75, 0x87, 0x65, 0x63, 0x68};
constexpr size_t sknCiphered = 0x104;

Bytes sknStream(ByteView data, size_t offset, size_t count)
{
    const auto source = slice(data, offset, count);
    Bytes content(source.begin(), source.end());
    const size_t head = std::min(content.size(), sknCiphered);
    for (size_t index = 0; index < head; ++index)
    {
        content[index] = static_cast<uint8_t>(content[index] ^ sknKey[index % sknKey.size()]);
    }
    return content;
}

std::wstring sknName(ByteView bytes)
{
    std::wstring name(bytes.size(), L'\0');
    for (size_t index = 0; index < bytes.size(); ++index)
    {
        const auto value = static_cast<uint8_t>(bytes[index] ^ sknKey[index % sknKey.size()]);
        require(value >= 0x20 && value <= 0x7e);
        name[index] = static_cast<wchar_t>(value);
    }
    return name;
}

Bytes rawInflate(ByteView compressed, size_t size)
{
    require(size && size <= maxBytes);
    struct Stream
    {
        mz_stream zip{};
        ~Stream()
        {
            mz_inflateEnd(&zip);
        }
    } stream;
    require(mz_inflateInit2(&stream.zip, -15) == MZ_OK);
    stream.zip.next_in = compressed.data();
    stream.zip.avail_in = static_cast<mz_uint>(compressed.size());
    Bytes plain(size);
    stream.zip.next_out = plain.data();
    stream.zip.avail_out = static_cast<mz_uint>(size);
    require(mz_inflate(&stream.zip, MZ_FINISH) == MZ_STREAM_END && stream.zip.avail_out == 0 &&
            stream.zip.avail_in == 0);
    return plain;
}

Entries readSkn(ByteView data)
{
    // The container mirrors ZIP with "ZC" magics: ZC\x03\x04 local, ZC\x01\x02 central,
    // ZC\x05\x06 end of central directory. The engine accepts "PK" magics too; vendor skins use "ZC".
    constexpr uint32_t localHeader = 0x0403435a;
    constexpr uint32_t centralHeader = 0x0201435a;
    constexpr uint32_t endOfDirectory = 0x0605435a;
    size_t footer = data.size() >= 22 ? data.size() - 22 : 0;
    for (;; footer = footer ? footer - 1 : 0)
    {
        if (little32(data, footer) == endOfDirectory)
        {
            break;
        }
        require(footer);
    }
    const auto count = little16(data, footer + 10);
    const auto centralSize = little32(data, footer + 12);
    const auto centralOffset = little32(data, footer + 16);
    require(count <= maxEntries && centralOffset <= footer && centralSize == footer - centralOffset);
    const auto files = data.first(centralOffset);
    Entries entries;
    size_t total = 0;
    size_t cursor = centralOffset;
    for (size_t index = 0; index < count; ++index)
    {
        require(footer - cursor >= 46 && little32(data, cursor) == centralHeader);
        const auto method = little16(data, cursor + 10);
        const auto crc = little32(data, cursor + 16);
        const auto compressedSize = little32(data, cursor + 20);
        const auto plainSize = little32(data, cursor + 24);
        const auto nameLength = little16(data, cursor + 28);
        const auto local = little32(data, cursor + 42);
        require(nameLength <= 1024 && nameLength <= footer - cursor - 46);
        auto name = sknName(slice(data, cursor + 46, nameLength));
        require(little32(files, local) == localHeader);
        require(plainSize <= maxBytes - total);
        total += plainSize;
        require(method == 8 || (method == 0 && compressedSize == plainSize));
        auto content = sknStream(files, local + 4, compressedSize);
        if (method == 8)
        {
            content = rawInflate(content, plainSize);
        }
        require(mz_crc32(0, content.data(), content.size()) == crc);
        add(entries, std::move(name), std::move(content));
        cursor += 46 + nameLength;
    }
    require(cursor == footer);
    return entries;
}

Entries readQpys(ByteView data)
{
    require(magic(data, "SYPQ") && data.size() > 12);
    const auto compressed = data.subspan(12);
    require(mz_crc32(0, compressed.data(), compressed.size()) == little32(data, 4));
    const auto blob = inflate(compressed, little32(data, 8));
    constexpr size_t headerSize = 0x114;
    require(magic(blob, "FSPQ") && blob.size() >= headerSize + 512 && little32(blob, 4) == 1 &&
            little32(blob, 12) == blob.size() - headerSize);
    const auto cfb = ByteView(blob).subspan(headerSize);

    return readCompound(cfb);
}

} // namespace

std::wstring decodeText(ByteView bytes)
{
    if (magic(bytes, "\xff\xfe"))
    {
        return utf16(bytes.subspan(2));
    }
    if (magic(bytes, "\xfe\xff"))
    {
        return utf16(bytes.subspan(2), true);
    }
    if (magic(bytes, "\xef\xbb\xbf"))
    {
        bytes = bytes.subspan(3);
    }
    auto utf8 = decode(bytes, 65001);
    return utf8.empty() ? decode(bytes, 54936) : utf8;
}

Entries readArchive(const std::filesystem::path& source)
{
    std::ifstream input(source, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    require(size > 0 && size <= static_cast<std::streamoff>(maxBytes));
    Bytes bytes(static_cast<size_t>(size));
    input.seekg(0);
    require(static_cast<bool>(input.read(reinterpret_cast<char*>(bytes.data()), size)));
    const auto extension = lower(source.extension().wstring());
    if (extension == L".skn")
    {
        return readSkn(bytes);
    }
    if (extension == L".qpys")
    {
        return readQpys(bytes);
    }
    if (extension == L".ssf" && magic(bytes, "Skin"))
    {
        return encryptedSsf(bytes);
    }
    if (extension == L".ssf" || extension == L".bps")
    {
        return unzip(bytes);
    }
    throw std::runtime_error("unsupported skin archive");
}

} // namespace ime::skin
