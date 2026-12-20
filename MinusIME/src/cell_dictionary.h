#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ime
{

enum class Scheme;

enum class BaseDictionarySource : unsigned
{
    Rime,
    Qq,
    Sogou,
    Baidu,
    Wanxiang,
    RimeIce,
    Count
};

enum class CellDictionaryResult
{
    Saved,
    InvalidSource,
    Duplicate,
    Unavailable
};

std::optional<std::vector<std::wstring>> listCellDictionaries(const std::filesystem::path& merged);
std::optional<BaseDictionarySource> selectedBaseDictionary(const std::filesystem::path& merged) noexcept;
bool selectBaseDictionary(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
                          BaseDictionarySource selection) noexcept;
CellDictionaryResult importCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, const std::filesystem::path& source,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);
CellDictionaryResult removeCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, std::wstring_view name,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);

} // namespace ime
