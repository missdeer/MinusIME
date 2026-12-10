#pragma once

#include "cell_dictionary.h"
#include "server.h"

namespace ime
{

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
    bool operator==(const InputSettings&) const = default;
};

InputSettings loadSettings(Scheme scheme);
void showSettings(HWND owner, const Profile& profile);
void showCellDictionaries(HWND owner, const std::filesystem::path& base, const std::filesystem::path& merged,
                          const Profile& profile, BaseDictionarySource selection);

} // namespace ime
