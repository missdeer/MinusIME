#pragma once
#include "wubi.h"
#include "dictionary_paths.h"
#include <functional>

namespace ime
{
struct KeyEvent
{
    enum
    {
        back = 8,
        tab = 9,
        enter = 13,
        escape = 27,
        space = 32,
        previous = 128,
        next,
        up,
        down
    };
    int key{}; // Uppercase ASCII key, or one of the navigation keys above.
    Unit ascii{};
    char digit{};
    bool letter{}, shift{}, control{}, alternate{}, repeated{};
    bool shortcut() const
    {
        return control || alternate;
    }
};

// Negative results propagate host edit failures. Never publish a new candidate list
// until the client accepts the marked text.
inline constexpr int32_t handled = 0, unhandled = 1;
struct Editor
{
    std::function<int32_t(TextView)> mark, finish;
    std::function<int32_t(Unit)> insert;
    std::function<bool()> reselect;
    std::function<void()> resetHistory, show, reload, invalidate;
    std::function<void(bool)> beep;
    std::function<Association*()> learning;
    uint64_t now;
};

class Composition
{
  protected:
    explicit Composition(Scheme scheme) : scheme_(scheme)
    {
    }
    const Scheme scheme_;
    std::filesystem::path auxDirectory_;
    bool chinese_{true};
    bool fullWidth_{};
    bool chinesePunctuation_{true};
    std::optional<bool> punctuationBeforeShift_;
    bool doubleQuoteOpen_{};
    bool singleQuoteOpen_{};
    InputSettings settings_;
    std::filesystem::path dataDirectory_;
    std::filesystem::path mergedDictionary_;
    std::shared_ptr<const Dictionary> dictionary_;
    std::shared_ptr<const Dictionary> wubiExtension_;
    std::optional<WubiTable> wubi_;
    std::string code_;
    struct Segment
    {
        Text text;
        size_t end;
    };

    std::vector<Segment> segments_;
    std::vector<Candidate> normal_;
    std::vector<Candidate> predicted_;
    size_t selected_{};
    size_t page_{};
    bool afterDigit_{};
    bool auxReady_{};
    bool singleOnly_{};
    uint64_t undoUntil_{};
    struct AuxCodes
    {
        std::string strokes;
        std::vector<std::string> radicals;
    };
    std::map<Unit, AuxCodes> auxiliary_;
    static std::shared_ptr<const Dictionary> dictionaryFor(Scheme scheme, const std::filesystem::path& data,
                                                           const std::filesystem::path& merged);
    std::filesystem::path editFile(BaseDictionarySource source) const;
    void refreshDictionary();
    void refreshWubiExtension();
    void configure(Association* learning);
    void clearInput();
    std::array<const Candidate*, pageSize + 3> pageRows() const;
    std::array<const Candidate*, pageSize + 3> pageRows(size_t page) const;
    bool selectModifier(bool control, size_t row) const;
    bool switchModifier(bool control, bool right) const;
    static Text selectedText(const std::vector<Segment>& segments);
    static Text preedit(std::string_view code, const std::vector<Segment>& segments);
    void setLanguage(bool chinese, bool viaShift = false);
    bool startsEnglish(Unit c) const;
    bool englishCode(std::string_view code) const;
    static Unit wideAscii(Unit value);
    Unit directCharacter(Unit ascii) const;
    void recordPunctuation(Unit character);
    Text rawCode() const;
    Text candidateTitle(bool includePages = true) const;
    struct CandidateParts
    {
        Text sequence, word, hint;
    };
    CandidateParts candidateParts(size_t index, const Candidate& candidate) const;
    Text candidateLabel(size_t index, const Candidate& candidate) const;
    size_t candidatesPerPage() const;
    size_t subsequentCapacity() const;
    size_t pageCount() const;
    bool numberComposition() const;
    bool fourCodeFrequency(std::string_view code) const;
    void loadAuxiliary();
    bool matchesAuxiliary(TextView word, std::string_view code) const;
    TextView symbolGroup(std::string_view code) const;
    void arrange(std::vector<Candidate>& items, std::string_view code, std::string_view aux, bool singleOnly);
    int32_t choose(Editor& editor, const Candidate& candidate);
    int32_t refresh(Editor& editor, std::string code);
    int32_t refresh(Editor& editor, std::string code, std::vector<Segment> segments);
    int32_t process(Editor& editor, const KeyEvent& event);
};
} // namespace ime
