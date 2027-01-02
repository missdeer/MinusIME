#include "Bridge.h"
#include "cell_dictionary.h"
#include "composition.h"
#include <chrono>
#include <format>

using namespace ime;
namespace fs = std::filesystem;
using Source = BaseDictionarySource;

struct MinusSession final : Composition
{
    Association learning;
    Source source{};
    std::vector<Text> cells;
    MinusModes modes() const
    {
        return {chinese_,         fullWidth_,       chinesePunctuation_,
                singleQuoteOpen_, doubleQuoteOpen_, punctuationBeforeShift_ ? int(*punctuationBeforeShift_) : -1};
    }
    void restore(MinusModes mode)
    {
        chinese_ = mode.chinese;
        fullWidth_ = mode.fullWidth;
        chinesePunctuation_ = mode.punctuation;
        singleQuoteOpen_ = mode.singleQuote;
        doubleQuoteOpen_ = mode.doubleQuote;
        punctuationBeforeShift_.reset();
        if (mode.priorPunctuation >= 0)
        {
            punctuationBeforeShift_ = mode.priorPunctuation != 0;
        }
    }
    const Candidate* at(int page, int row) const
    {
        if (page < 0 || static_cast<size_t>(page) >= pageCount() || row < 0 || row >= int(pageSize + 3))
        {
            return nullptr;
        }
        return pageRows(page)[row];
    }
    bool focus(int page, int row)
    {
        if (!at(page, row))
        {
            return false;
        }
        selected_ = row;
        page_ = page;
        return true;
    }
    std::string marked, committed, scratch;
    int beep{};
    MinusSession(const char* data, const char* user, bool wubi)
        : Composition(wubi ? Scheme::Wubi : Scheme::Pinyin),
          learning(fs::path(data) / "association.txt",
                   *user ? fs::path(user) / "assoc" / (wubi ? "wubi.sqlite3" : "pinyin.sqlite3") : fs::path{})
    {
        dataDirectory_ = data;
        if (*user)
        {
            auxDirectory_ = fs::path(user) / "fzm";
            mergedDictionary_ = fs::path(user) / "dictionaries" / bases()[0].file;
        }
        if (wubi)
        {
            settings_.switchKey = 0;
        }
        load();
        if (!dictionary_)
        {
            throw std::runtime_error("Missing dictionary");
        }
    }
    auto bases() const -> const BaseDictionaryInfo*
    {
        return baseDictionaries[static_cast<size_t>(scheme_)];
    }
    bool available(int i) const
    {
        return i >= 0 && i < static_cast<int>(Source::Count) && bases()[i].file &&
               fs::is_regular_file(dataDirectory_ / bases()[i].file);
    }
    void load()
    {
        source = selectedSource(scheme_, mergedDictionary_);
        refreshDictionary();
    }
    void apply(const char* aux)
    {
        if (scheme_ == Scheme::Pinyin)
        {
            settings_.auxFile = utf16(aux);
            if (!settings_.auxFile.ends_with(u".txt") || settings_.auxFile.find_first_of(u"/\\:") != Text::npos)
            {
                settings_.customAux = false;
            }
        }
        configure(&learning);
    }
    void boundary()
    {
        clearInput();
        marked.clear();
        committed.clear();
        learning.resetContext();
        afterDigit_ = false;
        undoUntil_ = 0;
        beep = 0;
    }
    Editor begin()
    {
        committed.clear();
        beep = 0;
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return {[this](TextView text)
                {
                    marked = utf8(text);
                    return handled;
                },
                [this](TextView text)
                {
                    committed += utf8(text);
                    marked.clear();
                    clearInput();
                    return handled;
                },
                [this](Unit c)
                {
                    committed += utf8(TextView(&c, 1));
                    return handled;
                },
                []
                {
                    return true;
                },
                [this]
                {
                    learning.resetContext();
                },
                []
                {
                },
                [this]
                {
                    if (code_.empty())
                    {
                        load();
                    }
                },
                []
                {
                },
                [this](bool collision)
                {
                    beep = collision ? 2 : 1;
                },
                [this]
                {
                    return &learning;
                },
                static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count())};
    }
    bool pick(int row)
    {
        auto editor = begin();
        const auto rows = pageRows();
        return row >= 0 && static_cast<size_t>(row) < rows.size() && rows[row] && choose(editor, *rows[row]) == handled;
    }
    bool key(MinusKey input)
    {
        auto editor = begin();
        const int key = input.key;
        if (key != KeyEvent::back)
        {
            undoUntil_ = 0;
        }
        if (key == MinusCommit || key == MinusCancel)
        {
            if (code_.empty())
            {
                return false;
            }
            editor.finish(key == MinusCancel ? Text{} : rawCode());
            learning.resetContext();
            return true;
        }
        if (key == MinusWidth || (key == ' ' && input.shift && !input.control && !input.alternate))
        {
            if (!input.repeated)
            {
                fullWidth_ = !fullWidth_;
            }
            return true;
        }
        if (key == MinusPunctuation || (key == '.' && input.control && !input.shift && !input.alternate))
        {
            if (input.repeated)
            {
                return true;
            }
            chinesePunctuation_ = !chinesePunctuation_;
            punctuationBeforeShift_.reset();
            return true;
        }
        if (key >= MinusLeftShift && key <= MinusLanguage)
        {
            if (key == MinusLanguage)
            {
                setLanguage(!chinese_);
                boundary();
                return true;
            }
            const bool control = key >= MinusLeftCtrl, right = key == MinusRightCtrl || key == MinusRightShift;
            if (selectModifier(control, right ? 2 : 1))
            {
                return pick(right ? 2 : 1);
            }
            if (!switchModifier(control, right))
            {
                return false;
            }
            if (!code_.empty())
            {
                editor.finish(settings_.commitOnSwitch ? rawCode() : Text{});
            }
            setLanguage(!chinese_, !control);
            learning.resetContext();
            return true;
        }
        const bool shortcut = input.control || input.alternate;
        const bool letter = key >= 'A' && key <= 'Z' && !shortcut && !input.shift && !input.caps;
        const char digit = key >= '0' && key <= '9' ? static_cast<char>(key) : 0;
        const Unit ascii = !shortcut && input.ascii >= 32 && input.ascii <= 126 ? input.ascii : 0;
        if (code_.empty() &&
            !(chinese_ && (letter || (wubi_ && startsEnglish(ascii)) ||
                           (settings_.chineseNumbers && digit && !shortcut && !input.shift))) &&
            !directCharacter(ascii))
        {
            if (key == KeyEvent::back && !shortcut && undoUntil_ && undoUntil_ >= editor.now)
            {
                learning.undoNewWord();
            }
            undoUntil_ = 0;
            afterDigit_ = digit && !shortcut && !input.shift;
            learning.resetContext();
            return false;
        }
        return process(editor, {key, ascii, digit, letter, input.shift, input.control, input.alternate,
                                input.repeated}) == handled;
    }
    MinusState state() const
    {
        return {chinese_,
                fullWidth_,
                chinesePunctuation_,
                beep,
                static_cast<int>(selected_),
                static_cast<int>(page_ + 1),
                static_cast<int>(pageCount())};
    }
    const char* original()
    {
        scratch = utf8(rawCode());
        return scratch.c_str();
    }
    const char* title()
    {
        scratch = utf8(candidateTitle());
        return scratch.c_str();
    }
    std::string sequence, prompt;
    MinusParts parts(int row)
    {
        if (row == -1)
        {
            scratch = utf8(candidateTitle(false));
            return {"", scratch.c_str(), ""};
        }
        const auto rows = pageRows();
        if (row < 0 || static_cast<size_t>(row) >= rows.size() || !rows[row])
        {
            return {};
        }
        auto item = candidateParts(row, *rows[row]);
        scratch = utf8(item.word);
        sequence = utf8(item.sequence);
        prompt = utf8(item.hint);
        return {sequence.c_str(), scratch.c_str(), prompt.c_str()};
    }
    const char* candidate(int i, bool* prediction)
    {
        auto rows = pageRows();
        if (i < 0 || static_cast<size_t>(i) >= rows.size() || !rows[i])
        {
            return nullptr;
        }
        const auto& item = *rows[i];
        *prediction = item.prediction;
        scratch = utf8(candidateLabel(static_cast<size_t>(i), item));
        return scratch.c_str();
    }
    int option(std::string_view key, int value)
    {
        auto field = [value](auto& target, int low = 0, int high = 1)
        {
            if (value >= low && value <= high)
            {
                target = static_cast<std::remove_reference_t<decltype(target)>>(value);
            }
            return static_cast<int>(target);
        };
// Option names are also the persisted UserDefaults keys.
#define OPTION(member, ...)                                                                                            \
    if (key == #member)                                                                                                \
    {                                                                                                                  \
        return field(settings_.member __VA_OPT__(, ) __VA_ARGS__);                                                     \
    }
        OPTION(shortInitials, 0, 1)
        OPTION(frequency, 0, 2)
        OPTION(dictionarySize, 0, 2)
        OPTION(charset, 0, 4)
        OPTION(chinesePunctuation)
        OPTION(fullWidth)
        OPTION(chineseNumbers)
        OPTION(arabicFirst)
        OPTION(initialEnglish)
        OPTION(compose)
        OPTION(forgetSentences)
        OPTION(phraseFrequency)
        OPTION(singleFrequency)
        OPTION(noUserDictionary)
        OPTION(fuzzy[0])
        OPTION(fuzzy[1])
        OPTION(fuzzy[2])
        OPTION(fuzzy[3])
        OPTION(fuzzy[4])
        OPTION(fuzzy[5])
        OPTION(fuzzy[6])
        OPTION(fuzzy[7])
        OPTION(fuzzy[8])
        OPTION(fuzzy[9])
        OPTION(fuzzy[10])
        OPTION(selectionKey, 0, 3)
        OPTION(minusEquals)
        OPTION(brackets)
        OPTION(commaPeriod)
        OPTION(switchKey, 0, 6)
        OPTION(commitOnSwitch)
        OPTION(noDigitSelection)
        OPTION(strokeDigits)
        OPTION(candidatesPerPage, 1, 9)
        OPTION(otherPage, 1, 9)
        OPTION(limitPages)
        OPTION(phrasePages, 1, 99)
        OPTION(pinWords)
        OPTION(symbols)
        OPTION(symbolGroups)
        OPTION(afterNumber, 0, 2)
        OPTION(longMode, 0, 2)
        OPTION(longStart, 1, 16)
        OPTION(longPosition, 1, 9)
        OPTION(longCount, 0, 99)
        OPTION(separate)
        OPTION(pushPunctuation)
        OPTION(pageAux)
        OPTION(selectAux)
        OPTION(zeroAux)
        OPTION(tabSingle)
        OPTION(vEnglish)
        OPTION(vSpaces)
        OPTION(incomplete)
        OPTION(autoSplit)
        OPTION(repeatSymbols)
        OPTION(undoWord)
        OPTION(punctuationSelection)
        OPTION(noStrokes)
        OPTION(auxSingle)
        OPTION(customAux)
        OPTION(followCaret)
        OPTION(topmost)
        OPTION(hideMarker)
        OPTION(hideTips)
        OPTION(horizontal)
        OPTION(keepFocus)
        OPTION(muteErrors)
        OPTION(phrases)
        OPTION(fullPhrases)
        OPTION(codeHints)
        OPTION(highlightShort)
        OPTION(demoteShort)
        OPTION(triple)
        OPTION(moveOne)
        OPTION(fourCodeFrequency)
        OPTION(customFirst)
        OPTION(collisionSound)
        OPTION(wave)
        OPTION(commaSelection)
        OPTION(noShiftSelection)
        OPTION(tabPages)
        OPTION(enterCode)
        OPTION(quickEnglish)
        OPTION(capitalEnglish)
        OPTION(layout, 0, 2)
        OPTION(fontSize, 0, 2)
        OPTION(order, 0, 3)
        OPTION(wanxiangExtension)
#undef OPTION
        return -1;
    }
    int readCells()
    {
        cells.clear();
        auto names = listCellDictionaries(mergedDictionary_);
        if (!names)
        {
            return -1;
        }
        cells = std::move(*names);
        return static_cast<int>(cells.size());
    }
    const char* cell(int i)
    {
        if (i < 0 || static_cast<size_t>(i) >= cells.size())
        {
            return nullptr;
        }
        scratch = utf8(cells[i]);
        return scratch.c_str();
    }
    bool editWubi(int action, int list, const char* path)
    {
        if (mergedDictionary_.empty() || !wubi_ || list < 0 || list > 2)
        {
            return false;
        }
        const auto type = static_cast<WubiList>(list);
        switch (action)
        {
        case MinusImport:
            return wubi_->importList(type, path);
        case MinusExport:
            return wubi_->exportList(type, path);
        case MinusDelete:
            return wubi_->remove(list != 0);
        case MinusRestore:
            return wubi_->restore();
        default:
            return false;
        }
    }
    const char* stats(int index)
    {
        constexpr CharacterSet ranges[]{CharacterSet::Common, CharacterSet::GBK, CharacterSet::GB18030,
                                        CharacterSet::Unrestricted};
        if (!wubi_ || index < 0 || static_cast<size_t>(index) >= std::size(ranges))
        {
            return nullptr;
        }
        scratch = utf8(wubi_->stats(ranges[index]).summary());
        return scratch.c_str();
    }
};

// Keep exceptions inside the C++ boundary.
template <class R> static R attempt(auto action, R fallback) noexcept
{
    try
    {
        return action();
    }
    catch (...)
    {
        return fallback;
    }
}
MinusSession* minusCreate(const char* data, const char* user, bool wubi)
{
    return attempt<MinusSession*>(
        [&]
        {
            return new MinusSession(data, user, wubi);
        },
        nullptr);
}
void minusDestroy(MinusSession* s)
{
    delete s;
}
bool minusKey(MinusSession* s, MinusKey event)
{
    return attempt(
        [&]
        {
            return s->key(event);
        },
        false);
}
bool minusChoose(MinusSession* s, int row)
{
    return attempt(
        [&]
        {
            return s->pick(row);
        },
        false);
}
bool minusSave(MinusSession* s)
{
    return attempt(
        [&]
        {
            return s->learning.save();
        },
        false);
}
void minusBoundary(MinusSession* s)
{
    s->boundary();
}
MinusState minusState(MinusSession* s)
{
    return s->state();
}
MinusParts minusParts(MinusSession* s, int row)
{
    return attempt<MinusParts>(
        [&]
        {
            return s->parts(row);
        },
        {});
}
const char* minusTitle(MinusSession* s)
{
    return attempt<const char*>(
        [&]
        {
            return s->title();
        },
        s->marked.c_str());
}
const char* minusOriginal(MinusSession* s)
{
    return attempt<const char*>(
        [&]
        {
            return s->original();
        },
        nullptr);
}
const char* minusMarked(MinusSession* s)
{
    return s->marked.c_str();
}
const char* minusCommitted(MinusSession* s)
{
    return s->committed.c_str();
}
const char* minusCandidate(MinusSession* s, int row, bool* prediction)
{
    return attempt<const char*>(
        [&]
        {
            return s->candidate(row, prediction);
        },
        nullptr);
}
int minusOption(MinusSession* s, const char* key, int value)
{
    return s->option(key, value);
}
void minusApply(MinusSession* s, const char* aux)
{
    attempt(
        [&]
        {
            s->apply(aux);
            return true;
        },
        false);
}
const char* minusBase(MinusSession* s, int i)
{
    return attempt<const char*>(
        [&]() -> const char*
        {
            if (!s->available(i))
            {
                return nullptr;
            }
            s->scratch = utf8(s->bases()[i].label);
            return s->scratch.c_str();
        },
        nullptr);
}
int minusSource(MinusSession* s)
{
    return static_cast<int>(s->source);
}
MinusModes minusModes(MinusSession* s)
{
    return s->modes();
}
void minusRestoreModes(MinusSession* s, MinusModes modes)
{
    s->restore(modes);
}
void minusReload(MinusSession* s)
{
    s->boundary();
    attempt(
        [&]
        {
            s->load();
            return true;
        },
        false);
}
const char* minusRawCandidate(MinusSession* s, int page, int row)
{
    return attempt<const char*>(
        [&]() -> const char*
        {
            auto item = s->at(page, row);
            if (!item)
            {
                return nullptr;
            }
            s->scratch = utf8(item->text);
            return s->scratch.c_str();
        },
        nullptr);
}
bool minusFocusCandidate(MinusSession* s, int page, int row)
{
    return s->focus(page, row);
}
int minusReadCells(MinusSession* s)
{
    return attempt(
        [&]
        {
            return s->readCells();
        },
        -1);
}
const char* minusCell(MinusSession* s, int i)
{
    return attempt<const char*>(
        [&]
        {
            return s->cell(i);
        },
        nullptr);
}
// Background jobs use immutable paths and the dictionary file lock. Never access a live input session here.
int minusUpdateDictionary(const char* data, const char* user, bool wubi, int action, int index, const char* name)
try
{
    if (!*user)
    {
        return MinusUnavailable;
    }
    auto scheme = wubi ? Scheme::Wubi : Scheme::Pinyin;
    const auto& tables = baseDictionaries[static_cast<size_t>(scheme)];
    const auto merged = fs::path(user) / "dictionaries" / tables[0].file;
    if (action == MinusSelectBase)
    {
        if (index < 0 || index >= static_cast<int>(Source::Count) || !tables[index].file)
        {
            return MinusUnavailable;
        }
        auto id = static_cast<Source>(index);
        const auto base = baseDictionaryPath(scheme, id, data);
        return fs::is_regular_file(base) && selectBaseDictionary(base, merged, scheme, id) ? MinusSaved
                                                                                           : MinusUnavailable;
    }
    const auto id = selectedSource(scheme, merged);
    const auto base = baseDictionaryPath(scheme, id, data);
    if (action != MinusImportCell && action != MinusRemoveCell)
    {
        return MinusUnavailable;
    }
    auto status = action == MinusRemoveCell ? removeCellDictionary(base, merged, scheme, utf16(name), id)
                                            : importCellDictionary(base, merged, scheme, name, id);
    switch (status)
    {
    case CellDictionaryResult::Saved:
        return MinusSaved;
    case CellDictionaryResult::InvalidSource:
        return MinusInvalid;
    case CellDictionaryResult::Duplicate:
        return MinusDuplicate;
    default:
        return MinusUnavailable;
    }
}
catch (...)
{
    return MinusUnavailable;
}
bool minusEditWubi(MinusSession* s, int action, int list, const char* path)
{
    return attempt(
        [&]
        {
            return s->editWubi(action, list, path);
        },
        false);
}
const char* minusStats(MinusSession* s, int range)
{
    return attempt<const char*>(
        [&]
        {
            return s->stats(range);
        },
        nullptr);
}
