#pragma once

#include <windows.h>

#include <filesystem>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace ime::skin
{

using Bytes = std::vector<BYTE>;
using Entries = std::map<std::wstring, Bytes, std::less<>>;

std::wstring lower(std::wstring value);
std::wstring decodeText(std::span<const BYTE> bytes);
Entries readArchive(const std::filesystem::path& source);

bool importFile(const std::filesystem::path& source, const std::filesystem::path& root);

} // namespace ime::skin
