#pragma once
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
namespace ime::online
{
inline constexpr wchar_t baiduClicks[] = LR"JS(
if (window === top && location.origin === 'https://shurufa.baidu.com') {
    window.addEventListener('click', event => {
        const a = event.target.closest('a[dict-innerid], a[href^="/skin_download?"]');
        if (!a || !event.isTrusted) return;
        event.preventDefault();
        event.stopImmediatePropagation();
        const id = a.getAttribute('dict-innerid');
        if (id === null) location.href = a.href;
        else if (/^[0-9]{1,10}$/.test(id)) location.href = '/dict_innerid_download?innerid=' + id;
    }, true);
}
)JS";

using View = std::wstring_view;

inline constexpr const wchar_t* home[][3]{
    {L"https://skin.qq.pinyin.cn/", L"https://pinyin.sogou.com/skins/", L"https://shurufa.baidu.com/skin"},
    {L"https://cdict.qq.pinyin.cn/", L"https://pinyin.sogou.com/dict/", L"https://shurufa.baidu.com/dict"}};

inline int site(View url, bool dict)
{
    const auto path = url.substr(0, url.find_first_of(L"?#"));
    if (path.starts_with(home[dict][0]))
    {
        const auto tail = path.substr(View(home[dict][0]).size());
        if (tail.empty() || tail == L"index" ||
            (dict ? tail == L"list" || tail == L"detail" : tail == L"skin_list" || tail == L"skin_detail"))
        {
            return 0;
        }
    }
    if (path.starts_with(home[dict][1]))
    {
        return 1;
    }
    if (path == home[dict][2] ||
        path == (dict ? L"https://shurufa.baidu.com/dict_list" : L"https://shurufa.baidu.com/skin_list") ||
        (!dict &&
         (path == L"https://shurufa.baidu.com/skin_info" || path == L"https://shurufa.baidu.com/user_info_skin")))
    {
        return 2;
    }
    return -1;
}

struct Package
{
    std::wstring url;
    std::wstring name;
    std::wstring title;

    std::wstring label() const
    {
        if (title.empty() || title.size() > 100 ||
            std::ranges::any_of(title,
                                [](wchar_t c)
                                {
                                    return c < L' ' || (c >= 0x7f && c <= 0x9f) || (c >= 0x2028 && c <= 0x202e) ||
                                           (c >= 0x2066 && c <= 0x2069);
                                }))
        {
            return name;
        }
        return L"「" + title + L"」";
    }
};

// Only interpolate the vendor and numeric ID from package()'s generated filename.
inline std::wstring skinTitleScript(const Package& item)
{
    return L"(() => { const [vendor, id] = '" + item.name + LR"JS('.split(/[.-]/);
    const find = selector => document.querySelector(selector);
    let title;
    if (vendor === 'qq' && location.origin === 'https://skin.qq.pinyin.cn') {
        const button = find(`.download-link-btn[skinid="${id}"]`);
        title = button?.closest('.skin-item, .skin-basic-info')
            ?.querySelector('.skin-name-link, .item-right-author, .sdb-title')?.textContent;
    } else if (vendor === 'sogou' && location.origin === 'https://pinyin.sogou.com') {
        const path = `/d/skins/download.php?skin_id=${id}`;
        const button = find(`a[href*="${path}&"], a[href$="${path}"]`);
        const link = button?.closest('.skin_dl, .skin_down')?.querySelector('.skindl1, .skin_name');
        title = link?.title || link?.textContent || (button?.closest('#skin_dl_btn') && find('#skin_title')?.textContent);
    } else if (vendor === 'baidu' && location.origin === 'https://shurufa.baidu.com') {
        title = find(`a[skinid="${id}"][skinname]`)?.getAttribute('skinname');
    }
    return title?.replace(/\s+/g, ' ').trim();
})()
)JS";
}

inline bool digits(View id)
{
    return !id.empty() && id.size() <= 10 && id.find_first_not_of(L"0123456789") == View::npos;
}

inline std::optional<Package> package(View url, bool dict)
{
    if (url.size() > 4096 || url.find_first_of(L"\\#\r\n\t ") != View::npos)
    {
        return {};
    }
    // QQ's page resolves its JSON response before navigating to the PC skin.
    constexpr View skins = L"https://dl.qqpy.sogou.com/skin/";
    if (!dict && url.starts_with(skins) && url.ends_with(L".qpys"))
    {
        const auto path = url.substr(skins.size(), url.size() - skins.size() - 5);
        const auto id = path.substr(path.rfind(L'/') + 1);
        if (path.find_first_not_of(L"0123456789/") == View::npos && digits(id))
        {
            return Package{std::wstring(url), L"qq-" + std::wstring(id) + L".qpys"};
        }
        return {};
    }
    struct Link
    {
        View prefix;
        const wchar_t* vendor;
        const wchar_t* extension;
        bool dictionary;
    };
    constexpr Link links[]{{L"https://cdict.qq.pinyin.cn/download?dict_id=", L"qq-", L".qcel", true},
                           {L"https://pinyin.sogou.com/d/skins/download.php?skin_id=", L"sogou-", L".ssf", false},
                           {L"https://pinyin.sogou.com/d/dict/download_cell.php?id=", L"sogou-", L".scel", true},
                           {L"https://shurufa.baidu.com/skin_download?id=", L"baidu-", L".bps", false},
                           {L"https://shurufa.baidu.com/dict_innerid_download?innerid=", L"baidu-", L".bdict", true}};
    for (const auto& link : links)
    {
        if (link.dictionary != dict || !url.starts_with(link.prefix))
        {
            continue;
        }
        auto query = url.substr(link.prefix.size());
        const auto id = query.substr(0, query.find(L'&'));
        auto number = id;
        if (View(link.vendor) == L"qq-")
        {
            if (!id.starts_with(L's') && !id.starts_with(L'q'))
            {
                return {};
            }
            number.remove_prefix(1);
        }
        if (!digits(number))
        {
            return {};
        }
        query.remove_prefix(id.size());
        while (!query.empty())
        {
            if (View(link.vendor) != L"sogou-" ||
                !(query.starts_with(L"&name=") || query.starts_with(L"&rf=") || query.starts_with(L"&f=")))
            {
                return {};
            }
            query.remove_prefix(1);
            query.remove_prefix(std::min(query.size(), query.find(L'&')));
        }
        return Package{std::wstring(url), link.vendor + std::wstring(id) + link.extension};
    }
    return {};
}

inline std::wstring qqRedirect(View url)
{
    constexpr View host = L"dl.qqpy.sogou.com/dict/package/";
    if (!url.starts_with(L"http://") && !url.starts_with(L"https://"))
    {
        return {};
    }
    url.remove_prefix(url.find(L"://") + 3);
    if (!url.starts_with(host) || !url.ends_with(L".qcel"))
    {
        return {};
    }
    const auto path = url.substr(host.size(), url.size() - host.size() - 5);
    const auto slash = path.find(L'/');
    if (slash == View::npos || !digits(path.substr(0, slash)))
    {
        return {};
    }
    const auto file = path.substr(slash + 1);
    if (file.empty() ||
        file.find_first_not_of(L"0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-%") != View::npos)
    {
        return {};
    }
    // Only allow encoded non-ASCII bytes and spaces, never escaped path separators.
    for (auto pos = file.find(L'%'); pos != View::npos; pos = file.find(L'%', pos + 3))
    {
        const auto hex = file.substr(pos + 1, 2);
        if (hex.size() != 2 || hex.find_first_not_of(L"0123456789abcdefABCDEF") != View::npos ||
            (hex.front() < L'8' && hex != L"20"))
        {
            return {};
        }
    }
    return L"https://" + std::wstring(url);
}

} // namespace ime::online
