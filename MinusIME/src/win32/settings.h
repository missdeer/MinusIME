#pragma once

#include "cell_dictionary.h"
#include "server.h"
#include "wubi.h"

namespace ime
{

InputSettings loadSettings(Scheme scheme);
bool saveCandidateLayout(Scheme scheme, bool horizontal, InputSettings& current);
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
struct WubiDialog
{
    WubiTable* table;
    std::filesystem::path skins;
    std::vector<std::wstring> ids;
    std::wstring initial, selected;
};

INT_PTR wubiCommand(HWND page, UINT message, WPARAM key, LPARAM data, WubiDialog& state);
bool applySkin(const WubiDialog& state);
void showSettings(HWND owner, const std::filesystem::path& auxiliary, CellDictionaryPage& dictionaries,
                  WubiTable* table);

} // namespace ime
