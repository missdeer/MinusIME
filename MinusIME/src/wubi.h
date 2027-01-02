#pragma once
#include "text.h"

#include "engine.h"

#include <set>
#include <unordered_map>

namespace ime
{
enum class WubiList
{
    Words,
    Triple,
    Common
};

struct WubiStats
{
    Text summary() const;
    size_t characters{}, phrases{}, characterCodes{}, phraseCodes{}, codes{};
};

class WubiTable
{
  public:
    explicit WubiTable(const Dictionary& dictionary, std::filesystem::path file = {});
    bool reload();
    bool importList(WubiList list, const std::filesystem::path& source);
    bool exportList(WubiList list, const std::filesystem::path& destination) const;
    bool remove(bool symbols);
    bool restore();
    bool promote(std::string_view code, const std::vector<Candidate>& candidates, size_t index, bool one);
    WubiStats stats(CharacterSet charset) const;
    std::vector<Candidate> decode(std::string_view code, CharacterSet charset, const InputSettings& options,
                                  const Dictionary* extension = nullptr) const;
    void arrange(std::string_view code, std::vector<Candidate>& items, const InputSettings& options) const;

  private:
    using Words = std::map<std::string, std::vector<Text>, std::less<>>;
    struct Changes
    {
        Words words, triple, manual;
        std::set<Text, std::less<>> common;
        bool hideWords{}, hideSymbols{};
    };
    bool save(Changes changes);
    const Words& triples() const;
    mutable Words generated_;
    bool included(TextView word, CharacterSet charset) const;
    template <class F>
    void visit(std::string_view prefix, bool complete, F action, const Dictionary* extension = nullptr) const;
    const Dictionary& dictionary_;
    std::filesystem::path file_;
    std::filesystem::file_time_type modified_{};
    Changes changes_;
    mutable std::unordered_map<TextView, std::string_view> shortCodes_;
};
} // namespace ime
