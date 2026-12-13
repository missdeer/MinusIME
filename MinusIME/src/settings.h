#pragma once

#include "cell_dictionary.h"
#include "server.h"

namespace ime
{

InputSettings loadSettings(Scheme scheme);
struct CellDictionaryPage
{
    const std::filesystem::path& base;
    const std::filesystem::path& merged;
    Scheme scheme;
    BaseDictionarySource selection;
    std::vector<std::wstring> names;
    bool changed{};
};

INT_PTR CALLBACK manageDictionaries(HWND dialog, UINT message, WPARAM command, LPARAM param) noexcept;
void showSettings(HWND owner, const std::filesystem::path& auxiliary, CellDictionaryPage& dictionaries);

} // namespace ime
