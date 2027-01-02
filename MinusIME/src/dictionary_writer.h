#pragma once
#include "text.h"

#include <cstdint>
#include <iosfwd>
#include <span>
#include <string>

namespace ime
{
enum class Scheme;

struct SourceEntry
{
    std::string code;
    Text word;
    double score;
    uint64_t requiredLetters;
};

// Preserve the caller's ordering, including ties within a code.
bool writeSortedDictionary(std::span<const SourceEntry> entries, std::ostream& output, Scheme scheme);
} // namespace ime
