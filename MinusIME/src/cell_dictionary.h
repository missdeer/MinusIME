#pragma once
#include "text.h"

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

constexpr const Unit* wubiExtensionFile(BaseDictionarySource source)
{
    return source >= BaseDictionarySource::RimeXsj  ? IME_TEXT("wanxiang_wubixsj.v1.dict")
           : source >= BaseDictionarySource::Rime98 ? IME_TEXT("wanxiang_wubi98.v1.dict")
                                                    : IME_TEXT("wanxiang_wubi86.v1.dict");
}

struct BaseDictionaryInfo
{
    const Unit* file;
    const Unit* label;
};

// Columns follow the source IDs stored in the merged dictionary.
inline constexpr BaseDictionaryInfo baseDictionaries[][static_cast<size_t>(BaseDictionarySource::Count)]{
    {{IME_TEXT("pinyin.v1.dict"), IME_TEXT("Rime拼音")},
     {IME_TEXT("qq_pinyin.v1.dict"), IME_TEXT("QQ拼音")},
     {IME_TEXT("sogou_pinyin.v1.dict"), IME_TEXT("搜狗拼音")},
     {IME_TEXT("baidu_pinyin.v1.dict"), IME_TEXT("百度拼音")},
     {IME_TEXT("wanxiang_pinyin.v1.dict"), IME_TEXT("万象拼音")},
     {IME_TEXT("rime_ice_pinyin.v1.dict"), IME_TEXT("雾凇拼音")},
     {}},
    {{IME_TEXT("wubi.v1.dict"), IME_TEXT("Rime 86五笔")},
     {IME_TEXT("qq_wubi86.v1.dict"), IME_TEXT("QQ 86五笔")},
     {IME_TEXT("sogou_wubi86.v1.dict"), IME_TEXT("搜狗 86五笔")},
     {IME_TEXT("baidu_wubi.v1.dict"), IME_TEXT("百度 86五笔")},
     {},
     {},
     {IME_TEXT("jidian_wubi86.v1.dict"), IME_TEXT("极点 86五笔")},
     {IME_TEXT("wubi98.v1.dict"), IME_TEXT("Rime 98五笔")},
     {IME_TEXT("qq_wubi98.v1.dict"), IME_TEXT("QQ 98五笔")},
     {IME_TEXT("sogou_wubi98.v1.dict"), IME_TEXT("搜狗 98五笔")},
     {IME_TEXT("baidu_wubi98.v1.dict"), IME_TEXT("百度 98五笔")},
     {IME_TEXT("jidian_wubi98.v1.dict"), IME_TEXT("极点 98五笔")},
     {IME_TEXT("wubixsj.v1.dict"), IME_TEXT("Rime 新世纪五笔")},
     {IME_TEXT("qq_wubixsj.v1.dict"), IME_TEXT("QQ 新世纪五笔")},
     {IME_TEXT("sogou_wubixsj.v1.dict"), IME_TEXT("搜狗 新世纪五笔")},
     {IME_TEXT("baidu_wubixsj.v1.dict"), IME_TEXT("百度 新世纪五笔")},
     {IME_TEXT("jidian_wubixsj.v1.dict"), IME_TEXT("极点 新世纪五笔")}},
};

enum class CellDictionaryResult
{
    Saved,
    InvalidSource,
    Duplicate,
    Unavailable
};

std::optional<std::vector<Text>> listCellDictionaries(const std::filesystem::path& merged);
std::optional<BaseDictionarySource> selectedBaseDictionary(const std::filesystem::path& merged) noexcept;
bool selectBaseDictionary(const std::filesystem::path& base, const std::filesystem::path& merged, Scheme scheme,
                          BaseDictionarySource selection) noexcept;
CellDictionaryResult importCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, const std::filesystem::path& source,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);
CellDictionaryResult removeCellDictionary(const std::filesystem::path& base, const std::filesystem::path& merged,
                                          Scheme scheme, TextView name,
                                          BaseDictionarySource selection = BaseDictionarySource::Rime);

} // namespace ime
