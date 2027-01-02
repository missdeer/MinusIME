#pragma once

#include <windows.h>
#include "skin_format.h"

#include <filesystem>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace ime::skin
{

bool importFile(const std::filesystem::path& source, const std::filesystem::path& root);
std::filesystem::path activeFolder(const std::filesystem::path& root);
std::vector<std::wstring> missingFonts(const std::filesystem::path& folder);

} // namespace ime::skin
