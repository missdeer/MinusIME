#include "wubi.h"

#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <limits>
#include <ranges>
#include <unordered_set>

namespace ime
{
namespace
{
namespace fs = std::filesystem;

bool single(std::wstring_view text)
{
    return text.size() == 1 || (text.size() == 2 && IS_SURROGATE_PAIR(text[0], text[1]));
}

bool symbol(std::wstring_view text)
{
    // Skip prefixes such as U in U盘, keeping units like nm and labels like (符号)z as symbols.
    while (!text.empty() && text.front() < 128 && std::iswalnum(text.front()))
    {
        text.remove_prefix(1);
    }
    if (text.empty())
    {
        return true;
    }
    const auto c = text.front();
    return !(c >= 0x3400 && c <= 0x9fff) && !(c >= 0xf900 && c <= 0xfaff) && !(c >= 0xd840 && c <= 0xd88f) &&
           c != L'〇';
}

bool valid(std::string_view code)
{
    return !code.empty() && code.size() <= 4 && code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == code.npos;
}

constexpr size_t maxFile = 32 * 1024 * 1024;
bool readRows(const fs::path& path, auto add)
{
    if (fs::file_size(path) > maxFile)
    {
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    std::string line;
    size_t bytes = 0;
    while (std::getline(input, line))
    {
        bytes += line.size() + 1;
        if (bytes > maxFile || line.size() > 300)
        {
            return false;
        }
        if (line.starts_with("\xef\xbb\xbf"))
        {
            line.erase(0, 3);
        }
        if (line.ends_with('\r'))
        {
            line.pop_back();
        }
        if (line.empty())
        {
            continue;
        }
        auto split = line.find('\t');
        const auto text = line.substr(0, split);
        const auto code = split == line.npos ? std::string{} : line.substr(split + 1);
        wchar_t buffer[64];
        const auto size =
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), buffer, 64);
        std::wstring word(buffer, size);
        if (!size ||
            std::ranges::any_of(word,
                                [](wchar_t c)
                                {
                                    return c < L' ';
                                }) ||
            !add(code, word))
        {
            return false;
        }
    }
    return input.eof() && !input.bad();
}

void append(std::string& bytes, std::wstring_view word, std::string_view code = {})
{
    char text[256];
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, word.data(), static_cast<int>(word.size()), text,
                                      256, nullptr, nullptr);
    if (!n || bytes.size() + n + code.size() + 2 > maxFile)
    {
        throw std::runtime_error("Invalid or oversized Wubi list");
    }
    bytes.append(text, n);
    if (!code.empty())
    {
        bytes.append("\t").append(code);
    }
    bytes += '\n';
}

bool publish(const fs::path& file, const std::string& bytes, bool replace)
{
    const fs::path tmp = file.native() + L".tmp";
    HANDLE handle = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    DWORD written{};
    const bool ok = WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                    written == bytes.size() && FlushFileBuffers(handle);
    if (CloseHandle(handle) && ok && MoveFileExW(tmp.c_str(), file.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0))
    {
        return true;
    }
    DeleteFileW(tmp.c_str());
    return false;
}
} // namespace

WubiTable::WubiTable(const Dictionary& dictionary, fs::path file) : dictionary_(dictionary), file_(std::move(file))
{
    reload();
}

bool WubiTable::reload()
try
{
    if (file_.empty())
    {
        return true;
    }
    const auto time = fs::exists(file_) ? fs::last_write_time(file_) : fs::file_time_type{};
    if (time == modified_)
    {
        return true;
    }
    Changes next;
    if (time != fs::file_time_type{} &&
        !readRows(file_,
                  [&](std::string key, const std::wstring& word)
                  {
                      if (key.empty())
                      {
                          return false;
                      }
                      const auto kind = key.front();
                      key.erase(0, 1);
                      if (kind == 'C' && key.empty() && single(word) && !symbol(word))
                      {
                          next.common.insert(word);
                      }
                      else if (kind == 'D' && key.empty() && word == L"words")
                      {
                          next.hideWords = true;
                      }
                      else if (kind == 'D' && key.empty() && word == L"symbols")
                      {
                          next.hideSymbols = true;
                      }
                      else if (valid(key) && (kind == 'W' || kind == 'T' || kind == 'M'))
                      {
                          auto& rows = (kind == 'W' ? next.words : kind == 'T' ? next.triple : next.manual)[key];
                          if (kind == 'T' && (key.size() != 2 || !single(word) || symbol(word) || rows.size() >= 3))
                          {
                              return false;
                          }
                          if (kind == 'W' && single(word) && !symbol(word))
                          {
                              return false;
                          }
                          if (rows.size() >= 1024)
                          {
                              return false;
                          }
                          rows.push_back(word);
                      }
                      else
                      {
                          return false;
                      }
                      return true;
                  }))
    {
        return false;
    }
    changes_ = std::move(next);
    modified_ = time;
    return true;
}
catch (...)
{
    return false;
}

bool WubiTable::save(Changes next)
try
{
    if (file_.empty())
    {
        return false;
    }
    fs::create_directories(file_.parent_path());
    std::string bytes;
    if (next.hideWords)
    {
        append(bytes, L"words", "D");
    }
    if (next.hideSymbols)
    {
        append(bytes, L"symbols", "D");
    }
    for (const auto& word : next.common)
    {
        append(bytes, word, "C");
    }
    const auto write = [&](const Words& rows, char tag)
    {
        for (const auto& [code, words] : rows)
        {
            for (const auto& word : words)
            {
                append(bytes, word, tag + code);
            }
        }
    };
    write(next.words, 'W');
    write(next.triple, 'T');
    write(next.manual, 'M');
    // Serialize writers and reject stale dialog snapshots.
    HANDLE lock = CreateFileW((file_.native() + L".lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    std::unique_ptr<void, decltype(&CloseHandle)> guard(lock, CloseHandle);
    if ((fs::exists(file_) ? fs::last_write_time(file_) : fs::file_time_type{}) != modified_ ||
        !publish(file_, bytes, true))
    {
        return false;
    }
    changes_ = std::move(next);
    modified_ = fs::last_write_time(file_);
    return true;
}
catch (...)
{
    return false;
}

bool WubiTable::importList(WubiList list, const fs::path& source)
try
{
    Changes next = changes_;
    if (list == WubiList::Common)
    {
        next.common.clear();
    }
    if (list == WubiList::Triple)
    {
        next.triple.clear();
    }
    bool any = false;
    if (!readRows(source,
                  [&](const std::string& code, const std::wstring& word)
                  {
                      any = true;
                      if (list == WubiList::Common)
                      {
                          if (!code.empty() || !single(word) || symbol(word))
                          {
                              return false;
                          }
                          next.common.insert(word);
                          return true;
                      }
                      if (!valid(code))
                      {
                          return false;
                      }
                      if (list == WubiList::Triple && (code.size() != 2 || !single(word) || symbol(word)))
                      {
                          return false;
                      }
                      if (list == WubiList::Words && single(word) && !symbol(word))
                      {
                          return false;
                      }
                      auto& words = (list == WubiList::Triple ? next.triple : next.words)[code];
                      if (!std::ranges::contains(words, word))
                      {
                          if (words.size() >= (list == WubiList::Triple ? 3u : 1024u))
                          {
                              return false;
                          }
                          words.push_back(word);
                      }
                      return true;
                  }) ||
        !any)
    {
        return false;
    }
    return save(std::move(next));
}
catch (...)
{
    return false;
}

bool WubiTable::remove(bool symbols)
{
    auto next = changes_;
    (symbols ? next.hideSymbols : next.hideWords) = true;
    for (auto& [code, words] : next.words)
    {
        std::erase_if(words,
                      [=](const auto& word)
                      {
                          return symbol(word) == symbols;
                      });
    }
    for (auto& [code, words] : next.manual)
    {
        std::erase_if(words,
                      [=](const auto& word)
                      {
                          return symbols ? symbol(word) : !single(word) && !symbol(word);
                      });
    }
    return save(std::move(next));
}

bool WubiTable::restore()
{
    auto next = changes_;
    next.hideWords = next.hideSymbols = false;
    return save(std::move(next));
}

bool WubiTable::promote(std::string_view code, const std::vector<Candidate>& candidates, size_t index, bool one)
{
    if (!valid(code) || index >= candidates.size() || candidates[index].spelling != code)
    {
        return false;
    }
    auto next = changes_;
    auto& order = next.manual[std::string(code)];
    order.clear();
    for (const auto& item : candidates)
    {
        if (item.spelling == code)
        {
            order.push_back(item.text);
        }
    }
    const auto it = std::ranges::find(order, candidates[index].text);
    if (it == order.begin() || it == order.end())
    {
        return false;
    }
    std::rotate(one ? it - 1 : order.begin(), it, it + 1);
    return save(std::move(next));
}

template <class F>
void WubiTable::visit(std::string_view prefix, bool complete, F action, const Dictionary* extension) const
{
    const auto& dictionary = extension ? *extension : dictionary_;
    const auto indices = std::views::iota(size_t{}, dictionary.count_);
    const auto begin = std::ranges::lower_bound(indices, prefix, {},
                                                [&](size_t i)
                                                {
                                                    return dictionary.entryAt(i).code;
                                                });
    for (auto it = begin; it != indices.end(); ++it)
    {
        const auto row = dictionary.entryAt(*it);
        if (complete ? !row.code.starts_with(prefix) : row.code != prefix)
        {
            break;
        }
        if (symbol(row.word) ? changes_.hideSymbols : changes_.hideWords && !single(row.word))
        {
            continue;
        }
        action(row.code, row.word, row.score, false);
    }
    if (extension)
    {
        return;
    }
    for (auto it = changes_.words.lower_bound(prefix); it != changes_.words.end(); ++it)
    {
        if (complete ? !it->first.starts_with(prefix) : it->first != prefix)
        {
            break;
        }
        for (const auto& word : it->second)
        {
            action(it->first, word, 1.0, true);
        }
    }
}

bool WubiTable::included(std::wstring_view word, CharacterSet charset) const
{
    return charset == CharacterSet::Common && !changes_.common.empty() ? changes_.common.contains(word)
                                                                       : inCharacterSet(word, charset);
}

const WubiTable::Words& WubiTable::triples() const
{
    if (!changes_.triple.empty())
    {
        return changes_.triple;
    }
    if (!generated_.empty())
    {
        return generated_;
    }
    // Keep existing two-key characters first, then fill vacant slots by frequency.
    std::map<std::string, std::vector<std::pair<double, std::wstring_view>>> groups;
    for (size_t i = 0; i < dictionary_.count_; ++i)
    {
        const auto row = dictionary_.entryAt(i);
        if (row.code.size() >= 2 && single(row.word) && !symbol(row.word))
        {
            groups[std::string(row.code.substr(0, 2))].emplace_back(
                row.code.size() == 2 ? std::numeric_limits<double>::max() : row.score, row.word);
        }
    }
    for (auto& [code, items] : groups)
    {
        std::stable_sort(items.begin(), items.end(),
                         [](auto a, auto b)
                         {
                             return a.first > b.first;
                         });
        auto& words = generated_[code];
        for (auto [score, word] : items)
        {
            if (!std::ranges::contains(words, word))
            {
                words.emplace_back(word);
            }
            if (words.size() == 3)
            {
                break;
            }
        }
    }
    return generated_;
}

bool WubiTable::exportList(WubiList list, const fs::path& destination) const
try
{
    std::string bytes;
    if (list == WubiList::Triple)
    {
        for (const auto& [code, words] : triples())
        {
            for (const auto& word : words)
            {
                append(bytes, word, code);
            }
        }
    }
    else
    {
        std::set<std::pair<std::string, std::wstring>> rows;
        if (list == WubiList::Common && !changes_.common.empty())
        {
            for (const auto& word : changes_.common)
            {
                append(bytes, word);
            }
        }
        else
        {
            visit("", true,
                  [&](std::string_view code, std::wstring_view word, double, bool)
                  {
                      if (list == WubiList::Common)
                      {
                          if (single(word) && !symbol(word) && included(word, CharacterSet::Common))
                          {
                              rows.emplace("", word);
                          }
                      }
                      else if (!single(word) || symbol(word))
                      {
                          rows.emplace(code, word);
                      }
                  });
            for (const auto& [code, word] : rows)
            {
                append(bytes, word, code);
            }
        }
    }
    return publish(destination, bytes, false);
}
catch (...)
{
    return false;
}

WubiStats WubiTable::stats(CharacterSet charset) const
{
    WubiStats s;
    std::unordered_set<std::string_view> chars, phrases, all;
    std::set<std::pair<std::string_view, std::wstring_view>> seen;
    visit("", true,
          [&](std::string_view code, std::wstring_view word, double, bool)
          {
              if (symbol(word) || !seen.emplace(code, word).second)
              {
                  return;
              }
              if (single(word))
              {
                  if (!included(word, charset))
                  {
                      return;
                  }
                  ++s.characters;
                  chars.insert(code);
              }
              else
              {
                  ++s.phrases;
                  phrases.insert(code);
              }
              all.insert(code);
          });
    s.codes = all.size();
    s.characterCodes = chars.size();
    s.phraseCodes = phrases.size();
    return s;
}

std::vector<Candidate> WubiTable::decode(std::string_view code, CharacterSet charset, const InputSettings& options,
                                         const Dictionary* extension) const
{
    if (code.empty() || !valid(code))
    {
        return {};
    }
    struct Match
    {
        std::string_view code;
        std::wstring_view word;
        double score;
        bool custom;
        bool extension{};
    };
    std::vector<Match> matches;
    const bool triple = options.triple && code.size() == 2;
    const auto& table = triple ? triples() : changes_.triple;
    const auto replacement = table.find(code);
    if (triple && replacement != table.end())
    {
        for (const auto& word : replacement->second)
        {
            if (included(word, charset))
            {
                matches.push_back({code, word, 32.0, false});
            }
        }
    }
    bool supplement = false;
    const auto collect = [&](std::string_view spelling, std::wstring_view word, double score, bool custom)
    {
        if (custom && options.noUserDictionary)
        {
            return;
        }
        if (symbol(word))
        {
            if (!options.symbols)
            {
                return;
            }
        }
        else if (single(word))
        {
            if (!included(word, charset) || (triple && spelling == code && replacement != table.end()))
            {
                return;
            }
        }
        else if (!options.phrases || (options.fullPhrases && code.size() < 4))
        {
            return;
        }
        if (spelling != code)
        {
            score *= 0.01 / (1 + double(spelling.size() - code.size()));
        }
        matches.push_back({spelling, word, score, custom, supplement});
    };
    visit(code, options.incomplete, collect);
    if (options.wanxiangExtension && extension && code.size() == 4)
    {
        supplement = true;
        visit(code, false, collect, extension);
    }
    std::stable_sort(matches.begin(), matches.end(),
                     [&](const Match& a, const Match& b)
                     {
                         if (a.extension != b.extension)
                         {
                             return !a.extension;
                         }
                         if ((a.code == code) != (b.code == code))
                         {
                             return a.code == code;
                         }
                         if (options.customFirst && a.custom != b.custom)
                         {
                             return a.custom;
                         }
                         if (a.score != b.score)
                         {
                             return a.score > b.score;
                         }
                         return a.code != code && a.word < b.word;
                     });
    if ((options.highlightShort || options.demoteShort || options.codeHints) && shortCodes_.empty())
    {
        for (size_t i = 0; i < dictionary_.count_; ++i)
        {
            auto entry = dictionary_.entryAt(i);
            if (entry.code.size() < 4 && single(entry.word))
            {
                auto& shortest = shortCodes_[entry.word];
                if (shortest.empty() || entry.code.size() < shortest.size())
                {
                    shortest = entry.code;
                }
            }
        }
    }
    std::vector<Candidate> result;
    std::unordered_set<std::wstring_view> seen;
    for (auto& m : matches)
    {
        if (!seen.insert(m.word).second)
        {
            continue;
        }
        std::wstring word(m.word);
        Candidate item{word, m.score, false, {word}};
        item.spelling = m.code;
        if (auto it = shortCodes_.find(m.word); it != shortCodes_.end() && it->second.size() < m.code.size())
        {
            item.shortCode = it->second;
        }
        item.custom = m.custom;
        item.extension = m.extension;
        result.push_back(std::move(item));
        if (result.size() == 60)
        {
            break;
        }
    }
    return result;
}

void WubiTable::arrange(std::string_view code, std::vector<Candidate>& items, const InputSettings& options) const
{
    auto manual = changes_.manual.find(code);
    const auto rank = [&](const Candidate& c)
    {
        const bool character = single(c.text) && !symbol(c.text);
        const bool priority = options.order == 1   ? character
                              : options.order == 2 ? character && included(c.text, CharacterSet::Common)
                                                   : options.order == 3 && !single(c.text) && !symbol(c.text);
        const auto position =
            manual == changes_.manual.end() ? 0 : std::ranges::find(manual->second, c.text) - manual->second.begin();
        return std::tuple{c.spelling != code, position, options.customFirst && !c.custom, !priority,
                          options.demoteShort && !c.shortCode.empty()};
    };
    std::ranges::stable_sort(items, {}, rank);
}
} // namespace ime
