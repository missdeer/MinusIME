#pragma once
#include "cell_dictionary.h"
#include "engine.h"

namespace ime
{
std::filesystem::path dictionaryPath(const std::filesystem::path& data, const Unit* name);
inline BaseDictionarySource selectedSource(Scheme scheme, const std::filesystem::path& merged)
{
    const auto source = merged.empty() ? BaseDictionarySource::Rime
                                       : selectedBaseDictionary(merged).value_or(BaseDictionarySource::Rime);
    return baseDictionaries[static_cast<size_t>(scheme)][static_cast<size_t>(source)].file ? source
                                                                                           : BaseDictionarySource::Rime;
}

inline std::filesystem::path baseDictionaryPath(Scheme scheme, BaseDictionarySource source,
                                                const std::filesystem::path& data)
{
    return dictionaryPath(data, baseDictionaries[static_cast<size_t>(scheme)][static_cast<size_t>(source)].file);
}

} // namespace ime
