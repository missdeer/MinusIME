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
    GBK
};
bool inCharacterSet(std::wstring_view text, CharacterSet charset);

struct Candidate
{
    std::wstring text;
    double score{};
    bool prediction{};
    std::vector<std::wstring> tokens;
    bool learnedPrediction{};
};

std::vector<Candidate> chineseNumberCandidates(std::string_view digits);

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
    static bool merge(const std::filesystem::path& base, const std::filesystem::path& destination, Scheme scheme,
                      const std::vector<std::pair<std::string, std::wstring>>& additions);
    std::vector<Candidate> decode(std::string_view code, CharacterSet charset = CharacterSet::Unrestricted) const;

  private:
    struct Entry
    {
        std::string_view code;
        std::wstring_view word;
        double score{};
        uint64_t requiredLetters{};
    };
    Entry entryAt(size_t index) const;
    struct Unmap
    {
        void* file;
        void operator()(const void* view) const noexcept;
    };
    std::unique_ptr<const void, Unmap> view_{nullptr, Unmap{nullptr}};
    size_t count_{};
    Scheme scheme_{};
};

class Association
{
  public:
    Association(const std::filesystem::path& corpus, std::filesystem::path userFile, unsigned strength = 1);
    void commit(std::wstring_view text, std::string_view code, const std::vector<std::wstring>& words, bool prediction,
                bool fourCodeFrequency = false);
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
    std::vector<Ranked> top(const Followers& followers, size_t limit, double predictionMinCount = 0) const;
    void record(Key key, int today);
    const ContextCache& query();
    std::filesystem::path userFile_;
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
};

} // namespace ime
