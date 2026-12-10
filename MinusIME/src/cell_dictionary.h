#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ime
{

enum class Scheme;

enum class CellDictionaryResult
{
    Saved,
    InvalidSource,
    Duplicate,
    Unavailable
};

std::optional<std::vector<std::wstring>> listCellDictionaries(const std::filesystem::path& merged);
CellDictionaryResult importCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, const std::filesystem::path& source);
CellDictionaryResult removeCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, std::wstring_view name);

} // namespace ime
