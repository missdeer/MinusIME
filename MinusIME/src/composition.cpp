#include "composition.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <mutex>

namespace ime
{
std::shared_ptr<const Dictionary> Composition::dictionaryFor(Scheme scheme, const std::filesystem::path& data,
                                                             const std::filesystem::path& merged)
{
    static std::mutex mutex;
    static std::array<std::weak_ptr<const Dictionary>, static_cast<size_t>(BaseDictionarySource::Count)>
        dictionaries[2];
    static std::array<std::weak_ptr<const Dictionary>, 2> mergedDictionaries;
    std::scoped_lock lock(mutex);
    const auto index = scheme == Scheme::Pinyin ? 0 : 1;
    if (!merged.empty())
    {
        auto& mergedDictionary = mergedDictionaries[index];
        auto result = Dictionary::load(merged, scheme, mergedDictionary.lock());
        mergedDictionary = result;
        if (result)
        {
            return result;
        }
    }
    const auto source = selectedSource(scheme, merged);
    const auto loadBase = [&](BaseDictionarySource selection)
    {
        auto& entry = dictionaries[index][static_cast<size_t>(selection)];
        auto result = entry.lock();
        if (!result)
        {
            result = Dictionary::load(baseDictionaryPath(scheme, selection, data), scheme);
            entry = result;
        }
        return result;
    };
    auto result = loadBase(source);
    return result || source == BaseDictionarySource::Rime ? result : loadBase(BaseDictionarySource::Rime);
}

std::filesystem::path Composition::editFile(BaseDictionarySource source) const
{
    if (mergedDictionary_.empty())
    {
        return {};
    }
    auto file = mergedDictionary_.parent_path() / baseDictionaries[1][static_cast<size_t>(source)].file;
    file.replace_extension("edits");
    return file;
}

void Composition::refreshWubiExtension()
{
    if (!wubi_ || !settings_.wanxiangExtension)
    {
        wubiExtension_.reset();
        return;
    }
    const auto source = selectedSource(Scheme::Wubi, mergedDictionary_);
    wubiExtension_ =
        Dictionary::load(dictionaryPath(dataDirectory_, wubiExtensionFile(source)), Scheme::Wubi, wubiExtension_);
}

void Composition::refreshDictionary()
{
    auto next = dictionaryFor(scheme_, dataDirectory_, mergedDictionary_);
    if (next == dictionary_)
    {
        return;
    }
    wubi_.reset();
    dictionary_ = std::move(next);
    if (dictionary_ && scheme_ == Scheme::Wubi)
    {
        const auto source = selectedSource(scheme_, mergedDictionary_);
        wubi_.emplace(*dictionary_, editFile(source));
        refreshWubiExtension();
    }
}

void Composition::configure(Association* learning)
{
    if (scheme_ == Scheme::Pinyin)
    {
        chinese_ = !settings_.initialEnglish;
        fullWidth_ = settings_.fullWidth;
        chinesePunctuation_ = settings_.chinesePunctuation;
        punctuationBeforeShift_.reset();
        auxiliary_.clear();
    }
    else
    {
        settings_.otherPage = static_cast<uint8_t>(settings_.candidatesPerPage);
    }
    if (learning)
    {
        if (scheme_ == Scheme::Pinyin)
        {
            learning->configure(settings_);
        }
        else
        {
            learning->useUserDictionary(!settings_.noUserDictionary);
            refreshWubiExtension();
        }
    }
}

void Composition::clearInput()
{
    code_.clear();
    segments_.clear();
    normal_.clear();
    predicted_.clear();
    selected_ = page_ = 0;
    auxReady_ = singleOnly_ = false;
}
bool Composition::selectModifier(bool control, size_t row) const
{
    return !settings_.noShiftSelection &&
           (control ? settings_.selectionKey == 1 : settings_.selectionKey == 0 || settings_.selectionKey == 3) &&
           !code_.empty() && pageRows()[row];
}
bool Composition::switchModifier(bool control, bool right) const
{
    return settings_.switchKey == (control ? 1 : 0) || settings_.switchKey == (3 + 2 * control + right);
}
Text Composition::selectedText(const std::vector<Segment>& segments)
{
    Text text;
    for (const auto& segment : segments)
    {
        text += segment.text;
    }
    return text;
}

Text Composition::preedit(std::string_view code, const std::vector<Segment>& segments)
{
    auto text = selectedText(segments);
    code.remove_prefix(segments.empty() ? 0 : segments.back().end);
    text.append(code.begin(), code.end());
    return text;
}

void Composition::setLanguage(bool chinese, bool viaShift)
{
    if (chinese_ == chinese)
    {
        return;
    }
    if (punctuationBeforeShift_)
    {
        chinesePunctuation_ = *punctuationBeforeShift_;
        punctuationBeforeShift_.reset();
    }
    else if (viaShift)
    {
        punctuationBeforeShift_ = chinesePunctuation_;
        chinesePunctuation_ = chinese;
    }
    chinese_ = chinese;
}

bool Composition::startsEnglish(Unit c) const
{
    return code_.empty() &&
           ((settings_.quickEnglish && c == u';') || (settings_.capitalEnglish && c >= u'A' && c <= u'Z'));
}

bool Composition::englishCode(std::string_view code) const
{
    return (settings_.vEnglish && code.starts_with('v')) || (wubi_ && code.starts_with(';'));
}

Unit Composition::wideAscii(Unit value)
{
    if (value == u' ')
    {
        return u'\u3000';
    }
    if (value >= u'!' && value <= u'~')
    {
        return value + 0xfee0;
    }
    return value;
}

Unit Composition::directCharacter(Unit ascii) const
{
    if (!ascii)
    {
        return 0;
    }
    if ((afterDigit_ || numberComposition()) &&
        (settings_.afterNumber == 1 || (settings_.afterNumber == 2 && ascii == u'.')) &&
        std::ispunct(static_cast<unsigned char>(ascii)))
    {
        return ascii;
    }
    if (chinesePunctuation_)
    {
        constexpr TextView english = IME_TEXT("!(),.:;?[]\\^_`<>");
        constexpr TextView chinese = IME_TEXT("！（），。：；？【】、…—·《》");
        const auto index = english.find(ascii);
        if (index != english.npos)
        {
            return chinese[index];
        }
        if (ascii == u'"')
        {
            return doubleQuoteOpen_ ? u'”' : u'“';
        }
        if (ascii == u'\'')
        {
            return singleQuoteOpen_ ? u'’' : u'‘';
        }
    }
    return fullWidth_ ? wideAscii(ascii) : 0;
}

void Composition::recordPunctuation(Unit character)
{
    if (character == u'“' || character == u'”')
    {
        doubleQuoteOpen_ = character == u'“';
    }
    if (character == u'‘' || character == u'’')
    {
        singleQuoteOpen_ = character == u'‘';
    }
}

Text Composition::rawCode() const
{
    if (wubi_ && englishCode(code_))
    {
        return Text(code_.begin() + 1, code_.end());
    }
    Text raw(code_.begin(), code_.end());
    if (fullWidth_)
    {
        std::ranges::transform(raw, raw.begin(), wideAscii);
    }
    return raw;
}

Text Composition::candidateTitle(bool includePages) const
{
    auto title = preedit(code_, segments_);
    if (wubi_ && englishCode(code_))
    {
        title = IME_TEXT("英文  ") + title.substr(1);
    }
    if (!settings_.hideTips && auxReady_ && !code_.contains(';'))
    {
        title += IME_TEXT("  辅助码");
    }
    if (includePages && !settings_.hideTips && pageCount() > 1)
    {
        const auto pages = "  " + std::to_string(page_ + 1) + "/" + std::to_string(pageCount());
        title.append(pages.begin(), pages.end());
    }
    return title;
}

Composition::CandidateParts Composition::candidateParts(size_t index, const Candidate& candidate) const
{
    CandidateParts parts;
    if (!settings_.noDigitSelection && !numberComposition())
    {
        parts.sequence += static_cast<Unit>(u'1' + index);
        parts.sequence += u'.';
    }
    parts.word = candidate.text;
    if (settings_.highlightShort && !candidate.shortCode.empty())
    {
        parts.word += IME_TEXT(" ◆");
    }
    if (settings_.codeHints)
    {
        const auto& hint = candidate.shortCode.empty() ? candidate.spelling : candidate.shortCode;
        if (!hint.empty() && hint != code_)
        {
            parts.hint.assign(hint.begin(), hint.end());
        }
    }
    return parts;
}

Text Composition::candidateLabel(size_t index, const Candidate& candidate) const
{
    auto parts = candidateParts(index, candidate);
    Text label;
    if (!parts.sequence.empty())
    {
        label = parts.sequence + IME_TEXT(' ');
    }
    label += parts.word;
    if (!parts.hint.empty())
    {
        label += IME_TEXT(" [") + parts.hint + IME_TEXT(']');
    }
    return label;
}

size_t Composition::candidatesPerPage() const
{
    return settings_.noDigitSelection ? 3 : settings_.candidatesPerPage;
}

size_t Composition::subsequentCapacity() const
{
    return settings_.noDigitSelection ? 3 : settings_.otherPage;
}

size_t Composition::pageCount() const
{
    if (normal_.size() <= candidatesPerPage())
    {
        return 1;
    }
    return 2 + (normal_.size() - candidatesPerPage() - 1) / subsequentCapacity();
}

std::array<const Candidate*, pageSize + 3> Composition::pageRows() const
{
    return pageRows(page_);
}

std::array<const Candidate*, pageSize + 3> Composition::pageRows(size_t page) const
{
    std::array<const Candidate*, pageSize + 3> rows{};
    const auto capacity = page == 0 ? candidatesPerPage() : subsequentCapacity();
    const size_t first = page == 0 ? 0 : candidatesPerPage() + (page - 1) * capacity;
    for (size_t i = first; i < std::min(first + capacity, normal_.size()); ++i)
    {
        if (!normal_[i].text.empty())
        {
            rows[i - first] = &normal_[i];
        }
    }
    if (page == 0 && !settings_.noDigitSelection)
    {
        size_t index = capacity;
        const size_t end = std::min(rows.size(), capacity + 3);
        if (index == end)
        {
            return rows;
        }
        bool hasLearned = false;
        for (const auto& prediction : predicted_)
        {
            if (std::ranges::find(normal_, prediction.text, &Candidate::text) != normal_.end())
            {
                continue;
            }
            if (index < end)
            {
                rows[index++] = &prediction;
                hasLearned |= prediction.learnedPrediction;
            }
            else if (prediction.learnedPrediction)
            {
                rows[end - 1] = &prediction;
                break;
            }
            if (index == end && hasLearned)
            {
                break;
            }
        }
    }
    return rows;
}

bool Composition::numberComposition() const
{
    return !code_.empty() && code_.front() >= '0' && code_.front() <= '9';
}

bool Composition::fourCodeFrequency(std::string_view code) const
{
    return scheme_ == Scheme::Wubi && settings_.fourCodeFrequency && code.size() == 4;
}

void Composition::loadAuxiliary()
{
    auto read = [&](const std::filesystem::path& path, bool custom)
    {
        std::error_code error;
        if (std::filesystem::file_size(path, error) > 4 * 1024 * 1024 || error)
        {
            return;
        }
        std::ifstream input(path);
        std::string line;
        while (std::getline(input, line))
        {
            if (line.starts_with("\xef\xbb\xbf"))
            {
                line.erase(0, 3);
            }
            if (line.size() < 4)
            {
                continue;
            }
            if (line.ends_with('\r'))
            {
                line.pop_back();
            }
            const auto first = utf16(std::string_view(line).substr(0, 3));
            if (first.size() != 1 || first[0] < 0x3400 || first[0] > 0x9fff)
            {
                continue;
            }
            const auto ch = first[0];
            auto& entry = auxiliary_[ch];
            if (!custom)
            {
                auto last = line.rfind('\t');
                if (last == line.npos)
                {
                    continue;
                }
                entry.strokes = line.substr(last + 1);
                if (!settings_.customAux && last > 4)
                {
                    entry.radicals.push_back(line.substr(4, last - 4));
                }
            }
            else
            {
                std::istringstream codes(line.substr(3));
                std::string value;
                while (entry.radicals.size() < 16 && codes >> value)
                {
                    if (value.size() <= 16 && value.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == value.npos)
                    {
                        entry.radicals.push_back(value);
                    }
                }
            }
        }
    };
    read(dataDirectory_ / IME_TEXT("pinyin-aux.txt"), false);
    if (settings_.customAux && !auxDirectory_.empty())
    {
        read(auxDirectory_ / settings_.auxFile, true);
    }
}

bool Composition::matchesAuxiliary(TextView word, std::string_view code) const
{
    if (word.size() > 1 && code.size() > word.size())
    {
        return false;
    }
    for (size_t i = 0; i < code.size(); ++i)
    {
        auto it = auxiliary_.find(word[i]);
        if (it == auxiliary_.end())
        {
            return false;
        }
        const auto& entry = it->second;
        auto part = word.size() == 1 ? code : code.substr(i, 1);
        auto strokes = std::string(part);
        bool digits = false;
        for (auto& ch : strokes)
        {
            const auto index = std::string_view("67890").find(ch);
            if (index != std::string_view::npos)
            {
                digits = true;
                ch = "hspdz"[index];
            }
            else if (ch == 'n')
            {
                ch = 'd';
            }
        }
        if ((settings_.noStrokes || !entry.strokes.starts_with(strokes)) &&
            (digits || std::ranges::none_of(entry.radicals,
                                            [part](const auto& radical)
                                            {
                                                return radical.starts_with(part);
                                            })))
        {
            return false;
        }
        if (word.size() == 1)
        {
            break;
        }
    }
    return true;
}

TextView Composition::symbolGroup(std::string_view code) const
{
    if (!settings_.symbolGroups || scheme_ != Scheme::Pinyin)
    {
        return {};
    }
    if (code == "osz")
    {
        return IME_TEXT("①②③④⑤⑥⑦⑧⑨⑩");
    }
    if (code == "osx")
    {
        return IME_TEXT("±×÷≈≠≤≥∞∑√∫");
    }
    if (code == "ojt")
    {
        return IME_TEXT("←↑→↓↔↕↖↗↘↙");
    }
    if (code == "obd")
    {
        return IME_TEXT("，。！？；：“”‘’、…—");
    }
    return {};
}

void Composition::arrange(std::vector<Candidate>& items, std::string_view code, std::string_view aux, bool singleOnly)
{
    if (!aux.empty() && auxiliary_.empty())
    {
        loadAuxiliary();
    }
    size_t longCount = 0;
    std::erase_if(items,
                  [&](const Candidate& item)
                  {
                      if ((singleOnly || (settings_.auxSingle && !aux.empty())) && item.text.size() != 1)
                      {
                          return true;
                      }
                      if (!aux.empty() && !matchesAuxiliary(item.text, aux))
                      {
                          return true;
                      }
                      return item.longWord && settings_.longCount && ++longCount > settings_.longCount;
                  });
    auto ordinary = std::stable_partition(items.begin(), items.end(),
                                          [](const Candidate& item)
                                          {
                                              return !item.longWord;
                                          });
    auto position = items.begin() + std::min<ptrdiff_t>(ordinary - items.begin(), settings_.longPosition - 1);
    std::rotate(position, ordinary, items.end());
    if (settings_.symbols && aux.empty() && !singleOnly)
    {
        static constexpr std::pair<std::string_view, Unit> symbols[]{
            {"jh", u'。'},  {"dh", u'，'},     {"wh", u'？'}, {"th", u'！'}, {"fh", u'；'},
            {"mh", u'：'},  {"dunhao", u'、'}, {"slh", u'…'}, {"pzh", u'—'}, {"du", u'°'},
            {"rmb", u'￥'}, {"dg", u'√'},      {"ch", u'×'}};
        for (auto [name, symbol] : symbols)
        {
            if (code == name)
            {
                items.insert(items.begin() + std::min<ptrdiff_t>(1, items.size()), Candidate{Text(1, symbol)});
            }
        }
    }
    if (settings_.limitPages || settings_.separate)
    {
        const auto limit = candidatesPerPage() + (settings_.phrasePages - 1) * subsequentCapacity();
        size_t count = 0;
        if (settings_.limitPages)
        {
            std::erase_if(items,
                          [&](const Candidate& item)
                          {
                              return item.text.size() > 1 && ++count > limit;
                          });
        }
        if (settings_.separate)
        {
            auto first = std::stable_partition(items.begin(), items.end(),
                                               [](const Candidate& item)
                                               {
                                                   return item.text.size() > 1;
                                               });
            const auto phrases = static_cast<size_t>(first - items.begin());
            if (phrases && first != items.end())
            {
                const auto padding =
                    phrases <= candidatesPerPage()
                        ? candidatesPerPage() - phrases
                        : (subsequentCapacity() - (phrases - candidatesPerPage()) % subsequentCapacity()) %
                              subsequentCapacity();
                items.insert(first, padding, Candidate{});
            }
        }
    }
}

int32_t Composition::choose(Editor& editor, const Candidate& candidate)
{
    const auto code = code_.substr(0, code_.find(';'));
    if (scheme_ == Scheme::Pinyin && !candidate.spelling.empty())
    {
        auto segments = segments_;
        const auto offset = segments.empty() ? 0 : segments.back().end;
        segments.push_back({candidate.text, offset + candidate.spelling.size()});
        return refresh(editor, code, std::move(segments));
    }
    // finish clears the candidate lists on success.
    auto item = candidate;
    const bool composed = !segments_.empty() || (scheme_ == Scheme::Pinyin && item.custom);
    for (auto it = segments_.rbegin(); it != segments_.rend(); ++it)
    {
        item.text.insert(0, it->text);
        item.tokens.insert(item.tokens.begin(), it->text);
    }
    const bool number = numberComposition();
    const bool repeat = segments_.empty() && settings_.repeatSymbols && !symbolGroup(code_).empty();
    const int32_t hr = editor.finish(item.text);
    if (hr >= 0 && repeat)
    {
        if (editor.reselect())
        {
            refresh(editor, code);
        }
        return hr;
    }
    if (hr >= 0 && !number && editor.learning())
    {
        try
        {
            editor.learning()->commit(item.text, code, item.tokens, item.prediction, fourCodeFrequency(code), composed);
            if (settings_.undoWord && item.text.size() > 1)
            {
                undoUntil_ = editor.now + 3000;
            }
        }
        catch (...)
        {
            editor.resetHistory();
        }
    }
    return hr;
}

int32_t Composition::refresh(Editor& editor, std::string code)
{
    return refresh(editor, std::move(code), segments_);
}

int32_t Composition::refresh(Editor& editor, std::string code, std::vector<Segment> segments)
{
    editor.reload();
    if (!dictionary_ || !editor.learning())
    {
        return unhandled;
    }
    const bool number = code.front() >= '0' && code.front() <= '9';
    const auto split = code.find(';');
    const auto offset = segments.empty() ? 0 : segments.back().end;
    const bool changingSegment = segments.size() != segments_.size();
    const auto spelling = std::string_view(code).substr(0, split).substr(offset);
    const auto aux = split == code.npos ? std::string_view{} : std::string_view(code).substr(split + 1);
    const auto group = symbolGroup(code);
    std::vector<Candidate> candidates;
    std::vector<Candidate> predictions;
    if (number)
    {
        candidates = chineseNumberCandidates(code);
        if (settings_.arabicFirst)
        {
            candidates.insert(candidates.begin(), Candidate{Text(code.begin(), code.end())});
        }
    }
    else if (!group.empty())
    {
        for (auto ch : group)
        {
            candidates.push_back({Text(1, ch)});
        }
    }
    else if (englishCode(code))
    {
        candidates.push_back({Text(code.begin() + 1, code.end())});
    }
    else
    {
        auto& association = (*editor.learning());
        if (wubi_ && code_.empty())
        {
            wubi_->reload();
        }
        candidates = wubi_ ? wubi_->decode(spelling, settings_.charset, settings_, wubiExtension_.get())
                           : dictionary_->decode(spelling, settings_.charset, settings_);
        association.rerank(spelling, candidates, candidatesPerPage(), fourCodeFrequency(spelling));
        if (scheme_ == Scheme::Pinyin)
        {
            arrange(candidates, spelling, aux, singleOnly_ && !changingSegment);
        }
        else if (wubi_)
        {
            wubi_->arrange(spelling, candidates, settings_);
        }
        if (segments.empty() && !settings_.noDigitSelection && !singleOnly_ && split == code.npos &&
            candidatesPerPage() < 9 && (!wubi_ || settings_.phrases))
        {
            predictions = code_.empty() ? association.predictions() : predicted_;
            if (code_.empty())
            {
                std::erase_if(predictions,
                              [&](const Candidate& candidate)
                              {
                                  return !inCharacterSet(candidate.text, settings_.charset);
                              });
            }
        }
    }
    const auto display = std::string_view(code).substr(wubi_ && englishCode(code) && code.size() > 1 ? 1 : 0);
    const int32_t hr = editor.mark(preedit(display, segments));
    if (hr < 0)
    {
        return hr;
    }
    code_ = std::move(code);
    if (changingSegment)
    {
        singleOnly_ = auxReady_ = false;
    }
    segments_ = std::move(segments);
    normal_ = std::move(candidates);
    predicted_ = std::move(predictions);
    editor.invalidate();
    page_ = selected_ = 0;
    if (normal_.empty() && !predicted_.empty())
    {
        selected_ = candidatesPerPage();
    }
    const bool collision = settings_.collisionSound && normal_.size() > 1 && normal_[1].spelling == code_;
    if (collision || (normal_.empty() && predicted_.empty() && !settings_.muteErrors && !code_.ends_with('\'')))
    {
        editor.beep(collision);
    }
    editor.show();
    return handled;
}

int32_t Composition::process(Editor& editor, const KeyEvent& event)
{
    undoUntil_ = 0;
    const bool number = numberComposition();
    const auto ascii = event.ascii;
    const auto key = event.key;
    const Unit character = directCharacter(ascii);
    afterDigit_ = false;
    if (chinese_ && wubi_ && startsEnglish(ascii))
    {
        std::string code = ";";
        if (ascii != u';')
        {
            code += static_cast<char>(ascii);
        }
        return refresh(editor, std::move(code));
    }
    if (wubi_ && !number && !code_.empty() && !englishCode(code_) && event.control && !event.alternate && key >= '1' &&
        key <= '9')
    {
        const size_t index = page_ ? candidatesPerPage() + (page_ - 1) * subsequentCapacity() + key - '1' : key - '1';
        if (!event.repeated && index && index < normal_.size() && pageRows()[key - '1'] == &normal_[index] &&
            normal_[index].spelling == code_)
        {
            if (wubi_->promote(code_, normal_, index, settings_.moveOne))
            {
                return refresh(editor, code_);
            }
            if (!settings_.muteErrors)
            {
                editor.beep(false);
            }
        }
        return handled;
    }
    if (englishCode(code_) && !event.shortcut())
    {
        if (key == KeyEvent::enter || (key == KeyEvent::space && !settings_.vSpaces))
        {
            editor.resetHistory();
            return editor.finish(Text(code_.begin() + 1, code_.end()));
        }
        if (ascii)
        {
            if (code_.size() >= 64)
            {
                return handled;
            }
            return refresh(editor, code_ + static_cast<char>(ascii));
        }
    }
    if (scheme_ == Scheme::Pinyin && !code_.empty() && !number && !event.shortcut())
    {
        const auto digit = event.digit;
        const bool plain = !event.shift;
        const auto stroke = std::string_view("67890").find(digit);
        const bool direct = plain && settings_.strokeDigits && !settings_.noStrokes && stroke != std::string_view::npos;
        if (direct || (auxReady_ && event.letter))
        {
            auto code = code_;
            if (!code.contains(';'))
            {
                code += ';';
            }
            if (code.size() >= 64)
            {
                return handled;
            }
            code += direct ? digit : static_cast<char>(key - 'A' + 'a');
            return refresh(editor, std::move(code));
        }
        if ((plain && digit == '0' && settings_.zeroAux) ||
            (key == KeyEvent::tab && plain && settings_.tabSingle && !singleOnly_))
        {
            singleOnly_ = true;
            auxReady_ = true;
            return refresh(editor, code_);
        }
        if (ascii == u'\'' && !settings_.punctuationSelection && !code_.contains(';'))
        {
            if (code_.size() >= 64 || code_.back() == '\'')
            {
                return handled;
            }
            return refresh(editor, code_ + '\'');
        }
    }
    if (const char digit = event.digit;
        digit && chinese_ && settings_.chineseNumbers && (code_.empty() || number) && !event.shortcut() && !event.shift)
    {
        if (code_.size() == 64)
        {
            return handled;
        }
        if (code_.empty())
        {
            editor.resetHistory();
        }
        return refresh(editor, code_ + digit);
    }
    if (chinese_ && event.letter)
    {
        const size_t maxLength = scheme_ == Scheme::Wubi ? 4 : 64;
        if (number || code_.size() == maxLength)
        {
            int32_t hr;
            if (!number && !normal_.empty() && (scheme_ == Scheme::Pinyin || normal_.front().score >= 1))
            {
                hr = choose(editor, normal_.front());
            }
            else
            {
                hr = editor.finish(rawCode());
                editor.resetHistory();
            }
            if (hr < 0)
            {
                return hr;
            }
            if (!editor.reselect())
            {
                return unhandled;
            }
        }
        auto code = code_;
        code.push_back(static_cast<char>(key - 'A' + 'a'));
        return refresh(editor, std::move(code));
    }
    if (code_.empty())
    {
        if (!character)
        {
            return unhandled;
        }
        editor.resetHistory();
        const auto result = editor.insert(character);
        if (result == handled)
        {
            recordPunctuation(character);
        }
        return result;
    }
    if (!event.shortcut())
    {
        const auto rows = pageRows();
        const auto digit = event.digit;
        const bool shifted = event.shift != 0;
        if (!number && !shifted && !settings_.noDigitSelection && digit >= '1' && digit <= '9')
        {
            if (const auto* candidate = rows[digit - '1'])
            {
                if (settings_.selectAux && !auxReady_ && !code_.contains(';') && symbolGroup(code_).empty())
                {
                    selected_ = digit - '1';
                    auxReady_ = true;
                    editor.show();
                    return handled;
                }
                return choose(editor, *candidate);
            }
        }
        if ((settings_.punctuationSelection && (ascii == u';' || ascii == u'\'')) ||
            (!number && settings_.commaSelection && (ascii == u',' || ascii == u'.')))
        {
            if (const auto* candidate = rows[ascii == u';' || ascii == u',' ? 1 : 2])
            {
                return choose(editor, *candidate);
            }
        }
        const bool previousPage = key == KeyEvent::previous ||
                                  (settings_.tabPages && key == KeyEvent::tab && shifted) ||
                                  (settings_.brackets && ascii == u'[') || (settings_.minusEquals && ascii == u'-') ||
                                  (settings_.commaPeriod && ascii == u',');
        const bool nextPage = key == KeyEvent::next || (settings_.tabPages && key == KeyEvent::tab && !shifted) ||
                              (settings_.brackets && ascii == u']') || (settings_.minusEquals && ascii == u'=') ||
                              (settings_.commaPeriod && ascii == u'.');
        if ((previousPage || nextPage) && !number)
        {
            auxReady_ = scheme_ == Scheme::Pinyin && (key == KeyEvent::tab || settings_.pageAux);
            if (nextPage && page_ + 1 < pageCount())
            {
                ++page_;
            }
            if (previousPage && page_ > 0)
            {
                --page_;
            }
            selected_ = normal_.empty() && !predicted_.empty() ? candidatesPerPage() : 0;
            editor.show();
            return handled;
        }
        switch (key)
        {
        case KeyEvent::escape:
            return editor.finish(IME_TEXT(""));
        case KeyEvent::enter:
        {
            if (!settings_.enterCode && !number)
            {
                return rows[selected_] ? choose(editor, *rows[selected_]) : editor.finish(IME_TEXT(""));
            }
            const int32_t hr = editor.finish(rawCode());
            editor.resetHistory();
            return hr;
        }
        case KeyEvent::space:
            if (rows[selected_])
            {
                return choose(editor, *rows[selected_]);
            }
            break;
        case KeyEvent::back:
            if (singleOnly_ && !code_.contains(';'))
            {
                singleOnly_ = auxReady_ = false;
                return refresh(editor, code_);
            }
            auxReady_ = false;
            if (!segments_.empty() && !code_.contains(';'))
            {
                auto segments = segments_;
                segments.pop_back();
                return refresh(editor, code_, std::move(segments));
            }
            if (code_.size() == 1 || (wubi_ && englishCode(code_) && code_.size() == 2))
            {
                return editor.finish(IME_TEXT(""));
            }
            {
                const bool lastAux = !englishCode(code_) && code_[code_.size() - 2] == ';';
                return refresh(editor, code_.substr(0, code_.size() - (lastAux ? 2 : 1)));
            }
        case KeyEvent::up:
        case KeyEvent::down:
            for (auto i = static_cast<int>(selected_) + (key == KeyEvent::up ? -1 : 1);
                 i >= 0 && i < static_cast<int>(rows.size()); i += key == KeyEvent::up ? -1 : 1)
            {
                if (rows[i])
                {
                    selected_ = i;
                    break;
                }
            }
            editor.show();
            return handled;
        }
    }
    auto raw = rawCode();
    if (settings_.pushPunctuation && std::ispunct(static_cast<unsigned char>(ascii)))
    {
        if (auto selected = pageRows()[selected_]; selected && (wubi_ || selected->spelling.empty()))
        {
            raw = selectedText(segments_) + selected->text;
        }
    }
    if (character)
    {
        raw += character;
    }
    const int32_t hr = editor.finish(raw);
    if (hr == handled)
    {
        recordPunctuation(character);
    }
    editor.resetHistory();
    return character ? hr : unhandled;
}

} // namespace ime
