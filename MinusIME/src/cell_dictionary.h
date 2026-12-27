#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ime
{

enum class Scheme;

enum class BaseDictionarySource : unsigned
{
    Rime,
    Qq,
    Sogou,
    Baidu,
    Wanxiang,
    RimeIce,
    Jidian,
    Rime98,
    Qq98,
    Sogou98,
    Baidu98,
    Jidian98,
    RimeXsj,
    QqXsj,
    SogouXsj,
    BaiduXsj,
    JidianXsj,
    Count
};

constexpr const wchar_t* wubiExtensionFile(BaseDictionarySource source)
{
    return source >= BaseDictionarySource::RimeXsj  ? L"wanxiang_wubixsj.v1.dict"
           : source >= BaseDictionarySource::Rime98 ? L"wanxiang_wubi98.v1.dict"
                                                    : L"wanxiang_wubi86.v1.dict";
}

struct BaseDictionaryInfo
{
    const wchar_t* file;
    const wchar_t* label;
};

// Columns follow the source IDs stored in the merged dictionary.
inline constexpr BaseDictionaryInfo baseDictionaries[][static_cast<size_t>(BaseDictionarySource::Count)]{
    {{L"pinyin.v1.dict", L"Rime拼音"},
     {L"qq_pinyin.v1.dict", L"QQ拼音"},
     {L"sogou_pinyin.v1.dict", L"搜狗拼音"},
     {L"baidu_pinyin.v1.dict", L"百度拼音"},
     {L"wanxiang_pinyin.v1.dict", L"万象拼音"},
     {L"rime_ice_pinyin.v1.dict", L"雾凇拼音"},
     {}},
    {{L"wubi.v1.dict", L"Rime 86五笔"},
     {L"qq_wubi86.v1.dict", L"QQ 86五笔"},
     {L"sogou_wubi86.v1.dict", L"搜狗 86五笔"},
     {L"baidu_wubi.v1.dict", L"百度 86五笔"},
     {},
     {},
     {L"jidian_wubi86.v1.dict", L"极点 86五笔"},
     {L"wubi98.v1.dict", L"Rime 98五笔"},
     {L"qq_wubi98.v1.dict", L"QQ 98五笔"},
     {L"sogou_wubi98.v1.dict", L"搜狗 98五笔"},
     {L"baidu_wubi98.v1.dict", L"百度 98五笔"},
     {L"jidian_wubi98.v1.dict", L"极点 98五笔"},
     {L"wubixsj.v1.dict", L"Rime 新世纪五笔"},
     {L"qq_wubixsj.v1.dict", L"QQ 新世纪五笔"},
     {L"sogou_wubixsj.v1.dict", L"搜狗 新世纪五笔"},
     {L"baidu_wubixsj.v1.dict", L"百度 新世纪五笔"},
     {L"jidian_wubixsj.v1.dict", L"极点 新世纪五笔"}},
};

enum class CellDictionaryResult
{
    Saved,
    InvalidSource,
    Duplicate,
    Unavailable
};

std::optional<std::vector<std::wstring>> listCellDictionaries(const std::filesystem::path& merged);
std::optional<BaseDictionarySource> selectedBaseDictionary(const std::filesystem::path& merged) noexcept;
bool selectBaseDictionary(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
                          BaseDictionarySource selection) noexcept;
CellDictionaryResult importCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, const std::filesystem::path& source,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);
CellDictionaryResult removeCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, std::wstring_view name,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);

} // namespace ime
