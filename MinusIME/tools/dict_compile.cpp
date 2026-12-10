#include "engine.h"

#include <cstdio>
#include <cwchar>

int wmain(int argc, wchar_t** argv)
{
    if (argc != 4)
    {
        return 2;
    }
    const std::wstring_view scheme = argv[3];
    if (scheme != L"pinyin" && scheme != L"wubi")
    {
        return 2;
    }
    if (!ime::Dictionary::compile(argv[1], argv[2], scheme == L"pinyin" ? ime::Scheme::Pinyin : ime::Scheme::Wubi))
    {
        std::fwprintf(stderr, L"Could not compile dictionary %ls\n", argv[1]);
        return 1;
    }
    return 0;
}
