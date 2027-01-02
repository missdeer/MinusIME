#include "engine.h"

#include <cstdio>
#include <cwchar>

#ifdef _WIN32
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    if (argc != 4 && argc != 5)
    {
        return 2;
    }
    const auto scheme = std::filesystem::path(argv[3]).string();
    if (scheme == "wubi-extension" && argc == 5)
    {
        return ime::Dictionary::compileWubiExtension(argv[1], argv[4], argv[2]) ? 0 : 1;
    }
    if (scheme == "recode-wubi" && argc == 5)
    {
        return ime::Dictionary::recodeWubi(argv[1], argv[4], argv[2]) ? 0 : 1;
    }
    if (scheme != "pinyin" && scheme != "wubi")
    {
        return 2;
    }
    using ime::Dictionary;
    auto format = Dictionary::SourceFormat::Rime;
    if (argc == 5)
    {
        const auto source = std::filesystem::path(argv[4]).string();
        if (source == "tsv")
        {
            format = Dictionary::SourceFormat::Tsv;
        }
        else if (source == "priority-tsv")
        {
            format = Dictionary::SourceFormat::PriorityTsv;
        }
        else
        {
            return 2;
        }
    }
    if (!Dictionary::compile(argv[1], argv[2], scheme == "pinyin" ? ime::Scheme::Pinyin : ime::Scheme::Wubi, format))
    {
        std::fputs("Could not compile dictionary\n", stderr);
        return 1;
    }
    return 0;
}
