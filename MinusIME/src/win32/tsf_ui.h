#pragma once

#include "server.h"

#include <ctffunc.h>
#include <olectl.h>
#include <wrl/implements.h>
#include <algorithm>
#include <functional>
#include <utility>

namespace ime
{
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using ClassicCom = Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>;

struct ModeCompartment
{
    ComPtr<ITfCompartment> value;
    ComPtr<ITfSource> source;
    DWORD cookie{TF_INVALID_COOKIE};

    void connect(ITfCompartmentMgr* manager, REFGUID id, ITfCompartmentEventSink* sink)
    {
        if (SUCCEEDED(manager->GetCompartment(id, &value)) && SUCCEEDED(value.As(&source)))
        {
            source->AdviseSink(__uuidof(ITfCompartmentEventSink), sink, &cookie);
        }
    }
    void disconnect()
    {
        if (cookie != TF_INVALID_COOKIE)
        {
            source->UnadviseSink(cookie);
            cookie = TF_INVALID_COOKIE;
        }
        source.Reset();
        value.Reset();
    }
    LONG read(LONG fallback) const
    {
        VARIANT data{};
        if (value && value->GetValue(&data) == S_OK && data.vt == VT_I4)
        {
            fallback = data.lVal;
        }
        VariantClear(&data);
        return fallback;
    }
    void write(TfClientId client, LONG bits) const
    {
        if (value && read(~bits) != bits)
        {
            VARIANT data{};
            data.vt = VT_I4;
            data.lVal = bits;
            value->SetValue(client, &data);
        }
    }
};

inline HRESULT copyText(BSTR* out, const wchar_t* text)
{
    if (!out)
    {
        return E_POINTER;
    }
    *out = SysAllocString(text);
    return *out ? S_OK : E_OUTOFMEMORY;
}

inline constexpr GUID preeditAttribute{0x26631745, 0x1543, 0x47ae, {0xbe, 0xce, 0xfa, 0x0d, 0x87, 0x33, 0xec, 0x3a}};

class PreeditInfo final : public RuntimeClass<ClassicCom, ITfDisplayAttributeInfo>
{
  public:
    PreeditInfo()
    {
        Reset();
    }
    STDMETHODIMP GetGUID(GUID* id) override
    {
        if (!id)
        {
            return E_POINTER;
        }
        *id = preeditAttribute;
        return S_OK;
    }
    STDMETHODIMP GetDescription(BSTR* out) override
    {
        return copyText(out, L"减减未转换文本");
    }
    STDMETHODIMP GetAttributeInfo(TF_DISPLAYATTRIBUTE* out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        *out = style_;
        return S_OK;
    }
    STDMETHODIMP SetAttributeInfo(const TF_DISPLAYATTRIBUTE* style) override
    {
        if (!style)
        {
            return E_POINTER;
        }
        style_ = *style;
        return S_OK;
    }
    STDMETHODIMP Reset() override
    {
        style_ = {};
        style_.lsStyle = TF_LS_DOT;
        style_.bAttr = TF_ATTR_INPUT;
        return S_OK;
    }

  private:
    ModuleReference module_;
    TF_DISPLAYATTRIBUTE style_{};
};

class AttributeEnum final : public RuntimeClass<ClassicCom, IEnumTfDisplayAttributeInfo>
{
  public:
    explicit AttributeEnum(bool done = false) : done_(done)
    {
    }
    STDMETHODIMP Clone(IEnumTfDisplayAttributeInfo** out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        *out = Make<AttributeEnum>(done_).Detach();
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP Next(ULONG count, ITfDisplayAttributeInfo** items, ULONG* fetched) override
    {
        if (fetched)
        {
            *fetched = 0;
        }
        if (!count)
        {
            return S_OK;
        }
        if (!items || (count > 1 && !fetched))
        {
            return E_POINTER;
        }
        if (done_)
        {
            return S_FALSE;
        }
        *items = Make<PreeditInfo>().Detach();
        if (!*items)
        {
            return E_OUTOFMEMORY;
        }
        done_ = true;
        if (fetched)
        {
            *fetched = 1;
        }
        return count == 1 ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override
    {
        done_ = false;
        return S_OK;
    }
    STDMETHODIMP Skip(ULONG count) override
    {
        if (!count)
        {
            return S_OK;
        }
        const bool skipped = !done_ && count == 1;
        done_ = true;
        return skipped ? S_OK : S_FALSE;
    }

  private:
    ModuleReference module_;
    bool done_;
};

template <class Interface> class WindowElement : public RuntimeClass<ClassicCom, Interface>
{
  public:
    WindowElement(GUID id, const wchar_t* description) : guid_(id), description_(description)
    {
    }
    STDMETHODIMP GetGUID(GUID* id) override
    {
        if (!id)
        {
            return E_POINTER;
        }
        *id = guid_;
        return S_OK;
    }
    STDMETHODIMP GetDescription(BSTR* text) override
    {
        return copyText(text, description_);
    }
    STDMETHODIMP Show(BOOL visible) override
    {
        if (allowed == (visible != FALSE))
        {
            return S_OK;
        }
        allowed = visible != FALSE;
        if (visibility)
        {
            try
            {
                visibility(allowed);
            }
            catch (...)
            {
                return E_FAIL;
            }
        }
        return S_OK;
    }
    STDMETHODIMP IsShown(BOOL* shown) override
    {
        if (!shown)
        {
            return E_POINTER;
        }
        *shown = allowed && visibility;
        return S_OK;
    }

    void update(ITfUIElementMgr* manager, bool uiOnly)
    {
        if (id_ == TF_INVALID_UIELEMENTID)
        {
            BOOL show = TRUE;
            DWORD id = TF_INVALID_UIELEMENTID;
            if (manager && SUCCEEDED(manager->BeginUIElement(this, &show, &id)))
            {
                if (!visibility)
                {
                    manager->EndUIElement(id);
                    return;
                }
                id_ = id;
                allowed = allowed && show;
            }
            else
            {
                allowed = !uiOnly;
            }
        }
        if (manager && id_ != TF_INVALID_UIELEMENTID)
        {
            manager->UpdateUIElement(id_);
        }
    }
    void end(ITfUIElementMgr* manager)
    {
        visibility = {};
        allowed = false;
        if (manager && id_ != TF_INVALID_UIELEMENTID)
        {
            manager->EndUIElement(std::exchange(id_, TF_INVALID_UIELEMENTID));
        }
    }
    bool allowed{true};
    std::function<void(bool)> visibility;

  private:
    ModuleReference module_;
    GUID guid_;
    const wchar_t* description_;
    DWORD id_{TF_INVALID_UIELEMENTID};
};

using StatusElement = WindowElement<ITfUIElement>;
class CandidateElement final
    : public WindowElement<Microsoft::WRL::ChainInterfaces<ITfCandidateListUIElement, ITfUIElement>>
{
  public:
    CandidateElement()
        : WindowElement({0xc64dfb8f, 0x6284, 0x44dd, {0x91, 0x8a, 0x65, 0x11, 0xa4, 0x08, 0x56, 0xa8}}, L"减减候选词")
    {
    }
    STDMETHODIMP GetUpdatedFlags(DWORD* flags) override
    {
        if (!flags)
        {
            return E_POINTER;
        }
        *flags = TF_CLUIE_DOCUMENTMGR | TF_CLUIE_COUNT | TF_CLUIE_SELECTION | TF_CLUIE_STRING | TF_CLUIE_PAGEINDEX |
                 TF_CLUIE_CURRENTPAGE;
        return S_OK;
    }
    STDMETHODIMP GetDocumentMgr(ITfDocumentMgr** out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        return document.CopyTo(out);
    }
    STDMETHODIMP GetCount(UINT* count) override
    {
        if (!count)
        {
            return E_POINTER;
        }
        *count = static_cast<UINT>(items.size());
        return S_OK;
    }
    STDMETHODIMP GetSelection(UINT* index) override
    {
        if (!index)
        {
            return E_POINTER;
        }
        *index = selection;
        return S_OK;
    }
    STDMETHODIMP GetString(UINT index, BSTR* out) override
    {
        if (!out)
        {
            return E_POINTER;
        }
        *out = nullptr;
        if (index >= items.size())
        {
            return E_INVALIDARG;
        }
        return copyText(out, items[index].c_str());
    }
    STDMETHODIMP GetPageIndex(UINT* indices, UINT size, UINT* count) override
    {
        if (!count || (size && !indices))
        {
            return E_POINTER;
        }
        *count = static_cast<UINT>(pages.size());
        if (size)
        {
            std::copy_n(pages.begin(), std::min(size, *count), indices);
        }
        return size >= *count ? S_OK : S_FALSE;
    }
    STDMETHODIMP SetPageIndex(UINT* indices, UINT count) override
    {
        if (!indices || !count || indices[0] != 0 || count > items.size())
        {
            return E_INVALIDARG;
        }
        for (UINT i = 1; i < count; ++i)
        {
            if (indices[i] <= indices[i - 1] || indices[i] >= items.size())
            {
                return E_INVALIDARG;
            }
        }
        try
        {
            pages.assign(indices, indices + count);
        }
        catch (...)
        {
            return E_OUTOFMEMORY;
        }
        return S_OK;
    }
    STDMETHODIMP GetCurrentPage(UINT* page) override
    {
        if (!page)
        {
            return E_POINTER;
        }
        *page = pages.empty() ? 0 : static_cast<UINT>(std::ranges::upper_bound(pages, selection) - pages.begin() - 1);
        return S_OK;
    }
    ComPtr<ITfDocumentMgr> document;
    std::vector<std::wstring> items;
    std::vector<UINT> pages;
    std::vector<UINT> sourcePages;
    UINT selection{};
};

class ModeButton final
    : public RuntimeClass<ClassicCom, Microsoft::WRL::ChainInterfaces<ITfLangBarItemButton, ITfLangBarItem>, ITfSource>
{
  public:
    explicit ModeButton(const Profile& profile) : profile_(profile)
    {
    }
    STDMETHODIMP GetInfo(TF_LANGBARITEMINFO* info) override
    {
        if (!info)
        {
            return E_POINTER;
        }
        *info = {profile_.clsid,
                 GUID_LBI_INPUTMODE,
                 TF_LBI_STYLE_BTN_BUTTON | TF_LBI_STYLE_SHOWNINTRAY | TF_LBI_STYLE_TEXTCOLORICON,
                 0,
                 {}};
        wcscpy_s(info->szDescription, profile_.chinese);
        return S_OK;
    }
    STDMETHODIMP GetStatus(DWORD* status) override
    {
        if (!status)
        {
            return E_POINTER;
        }
        *status = hidden_ ? TF_LBI_STATUS_HIDDEN : 0;
        return S_OK;
    }
    STDMETHODIMP Show(BOOL show) override
    {
        if (hidden_ != !show)
        {
            hidden_ = !show;
            if (sink_)
            {
                sink_->OnUpdate(TF_LBI_STATUS);
            }
        }
        return S_OK;
    }
    STDMETHODIMP GetTooltipString(BSTR* text) override
    {
        return copyText(text, chinese_ ? L"中文模式，点击切换到英文" : L"英文模式，点击切换到中文");
    }
    STDMETHODIMP GetText(BSTR* text) override
    {
        return copyText(text, chinese_ ? L"中" : L"A");
    }
    STDMETHODIMP GetIcon(HICON* icon) override
    {
        if (!icon)
        {
            return E_POINTER;
        }
        // Monochrome 16-pixel glyphs let the input indicator choose the foreground color.
        constexpr BYTE zh[32]{0,  0,   1,  128, 1,  128, 1, 128, 63, 252, 33, 132, 33, 132, 33, 132,
                              33, 132, 63, 252, 33, 132, 1, 128, 1,  128, 1,  128, 1,  128, 0,  0};
        constexpr BYTE en[32]{0,  0,  0,  0,   1,  128, 3,  192, 3,  192, 6,  96, 6, 96, 12, 48,
                              12, 48, 31, 248, 31, 248, 24, 24,  48, 12,  48, 12, 0, 0,  0,  0};
        BYTE mask[32]{}, pixels[32]{};
        for (size_t i = 0; i < std::size(mask); ++i)
        {
            mask[i] = static_cast<BYTE>(~(chinese_ ? zh[i] : en[i]));
        }
        *icon = CreateIcon(module, 16, 16, 1, 1, mask, pixels);
        return *icon ? S_OK : E_FAIL;
    }
    STDMETHODIMP OnClick(TfLBIClick click, POINT, const RECT*) override
    {
        if (click != TF_LBI_CLK_LEFT || !toggle)
        {
            return S_FALSE;
        }
        toggle();
        return S_OK;
    }
    STDMETHODIMP InitMenu(ITfMenu*) override
    {
        return E_NOTIMPL;
    }
    STDMETHODIMP OnMenuSelect(UINT) override
    {
        return E_NOTIMPL;
    }
    STDMETHODIMP AdviseSink(REFIID iid, IUnknown* sink, DWORD* cookie) override
    {
        if (!sink || !cookie)
        {
            return E_POINTER;
        }
        if (iid != __uuidof(ITfLangBarItemSink))
        {
            return CONNECT_E_CANNOTCONNECT;
        }
        if (sink_)
        {
            return CONNECT_E_ADVISELIMIT;
        }
        HRESULT hr = sink->QueryInterface(IID_PPV_ARGS(&sink_));
        if (SUCCEEDED(hr))
        {
            *cookie = 1;
        }
        return hr;
    }
    STDMETHODIMP UnadviseSink(DWORD cookie) override
    {
        if (cookie != 1 || !sink_)
        {
            return CONNECT_E_NOCONNECTION;
        }
        sink_.Reset();
        return S_OK;
    }
    void update(bool chinese)
    {
        if (chinese_ != chinese)
        {
            chinese_ = chinese;
            if (sink_)
            {
                sink_->OnUpdate(TF_LBI_BTNALL);
            }
        }
    }
    std::function<void()> toggle;

  private:
    ModuleReference module_;
    const Profile& profile_;
    ComPtr<ITfLangBarItemSink> sink_;
    bool chinese_{true};
    bool hidden_{};
};

} // namespace ime
