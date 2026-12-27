#include "cell_dictionary.h"
#include "engine.h"
#include "miniz.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <span>
#include <unordered_map>

namespace ime
{
namespace
{

using Entries = std::vector<std::pair<std::string, std::wstring>>;
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

constexpr uint32_t maxSourceSize = 64 * 1024 * 1024;
constexpr uint32_t maxSourceBytes = 128 * 1024 * 1024;
constexpr size_t maxEntries = 1'000'000;
constexpr std::array sourceMagic{'M', 'I', 'M', 'E', 'C', 'E', 'L', '1'};
constexpr std::array selectedSourceMagic{'M', 'I', 'M', 'E', 'C', 'E', 'L', '2'};

struct InvalidData
{
};

class Reader
{
  public:
    explicit Reader(std::span<const char> bytes) : bytes_(bytes)
    {
    }

    std::span<const char> take(size_t size)
    {
        if (size > bytes_.size())
        {
            throw InvalidData{};
        }
        const auto head = bytes_.first(size);
        bytes_ = bytes_.subspan(size);
        return head;
    }

    template <class T> T number()
    {
        T value;
        std::memcpy(&value, take(sizeof(value)).data(), sizeof(value));
        return value;
    }

    std::wstring text(size_t size)
    {
        if (size == 0 || size % sizeof(wchar_t))
        {
            throw InvalidData{};
        }
        const auto bytes = take(size);
        std::wstring word(size / sizeof(wchar_t), L'\0');
        std::memcpy(word.data(), bytes.data(), bytes.size());
        return word;
    }

    bool empty() const
    {
        return bytes_.empty();
    }

  private:
    std::span<const char> bytes_;
};

template <class T> T field(std::span<const char> data, size_t offset)
{
    return Reader(data.subspan(offset)).number<T>();
}

bool tryAddEntry(Entries& entries, const std::string& pinyin, std::wstring word)
{
    if (entries.size() >= maxEntries)
    {
        throw InvalidData{};
    }
    const auto spaces = std::ranges::count(pinyin, ' ');
    if (pinyin.empty() || pinyin.size() - spaces > 64 || word.size() > 64 ||
        std::ranges::any_of(word,
                            [](wchar_t ch)
                            {
                                return ch < L' ';
                            }) ||
        !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, word.data(), static_cast<int>(word.size()), nullptr, 0,
                             nullptr, nullptr))
    {
        return false;
    }
    entries.emplace_back(pinyin, std::move(word));
    return true;
}

void addEntry(Entries& entries, const std::string& pinyin, std::wstring word)
{
    if (!tryAddEntry(entries, pinyin, std::move(word)))
    {
        throw InvalidData{};
    }
}

void parseDcs(std::span<const char> data, Entries& entries)
{
    constexpr size_t headerSize = 0x1540;
    if (data.size() < headerSize || field<uint32_t>(data, 0) != headerSize)
    {
        throw InvalidData{};
    }

    const auto magic = field<uint32_t>(data, 4);
    if (magic != 0x01534344 && magic != 0x01534345 && magic != 0x01536dd2)
    {
        throw InvalidData{};
    }
    const auto groupCount = field<uint32_t>(data, 0x120);
    auto wordsLeft = field<uint32_t>(data, 0x124);
    Reader reader(data.subspan(headerSize));
    const auto syllableCount = reader.number<uint32_t>();
    if (!syllableCount || syllableCount > 65536 || !groupCount || groupCount > wordsLeft ||
        wordsLeft > maxEntries - entries.size() || wordsLeft > data.size() / 6)
    {
        throw InvalidData{};
    }
    std::unordered_map<uint16_t, std::string> syllables;
    for (uint32_t i = 0; i < syllableCount; ++i)
    {
        const auto id = reader.number<uint16_t>();
        const auto text = reader.text(reader.number<uint16_t>());
        if (text.size() > 64)
        {
            throw InvalidData{};
        }
        std::string syllable;
        for (const auto ch : text)
        {
            if (ch >= L'A' && ch <= L'Z')
            {
                syllable += static_cast<char>(ch - L'A' + 'a');
            }
            else if (ch >= L'a' && ch <= L'z')
            {
                syllable += static_cast<char>(ch);
            }
            else
            {
                throw InvalidData{};
            }
        }
        if (!syllables.emplace(id, std::move(syllable)).second)
        {
            throw InvalidData{};
        }
    }
    for (uint32_t i = 0; i < groupCount; ++i)
    {
        const auto words = reader.number<uint16_t>();
        Reader codes(reader.take(reader.number<uint16_t>()));
        if (!words || words > wordsLeft || codes.empty())
        {
            throw InvalidData{};
        }
        wordsLeft -= words;
        std::string pinyin;
        while (!codes.empty())
        {
            const auto id = codes.number<uint16_t>();
            if (!pinyin.empty())
            {
                pinyin += ' ';
            }
            if (const auto found = syllables.find(id); found != syllables.end())
            {
                pinyin += found->second;
            }
            else if (magic == 0x01536dd2 && id >= 413 && id <= 438)
            {
                // Some QQ dictionaries omit the A–Z entries from the table.
                pinyin += static_cast<char>('a' + id - 413);
            }
            else
            {
                throw InvalidData{};
            }
            if (pinyin.size() > 127)
            {
                throw InvalidData{};
            }
        }
        for (uint16_t j = 0; j < words; ++j)
        {
            auto word = reader.text(reader.number<uint16_t>());
            reader.take(reader.number<uint16_t>());
            addEntry(entries, pinyin, std::move(word));
        }
    }
    if (wordsLeft)
    {
        throw InvalidData{};
    }
}

void parseBaidu(std::span<const char> data, Entries& entries)
{
    constexpr size_t headerSize = 0x350;
    constexpr std::string_view initials[]{"c", "d", "b", "f", "g", "h", "ch", "j",  "k", "l", "m", "n",
                                          "",  "p", "q", "r", "s", "t", "sh", "zh", "w", "x", "y", "z"};
    constexpr std::string_view finals[]{"uang", "iang", "iong", "ang", "eng", "ian", "iao", "ing", "ong", "uai", "uan",
                                        "ai",   "an",   "ao",   "ei",  "en",  "ie",  "in",  "iu",  "",    "",    "ou",
                                        "ia",   "ue",   "ui",   "un",  "uo",  "a",   "e",   "i",   "o",   "u",   "v"};
    // The field at 0x0C varies by dictionary date.
    if (data.size() < headerSize || field<uint32_t>(data, 8) != 1 || field<uint32_t>(data, 0x10) < 0x1e8480)
    {
        throw InvalidData{};
    }
    const auto type = std::string_view(data.data() + 4, 4);
    if (type != "bdsw" && type != "cdsw")
    {
        throw InvalidData{};
    }
    size_t offset = field<uint32_t>(data, 0x40);
    size_t size = field<uint32_t>(data, 0x44);
    const size_t textOffset = field<uint32_t>(data, 0x60);
    const size_t textSize = field<uint32_t>(data, 0x64);
    const auto mainCount = field<uint32_t>(data, 0x70);
    const auto textCount = field<uint32_t>(data, 0x78);
    if (textOffset || textSize || textCount)
    {
        if (textOffset < headerSize || textOffset > data.size() || !textSize || textSize > data.size() - textOffset ||
            !textCount || textCount > maxEntries - entries.size())
        {
            throw InvalidData{};
        }
    }
    const auto mainEnd = textOffset ? textOffset : data.size();
    if (!offset && !size)
    {
        offset = headerSize;
        size = mainEnd - offset;
    }
    if (offset < headerSize || offset > mainEnd || size > mainEnd - offset)
    {
        throw InvalidData{};
    }

    Reader reader(data.subspan(offset, size));
    const auto mainLimit = maxEntries - entries.size() - textCount;
    size_t records = 0;
    while (!reader.empty())
    {
        const auto count = reader.number<uint8_t>();
        ++records;
        if (!count || (count & 0xc0) || records > mainLimit)
        {
            throw InvalidData{};
        }
        reader.take(3);
        std::string pinyin;
        for (uint8_t i = 0; i < count; ++i)
        {
            const auto initial = reader.number<uint8_t>();
            const auto final = reader.number<uint8_t>() & 0x3fu;
            if (initial >= std::size(initials) || final >= std::size(finals))
            {
                throw InvalidData{};
            }
            if (i)
            {
                pinyin += ' ';
            }
            const auto onset = initials[initial];
            pinyin += onset;
            // The two codes denote ua and er. Only er can occur without an initial.
            pinyin += (final == 19 || final == 20) ? (onset.empty() ? "er" : "ua") : finals[final];
        }
        // A complete record can contain an unusable word without invalidating the next record.
        tryAddEntry(entries, pinyin, reader.text(count * sizeof(wchar_t)));
    }
    if (mainCount && records != mainCount)
    {
        throw InvalidData{};
    }
    Reader text(data.subspan(textOffset, textSize));
    for (uint32_t i = 0; i < textCount; ++i)
    {
        const auto plain = text.number<uint16_t>();
        const auto reserved = text.number<uint16_t>();
        const auto separated = text.number<uint16_t>();
        const auto length = text.number<uint16_t>();
        if (reserved || (plain == 0) == (separated == 0))
        {
            throw InvalidData{};
        }
        const auto spelling = text.text((plain + separated) * sizeof(wchar_t));
        if (!length)
        {
            continue;
        }
        auto word = text.text(length * sizeof(wchar_t));
        std::string pinyin;
        for (const auto ch : spelling)
        {
            if (ch >= L'A' && ch <= L'Z')
            {
                pinyin += static_cast<char>(ch - L'A' + 'a');
            }
            else if (ch >= L'a' && ch <= L'z')
            {
                pinyin += static_cast<char>(ch);
            }
            else if (ch == L'\'' && !pinyin.empty() && pinyin.back() != ' ')
            {
                pinyin += ' ';
            }
            else
            {
                pinyin.clear();
                break;
            }
        }
        if (!pinyin.empty() && pinyin.back() != ' ')
        {
            tryAddEntry(entries, pinyin, std::move(word));
        }
    }
    if (!text.empty())
    {
        throw InvalidData{};
    }
}

void parseQpyd(std::span<const char> data, Entries& entries)
{
    constexpr size_t headerSize = 0x60;
    if (data.size() < headerSize || field<uint32_t>(data, 0) != 0x7d1ea609 || field<uint32_t>(data, 4) != 1)
    {
        throw InvalidData{};
    }
    const auto offset = field<uint32_t>(data, 0x38);
    const auto size = field<uint32_t>(data, 0x3c);
    const auto rawSize = field<uint32_t>(data, 0x40);
    const auto count = field<uint32_t>(data, 0x44);
    if (offset < headerSize || offset > data.size() || !size || size != data.size() - offset || !rawSize ||
        rawSize > maxSourceSize || !count || count > maxEntries - entries.size() || count > rawSize / 10)
    {
        throw InvalidData{};
    }
    std::vector<char> raw(rawSize);
    auto inflated = static_cast<mz_ulong>(rawSize);
    auto consumed = static_cast<mz_ulong>(size);
    if (mz_uncompress2(reinterpret_cast<unsigned char*>(raw.data()), &inflated,
                       reinterpret_cast<const unsigned char*>(data.data() + offset), &consumed) != MZ_OK ||
        inflated != rawSize || consumed != size)
    {
        throw InvalidData{};
    }

    const auto pool = std::span<const char>(raw);
    size_t nextRecord = count * 10;
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto entry = pool.subspan(static_cast<size_t>(i) * 10, 10);
        // Bytes 2..5 are an f32 weight that only ranks candidates; the lengths delimit the record.
        const auto pinyinLength = static_cast<uint8_t>(entry[0]);
        const auto wordLength = static_cast<uint8_t>(entry[1]);
        const auto record = field<uint32_t>(entry, 6);
        if (!pinyinLength || !wordLength || (wordLength & 1) || record != nextRecord ||
            static_cast<size_t>(pinyinLength) + wordLength > raw.size() - nextRecord)
        {
            throw InvalidData{};
        }
        nextRecord += pinyinLength + wordLength;
        std::string pinyin(pool.data() + record, pinyinLength);
        for (auto& ch : pinyin)
        {
            if (ch == '\'')
            {
                ch = ' ';
            }
            else if (ch >= 'A' && ch <= 'Z')
            {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
            else if (ch < 'a' || ch > 'z')
            {
                throw InvalidData{};
            }
        }
        addEntry(entries, pinyin, Reader(pool.subspan(record + pinyinLength, wordLength)).text(wordLength));
    }
    if (nextRecord != pool.size())
    {
        throw InvalidData{};
    }
}

struct Source
{
    std::wstring name;
    std::vector<char> bytes;
};

struct SourceFooter
{
    std::array<char, 8> magic;
    uint32_t byteCount;
};

struct SourceMetadata
{
    BaseDictionarySource selection{};
    uint32_t byteCount{};
};

static_assert(sizeof(SourceFooter) == 12);

Handle openFile(const std::filesystem::path& file, DWORD access, DWORD share, DWORD disposition)
{
    const auto handle = CreateFileW(file.c_str(), access, share, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    return {handle == INVALID_HANDLE_VALUE ? nullptr : handle, CloseHandle};
}

void readBytes(HANDLE file, void* data, uint32_t size)
{
    DWORD read = 0;
    if (!ReadFile(file, data, size, &read, nullptr) || read != size)
    {
        throw InvalidData{};
    }
}

void seekFile(HANDLE file, LONGLONG offset, DWORD origin)
{
    LARGE_INTEGER distance;
    distance.QuadPart = offset;
    if (!SetFilePointerEx(file, distance, nullptr, origin))
    {
        throw InvalidData{};
    }
}

Handle openSources(const std::filesystem::path& merged)
{
    auto file = openFile(merged, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (!file)
    {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        {
            return file;
        }
        throw InvalidData{};
    }
    return file;
}

SourceMetadata readMetadata(HANDLE file)
{
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < sizeof(SourceFooter))
    {
        throw InvalidData{};
    }
    SourceFooter footer;
    seekFile(file, -static_cast<LONGLONG>(sizeof(footer)), FILE_END);
    readBytes(file, &footer, sizeof(footer));
    uint32_t selection = 0;
    LONGLONG trailerSize = sizeof(footer);
    if (footer.magic == selectedSourceMagic)
    {
        trailerSize += sizeof(selection);
        seekFile(file, -trailerSize, FILE_END);
        readBytes(file, &selection, sizeof(selection));
    }
    else if (footer.magic != sourceMagic)
    {
        throw InvalidData{};
    }
    if (selection >= static_cast<uint32_t>(BaseDictionarySource::Count) || footer.byteCount > maxSourceBytes ||
        footer.byteCount > size.QuadPart - trailerSize)
    {
        throw InvalidData{};
    }
    seekFile(file, -trailerSize - footer.byteCount, FILE_END);
    return {static_cast<BaseDictionarySource>(selection), footer.byteCount};
}

std::vector<Source> readSources(const std::filesystem::path& merged, bool includeBytes, BaseDictionarySource& selection)
{
    const auto file = openSources(merged);
    if (!file)
    {
        selection = BaseDictionarySource::Rime;
        return {};
    }
    const auto metadata = readMetadata(file.get());
    selection = metadata.selection;
    std::vector<Source> sources;
    auto remaining = metadata.byteCount;
    while (remaining)
    {
        std::array<uint32_t, 2> lengths;
        if (remaining < sizeof(lengths))
        {
            throw InvalidData{};
        }
        readBytes(file.get(), lengths.data(), sizeof(lengths));
        remaining -= sizeof(lengths);
        const auto [nameLength, dataSize] = lengths;
        const auto nameBytes = nameLength * sizeof(wchar_t);
        if (!nameLength || nameLength > 255 || nameBytes > remaining || !dataSize || dataSize > maxSourceSize ||
            dataSize > remaining - nameBytes)
        {
            throw InvalidData{};
        }
        auto& source = sources.emplace_back();
        source.name.resize(nameLength);
        readBytes(file.get(), source.name.data(), static_cast<uint32_t>(nameBytes));
        if (includeBytes)
        {
            source.bytes.resize(dataSize);
            readBytes(file.get(), source.bytes.data(), dataSize);
        }
        else
        {
            seekFile(file.get(), dataSize, FILE_CURRENT);
        }
        remaining -= static_cast<uint32_t>(nameBytes) + dataSize;
    }
    return sources;
}

bool publish(const std::filesystem::path& temporary, const std::filesystem::path& merged)
{
    {
        const auto output = openFile(temporary, GENERIC_WRITE, 0, OPEN_EXISTING);
        if (!output || !FlushFileBuffers(output.get()))
        {
            return false;
        }
    }
    const auto file = openFile(temporary, DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (!file)
    {
        return false;
    }
    const auto destination = std::filesystem::absolute(merged).native();
    const auto nameBytes = destination.size() * sizeof(wchar_t);
    auto buffer = std::make_unique<std::byte[]>(sizeof(FILE_RENAME_INFO) + nameBytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.get());
    // An already mapped dictionary must remain readable until its host reloads it.
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = static_cast<DWORD>(nameBytes);
    std::memcpy(buffer.get() + offsetof(FILE_RENAME_INFO, FileName), destination.data(), nameBytes);
    return SetFileInformationByHandle(file.get(), FileRenameInfoEx, info,
                                      static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + nameBytes)) != FALSE;
}

bool rebuild(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
             const std::vector<Source>& sources, BaseDictionarySource selection, bool selectionOnly = false)
{
    Entries entries;
    uint32_t size = 0;
    for (const auto& source : sources)
    {
        const auto bytes = sizeof(std::array<uint32_t, 2>) + source.name.size() * sizeof(wchar_t) + source.bytes.size();
        if (bytes > maxSourceBytes - size)
        {
            return false;
        }
        const auto count = entries.size();
        const auto data = std::span<const char>(source.bytes);
        if (data.size() >= 4 && std::string_view(data.data(), 4) == "bipt")
        {
            parseBaidu(data, entries);
        }
        else if (data.size() >= 4 && field<uint32_t>(data, 0) == 0x7d1ea609)
        {
            parseQpyd(data, entries);
        }
        else
        {
            parseDcs(data, entries);
        }
        if (entries.size() == count)
        {
            throw InvalidData{};
        }
        size += static_cast<uint32_t>(bytes);
    }

    auto temporary = merged;
    temporary += L".tmp";
    struct Cleanup
    {
        const std::filesystem::path& temporary;
        ~Cleanup()
        {
            DeleteFileW(temporary.c_str());
        }
    } cleanup{temporary};

    if (selectionOnly)
    {
        if (!Dictionary::load(base, scheme) || !std::ofstream(temporary, std::ios::binary | std::ios::trunc))
        {
            return false;
        }
    }
    else if (!Dictionary::merge(base, temporary, scheme, entries))
    {
        return false;
    }
    std::ofstream output(temporary, std::ios::binary | std::ios::app);
    for (const auto& [name, bytes] : sources)
    {
        const std::array lengths{static_cast<uint32_t>(name.size()), static_cast<uint32_t>(bytes.size())};
        output.write(reinterpret_cast<const char*>(lengths.data()), sizeof(lengths));
        output.write(reinterpret_cast<const char*>(name.data()), name.size() * sizeof(wchar_t));
        output.write(bytes.data(), bytes.size());
    }
    const bool hasSelection = selection != BaseDictionarySource::Rime;
    if (hasSelection)
    {
        const auto sourceId = static_cast<uint32_t>(selection);
        output.write(reinterpret_cast<const char*>(&sourceId), sizeof(sourceId));
    }
    const SourceFooter footer{hasSelection ? selectedSourceMagic : sourceMagic, size};
    output.write(reinterpret_cast<const char*>(&footer), sizeof(footer));
    output.close();
    return output && publish(temporary, merged);
}

Handle lockDictionary(const std::filesystem::path& merged)
{
    Handle unavailable(nullptr, CloseHandle);
    if (merged.empty())
    {
        return unavailable;
    }
    std::error_code error;
    std::filesystem::create_directories(merged.parent_path(), error);
    if (error)
    {
        return unavailable;
    }
    auto lockPath = merged;
    lockPath += L".lock";
    return openFile(lockPath, GENERIC_WRITE, 0, OPEN_ALWAYS);
}

CellDictionaryResult update(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
                            std::wstring_view name, const std::filesystem::path* source, BaseDictionarySource selection)
{
    const auto lock = lockDictionary(merged);
    if (!lock)
    {
        return CellDictionaryResult::Unavailable;
    }
    BaseDictionarySource active;
    auto sources = readSources(merged, true, active);
    if (active != selection)
    {
        return CellDictionaryResult::Unavailable;
    }
    const auto found = std::ranges::find_if(
        sources,
        [name](const Source& item)
        {
            return CompareStringOrdinal(item.name.c_str(), static_cast<int>(item.name.size()), name.data(),
                                        static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
        });
    if (source)
    {
        if (name.empty() || name.size() > 255)
        {
            return CellDictionaryResult::InvalidSource;
        }
        if (found != sources.end())
        {
            return CellDictionaryResult::Duplicate;
        }
        std::ifstream input(*source, std::ios::binary | std::ios::ate);
        const auto size = input.tellg();
        if (size <= 0 || size > maxSourceSize)
        {
            return CellDictionaryResult::InvalidSource;
        }
        auto& item = sources.emplace_back(Source{std::wstring(name), std::vector<char>(static_cast<size_t>(size))});
        if (!input.seekg(0).read(item.bytes.data(), size))
        {
            return CellDictionaryResult::InvalidSource;
        }
        try
        {
            return rebuild(base, merged, scheme, sources, active) ? CellDictionaryResult::Saved
                                                                  : CellDictionaryResult::Unavailable;
        }
        catch (const InvalidData&)
        {
            return CellDictionaryResult::InvalidSource;
        }
    }
    if (found == sources.end())
    {
        return CellDictionaryResult::Unavailable;
    }
    sources.erase(found);
    return rebuild(base, merged, scheme, sources, active) ? CellDictionaryResult::Saved
                                                          : CellDictionaryResult::Unavailable;
}

} // namespace

std::optional<std::vector<std::wstring>> listCellDictionaries(const std::filesystem::path& merged)
try
{
    std::vector<std::wstring> names;
    BaseDictionarySource selection;
    for (auto& source : readSources(merged, false, selection))
    {
        names.push_back(std::move(source.name));
    }
    return names;
}
catch (...)
{
    return std::nullopt;
}

std::optional<BaseDictionarySource> selectedBaseDictionary(const std::filesystem::path& merged) noexcept
try
{
    const auto file = openSources(merged);
    return file ? readMetadata(file.get()).selection : BaseDictionarySource::Rime;
}
catch (...)
{
    return std::nullopt;
}

bool selectBaseDictionary(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
                          BaseDictionarySource selection) noexcept
try
{
    const auto lock = lockDictionary(merged);
    if (!lock || selection >= BaseDictionarySource::Count ||
        !baseDictionaries[static_cast<size_t>(scheme)][static_cast<size_t>(selection)].file)
    {
        return false;
    }
    BaseDictionarySource active;
    const auto sources = readSources(merged, true, active);
    return selection == active || rebuild(base, merged, scheme, sources, selection, sources.empty());
}
catch (...)
{
    return false;
}

CellDictionaryResult importCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, const std::filesystem::path& source,
                                          BaseDictionarySource selection)
try
{
    return update(base, merged, scheme, source.filename().native(), &source, selection);
}
catch (...)
{
    return CellDictionaryResult::Unavailable;
}

CellDictionaryResult removeCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, std::wstring_view name, BaseDictionarySource selection)
try
{
    return update(base, merged, scheme, name, nullptr, selection);
}
catch (...)
{
    return CellDictionaryResult::Unavailable;
}

} // namespace ime
