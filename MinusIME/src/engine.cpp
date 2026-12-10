#include "engine.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <numeric>
#include <ranges>
#include <set>
#include <sstream>
#include <tuple>
#include <unordered_map>

namespace ime
{
namespace
{

constexpr int pairKind = 0;
constexpr int typingKind = 1;
constexpr std::array<size_t, 2> limits{50'000, 20'000};
constexpr size_t segmentLimit = 100;
constexpr std::wstring_view segmentDelimiters = L"。！？；，、：…!?;,.: \t\r\n";

constexpr std::array dictionaryMagic{'M', 'I', 'M', 'E', 'D', 'I', 'C', '1'};

struct DictionaryHeader
{
    std::array<char, 8> magic;
    uint32_t scheme;
    uint32_t count;
};

struct DictionaryRecord
{
    uint64_t requiredLetters;
    double score;
    uint32_t codeOffset;
    uint32_t wordOffset;
    uint32_t codeLength;
    uint32_t wordLength;
};

static_assert(sizeof(DictionaryHeader) == 16 && sizeof(DictionaryRecord) == 32 && sizeof(wchar_t) == 2);

DictionaryRecord readRecord(const char* bytes, size_t index)
{
    DictionaryRecord record;
    std::memcpy(&record, bytes + sizeof(DictionaryHeader) + index * sizeof(record), sizeof(record));
    return record;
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

struct SourceEntry
{
    std::string code;
    std::wstring word;
    double score;
    uint64_t requiredLetters;
};

std::pair<std::string, uint64_t> encodePinyin(std::string_view code)
{
    uint64_t requiredLetters = 0;
    std::string joined;
    for (const auto syllable : code | std::views::split(' '))
    {
        const std::string_view part(syllable);
        if (part.empty())
        {
            continue;
        }
        if (joined.size() + part.size() > 64)
        {
            joined.clear();
            break;
        }
        requiredLetters |= uint64_t{1} << joined.size();
        if (part.starts_with("zh") || part.starts_with("ch") || part.starts_with("sh"))
        {
            requiredLetters |= uint64_t{1} << (joined.size() + 1);
        }
        joined.append(part);
    }
    return {std::move(joined), requiredLetters};
}

std::string encodeWubi(std::wstring_view word, const std::unordered_map<std::wstring_view, std::string_view>& codes)
{
    std::array<std::string_view, 4> stems;
    size_t count = 0;
    for (size_t i = 0; i < word.size();)
    {
        const size_t units = IS_HIGH_SURROGATE(word[i]) ? 2 : 1;
        const auto found = codes.find(word.substr(i, units));
        if (found == codes.end() || found->second.empty())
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
    constexpr auto maxSize = std::numeric_limits<uint32_t>::max();
    if (entries.empty() || entries.size() > (maxSize - sizeof(DictionaryHeader)) / sizeof(DictionaryRecord))
    {
        return false;
    }
    const DictionaryHeader header{dictionaryMagic, static_cast<uint32_t>(scheme),
                                  static_cast<uint32_t>(entries.size())};
    const auto textOffset = sizeof(header) + entries.size() * sizeof(DictionaryRecord);
    std::string text;
    std::vector<DictionaryRecord> records;
    records.reserve(entries.size());
    for (const auto& entry : entries)
    {
        const size_t wordBytes = entry.word.size() * sizeof(wchar_t);
        const size_t padding = entry.code.size() % alignof(wchar_t);
        if (entry.code.size() + padding + wordBytes > maxSize - textOffset - text.size())
        {
            return false;
        }
        const auto codeOffset = static_cast<uint32_t>(textOffset + text.size());
        text.append(entry.code).append(padding, '\0');
        const auto wordOffset = static_cast<uint32_t>(textOffset + text.size());
        text.append(reinterpret_cast<const char*>(entry.word.data()), wordBytes);
        records.push_back({entry.requiredLetters, entry.score, codeOffset, wordOffset,
                           static_cast<uint32_t>(entry.code.size()), static_cast<uint32_t>(entry.word.size())});
    }
    std::ofstream output(destination, std::ios::binary);
    output.write(reinterpret_cast<const char*>(&header), sizeof(header));
    output.write(reinterpret_cast<const char*>(records.data()), records.size() * sizeof(DictionaryRecord));
    output.write(text.data(), text.size());
    output.close();
    return static_cast<bool>(output);
}

} // namespace

bool Dictionary::compile(const std::filesystem::path& source, const std::filesystem::path& destination, Scheme scheme,
                         SourceFormat format)
{
    std::vector<SourceEntry> entries;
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
        uint64_t requiredLetters = 0;
        if (scheme == Scheme::Pinyin)
        {
            if (format != SourceFormat::Rime)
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
            auto [joined, letters] = encodePinyin(code);
            code = std::move(joined);
            requiredLetters = letters;
        }
        if (!validCode(code))
        {
            continue;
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
                    constexpr unsigned priorityLevels = 1u << 11;
                    if (weight >= priorityLevels)
                    {
                        continue;
                    }
                    weight = priorityLevels - weight;
                }
            }
        }
        entries.push_back({std::move(code), std::move(word), 1.0 + std::log1p(weight), requiredLetters});
    }
    return !input.bad() && writeDictionary(entries, destination, scheme);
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
        auto [code, letters] = encodePinyin(pinyin);
        if (!validCode(code) || word.empty() || word.size() > 64)
        {
            return false;
        }
        entries.push_back({std::move(code), word, 1.0, letters});
    }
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

void Dictionary::Unmap::operator()(const void* view) const noexcept
{
    UnmapViewOfFile(view);
    CloseHandle(file);
}

std::shared_ptr<const Dictionary> Dictionary::load(const std::filesystem::path& file, Scheme scheme,
                                                   std::shared_ptr<const Dictionary> previous)
{
    const HANDLE raw = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE)
    {
        return {};
    }
    std::unique_ptr<void, decltype(&CloseHandle)> input(raw, CloseHandle);
    if (previous && previous->scheme_ == scheme)
    {
        BY_HANDLE_FILE_INFORMATION currentFile{}, previousFile{};
        if (GetFileInformationByHandle(input.get(), &currentFile) &&
            GetFileInformationByHandle(previous->view_.get_deleter().file, &previousFile) &&
            currentFile.dwVolumeSerialNumber == previousFile.dwVolumeSerialNumber &&
            currentFile.nFileIndexHigh == previousFile.nFileIndexHigh &&
            currentFile.nFileIndexLow == previousFile.nFileIndexLow)
        {
            return previous;
        }
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(input.get(), &size) || size.QuadPart < static_cast<LONGLONG>(sizeof(DictionaryHeader)) ||
        size.QuadPart > std::numeric_limits<uint32_t>::max())
    {
        return {};
    }
    const std::unique_ptr<void, decltype(&CloseHandle)> mapping(
        CreateFileMappingW(input.get(), nullptr, PAGE_READONLY, 0, 0, nullptr), CloseHandle);
    if (!mapping)
    {
        return {};
    }
    const auto* bytes = static_cast<const char*>(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    if (!bytes)
    {
        return {};
    }
    std::unique_ptr<const void, Unmap> view(bytes, Unmap{input.release()});
    DictionaryHeader header;
    std::memcpy(&header, bytes, sizeof(header));
    const auto length = static_cast<size_t>(size.QuadPart);
    if (header.magic != dictionaryMagic || header.scheme != static_cast<uint32_t>(scheme) || !header.count ||
        header.count > (length - sizeof(header)) / sizeof(DictionaryRecord))
    {
        return {};
    }
    const auto textOffset = sizeof(header) + header.count * sizeof(DictionaryRecord);
    const auto fits = [textOffset, length](size_t offset, size_t count)
    {
        return offset >= textOffset && offset <= length && count <= length - offset;
    };
    std::string_view previousCode;
    for (size_t i = 0; i < header.count; ++i)
    {
        const auto record = readRecord(bytes, i);
        if (!fits(record.codeOffset, record.codeLength) || record.wordLength == 0 || record.wordLength > 64 ||
            record.wordOffset % alignof(wchar_t) || !fits(record.wordOffset, record.wordLength * sizeof(wchar_t)) ||
            !std::isfinite(record.score) || record.score <= 0)
        {
            return {};
        }
        const std::string_view code(bytes + record.codeOffset, record.codeLength);
        if (!validCode(code) || code < previousCode)
        {
            return {};
        }
        previousCode = code;
    }
    auto dictionary = std::make_shared<Dictionary>();
    dictionary->view_ = std::move(view);
    dictionary->count_ = header.count;
    dictionary->scheme_ = scheme;
    return dictionary;
}

Dictionary::Entry Dictionary::entryAt(size_t index) const
{
    const auto* bytes = static_cast<const char*>(view_.get());
    const auto record = readRecord(bytes, index);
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
    BOOL usedDefault = FALSE;
    return WideCharToMultiByte(charset == CharacterSet::GB2312 ? 20936 : 936, WC_NO_BEST_FIT_CHARS, text.data(),
                               static_cast<int>(text.size()), nullptr, 0, nullptr, &usedDefault) != 0 &&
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

std::vector<Candidate> Dictionary::decode(std::string_view code, CharacterSet charset) const
{
    if (code.empty() || code.size() > 64)
    {
        return {};
    }
    constexpr size_t limit = 60;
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
    std::vector<Candidate> result;
    std::set<std::wstring, std::less<>> seen;
    for (; entry != entries.end() && result.size() < limit; ++entry)
    {
        const auto item = *entry;
        if (item.code != code)
        {
            break;
        }
        if (!seen.contains(item.word) && inCharacterSet(item.word, charset))
        {
            auto word = std::wstring(item.word);
            seen.insert(word);
            result.push_back({word, item.score, false, {word}});
        }
    }

    struct Path
    {
        double cost{};
        size_t start{};
        std::wstring_view word;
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
    if (result.empty() && scheme_ == Scheme::Pinyin)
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
                    if (inCharacterSet(next.word, charset))
                    {
                        if (wordToken(next.word))
                        {
                            const double cost = paths[start].cost + 1.0 + 1.0 / next.score;
                            if (paths[end].word.empty() || cost < paths[end].cost)
                            {
                                paths[end] = {cost, start, next.word};
                            }
                        }
                        break;
                    }
                }
            }
        }
        if (!paths.back().word.empty())
        {
            auto sentence = makeSentence(code.size(), 60);
            seen.insert(sentence.text);
            result.push_back(std::move(sentence));
        }
    }

    if (result.size() == limit)
    {
        return result;
    }
    const bool abbreviate = scheme_ == Scheme::Pinyin && code.size() > 1 && code.size() < 64 &&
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
        if (std::popcount(item.requiredLetters) > static_cast<int>(code.size()))
        {
            return false;
        }
        uint64_t offsets = 1;
        for (size_t i = 0; i < item.code.size() && offsets; ++i)
        {
            // Each bit marks a reachable offset in the typed code. Finals can be skipped.
            const uint64_t advanced = (offsets & typedLetters[item.code[i] - 'a']) << 1;
            const bool required = (item.requiredLetters & (uint64_t{1} << i)) != 0;
            offsets = required ? advanced : offsets | advanced;
        }
        return (offsets & (uint64_t{1} << code.size())) != 0;
    };
    struct Completion
    {
        std::wstring_view word;
        double score;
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
        if (item.code.size() <= code.size())
        {
            continue;
        }
        const double score = item.score / (1.0 + double(item.code.size() - code.size()));
        if (abbreviate && matchesAbbreviation(item))
        {
            if (inCharacterSet(item.word, charset))
            {
                completions.push_back({item.word, 0.03 * score});
            }
        }
        else if (item.code.starts_with(code) && inCharacterSet(item.word, charset))
        {
            completions.push_back({item.word, 0.01 * score});
        }
    }

    Candidate prefixSentence;
    if (result.empty() && completions.empty() && !paths.empty())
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
    for (const auto& [item, score] : completions)
    {
        auto text = prefixSentence.text;
        text.append(item);
        if (seen.insert(text).second)
        {
            auto tokens = prefixSentence.tokens;
            tokens.emplace_back(item);
            result.push_back({std::move(text), score, false, std::move(tokens)});
        }
        if (result.size() == limit)
        {
            break;
        }
    }
    return result;
}

double Association::Count::effective(int today) const
{
    return decay(value, day, today);
}

void Association::Count::add(double increment, int today)
{
    value = std::min(65535.0, effective(today) + increment);
    day = today;
}

Association::Association(const std::filesystem::path& corpus, std::filesystem::path userFile, unsigned strength)
    : userFile_(std::move(userFile)),
      threshold_(std::array{0.10, 0.05, 0.03, 0.02, 0.30}[strength >= 1 && strength <= 5 ? strength - 1 : 0])
{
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
        if (kind < 0 || kind > 1 || prefix.empty() || userSizes_[kind] >= limits[kind] ||
            !(count >= 1 && count <= 65535) || day > today || decay(count, day, today) < 1)
        {
            continue;
        }
        if (kind == pairKind && (!wordToken(prefix) || !wordToken(word)))
        {
            continue;
        }
        if (kind == typingKind && (prefix.size() != 16 || !word.empty()))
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

void Association::record(Key key, int today)
{
    const auto kind = key.kind;
    auto update = [&](UserTable& table, size_t& size)
    {
        auto [entry, inserted] = table.try_emplace(key);
        entry->second.add(1, today);
        if (!inserted || ++size <= limits[kind])
        {
            return;
        }
        size = limits[kind] - 512;
        trim(table, kind, size, today);
    };
    update(users_, userSizes_[kind]);
    if (!userFile_.empty())
    {
        update(pending_, pendingSizes_[kind]);
    }
}

void Association::commit(std::wstring_view text, std::string_view code, const std::vector<std::wstring>& words,
                         bool prediction, bool fourCodeFrequency)
{
    const int today = currentDay();
    if (fourCodeFrequency && !prediction)
    {
        record({typingKind, typingKey(code, text, true), {}}, today);
    }
    const bool remember = !prediction && text.size() > 1 && !code.empty();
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
    for (const auto& word : words)
    {
        if (!context_[1].empty())
        {
            record({pairKind, context_[1], word}, today);
        }
        if (remember && word.size() > 1)
        {
            record({typingKind, typingKey(code, word), {}}, today);
        }
        context_[0] = std::move(context_[1]);
        context_[1] = word;
    }
}

std::vector<Association::Ranked> Association::top(const Followers& followers, size_t limit,
                                                  double predictionMinCount) const
{
    const double total = predictionMinCount > 0 ? std::accumulate(followers.begin(), followers.end(), 0.0,
                                                                  [](double sum, const auto& row)
                                                                  {
                                                                      return sum + row.second;
                                                                  })
                                                : 0.0;
    std::vector<Ranked> ranked;
    for (const auto& [word, count] : followers)
    {
        if (predictionMinCount > 0)
        {
            if (word == lastCommit_ || count < predictionMinCount || count / total < threshold_)
            {
                continue;
            }
            const auto base = background_.find(word);
            if (base != background_.end() && count / total < 1.5 * (base->second / backgroundTotal_))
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
    const auto merge = [&](const Followers& followers, size_t limit, size_t length, int order, bool user)
    {
        for (const auto& row : top(followers, limit, user ? 3.0 : 2.0))
        {
            double score = std::log1p(row.count) + (order == 3 ? 0.25 : 0.0);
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

    if (const auto it = bigrams_.find(last); it != bigrams_.end())
    {
        cache.bigrams = top(it->second, 32);
        merge(it->second, 8, last.size(), 2, false);
    }
    if (!context_[0].empty())
    {
        if (const auto it = trigrams_.find(history(context_[0], last)); it != trigrams_.end())
        {
            cache.trigrams = top(it->second, 4);
            merge(it->second, 4, context_[0].size() + last.size(), 3, false);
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
        if (last.empty())
        {
            if (const auto it = bigrams_.find(segment); it != bigrams_.end())
            {
                merge(it->second, 8, segment.size(), 2, false);
            }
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
    const auto& cache = query();
    const auto has = [](const auto& list, const std::wstring& word)
    {
        return std::ranges::find(list, word, &Ranked::word) != list.end();
    };
    const auto frequency = [&](const Candidate& candidate, bool fullCode)
    {
        if (const auto item = users_.find({typingKind, typingKey(code, candidate.text, fullCode), {}});
            item != users_.end())
        {
            return item->second.effective(cache.day);
        }
        return 0.0;
    };
    const auto end = candidates.begin() + static_cast<ptrdiff_t>(std::min(firstPage, candidates.size()));
    for (auto it = candidates.begin(); it != end; ++it)
    {
        const auto& word = it->text;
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
            factor *= 1.25;
        }
        it->score *= std::min(2.0, factor);
    }
    std::stable_sort(candidates.begin(), end,
                     [](const Candidate& left, const Candidate& right)
                     {
                         return left.score > right.score;
                     });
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
    if (!exec(
            db.get(),
            "DELETE FROM learned WHERE effective(n,day)<1;"
            "DELETE FROM learned WHERE (kind,prefix,word) IN "
            "(SELECT kind,prefix,word FROM learned WHERE kind=0 ORDER BY effective(n,day) DESC LIMIT -1 OFFSET 50000);"
            "DELETE FROM learned WHERE (kind,prefix,word) IN "
            "(SELECT kind,prefix,word FROM learned WHERE kind=1 ORDER BY effective(n,day) DESC LIMIT -1 OFFSET 20000);"
            "COMMIT"))
    {
        return false;
    }
    pending_.clear();
    pendingSizes_ = {};
    return true;
}

} // namespace ime
