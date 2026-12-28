#include "engine.h"
#include "wubi.h"
#include "dictionary_writer.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <bit>
#include <bitset>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <numeric>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace ime
{
namespace
{

constexpr int pairKind = 0;
constexpr int typingKind = 1;
std::array<size_t, 2> dictionaryLimits(uint8_t mode)
{
    if (mode == 2)
    {
        return {SIZE_MAX, SIZE_MAX};
    }
    const size_t multiplier = mode == 1 ? 2 : 1;
    return {50000 * multiplier, 20000 * multiplier};
}
constexpr size_t segmentLimit = 100;
constexpr std::wstring_view segmentDelimiters = L"。！？；，、：…!?;,.: \t\r\n";

constexpr std::array dictionaryMagic{'M', 'I', 'M', 'E', 'D', 'I', 'C', '2'};

struct DictionaryHeader
{
    std::array<char, 8> magic;
    uint32_t scheme;
    uint32_t count;
};

static_assert(sizeof(DictionaryHeader) == 16 && sizeof(wchar_t) == 2);

// A block fits in 16 bits even with 64 code bytes and 64 UTF-16 units per entry.
constexpr size_t blockSize = 256;
static_assert(blockSize * (64 + 64 * sizeof(wchar_t)) <= UINT16_MAX);

struct TextIndex
{
    uint16_t offset;
    uint8_t codeLength;
    uint8_t wordLength;
};
static_assert(sizeof(TextIndex) == 4);

// Keep like values together for solid compression. Each column supports direct mapped lookup.
struct DictionaryLayout
{
    DictionaryLayout(uint64_t count, Scheme scheme, uint32_t scoreCount)
        : masks(sizeof(DictionaryHeader) + sizeof(uint32_t)),
          scores(masks + (scheme == Scheme::Pinyin ? count * sizeof(uint64_t) : 0)),
          scoreIds(scores + uint64_t{scoreCount} * sizeof(double)), blocks(scoreIds + count * sizeof(uint32_t)),
          indices(blocks + ((count + blockSize - 1) / blockSize) * sizeof(uint32_t)),
          text(indices + count * sizeof(TextIndex))
    {
    }

    uint64_t masks;
    uint64_t scores;
    uint64_t scoreIds;
    uint64_t blocks;
    uint64_t indices;
    uint64_t text;
};

template <typename T> T readValue(const char* bytes, size_t index = 0)
{
    T value;
    std::memcpy(&value, bytes + index * sizeof(T), sizeof(T));
    return value;
}

using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

FileHandle openReadOnly(const std::filesystem::path& path)
{
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    return {file == INVALID_HANDLE_VALUE ? nullptr : file, CloseHandle};
}

bool sameFile(HANDLE left, HANDLE right)
{
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    return GetFileInformationByHandle(left, &a) && GetFileInformationByHandle(right, &b) &&
           a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow;
}

std::pair<detail::MappedView, size_t> mapReadOnly(FileHandle file, size_t minimum)
{
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < static_cast<LONGLONG>(minimum) ||
        size.QuadPart > UINT32_MAX)
    {
        return {};
    }
    const FileHandle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr), CloseHandle);
    if (!mapping)
    {
        return {};
    }
    const auto* bytes = static_cast<const char*>(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    if (!bytes)
    {
        return {};
    }
    return {detail::MappedView(bytes, detail::Unmap{file.release()}), static_cast<size_t>(size.QuadPart)};
}

bool validCode(std::string_view code)
{
    return !code.empty() && code.size() <= 64 &&
           std::ranges::all_of(code,
                               [](char ch)
                               {
                                   return ch >= 'a' && ch <= 'z';
                               });
}

std::wstring utf16(std::string_view text)
{
    if (text.size() > INT_MAX)
    {
        return {};
    }
    const int length = static_cast<int>(text.size());
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    std::wstring result(size, L'\0');
    if (size)
    {
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, result.data(), size);
    }
    return result;
}

bool wordToken(std::wstring_view word)
{
    return !word.empty() && word.size() <= 16 &&
           std::ranges::all_of(word,
                               [](wchar_t ch)
                               {
                                   return (ch >= 0x3400 && ch <= 0x9fff) || (ch >= 0xf900 && ch <= 0xfaff);
                               });
}

std::wstring typingKey(std::string_view code, std::wstring_view word, bool fourCodeFrequency = false)
{
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char ch : code)
    {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    hash = (hash ^ static_cast<uint64_t>(fourCodeFrequency)) * 1099511628211ull;
    for (wchar_t ch : word)
    {
        hash = (hash ^ ch) * 1099511628211ull;
    }
    return std::format(L"{:016x}", hash);
}

std::wstring history(std::wstring_view before, std::wstring_view last)
{
    return std::format(L"{} {}", before, last);
}

int currentDay()
{
    using namespace std::chrono;
    return static_cast<int>(floor<days>(system_clock::now()).time_since_epoch().count());
}

double decay(double count, int lastDay, int today)
{
    return count * std::exp2(-std::max(0.0, double(today) - lastDay) / 30.0);
}

using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

bool exec(sqlite3* db, const char* sql)
{
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

Database openDatabase(const std::filesystem::path& file, bool write)
{
    sqlite3* handle = nullptr;
    const auto utf8 = file.u8string();
    const int mode = write ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
    const int status = sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()), &handle, mode, nullptr);
    Database db(handle, sqlite3_close);
    if (status != SQLITE_OK)
    {
        db.reset();
    }
    if (db)
    {
        sqlite3_busy_timeout(db.get(), 200);
    }
    return db;
}

Statement prepare(sqlite3* db, const char* sql)
{
    sqlite3_stmt* statement = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &statement, nullptr);
    return Statement(statement, sqlite3_finalize);
}

std::wstring columnText(sqlite3_stmt* statement, int index)
{
    const auto* data = static_cast<const wchar_t*>(sqlite3_column_text16(statement, index));
    const size_t length = sqlite3_column_bytes16(statement, index) / sizeof(wchar_t);
    return data && length <= 16 ? std::wstring(data, length) : std::wstring{};
}

struct PinyinCode
{
    std::string joined;
    uint64_t requiredLetters{};
    uint64_t alternateVowels{};
};

PinyinCode encodePinyin(std::string_view code)
{
    PinyinCode result;
    auto& [joined, requiredLetters, alternateVowels] = result;
    for (const auto syllable : code | std::views::split(' '))
    {
        const std::string_view part(syllable);
        if (part.empty())
        {
            continue;
        }
        if (joined.size() + part.size() > 64)
        {
            return {};
        }
        requiredLetters |= uint64_t{1} << joined.size();
        if (part.starts_with("zh") || part.starts_with("ch") || part.starts_with("sh"))
        {
            requiredLetters |= uint64_t{1} << (joined.size() + 1);
        }
        if (part == "lue" || part == "lve" || part == "nue" || part == "nve")
        {
            alternateVowels |= uint64_t{1} << (joined.size() + 1);
        }
        joined.append(part);
    }
    return result;
}

// Bound the extra entries across the entire input, since each interchangeable vowel doubles the spellings.
constexpr size_t maxAlternateSpellings = 1'000'000;

bool appendPinyin(std::vector<SourceEntry>& entries, PinyinCode code, std::wstring word, double score,
                  size_t& remaining)
{
    const auto extra = (size_t{1} << std::popcount(code.alternateVowels)) - 1;
    if (extra > remaining)
    {
        return false;
    }
    remaining -= extra;
    const auto first = entries.size();
    entries.push_back({std::move(code.joined), std::move(word), score, code.requiredLetters});
    for (auto bits = code.alternateVowels; bits; bits &= bits - 1)
    {
        const auto pos = std::countr_zero(bits);
        const auto end = entries.size();
        for (auto i = first; i < end; ++i)
        {
            entries.push_back(entries[i]);
            auto& vowel = entries.back().code[pos];
            vowel = vowel == 'u' ? 'v' : 'u';
        }
    }
    return true;
}

std::string encodeWubi(std::wstring_view word, const std::unordered_map<std::wstring_view, std::string_view>& codes)
{
    std::array<std::string_view, 4> stems;
    size_t count = 0;
    for (size_t i = 0; i < word.size();)
    {
        const size_t units = IS_HIGH_SURROGATE(word[i]) ? 2 : 1;
        const auto found = codes.find(word.substr(i, units));
        if (found == codes.end() || found->second.size() < 2)
        {
            return {};
        }
        stems[std::min(count, stems.size() - 1)] = found->second;
        ++count;
        i += units;
    }
    if (count == 2)
    {
        return std::string(stems[0].substr(0, 2)).append(stems[1].substr(0, 2));
    }
    if (count == 3)
    {
        return std::string{stems[0].front(), stems[1].front(), stems[2][0], stems[2][1]};
    }
    if (count >= 4)
    {
        return std::string{stems[0].front(), stems[1].front(), stems[2].front(), stems[3].front()};
    }
    return {};
}

bool writeDictionary(std::vector<SourceEntry>& entries, const std::filesystem::path& destination, Scheme scheme)
{
    if (entries.empty())
    {
        return false;
    }
    std::ranges::sort(entries,
                      [](const SourceEntry& left, const SourceEntry& right)
                      {
                          if (left.code != right.code)
                          {
                              return left.code < right.code;
                          }
                          if (left.score != right.score)
                          {
                              return left.score > right.score;
                          }
                          return left.word < right.word;
                      });
    std::ofstream output(destination, std::ios::binary);
    if (!output || !writeSortedDictionary(entries, output, scheme))
    {
        return false;
    }
    output.close();
    return static_cast<bool>(output);
}

} // namespace

bool writeSortedDictionary(std::span<const SourceEntry> entries, std::ostream& output, Scheme scheme)
{
    constexpr auto maxSize = std::numeric_limits<uint32_t>::max();
    if (entries.empty() || DictionaryLayout(entries.size(), scheme, 0).text > maxSize)
    {
        return false;
    }
    const DictionaryHeader header{dictionaryMagic, static_cast<uint32_t>(scheme),
                                  static_cast<uint32_t>(entries.size())};
    std::vector<uint64_t> masks;
    if (scheme == Scheme::Pinyin)
    {
        masks.reserve(entries.size());
    }
    std::unordered_map<double, uint32_t> scoreIndex;
    std::vector<double> scores;
    std::vector<uint32_t> scoreIds;
    std::vector<uint32_t> blocks;
    std::vector<TextIndex> indices;
    scoreIds.reserve(entries.size());
    indices.reserve(entries.size());
    std::string text;
    for (const auto& entry : entries)
    {
        const size_t wordBytes = entry.word.size() * sizeof(wchar_t);
        const size_t padding = entry.code.size() % alignof(wchar_t);
        if (entry.code.size() > 64 || entry.word.size() > 64 ||
            entry.code.size() + padding + wordBytes > maxSize - text.size())
        {
            return false;
        }
        if (scheme == Scheme::Pinyin)
        {
            masks.push_back(entry.requiredLetters);
        }
        const auto [slot, inserted] = scoreIndex.try_emplace(entry.score, static_cast<uint32_t>(scores.size()));
        if (inserted)
        {
            scores.push_back(entry.score);
        }
        scoreIds.push_back(slot->second);
        if (indices.size() % blockSize == 0)
        {
            blocks.push_back(static_cast<uint32_t>(text.size()));
        }
        indices.push_back({static_cast<uint16_t>(text.size() - blocks.back()), static_cast<uint8_t>(entry.code.size()),
                           static_cast<uint8_t>(entry.word.size())});
        text.append(entry.code).append(padding, '\0');
        text.append(reinterpret_cast<const char*>(entry.word.data()), wordBytes);
    }
    const auto scoreCount = static_cast<uint32_t>(scores.size());
    const DictionaryLayout layout(header.count, scheme, scoreCount);
    if (layout.text + text.size() > maxSize)
    {
        return false;
    }
    for (auto& block : blocks)
    {
        block += static_cast<uint32_t>(layout.text);
    }
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    output.write(reinterpret_cast<const char*>(&scoreCount), sizeof(scoreCount));
    const auto writeColumn = [&output]<typename T>(const std::vector<T>& column)
    {
        if (!column.empty())
        {
            output.write(reinterpret_cast<const char*>(column.data()), column.size() * sizeof(T));
        }
    };
    writeColumn(masks);
    writeColumn(scores);
    writeColumn(scoreIds);
    writeColumn(blocks);
    writeColumn(indices);
    output.write(text.data(), text.size());
    return static_cast<bool>(output);
}

struct Dictionary::Record
{
    uint64_t requiredLetters;
    double score;
    uint32_t codeOffset;
    uint32_t wordOffset;
    uint32_t codeLength;
    uint32_t wordLength;
};

Dictionary::Record Dictionary::recordAt(size_t index) const
{
    const auto item = readValue<TextIndex>(columns_.indices, index);
    const auto block = readValue<uint32_t>(columns_.blocks, index / blockSize);
    const auto code = block + item.offset;
    const auto word = code + item.codeLength + item.codeLength % 2;
    const auto scoreId = readValue<uint32_t>(columns_.scoreIds, index);
    return {columns_.masks ? readValue<uint64_t>(columns_.masks, index) : 0,
            readValue<double>(columns_.scores, scoreId),
            code,
            word,
            item.codeLength,
            item.wordLength};
}

namespace
{
bool readSourceRows(const std::filesystem::path& source, Scheme scheme, Dictionary::SourceFormat format, auto emit)
{
    using SourceFormat = Dictionary::SourceFormat;
    std::ifstream input(source);
    std::string line;
    bool started = format != SourceFormat::Rime;
    while (std::getline(input, line))
    {
        if (!started)
        {
            started = line == "...";
            continue;
        }
        if (line.empty() || line.front() == '#')
        {
            continue;
        }
        const auto first = line.find('\t');
        if (first == std::string::npos)
        {
            continue;
        }
        const auto second = line.find('\t', first + 1);
        auto code = line.substr(first + 1, second - (first + 1));
        if (scheme == Scheme::Pinyin && format != SourceFormat::Rime)
        {
            for (size_t pos = code.find("ü"); pos != std::string::npos; pos = code.find("ü", pos + 1))
            {
                code.replace(pos, sizeof("ü") - 1, "v");
            }
            for (char& ch : code)
            {
                if (ch >= 'A' && ch <= 'Z')
                {
                    ch = static_cast<char>(ch + ('a' - 'A'));
                }
            }
        }
        auto word = utf16(std::string_view(line).substr(0, first));
        if (word.empty() || word.size() > 64 ||
            std::ranges::any_of(word,
                                [](wchar_t ch)
                                {
                                    return ch < L' ';
                                }))
        {
            continue;
        }
        unsigned weight = 0;
        if (second != std::string::npos)
        {
            const auto begin = line.data() + second + 1;
            const auto end = line.data() + std::min(line.size(), line.find('\t', second + 1));
            if (begin != end)
            {
                const auto [parsed, error] = std::from_chars(begin, end, weight);
                if (error != std::errc{} || parsed != end)
                {
                    continue;
                }
                if (format == SourceFormat::PriorityTsv)
                {
                    const unsigned priorityLevels = scheme == Scheme::Wubi ? 4096 : 2048;
                    if (weight >= priorityLevels)
                    {
                        continue;
                    }
                    weight = priorityLevels - weight;
                }
            }
        }
        if (!emit(std::move(word), std::move(code), weight))
        {
            return false;
        }
    }
    return !input.bad();
}

bool readSource(const std::filesystem::path& source, Scheme scheme, Dictionary::SourceFormat format,
                std::vector<SourceEntry>& entries)
{
    size_t remaining = maxAlternateSpellings;
    const auto append = [&](std::wstring word, std::string code, unsigned weight)
    {
        const double score = 1.0 + std::log1p(weight);
        if (scheme == Scheme::Pinyin)
        {
            auto spelling = encodePinyin(code);
            if (validCode(spelling.joined) &&
                !appendPinyin(entries, std::move(spelling), std::move(word), score, remaining))
            {
                return false;
            }
        }
        else if (validCode(code))
        {
            entries.push_back({std::move(code), std::move(word), score, 0});
        }
        return true;
    };
    return readSourceRows(source, scheme, format, append) && !entries.empty();
}

bool writeUniqueDictionary(std::vector<SourceEntry>& entries, const std::filesystem::path& destination, Scheme scheme)
{
    std::ranges::sort(entries,
                      [](const SourceEntry& left, const SourceEntry& right)
                      {
                          const auto leftKey = std::tie(left.code, left.word, left.requiredLetters);
                          const auto rightKey = std::tie(right.code, right.word, right.requiredLetters);
                          return leftKey == rightKey ? left.score > right.score : leftKey < rightKey;
                      });
    const auto duplicates = std::ranges::unique(entries, {},
                                                [](const SourceEntry& entry)
                                                {
                                                    return std::tie(entry.code, entry.word, entry.requiredLetters);
                                                });
    entries.erase(duplicates.begin(), duplicates.end());
    return writeDictionary(entries, destination, scheme);
}
} // namespace

bool Dictionary::compile(const std::filesystem::path& source, const std::filesystem::path& destination, Scheme scheme,
                         SourceFormat format)
{
    std::vector<SourceEntry> entries;
    return readSource(source, scheme, format, entries) && writeDictionary(entries, destination, scheme);
}

bool Dictionary::compileWubiExtension(const std::filesystem::path& source, const std::filesystem::path& codes,
                                      const std::filesystem::path& destination)
{
    std::vector<SourceEntry> characters;
    if (!readSource(codes, Scheme::Wubi, codes.extension() == L".yaml" ? SourceFormat::Rime : SourceFormat::Tsv,
                    characters))
    {
        return false;
    }
    std::unordered_map<std::wstring_view, std::string_view> stems;
    for (const auto& row : characters)
    {
        if (row.word.size() == (IS_HIGH_SURROGATE(row.word.front()) ? 2u : 1u) && row.code.size() <= 4 &&
            !row.code.contains('z'))
        {
            auto& stem = stems[row.word];
            if (row.code.size() > stem.size())
            {
                stem = row.code;
            }
        }
    }
    // Sum readings before scoring, without generating alternate Pinyin spellings.
    std::unordered_map<std::wstring, uint64_t> frequencies;
    const auto count = [&](std::wstring word, const std::string&, unsigned weight)
    {
        frequencies[std::move(word)] += weight;
        return true;
    };
    if (!readSourceRows(source, Scheme::Wubi, SourceFormat::Tsv, count))
    {
        return false;
    }
    std::vector<SourceEntry> entries;
    entries.reserve(frequencies.size());
    size_t missing = 0, shortCodes = 0;
    for (const auto& [word, frequency] : frequencies)
    {
        const bool single = word.size() == (IS_HIGH_SURROGATE(word.front()) ? 2u : 1u);
        auto code = single ? std::string(stems[word]) : encodeWubi(word, stems);
        if (code.empty())
        {
            ++missing;
        }
        else if (code.size() < 4)
        {
            ++shortCodes;
        }
        else
        {
            entries.push_back({std::move(code), word, 1.0 + std::log1p(frequency), 0});
        }
    }
    std::printf("Wubi extension: %zu entries, %zu missing codes, %zu short-only characters\n", entries.size(), missing,
                shortCodes);
    return writeDictionary(entries, destination, Scheme::Wubi);
}

bool Dictionary::recodeWubi(const std::filesystem::path& base, const std::filesystem::path& codes,
                            const std::filesystem::path& destination)
{
    const auto source = load(base, Scheme::Wubi);
    std::vector<SourceEntry> characters;
    if (!source || !readSource(codes, Scheme::Wubi, SourceFormat::Tsv, characters))
    {
        return false;
    }
    const auto hanUnit = [](wchar_t c)
    {
        return c == L'〇' || (c >= 0x3400 && c <= 0x9fff) || (c >= 0xd840 && c <= 0xd88f) || IS_LOW_SURROGATE(c);
    };
    std::unordered_map<std::wstring_view, double> weights;
    std::vector<SourceEntry> entries;
    for (size_t i = 0; i < source->count_; ++i)
    {
        const auto row = source->entryAt(i);
        // Symbol shortcuts and mixed-script aliases are literal bindings.
        if (row.code.starts_with('z') || !std::ranges::all_of(row.word, hanUnit))
        {
            if (row.code.size() <= 4)
            {
                entries.push_back({std::string(row.code), std::wstring(row.word), row.score, 0});
            }
            continue;
        }
        auto& weight = weights[row.word];
        weight = std::max(weight, row.score);
    }
    std::unordered_map<std::wstring_view, std::string_view> stems;
    for (const auto& row : characters)
    {
        if (row.word.size() != (IS_HIGH_SURROGATE(row.word.front()) ? 2u : 1u) || row.code.size() > 4 ||
            row.code.contains('z'))
        {
            return false;
        }
        auto& stem = stems[row.word];
        if (row.code.size() > stem.size())
        {
            stem = row.code;
        }
        if (const auto it = weights.find(row.word); it != weights.end())
        {
            entries.push_back({row.code, row.word, row.code.size() <= 2 ? row.score : it->second, 0});
        }
    }
    for (const auto& [word, weight] : weights)
    {
        if (word.size() > (IS_HIGH_SURROGATE(word.front()) ? 2u : 1u))
        {
            auto code = encodeWubi(word, stems);
            if (code.size() == 4)
            {
                entries.push_back({std::move(code), std::wstring(word), weight, 0});
            }
        }
    }
    return writeUniqueDictionary(entries, destination, Scheme::Wubi);
}

bool Dictionary::merge(const std::filesystem::path& base, const std::filesystem::path& destination, Scheme scheme,
                       const std::vector<std::pair<std::string, std::wstring>>& additions)
{
    const auto dictionary = load(base, scheme);
    if (!dictionary)
    {
        return false;
    }
    std::vector<SourceEntry> entries;
    entries.reserve(dictionary->count_ + additions.size());
    std::unordered_map<std::wstring_view, std::string_view> wubiWords;
    for (size_t i = 0; i < dictionary->count_; ++i)
    {
        const auto entry = dictionary->entryAt(i);
        entries.push_back({std::string(entry.code), std::wstring(entry.word), entry.score, entry.requiredLetters});
        if (scheme == Scheme::Wubi && !additions.empty())
        {
            auto& code = wubiWords[entry.word];
            if (entry.code.size() >= 2 && entry.code.size() <= 4 && !entry.code.starts_with('z') &&
                entry.code.size() > code.size())
            {
                code = entry.code;
            }
        }
    }
    size_t remaining = maxAlternateSpellings;
    for (const auto& [pinyin, word] : additions)
    {
        if (scheme == Scheme::Wubi)
        {
            if (!wubiWords.contains(word))
            {
                auto code = encodeWubi(word, wubiWords);
                if (code.size() == 4)
                {
                    entries.push_back({std::move(code), word, 1.0, 0});
                }
            }
            continue;
        }
        auto spelling = encodePinyin(pinyin);
        if (!validCode(spelling.joined) || word.empty() || word.size() > 64 ||
            !appendPinyin(entries, std::move(spelling), word, 1.0, remaining))
        {
            return false;
        }
    }
    return writeUniqueDictionary(entries, destination, scheme);
}

void detail::Unmap::operator()(const void* view) const noexcept
{
    UnmapViewOfFile(view);
    CloseHandle(file);
}

std::shared_ptr<const Dictionary> Dictionary::load(const std::filesystem::path& file, Scheme scheme,
                                                   std::shared_ptr<const Dictionary> previous)
{
    auto input = openReadOnly(file);
    if (!input)
    {
        return {};
    }
    if (previous && previous->scheme_ == scheme && sameFile(input.get(), previous->view_.get_deleter().file))
    {
        return previous;
    }
    auto [view, length] = mapReadOnly(std::move(input), sizeof(DictionaryHeader));
    if (!view)
    {
        return {};
    }
    const auto* bytes = view.get();
    DictionaryHeader header;
    std::memcpy(&header, bytes, sizeof(header));
    if (header.magic != dictionaryMagic || header.scheme != static_cast<uint32_t>(scheme) || !header.count ||
        length < sizeof(header) + sizeof(uint32_t))
    {
        return {};
    }
    const auto scoreCount = readValue<uint32_t>(bytes + sizeof(header));
    const DictionaryLayout layout(header.count, scheme, scoreCount);
    if (!scoreCount || scoreCount > header.count || layout.text > length)
    {
        return {};
    }
    auto dictionary = std::make_shared<Dictionary>();
    dictionary->view_ = std::move(view);
    auto& columns = dictionary->columns_;
    columns = {scheme == Scheme::Pinyin ? bytes + layout.masks : nullptr, bytes + layout.scores,
               bytes + layout.scoreIds, bytes + layout.blocks, bytes + layout.indices};
    const auto textOffset = static_cast<size_t>(layout.text);
    const auto fits = [textOffset, fileSize = length](size_t offset, size_t count)
    {
        return offset >= textOffset && offset <= fileSize && count <= fileSize - offset;
    };
    std::string_view previousCode;
    size_t nextOffset = textOffset;
    for (size_t i = 0; i < header.count; ++i)
    {
        if (readValue<uint32_t>(columns.scoreIds, i) >= scoreCount ||
            (i % blockSize == 0 && readValue<uint32_t>(columns.blocks, i / blockSize) != nextOffset))
        {
            return {};
        }
        const auto record = dictionary->recordAt(i);
        if (record.codeOffset != nextOffset || !fits(record.codeOffset, record.codeLength) || record.wordLength == 0 ||
            record.wordLength > 64 || record.wordOffset % alignof(wchar_t) ||
            !fits(record.wordOffset, record.wordLength * sizeof(wchar_t)) || !std::isfinite(record.score) ||
            record.score <= 0)
        {
            return {};
        }
        const std::string_view code(bytes + record.codeOffset, record.codeLength);
        if (!validCode(code) || code < previousCode)
        {
            return {};
        }
        previousCode = code;
        nextOffset = record.wordOffset + record.wordLength * sizeof(wchar_t);
    }
    dictionary->count_ = header.count;
    dictionary->scheme_ = scheme;
    return dictionary;
}

Dictionary::Entry Dictionary::entryAt(size_t index) const
{
    const auto* bytes = view_.get();
    const auto record = recordAt(index);
    return {{bytes + record.codeOffset, record.codeLength},
            {reinterpret_cast<const wchar_t*>(bytes + record.wordOffset), record.wordLength},
            record.score,
            record.requiredLetters};
}

bool inCharacterSet(std::wstring_view text, CharacterSet charset)
{
    if (charset == CharacterSet::Unrestricted || text.empty())
    {
        return true;
    }
    if (charset == CharacterSet::GB18030)
    {
        return WideCharToMultiByte(54936, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                   nullptr, nullptr) > 0;
    }
    BOOL usedDefault = FALSE;
    return WideCharToMultiByte((charset == CharacterSet::GB2312 || charset == CharacterSet::Common) ? 20936 : 936,
                               WC_NO_BEST_FIT_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                               &usedDefault) != 0 &&
           !usedDefault;
}

std::vector<Candidate> chineseNumberCandidates(std::string_view digits)
{
    if (digits.empty() || digits.find_first_not_of("0123456789") != digits.npos)
    {
        return {};
    }
    constexpr std::wstring_view ordinary = L"零一二三四五六七八九";
    constexpr std::wstring_view financial = L"零壹贰叁肆伍陆柒捌玖";
    std::vector<Candidate> candidates(1);
    for (const char digit : digits)
    {
        candidates.front().text += ordinary[digit - '0'];
    }
    const auto nonzero = digits.find_first_not_of('0');
    digits.remove_prefix(nonzero == digits.npos ? digits.size() - 1 : nonzero);
    constexpr std::wstring_view sections = L" 万亿兆京";
    if (digits.size() > sections.size() * 4)
    {
        return candidates;
    }
    for (const bool formal : {false, true})
    {
        const auto characters = formal ? financial : ordinary;
        const std::wstring_view units = formal ? L" 拾佰仟" : L" 十百千";
        std::wstring result;
        bool zero = false;
        bool sectionHasDigits = false;
        for (size_t i = 0; i < digits.size(); ++i)
        {
            const size_t remaining = digits.size() - i - 1;
            const size_t unit = remaining % 4;
            const auto value = digits[i] - '0';
            if (value == 0)
            {
                zero = !result.empty();
            }
            else
            {
                if (zero)
                {
                    result += characters[0];
                }
                if (formal || i != 0 || unit != 1 || value != 1)
                {
                    result += characters[value];
                }
                if (unit != 0)
                {
                    result += units[unit];
                }
                sectionHasDigits = true;
                zero = false;
            }
            if (unit == 0)
            {
                if (sectionHasDigits && remaining != 0)
                {
                    result += sections[remaining / 4];
                }
                sectionHasDigits = false;
            }
        }
        if (result.empty())
        {
            result = characters[0];
        }
        if (std::ranges::find(candidates, result, &Candidate::text) == candidates.end())
        {
            candidates.push_back({std::move(result), 0, false, {}});
        }
    }
    return candidates;
}

namespace
{
// A required h after z/c/s belongs to the same syllable.
uint64_t syllables(std::string_view code, uint64_t mask)
{
    for (auto bits = mask & ~uint64_t{1}; bits; bits &= bits - 1)
    {
        size_t i = std::countr_zero(bits);
        if (i < code.size() && code[i] == 'h' && std::string_view("zcs").contains(code[i - 1]))
        {
            mask &= ~(uint64_t{1} << i);
        }
    }
    return mask;
}

constexpr std::pair<std::string_view, std::string_view> fuzzyPairs[]{
    {"zh", "z"},   {"ch", "c"},   {"sh", "s"},   {"n", "l"},      {"l", "r"},     {"f", "h"},
    {"an", "ang"}, {"en", "eng"}, {"in", "ing"}, {"ian", "iang"}, {"uan", "uang"}};

bool fuzzyMatch(std::string_view typed, std::string_view spelling, uint64_t starts, const InputSettings& settings)
{
    std::bitset<65> offsets{1};
    auto match = [&](std::string_view target, size_t first, size_t end)
    {
        std::bitset<65> next;
        for (size_t offset = 0; offset <= typed.size(); ++offset)
        {
            if (!offsets[offset])
            {
                continue;
            }
            const auto tail = typed.substr(offset);
            if (tail.starts_with(target))
            {
                next.set(offset + target.size());
            }
            for (size_t i = first; i < end; ++i)
            {
                if (!settings.fuzzy[i])
                {
                    continue;
                }
                auto [a, b] = fuzzyPairs[i];
                if (target == a)
                {
                    std::swap(a, b);
                }
                if (target == b && tail.starts_with(a))
                {
                    next.set(offset + a.size());
                }
            }
        }
        offsets = next;
        return offsets.any();
    };
    while (!spelling.empty())
    {
        const size_t length = std::min(spelling.size(), static_cast<size_t>(std::countr_zero(starts & ~uint64_t{1})));
        const auto part = spelling.substr(0, length);
        const size_t initialLength = part.starts_with("zh") || part.starts_with("sh") || part.starts_with("ch") ? 2
                                     : std::string_view("aeo").contains(part.front())                           ? 0
                                                                                                                : 1;
        if (!match(part.substr(0, initialLength), 0, 6) || !match(part.substr(initialLength), 6, std::size(fuzzyPairs)))
        {
            return false;
        }
        spelling.remove_prefix(length);
        if (!spelling.empty())
        {
            starts >>= length;
        }
    }
    return offsets[typed.size()];
}
} // namespace

std::vector<Candidate> Dictionary::decode(std::string_view code, CharacterSet charset,
                                          const InputSettings& options) const
{
    if (code.empty() || code.size() > 64)
    {
        return {};
    }
    if (scheme_ == Scheme::Wubi)
    {
        return WubiTable(*this).decode(code, charset, options);
    }
    const auto typed = code;
    std::string joined;
    uint64_t separators = 0;
    if (code.contains('\''))
    {
        for (char c : code)
        {
            if (c == '\'')
            {
                separators |= uint64_t{1} << joined.size();
            }
            else
            {
                joined += c;
            }
        }
        code = joined;
        if (code.empty())
        {
            return {};
        }
    }
    const auto boundaries = [&](const Entry& item, size_t offset = 0)
    {
        if (options.autoSplit && !separators)
        {
            return true;
        }
        const auto starts = syllables(item.code, item.requiredLetters);
        const auto explicitStarts = (separators >> offset) & (~uint64_t{} >> (64 - item.code.size()));
        if ((explicitStarts & starts) != explicitStarts)
        {
            return false;
        }
        for (size_t i = 0; !options.autoSplit && i < item.code.size(); ++i)
        {
            if (offset + i && ((starts & ~explicitStarts) >> i & 1) && std::string_view("aeo").contains(item.code[i]))
            {
                return false;
            }
        }
        return true;
    };
    constexpr size_t limit = 1000;
    const auto entries = std::views::iota(size_t{0}, count_) | std::views::transform(
                                                                   [this](size_t index)
                                                                   {
                                                                       return entryAt(index);
                                                                   });
    const auto best = [&entries](std::string_view key)
    {
        return std::ranges::lower_bound(entries, key, {}, &Entry::code);
    };
    auto entry = best(code);
    uint64_t reading = 0;
    std::vector<Candidate> result;
    std::set<std::wstring, std::less<>> seen;
    for (; entry != entries.end() && result.size() < limit; ++entry)
    {
        const auto item = *entry;
        if (item.code != code)
        {
            break;
        }
        if (!seen.contains(item.word) && boundaries(item) && inCharacterSet(item.word, charset))
        {
            if (result.empty())
            {
                reading = syllables(item.code, item.requiredLetters);
            }
            auto word = std::wstring(item.word);
            seen.insert(word);
            result.push_back({word, item.score, false, {word}});
        }
    }

    if (std::ranges::contains(options.fuzzy, true) && !separators)
    {
        std::string initials(1, code.front());
        for (size_t i = 3; i < 6; ++i)
        {
            if (!options.fuzzy[i])
            {
                continue;
            }
            auto [a, b] = fuzzyPairs[i];
            if (code.starts_with(a))
            {
                initials += b;
            }
            if (code.starts_with(b))
            {
                initials += a;
            }
        }
        const auto exact = result.size();
        for (char initial : initials)
        {
            for (auto it = best(std::string_view(&initial, 1)); it != entries.end(); ++it)
            {
                auto item = *it;
                if (item.code.front() != initial)
                {
                    break;
                }
                if (item.code != code &&
                    fuzzyMatch(code, item.code, syllables(item.code, item.requiredLetters), options) &&
                    boundaries(item) && inCharacterSet(item.word, charset) && seen.emplace(item.word).second)
                {
                    auto word = std::wstring(item.word);
                    result.push_back({word, item.score * 0.8, false, {word}});
                }
            }
        }
        std::ranges::sort(result.begin() + static_cast<ptrdiff_t>(exact), result.end(), std::greater{},
                          &Candidate::score);
    }
    struct Path
    {
        double cost{};
        size_t start{};
        std::wstring_view word;
        uint64_t starts{};
    };
    std::vector<Path> paths;
    const auto makeSentence = [&](size_t end, double score)
    {
        Candidate sentence{L"", score, false, {}};
        for (; end != 0; end = paths[end].start)
        {
            sentence.tokens.emplace_back(paths[end].word);
        }
        std::ranges::reverse(sentence.tokens);
        for (const auto& token : sentence.tokens)
        {
            sentence.text += token;
        }
        return sentence;
    };

    // shortcut: keep one segmented path, expand to a lattice when sentence ranking is needed.
    if (result.empty() && options.compose)
    {
        paths.resize(code.size() + 1);
        for (size_t end = 1; end <= code.size(); ++end)
        {
            for (size_t start = 0; start < end; ++start)
            {
                if (start != 0 && paths[start].word.empty())
                {
                    continue;
                }
                const auto segment = code.substr(start, end - start);
                for (auto found = best(segment); found != entries.end(); ++found)
                {
                    const auto next = *found;
                    if (next.code != segment)
                    {
                        break;
                    }
                    if (!boundaries(next, start))
                    {
                        continue;
                    }
                    if (inCharacterSet(next.word, charset))
                    {
                        if (wordToken(next.word))
                        {
                            const double cost = paths[start].cost + 1.0 + 1.0 / next.score;
                            if (paths[end].word.empty() || cost < paths[end].cost)
                            {
                                paths[end] = {cost, start, next.word,
                                              paths[start].starts |
                                                  (syllables(next.code, next.requiredLetters) << start)};
                            }
                        }
                        break;
                    }
                }
            }
        }
        if (!paths.back().word.empty())
        {
            reading = paths.back().starts;
            auto sentence = makeSentence(code.size(), 60);
            seen.insert(sentence.text);
            result.push_back(std::move(sentence));
        }
    }

    // Offer only prefixes ending at syllable boundaries of the full reading.
    const auto fullCount = result.size();
    for (auto bits = reading & ~uint64_t{1}; options.compose && bits && result.size() < limit;)
    {
        const size_t split = std::bit_width(bits) - 1;
        bits ^= uint64_t{1} << split;
        const auto prefix = code.substr(0, split);
        const auto consumed = split + std::popcount(separators & (~uint64_t{} >> (63 - split)));
        for (auto it = best(prefix); it != entries.end() && result.size() < limit; ++it)
        {
            const auto item = *it;
            if (item.code != prefix)
            {
                break;
            }
            if (wordToken(item.word) && boundaries(item) && inCharacterSet(item.word, charset) &&
                seen.emplace(item.word).second)
            {
                auto word = std::wstring(item.word);
                result.push_back({word, 0, false, {word}});
                result.back().spelling = typed.substr(0, consumed);
            }
        }
        // A repeated final syllable can also be a doubled character absent from the phrase table.
        if (!paths.empty() && paths.back().start == split && std::popcount(reading >> split) == 2)
        {
            const auto tail = code.substr(split);
            const auto half = tail.substr(0, tail.size() / 2);
            if (tail.substr(half.size()) != half || !(reading & (uint64_t{1} << (split + half.size()))))
            {
                continue;
            }
            const auto end = std::min(limit, result.size() + 2 * pageSize);
            for (auto it = best(half); it != entries.end() && result.size() < end; ++it)
            {
                const auto item = *it;
                if (item.code != half)
                {
                    break;
                }
                if (item.word.size() == 1 && wordToken(item.word) && inCharacterSet(item.word, charset))
                {
                    auto sentence = makeSentence(split, 0);
                    sentence.text.append(2, item.word.front());
                    if (seen.insert(sentence.text).second)
                    {
                        sentence.tokens.insert(sentence.tokens.end(), 2, std::wstring(item.word));
                        result.push_back(std::move(sentence));
                    }
                }
            }
        }
    }
    if (result.size() >= limit)
    {
        return result;
    }
    const bool abbreviate = code.size() > 1 && code.size() < 64 &&
                            std::ranges::all_of(code,
                                                [](char ch)
                                                {
                                                    return ch >= 'a' && ch <= 'z';
                                                });
    std::array<uint64_t, 26> typedLetters{};
    if (abbreviate)
    {
        for (size_t i = 0; i < code.size(); ++i)
        {
            typedLetters[code[i] - 'a'] |= uint64_t{1} << i;
        }
        entry = best(code.substr(0, 1));
    }
    const auto matchesAbbreviation = [&](const Entry& item)
    {
        const auto requiredLetters =
            options.shortInitials ? syllables(item.code, item.requiredLetters) : item.requiredLetters;
        if (std::popcount(requiredLetters) > static_cast<int>(code.size()))
        {
            return false;
        }
        uint64_t offsets = 1;
        for (size_t i = 0; i < item.code.size() && offsets; ++i)
        {
            // Each bit marks a reachable offset in the typed code. Finals can be skipped.
            const uint64_t advanced = (offsets & typedLetters[item.code[i] - 'a']) << 1;
            const bool required = (requiredLetters & (uint64_t{1} << i)) != 0;
            offsets = required ? advanced : offsets | advanced;
        }
        return (offsets & (uint64_t{1} << code.size())) != 0;
    };
    struct Completion
    {
        std::wstring_view word;
        double score;
        bool longWord{};
    };
    std::vector<Completion> completions;
    const auto prefix = abbreviate ? code.substr(0, 1) : code;
    for (; entry != entries.end(); ++entry)
    {
        const auto item = *entry;
        if (!item.code.starts_with(prefix))
        {
            break;
        }
        if (item.code.size() <= code.size() || !boundaries(item))
        {
            continue;
        }
        const double score = item.score / (1.0 + double(item.code.size() - code.size()));
        if (abbreviate && options.incomplete && matchesAbbreviation(item))
        {
            if (inCharacterSet(item.word, charset))
            {
                completions.push_back({item.word, 0.03 * score});
            }
        }
        else if (code.size() >= options.longStart && item.word.size() > options.longStart &&
                 inCharacterSet(item.word, charset))
        {
            auto starts = syllables(item.code, item.requiredLetters);
            size_t initials = 0;
            for (auto bits = starts; bits && initials < code.size(); bits &= bits - 1)
            {
                const auto pos = static_cast<size_t>(std::countr_zero(bits));
                if (pos >= item.code.size() || item.code[pos] != code[initials])
                {
                    break;
                }
                ++initials;
            }
            const bool fullPrefix = item.code.starts_with(code);
            const bool longer = (starts >> code.size()) != 0;
            if ((options.longMode != 2 && initials == code.size() && initials < item.word.size()) ||
                (fullPrefix && longer && options.longMode == 0 &&
                 std::popcount(starts & ((uint64_t{1} << code.size()) - 1)) >= options.longStart))
            {
                completions.push_back({item.word, 0.02 * score, true});
            }
            else if (fullPrefix && options.incomplete && !longer)
            {
                completions.push_back({item.word, 0.01 * score});
            }
        }
        else if (item.code.starts_with(code) && options.incomplete && inCharacterSet(item.word, charset))
        {
            completions.push_back({item.word, 0.01 * score});
        }
    }

    Candidate prefixSentence;
    if (options.incomplete && options.autoSplit && !separators && result.empty() && completions.empty() &&
        !paths.empty())
    {
        // Complete the unfinished tail after the longest decoded prefix.
        for (size_t split = code.size() - 1; split > 0; --split)
        {
            if (paths[split].word.empty())
            {
                continue;
            }
            const auto tail = code.substr(split);
            for (auto next = best(tail); next != entries.end(); ++next)
            {
                const auto item = *next;
                if (!item.code.starts_with(tail))
                {
                    break;
                }
                if (wordToken(item.word) && inCharacterSet(item.word, charset))
                {
                    completions.push_back(
                        {item.word, 0.01 * item.score / (1.0 + double(item.code.size() - tail.size()))});
                }
            }
            if (completions.empty())
            {
                continue;
            }
            prefixSentence = makeSentence(split, 0);
            break;
        }
    }

    std::ranges::sort(completions,
                      [](const Completion& left, const Completion& right)
                      {
                          if (left.score != right.score)
                          {
                              return left.score > right.score;
                          }
                          return left.word < right.word;
                      });
    const auto completionStart = result.size();
    for (const auto& [item, score, longWord] : completions)
    {
        auto text = prefixSentence.text;
        text.append(item);
        if (seen.insert(text).second)
        {
            auto tokens = prefixSentence.tokens;
            tokens.emplace_back(item);
            result.push_back({std::move(text), score, false, std::move(tokens), false, longWord});
        }
        if (result.size() == limit)
        {
            break;
        }
    }
    // Keep the first page of whole-code matches (including abbreviations) ahead of prefixes.
    if (fullCount < pageSize && fullCount < completionStart)
    {
        const auto end = std::min(result.size(), completionStart + pageSize - fullCount);
        std::rotate(result.begin() + fullCount, result.begin() + completionStart, result.begin() + end);
    }
    return result;
}

// tools/build_association.py writes sorted UTF-16 words and CSR rows. Word IDs start at one.
struct Association::Ngrams
{
    struct Header
    {
        char magic[8];
        uint32_t words, rows, edges, tokens;
    };
    struct Word
    {
        wchar_t text[8];
        uint32_t count;
        std::wstring_view value() const
        {
            return {text, std::find(std::begin(text), std::end(text), L'\0')};
        }
    };
    struct Row
    {
        uint32_t before, last, offset, total;
        auto key() const
        {
            return std::pair{before, last};
        }
    };
    struct Edge
    {
        uint32_t word, count;
    };
    static_assert(sizeof(Header) == 24 && sizeof(Word) == 20 && sizeof(Row) == 16 && sizeof(Edge) == 8);

    detail::MappedView view;
    std::span<const Word> words;
    std::span<const Row> rows;
    std::span<const Edge> edges;
    double tokens{};

    static std::shared_ptr<const Ngrams> load(const std::filesystem::path& file)
    {
        static std::mutex mutex;
        static std::weak_ptr<const Ngrams> cached;
        std::scoped_lock lock(mutex);
        auto input = openReadOnly(file);
        if (!input)
        {
            return {};
        }
        if (const auto previous = cached.lock(); previous && sameFile(input.get(), previous->view.get_deleter().file))
        {
            return previous;
        }
        auto [mapping, length] = mapReadOnly(std::move(input), sizeof(Header));
        if (!mapping)
        {
            return {};
        }
        const auto* bytes = mapping.get();
        const auto header = readValue<Header>(bytes);
        const uint64_t expected = sizeof(Header) + uint64_t{header.words} * sizeof(Word) +
                                  uint64_t{header.rows} * sizeof(Row) + uint64_t{header.edges} * sizeof(Edge);
        if (std::memcmp(header.magic, "MIMENG01", 8) != 0 || expected != length || !header.tokens || !header.words ||
            !header.rows || header.rows > header.edges)
        {
            return {};
        }
        const auto* words = reinterpret_cast<const Word*>(bytes + sizeof(Header));
        const auto* rows = reinterpret_cast<const Row*>(words + header.words);
        const auto* edges = reinterpret_cast<const Edge*>(rows + header.rows);
        auto table = std::make_shared<Ngrams>();
        table->view = std::move(mapping);
        table->words = {words, header.words};
        table->rows = {rows, header.rows};
        table->edges = {edges, header.edges};
        table->tokens = header.tokens;
        if (table->words.front().value().empty() || !std::ranges::is_sorted(table->words, {}, &Word::value) ||
            !std::ranges::is_sorted(table->rows, {}, &Row::key))
        {
            return {};
        }
        cached = table;
        return table;
    }

    uint32_t id(std::wstring_view text) const
    {
        const auto it = std::ranges::lower_bound(words, text, {}, &Word::value);
        return it != words.end() && it->value() == text ? static_cast<uint32_t>(it - words.begin()) + 1 : 0;
    }

    double lookup(std::wstring_view before, std::wstring_view last, Followers& result) const
    {
        const auto key = std::pair{before.empty() ? 0u : id(before), id(last)};
        if ((!before.empty() && !key.first) || !key.second)
        {
            return 0;
        }
        const auto row = std::ranges::lower_bound(rows, key, {}, &Row::key);
        if (row == rows.end() || row->key() != key)
        {
            return 0;
        }
        const size_t end = row + 1 == rows.end() ? edges.size() : (row + 1)->offset;
        if (end > edges.size() || end <= row->offset || end - row->offset > 32 || row->total > tokens)
        {
            return 0;
        }
        // Validate only the requested row so activation need not fault in every edge.
        uint32_t remaining = row->total;
        for (const auto& edge : edges.subspan(row->offset, end - row->offset))
        {
            if (!edge.word || edge.word > words.size() || !edge.count || edge.count > remaining ||
                !wordToken(words[edge.word - 1].value()))
            {
                result.clear();
                return 0;
            }
            remaining -= edge.count;
            result.emplace(words[edge.word - 1].value(), edge.count);
        }
        return row->total;
    }
};

double Association::Count::effective(int today) const
{
    return decay(value, day, today);
}

void Association::Count::add(double increment, int today)
{
    value = std::min(65535.0, effective(today) + increment);
    day = today;
}

Association::Association(const std::filesystem::path& corpus, std::filesystem::path userFile, unsigned strength,
                         uint8_t dictionarySize)
    : userFile_(std::move(userFile)),
      threshold_(std::array{0.10, 0.05, 0.03, 0.02, 0.30}[strength >= 1 && strength <= 5 ? strength - 1 : 0]),
      limits_(dictionaryLimits(dictionarySize))
{
    if (!corpus.empty())
    {
        auto model = corpus;
        ngrams_ = Ngrams::load(model.replace_extension(L".bin"));
    }
    std::ifstream input(corpus);
    std::string line;
    while (std::getline(input, line))
    {
        std::istringstream row(line);
        std::string field;
        if (!(row >> field))
        {
            continue;
        }
        unsigned frequency = 0;
        const auto end = field.data() + field.size();
        const auto [parsed, error] = std::from_chars(field.data(), end, frequency);
        if (error != std::errc{} || parsed != end || !frequency)
        {
            continue;
        }
        std::vector<std::wstring> words;
        for (std::string text; row >> text;)
        {
            words.push_back(utf16(text));
        }
        if (!std::ranges::all_of(words, wordToken))
        {
            continue;
        }
        std::wstring segment;
        for (size_t i = 0; i < words.size(); ++i)
        {
            background_[words[i]] += frequency;
            backgroundTotal_ += frequency;
            if (i >= 1)
            {
                bigrams_[words[i - 1]][words[i]] += frequency;
            }
            if (i >= 2)
            {
                trigrams_[history(words[i - 2], words[i - 1])][words[i]] += frequency;
                if (segment.size() <= segmentLimit)
                {
                    segments_[segment][words[i]] += frequency;
                }
            }
            if (segment.size() <= segmentLimit)
            {
                segment += words[i];
            }
        }
    }

    if (userFile_.empty())
    {
        return;
    }
    const auto db = openDatabase(userFile_, false);
    if (!db)
    {
        return;
    }
    const auto statement = prepare(db.get(), "SELECT kind,prefix,word,n,day FROM learned");
    if (!statement)
    {
        return;
    }
    const int today = currentDay();
    while (sqlite3_step(statement.get()) == SQLITE_ROW)
    {
        const int kind = sqlite3_column_int(statement.get(), 0);
        auto prefix = columnText(statement.get(), 1);
        auto word = columnText(statement.get(), 2);
        const double count = sqlite3_column_double(statement.get(), 3);
        const int day = sqlite3_column_int(statement.get(), 4);
        if (kind < 0 || kind > 1 || prefix.empty() || userSizes_[kind] >= limits_[kind] ||
            !(count >= 1 && count <= 65535) || day > today || decay(count, day, today) < 1)
        {
            continue;
        }
        if (kind == pairKind && (!wordToken(prefix) || !wordToken(word)))
        {
            continue;
        }
        if (kind == typingKind && (prefix.size() != 16 || (!word.empty() && !wordToken(word))))
        {
            continue;
        }
        users_.emplace(Key{kind, std::move(prefix), std::move(word)}, Count{count, day});
        ++userSizes_[kind];
    }
}

void Association::resetContext()
{
    context_ = {};
    lastCommit_.clear();
    cache_.reset();
}

void Association::trim(UserTable& table, int kind, size_t limit, int today)
{
    std::vector<UserTable::iterator> entries;
    for (auto it = table.lower_bound(Key{kind, {}, {}}); it != table.end() && it->first.kind == kind; ++it)
    {
        entries.push_back(it);
    }
    if (entries.size() <= limit)
    {
        return;
    }
    const auto boundary = entries.begin() + static_cast<ptrdiff_t>(limit);
    std::nth_element(entries.begin(), boundary, entries.end(),
                     [today](auto left, auto right)
                     {
                         return left->second.effective(today) > right->second.effective(today);
                     });
    for (auto it = boundary; it != entries.end(); ++it)
    {
        table.erase(*it);
    }
}

void Association::configure(const InputSettings& settings)
{
    pinyin_ = true;
    options_ = settings;
    limits_ = dictionaryLimits(settings.dictionarySize);
    useUserDictionary(!settings.noUserDictionary);
}

void Association::undoNewWord()
{
    for (const auto& key : newEntries_)
    {
        userSizes_[key.kind] -= users_.erase(key);
        pendingSizes_[key.kind] -= pending_.erase(key);
    }
    newEntries_.clear();
    resetContext();
}

void Association::record(Key key, int today)
{
    const auto kind = key.kind;
    // Give a new hand-built phrase one half-life before decay drops it below one use.
    const bool newPhrase = kind == typingKind && !key.word.empty() && !users_.contains(key);
    auto update = [&](UserTable& table, size_t& size)
    {
        auto [entry, inserted] = table.try_emplace(key);
        entry->second.add(newPhrase ? 2 : 1, today);
        if (!inserted || ++size <= limits_[kind])
        {
            return;
        }
        size = limits_[kind] - 512;
        trim(table, kind, size, today);
    };
    if (options_.undoWord && !users_.contains(key))
    {
        newEntries_.push_back(key);
    }
    update(users_, userSizes_[kind]);
    if (!userFile_.empty())
    {
        update(pending_, pendingSizes_[kind]);
    }
}

void Association::commit(std::wstring_view text, std::string_view code, const std::vector<std::wstring>& words,
                         bool prediction, bool fourCodeFrequency, bool composed)
{
    const int today = currentDay();
    newEntries_.clear();
    if (fourCodeFrequency && !prediction)
    {
        record({typingKind, typingKey(code, text, true), {}}, today);
    }
    const bool learn = options_.frequency != 2 && !(options_.forgetSentences && (composed || words.size() > 1)) &&
                       (!composed || useUserDictionary_);
    const bool remember = learn && !prediction &&
                          (text.size() > 1 ? options_.phraseFrequency : options_.singleFrequency) && !code.empty();
    if (text.empty() || words.empty() || !std::ranges::all_of(words, wordToken) ||
        !std::ranges::all_of(text,
                             [](wchar_t ch)
                             {
                                 return wordToken(std::wstring_view(&ch, 1));
                             }))
    {
        resetContext();
        lastCommit_.assign(text.substr(text.size() - std::min(text.size(), segmentLimit + 1)));
        if (remember && wordToken(text))
        {
            record({typingKind, typingKey(code, text), {}}, today);
        }
        return;
    }
    cache_.reset();
    lastCommit_.assign(text);
    if (remember && wordToken(text))
    {
        if (composed && pinyin_)
        {
            record({typingKind, typingKey(code, {}), std::wstring(text)}, today);
        }
        else
        {
            record({typingKind, typingKey(code, text), {}}, today);
        }
    }
    for (const auto& word : words)
    {
        if (learn && !context_[1].empty())
        {
            record({pairKind, context_[1], word}, today);
        }
        context_[0] = std::move(context_[1]);
        context_[1] = word;
    }
}

std::vector<Association::Ranked> Association::top(const Followers& followers, size_t limit, double predictionMinCount,
                                                  double corpusTotal) const
{
    double total = corpusTotal;
    if (predictionMinCount > 0 && total == 0)
    {
        total = std::accumulate(followers.begin(), followers.end(), 0.0,
                                [](double sum, const auto& row)
                                {
                                    return sum + row.second;
                                });
    }
    std::vector<Ranked> ranked;
    for (const auto& [word, count] : followers)
    {
        if (predictionMinCount > 0)
        {
            if (word == lastCommit_ || count < predictionMinCount || count / total < threshold_)
            {
                continue;
            }
            double background = 0;
            if (corpusTotal > 0)
            {
                const auto id = ngrams_->id(word);
                if (id)
                {
                    background = ngrams_->words[id - 1].count / ngrams_->tokens;
                }
            }
            else if (const auto base = background_.find(word); base != background_.end())
            {
                background = base->second / backgroundTotal_;
            }
            if (count / total < 1.5 * background)
            {
                continue;
            }
        }
        ranked.push_back({word, count});
    }
    const size_t size = std::min(limit, ranked.size());
    std::partial_sort(ranked.begin(), ranked.begin() + static_cast<ptrdiff_t>(size), ranked.end(),
                      [](const Ranked& left, const Ranked& right)
                      {
                          if (left.count != right.count)
                          {
                              return left.count > right.count;
                          }
                          return left.word < right.word;
                      });
    ranked.resize(size);
    return ranked;
}

const Association::ContextCache& Association::query()
{
    const int today = currentDay();
    if (cache_ && cache_->day == today)
    {
        return *cache_;
    }
    auto& cache = cache_.emplace();
    cache.day = today;
    const auto& last = context_[1];
    struct Evidence
    {
        double score{-1e9};
        int order{};
        int sources{};
        bool learned{};
    };
    std::map<std::wstring, Evidence> combined;
    const auto merge =
        [&](const Followers& followers, size_t limit, size_t length, int order, bool user, double corpusTotal = 0)
    {
        for (const auto& row : top(followers, limit, user ? 3.0 : 2.0, corpusTotal))
        {
            // Keep large corpus counts on the same scale as learned and curated pairs.
            const double count = corpusTotal > 16 ? 16 * row.count / corpusTotal : row.count;
            double score = std::log1p(count) + (order == 3 ? 0.25 : 0.0);
            score += length == 1 ? -0.15 : (length == 2 ? -0.07 : 0.0);
            if (user)
            {
                score += 0.60 * (1.0 - std::exp(-row.count / 3.0));
            }
            auto& evidence = combined[row.word];
            ++evidence.sources;
            evidence.score = std::max(evidence.score, score);
            evidence.order = std::max(evidence.order, order);
            evidence.learned |= user;
        }
    };

    const auto lookup = [&](std::wstring_view before, std::wstring_view word, std::vector<Ranked>* rerank)
    {
        const bool pair = before.empty();
        const auto& table = pair ? bigrams_ : trigrams_;
        const auto it = pair ? table.find(word) : table.find(history(before, word));
        Followers mapped;
        double total = 0;
        if (it == table.end())
        {
            total = ngrams_ ? ngrams_->lookup(before, word, mapped) : 0;
            if (total == 0)
            {
                return;
            }
        }
        const auto& followers = it == table.end() ? mapped : it->second;
        if (rerank)
        {
            *rerank = top(followers, pair ? 32 : 4);
        }
        merge(followers, pair ? 8 : 4, before.size() + word.size(), pair ? 2 : 3, false, total);
    };
    if (!last.empty())
    {
        lookup({}, last, &cache.bigrams);
        if (!context_[0].empty())
        {
            lookup(context_[0], last, &cache.trigrams);
        }
    }
    if (combined.empty() && !lastCommit_.empty())
    {
        // Keep one extra code unit so an unbroken segment cut by the window cannot match.
        std::wstring_view segment(lastCommit_);
        segment.remove_prefix(segment.size() - std::min(segment.size(), segmentLimit + 1));
        if (const auto delimiter = segment.find_last_of(segmentDelimiters); delimiter != segment.npos)
        {
            segment.remove_prefix(delimiter + 1);
        }
        if (last.empty() && !segment.empty())
        {
            lookup({}, segment, nullptr);
        }
        if (combined.empty())
        {
            if (const auto it = segments_.find(segment); it != segments_.end())
            {
                merge(it->second, 8, segment.size(), 2, false);
            }
        }
    }
    if (useUserDictionary_ && !last.empty())
    {
        Followers learned;
        for (auto it = users_.lower_bound(Key{pairKind, last, {}});
             it != users_.end() && it->first.kind == pairKind && it->first.prefix == last; ++it)
        {
            const double value = it->second.effective(today);
            if (value >= 1)
            {
                learned.emplace(it->first.word, value);
            }
        }
        cache.learned = top(learned, 32);
        merge(learned, 8, last.size(), 2, true);
    }

    std::vector<std::pair<std::wstring, Evidence>> ranked(combined.begin(), combined.end());
    for (auto& [word, evidence] : ranked)
    {
        evidence.score += 0.05 * (evidence.sources - 1);
    }
    std::ranges::sort(ranked,
                      [](const auto& left, const auto& right)
                      {
                          if (left.second.score != right.second.score)
                          {
                              return left.second.score > right.second.score;
                          }
                          if (left.second.order != right.second.order)
                          {
                              return left.second.order > right.second.order;
                          }
                          return left.first < right.first;
                      });
    if (!ranked.empty())
    {
        const double maximum = ranked.front().second.score;
        for (const auto& [word, evidence] : ranked)
        {
            const double relative = std::exp(evidence.score - maximum);
            if (relative >= threshold_)
            {
                cache.predictions.push_back({word, relative, true, {word}, evidence.learned});
            }
        }
    }
    return cache;
}

const std::vector<Candidate>& Association::predictions()
{
    return query().predictions;
}

void Association::useUserDictionary(bool use)
{
    if (useUserDictionary_ != use)
    {
        useUserDictionary_ = use;
        cache_.reset();
    }
}

void Association::rerank(std::string_view code, std::vector<Candidate>& candidates, size_t firstPage,
                         bool fourCodeFrequency)
{
    if (options_.frequency == 2)
    {
        return;
    }
    const auto& cache = query();
    std::wstring phraseKey;
    if (pinyin_ && useUserDictionary_ && options_.compose && options_.phraseFrequency && userSizes_[typingKind])
    {
        phraseKey = typingKey(code, {});
        for (auto it = users_.lower_bound({typingKind, phraseKey, {}});
             it != users_.end() && it->first.prefix == phraseKey; ++it)
        {
            const auto& word = it->first.word;
            if (word.empty() || it->second.effective(cache.day) < 1 || !inCharacterSet(word, options_.charset))
            {
                continue;
            }
            auto match = std::ranges::find(candidates, word, &Candidate::text);
            if (match == candidates.end())
            {
                candidates.push_back({word, 1, false, {word}});
                match = candidates.end() - 1;
            }
            match->spelling.clear();
            match->custom = true;
        }
    }
    const auto has = [](const auto& list, const std::wstring& word)
    {
        return std::ranges::find(list, word, &Ranked::word) != list.end();
    };
    const auto frequency = [&](const Candidate& candidate, bool fullCode)
    {
        const Key key = pinyin_ && candidate.custom ? Key{typingKind, phraseKey, candidate.text}
                                                    : Key{typingKind, typingKey(code, candidate.text, fullCode), {}};
        if (const auto item = users_.find(key); item != users_.end())
        {
            return item->second.effective(cache.day);
        }
        return 0.0;
    };
    const auto end = candidates.begin() + static_cast<ptrdiff_t>(std::min(firstPage, candidates.size()));
    for (auto it = candidates.begin(); it != end; ++it)
    {
        const auto& word = it->text;
        if (pinyin_ && (word.size() == 1 ? !options_.singleFrequency : !options_.phraseFrequency))
        {
            continue;
        }
        double factor = 1.0;
        if (has(cache.bigrams, word) || has(cache.learned, word))
        {
            factor *= 1.35;
        }
        if (has(cache.trigrams, word))
        {
            factor *= 1.15;
        }
        if (useUserDictionary_ && frequency(*it, false) >= 1)
        {
            factor *= options_.frequency == 0 ? 1.25 : std::min(1.25, 1.0 + 0.05 * frequency(*it, false));
        }
        it->score *= std::min(2.0, factor);
    }
    std::stable_sort(candidates.begin(), end,
                     [](const Candidate& left, const Candidate& right)
                     {
                         if (left.extension != right.extension)
                         {
                             return !left.extension;
                         }
                         return left.score > right.score;
                     });
    if (pinyin_ && options_.pinWords && useUserDictionary_ && userSizes_[typingKind] && !fourCodeFrequency &&
        !candidates.empty())
    {
        double highest = options_.frequency == 0 ? 0.0 : 2.0;
        auto best = candidates.begin();
        for (auto it = candidates.begin(); it != candidates.end(); ++it)
        {
            if (it->text.size() == 1 ? !options_.singleFrequency : !options_.phraseFrequency)
            {
                continue;
            }
            if (auto count = frequency(*it, false); count > highest)
            {
                highest = count;
                best = it;
            }
        }
        std::rotate(candidates.begin(), best, best + 1);
    }
    if (fourCodeFrequency && useUserDictionary_)
    {
        std::stable_sort(candidates.begin(), candidates.end(),
                         [&](const Candidate& left, const Candidate& right)
                         {
                             return frequency(left, true) > frequency(right, true);
                         });
    }
}

bool Association::save()
{
    if (userFile_.empty() || pending_.empty())
    {
        return true;
    }
    std::error_code error;
    std::filesystem::create_directories(userFile_.parent_path(), error);
    if (error)
    {
        return false;
    }
    const auto db = openDatabase(userFile_, true);
    if (!db ||
        !exec(db.get(), "CREATE TABLE IF NOT EXISTS learned(kind INTEGER,prefix TEXT,word TEXT,"
                        "n REAL,day INTEGER,PRIMARY KEY(kind,prefix,word)) WITHOUT ROWID") ||
        !exec(db.get(), "BEGIN IMMEDIATE"))
    {
        return false;
    }

    const int today = currentDay();
    if (sqlite3_create_function_v2(
            db.get(), "effective", 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC, const_cast<int*>(&today),
            [](sqlite3_context* ctx, int, sqlite3_value** values)
            {
                const int now = *static_cast<const int*>(sqlite3_user_data(ctx));
                sqlite3_result_double(ctx, decay(sqlite3_value_double(values[0]), sqlite3_value_int(values[1]), now));
            },
            nullptr, nullptr, nullptr) != SQLITE_OK)
    {
        return false;
    }

    auto write = prepare(db.get(), "INSERT INTO learned VALUES(?,?,?,?,?) ON CONFLICT(kind,prefix,word) "
                                   "DO UPDATE SET n=min(65535,effective(n,day)+excluded.n),day=excluded.day");
    if (!write)
    {
        return false;
    }
    for (const auto& [key, count] : pending_)
    {
        const double increment = count.effective(today);
        if (increment < 1)
        {
            continue;
        }
        if (sqlite3_bind_int(write.get(), 1, key.kind) != SQLITE_OK ||
            sqlite3_bind_text16(write.get(), 2, key.prefix.c_str(), -1, SQLITE_STATIC) != SQLITE_OK ||
            sqlite3_bind_text16(write.get(), 3, key.word.c_str(), -1, SQLITE_STATIC) != SQLITE_OK ||
            sqlite3_bind_double(write.get(), 4, increment) != SQLITE_OK ||
            sqlite3_bind_int(write.get(), 5, today) != SQLITE_OK || sqlite3_step(write.get()) != SQLITE_DONE ||
            sqlite3_reset(write.get()) != SQLITE_OK)
        {
            return false;
        }
    }
    write.reset();
    if (!exec(db.get(), "DELETE FROM learned WHERE effective(n,day)<1;"))
    {
        return false;
    }
    for (size_t kind = 0; kind < limits_.size(); ++kind)
    {
        if (limits_[kind] == SIZE_MAX)
        {
            continue;
        }
        auto sql = std::format(
            "DELETE FROM learned WHERE (kind,prefix,word) IN "
            "(SELECT kind,prefix,word FROM learned WHERE kind={} ORDER BY effective(n,day) DESC LIMIT -1 OFFSET {})",
            kind, limits_[kind]);
        if (!exec(db.get(), sql.c_str()))
        {
            return false;
        }
    }
    if (!exec(db.get(), "COMMIT"))
    {
        return false;
    }
    pending_.clear();
    pendingSizes_ = {};
    return true;
}

} // namespace ime
