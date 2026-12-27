#include "engine.h"

#include <cstdio>
#include <cwchar>

int wmain(int argc, wchar_t** argv)
{
    if (argc != 4 && argc != 5)
    {
        return 2;
    }
    const std::wstring_view scheme = argv[3];
    if (scheme == L"wubi-extension" && argc == 5)
    {
        return ime::Dictionary::compileWubiExtension(argv[1], argv[4], argv[2]) ? 0 : 1;
    }
    if (scheme == L"recode-wubi" && argc == 5)
    {
        return ime::Dictionary::recodeWubi(argv[1], argv[4], argv[2]) ? 0 : 1;
    }
    if (scheme != L"pinyin" && scheme != L"wubi")
    {
        return 2;
    }
    using ime::Dictionary;
    auto format = Dictionary::SourceFormat::Rime;
    if (argc == 5)
    {
        const std::wstring_view source = argv[4];
        if (source == L"tsv")
        {
            format = Dictionary::SourceFormat::Tsv;
        }
        else if (source == L"priority-tsv")
        {
            format = Dictionary::SourceFormat::PriorityTsv;
        }
        else
        {
            return 2;
        }
    }
    if (!Dictionary::compile(argv[1], argv[2], scheme == L"pinyin" ? ime::Scheme::Pinyin : ime::Scheme::Wubi, format))
    {
        std::fwprintf(stderr, L"Could not compile dictionary %ls\n", argv[1]);
        return 1;
    }
    return 0;
}
