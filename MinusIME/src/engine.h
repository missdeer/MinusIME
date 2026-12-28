#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ime
{

enum class Scheme
{
    Pinyin,
    Wubi
};
inline constexpr size_t pageSize = 6;

enum class CharacterSet
{
    Unrestricted,
    GB2312,
    GBK,
    GB18030,
    Common
};
bool inCharacterSet(std::wstring_view text, CharacterSet charset);

struct InputSettings
{
    size_t candidatesPerPage{pageSize};
    CharacterSet charset{};
    bool noDigitSelection{};
    bool minusEquals{};
    bool commaPeriod{};
    bool chineseNumbers{};
    bool fourCodeFrequency{};
    bool noUserDictionary{};
    bool muteErrors{};
    bool punctuationSelection{};
    bool noShiftSelection{};
    bool phrases{true};
    bool fullPhrases{};
    bool wanxiangExtension{};
    bool codeHints{};
    bool highlightShort{};
    bool demoteShort{};
    bool triple{};
    bool moveOne{};
    bool customFirst{};
    bool collisionSound{};
    bool wave{};
    bool commaSelection{};
    bool tabPages{true};
    bool enterCode{true};
    bool quickEnglish{};
    bool capitalEnglish{};
    uint8_t layout{2};
    uint8_t fontSize{1};
    uint8_t order{};

    uint8_t shortInitials{};
    uint8_t frequency{};
    uint8_t dictionarySize{};
    bool chinesePunctuation{true};
    bool fullWidth{};
    bool arabicFirst{};
    bool initialEnglish{};
    bool compose{true};
    bool forgetSentences{};
    bool phraseFrequency{true};
    bool singleFrequency{};
    std::array<bool, 11> fuzzy{};
    uint8_t selectionKey{};
    bool brackets{};
    uint8_t switchKey{2};
    bool commitOnSwitch{true};
    bool strokeDigits{};
    uint8_t otherPage{6};
    bool limitPages{};
    uint8_t phrasePages{50};
    bool pinWords{true};
    bool symbols{true};
    bool symbolGroups{true};
    uint8_t afterNumber{};
    uint8_t longMode{};
    uint8_t longStart{5};
    uint8_t longPosition{2};
    uint8_t longCount{5};
    bool separate{};
    bool pushPunctuation{};
    bool pageAux{};
    bool selectAux{};
    bool zeroAux{true};
    bool tabSingle{};
    bool vEnglish{};
    bool vSpaces{};
    bool incomplete{true};
    bool autoSplit{true};
    bool repeatSymbols{true};
    bool undoWord{};
    bool noStrokes{};
    bool auxSingle{};
    bool customAux{};
    bool followCaret{true};
    bool topmost{true};
    bool hideMarker{};
    bool hideTips{};
    bool horizontal{};
    bool keepFocus{true};
    std::wstring auxFile;
    bool operator==(const InputSettings&) const = default;
};

struct Candidate
{
    std::wstring text;
    double score{};
    bool prediction{};
    std::vector<std::wstring> tokens;
    bool learnedPrediction{};
    bool longWord{};
    std::string spelling;
    std::string shortCode;
    bool custom{};
    bool extension{};
};

std::vector<Candidate> chineseNumberCandidates(std::string_view digits);

namespace detail
{
struct Unmap
{
    void* file{};
    void operator()(const void* view) const noexcept;
};
using MappedView = std::unique_ptr<const char, Unmap>;
} // namespace detail

class Dictionary
{
  public:
    enum class SourceFormat
    {
        Rime,
        Tsv,
        PriorityTsv
    };

    static std::shared_ptr<const Dictionary> load(const std::filesystem::path& file, Scheme scheme,
                                                  std::shared_ptr<const Dictionary> previous = {});
    static bool compile(const std::filesystem::path& source, const std::filesystem::path& destination, Scheme scheme,
                        SourceFormat format = SourceFormat::Rime);
    static bool recodeWubi(const std::filesystem::path& base, const std::filesystem::path& codes,
                           const std::filesystem::path& destination);
    static bool compileWubiExtension(const std::filesystem::path& source, const std::filesystem::path& codes,
                                     const std::filesystem::path& destination);
    static bool merge(const std::filesystem::path& base, const std::filesystem::path& destination, Scheme scheme,
                      const std::vector<std::pair<std::string, std::wstring>>& additions);
    std::vector<Candidate> decode(std::string_view code, CharacterSet charset = CharacterSet::Unrestricted,
                                  const InputSettings& options = {}) const;

  private:
    friend class WubiTable;
    struct Entry
    {
        std::string_view code;
        std::wstring_view word;
        double score{};
        uint64_t requiredLetters{};
    };
    Entry entryAt(size_t index) const;
    detail::MappedView view_;
    struct Columns
    {
        const char* masks{};
        const char* scores{};
        const char* scoreIds{};
        const char* blocks{};
        const char* indices{};
    } columns_;
    struct Record;
    Record recordAt(size_t index) const;
    size_t count_{};
    Scheme scheme_{};
};

class Association
{
  public:
    Association(const std::filesystem::path& corpus, std::filesystem::path userFile, unsigned strength = 1,
                uint8_t dictionarySize = 0);
    void configure(const InputSettings& settings);
    void undoNewWord();
    void commit(std::wstring_view text, std::string_view code, const std::vector<std::wstring>& words, bool prediction,
                bool fourCodeFrequency = false, bool composed = false);
    void resetContext();
    void useUserDictionary(bool use);
    const std::vector<Candidate>& predictions();
    void rerank(std::string_view code, std::vector<Candidate>& candidates, size_t firstPage = pageSize,
                bool fourCodeFrequency = false);
    bool save();

  private:
    struct Key
    {
        int kind{};
        std::wstring prefix;
        std::wstring word;
        auto operator<=>(const Key&) const = default;
    };
    struct Count
    {
        double value{};
        int day{};
        double effective(int today) const;
        void add(double increment, int today);
    };
    using UserTable = std::map<Key, Count>;
    using Followers = std::map<std::wstring, double>;
    using StaticTable = std::map<std::wstring, Followers, std::less<>>;
    struct Ranked
    {
        std::wstring word;
        double count{};
    };
    struct ContextCache
    {
        std::vector<Candidate> predictions;
        std::vector<Ranked> bigrams;
        std::vector<Ranked> trigrams;
        std::vector<Ranked> learned;
        int day{};
    };

    static void trim(UserTable& table, int kind, size_t limit, int today);
    std::vector<Ranked> top(const Followers& followers, size_t limit, double predictionMinCount = 0,
                            double corpusTotal = 0) const;
    void record(Key key, int today);
    const ContextCache& query();
    std::filesystem::path userFile_;
    struct Ngrams;
    std::shared_ptr<const Ngrams> ngrams_;
    StaticTable bigrams_;
    StaticTable trigrams_;
    StaticTable segments_;
    Followers background_;
    double backgroundTotal_{};
    UserTable users_;
    UserTable pending_;
    std::array<size_t, 2> userSizes_{};
    std::array<size_t, 2> pendingSizes_{};
    std::array<std::wstring, 2> context_;
    std::wstring lastCommit_;
    std::optional<ContextCache> cache_;
    double threshold_;
    bool useUserDictionary_{true};
    std::array<size_t, 2> limits_{};
    bool pinyin_{};
    InputSettings options_;
    std::vector<Key> newEntries_;
};

} // namespace ime
