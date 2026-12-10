#pragma once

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

} // namespace ime
