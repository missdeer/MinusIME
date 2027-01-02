#include "cell_dictionary.h"
#include "dictionary_writer.h"
#include "engine.h"

#include "storage.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
namespace fs = std::filesystem;

struct Header
{
    std::array<char, 8> magic;
    uint32_t scheme;
    uint32_t count;
};

struct Record
{
    uint64_t requiredLetters;
    double score;
    uint32_t codeOffset;
    uint32_t wordOffset;
    uint32_t codeLength;
    uint32_t wordLength;
};
static_assert(sizeof(Header) == 16 && sizeof(Record) == 32 && sizeof(ime::Unit) == 2);

void convert(const fs::path& source, const fs::path& destination)
{
    std::ifstream input(source, std::ios::binary | std::ios::ate);
    const std::streamoff size = input.tellg();
    Header header{};
    if (size < static_cast<std::streamoff>(sizeof(header)) || size > UINT32_MAX ||
        !input.seekg(0).read(reinterpret_cast<char*>(&header), sizeof(header)))
    {
        throw std::runtime_error("Cannot read dictionary header.");
    }
    if (std::string_view(header.magic.data(), header.magic.size()) != "MIMEDIC1")
    {
        throw std::runtime_error("Expected a MIMEDIC1 dictionary. V2 and selection-only files need no conversion.");
    }
    const auto length = static_cast<size_t>(size);
    if (header.scheme > 1 || !header.count || header.count > (length - sizeof(header)) / sizeof(Record))
    {
        throw std::runtime_error("Invalid V1 scheme or record count.");
    }
    const auto scheme = static_cast<ime::Scheme>(header.scheme);
    std::vector<Record> records(header.count);
    const auto indexBytes = records.size() * sizeof(Record);
    if (!input.read(reinterpret_cast<char*>(records.data()), indexBytes))
    {
        throw std::runtime_error("Truncated V1 index.");
    }
    std::vector<ime::SourceEntry> entries;
    entries.reserve(records.size());
    size_t offset = sizeof(header) + indexBytes;
    for (const auto& record : records)
    {
        if (!record.codeLength || record.codeLength > 64 || !record.wordLength || record.wordLength > 64 ||
            !std::isfinite(record.score) || record.score <= 0 || record.codeOffset != offset ||
            (scheme == ime::Scheme::Wubi && record.requiredLetters != 0))
        {
            throw std::runtime_error("Invalid V1 record.");
        }
        const size_t padded = record.codeLength + record.codeLength % 2;
        const size_t wordBytes = record.wordLength * sizeof(ime::Unit);
        if (padded + wordBytes > length - offset || record.wordOffset != offset + padded)
        {
            throw std::runtime_error("Invalid V1 text offset or length.");
        }
        std::string code(padded, '\0');
        ime::Text word(record.wordLength, u'\0');
        if (!input.read(code.data(), padded) || !input.read(reinterpret_cast<char*>(word.data()), wordBytes))
        {
            throw std::runtime_error("Truncated V1 text.");
        }
        code.resize(record.codeLength);
        if (code.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos ||
            (!entries.empty() && entries.back().code > code))
        {
            throw std::runtime_error("Invalid or unsorted V1 code.");
        }
        entries.push_back({std::move(code), std::move(word), record.score, record.requiredLetters});
        offset += padded + wordBytes;
    }

    auto temporary = destination;
    temporary += IME_TEXT(".tmp");
    std::ofstream output(temporary, std::ios::binary | std::ios::noreplace);
    if (!output)
    {
        throw std::runtime_error("Cannot create temporary output. Check the directory and existing .tmp files.");
    }
    struct Cleanup
    {
        std::ofstream& stream;
        const fs::path& path;
        bool published{};
        ~Cleanup()
        {
            if (published)
            {
                return;
            }
            if (stream.is_open())
            {
                stream.close();
            }
            std::error_code error;
            fs::remove(path, error);
        }
    } cleanup{output, temporary};
    if (!ime::writeSortedDictionary(entries, output, scheme))
    {
        throw std::runtime_error("Cannot write V2 dictionary.");
    }
    // Source names, original cell dictionary bytes and selection metadata are independent of the index format.
    if (offset < length)
    {
        const auto before = output.tellp();
        output << input.rdbuf();
        if (output.tellp() - before != static_cast<std::streamoff>(length - offset))
        {
            throw std::runtime_error("Incomplete cell dictionary data.");
        }
    }
    output.close();
    if (!output || !ime::Dictionary::load(temporary, scheme) ||
        (offset < length && !ime::listCellDictionaries(temporary)))
    {
        throw std::runtime_error("Invalid cell dictionary metadata or incomplete V2 output.");
    }
    if (!ime::moveNew(temporary, destination))
    {
        throw std::runtime_error("Cannot publish output. Choose a new destination file.");
    }
    cleanup.published = true;
    std::printf("Converted %u %s entries to MIMEDIC2.\n", header.count, header.scheme ? "Wubi" : "Pinyin");
}
} // namespace

#ifdef _WIN32
int wmain(int argc, ime::Unit** argv)
#else
int main(int argc, char** argv)
#endif
try
{
    if (argc != 3)
    {
        std::fputs("Usage: dict_convert <V1 input> <new V2 output>\n", stderr);
        return 2;
    }
    convert(argv[1], argv[2]);
    return 0;
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "dict_convert: %s\n", error.what());
    return 1;
}
