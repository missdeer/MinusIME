#include "server.h"
#include "paths.h"
#include "settings.h"
#include "skin.h"
#include "tsf_ui.h"

#include <initguid.h>
#include <inputscope.h>
#include <mmsystem.h>

#include <algorithm>
#include <functional>
#include <format>
#include <list>
#include <fstream>
#include <sstream>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace ime
{
namespace
{

class EditSession final : public ITfEditSession
{
  public:
    explicit EditSession(std::function<HRESULT(TfEditCookie)> action) : action_(std::move(action))
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(ITfEditSession))
        {
            return E_NOINTERFACE;
        }
        *result = static_cast<ITfEditSession*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++references_;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --references_;
        if (!remaining)
        {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override
    {
        try
        {
            return action_(cookie);
        }
        catch (...)
        {
            return E_FAIL;
        }
    }

  private:
    ModuleReference moduleReference_;
    std::atomic_ulong references_{1};
    std::function<HRESULT(TfEditCookie)> action_;
};

HRESULT edit(TfClientId client, ITfContext* context, DWORD access, std::function<HRESULT(TfEditCookie)> action)
{
    ComPtr<ITfEditSession> session;
    session.Attach(new EditSession(std::move(action)));
    HRESULT result = E_FAIL;
    const HRESULT hr = context->RequestEditSession(client, session.Get(), access | TF_ES_READWRITE, &result);
    return FAILED(hr) ? hr : result;
}

std::shared_ptr<const Dictionary> dictionaryFor(Scheme scheme, const std::filesystem::path& data,
                                                const std::filesystem::path& merged)
{
    static std::mutex mutex;
    static std::array<std::weak_ptr<const Dictionary>, static_cast<size_t>(BaseDictionarySource::Count)>
        dictionaries[2];
    static std::array<std::weak_ptr<const Dictionary>, 2> mergedDictionaries;
    std::scoped_lock lock(mutex);
    const auto index = scheme == Scheme::Pinyin ? 0 : 1;
    if (!merged.empty())
    {
        auto& mergedDictionary = mergedDictionaries[index];
        auto result = Dictionary::load(merged, scheme, mergedDictionary.lock());
        mergedDictionary = result;
        if (result)
        {
            return result;
        }
    }
    const auto source = selectedSource(scheme, merged);
    const auto loadBase = [&](BaseDictionarySource selection)
    {
        auto& entry = dictionaries[index][static_cast<size_t>(selection)];
        auto result = entry.lock();
        if (!result)
        {
            result = Dictionary::load(baseDictionaryPath(scheme, selection, data), scheme);
            entry = result;
        }
        return result;
    };
    auto result = loadBase(source);
    return result || source == BaseDictionarySource::Rime ? result : loadBase(BaseDictionarySource::Rime);
}

struct LearningSession
{
    ModuleReference module;
    Association association;

    LearningSession(const std::filesystem::path& corpus, std::filesystem::path userFile, uint8_t dictionarySize)
        : association(corpus, std::move(userFile), 1, dictionarySize)
    {
    }
};

std::mutex deferredLearningMutex;
std::list<LearningSession> deferredLearning;

bool saveLearning(Association& association) noexcept
{
    try
    {
        return association.save();
    }
    catch (...)
    {
    }
    return false;
}

void retryLearning()
{
    std::list<LearningSession> pending;
    {
        std::scoped_lock lock(deferredLearningMutex);
        pending.splice(pending.end(), deferredLearning);
    }
    for (auto item = pending.begin(); item != pending.end();)
    {
        if (saveLearning(item->association))
        {
            item = pending.erase(item);
        }
        else
        {
            ++item;
        }
    }
    std::scoped_lock lock(deferredLearningMutex);
    deferredLearning.splice(deferredLearning.end(), pending);
}

HRESULT cancelPreedit(ITfComposition* composition, TfEditCookie cookie, bool& eraseText)
{
    if (eraseText)
    {
        ComPtr<ITfRange> range;
        HRESULT hr = composition->GetRange(&range);
        if (FAILED(hr))
        {
            return hr;
        }
        hr = range->SetText(cookie, 0, L"", 0);
        if (FAILED(hr))
        {
            return hr;
        }
        eraseText = false;
    }
    return composition->EndComposition(cookie);
}

ComPtr<ITfRange> selection(ITfContext* context, TfEditCookie cookie)
{
    TF_SELECTION selected{};
    ULONG fetched = 0;
    ComPtr<ITfRange> range;
    if (SUCCEEDED(context->GetSelection(cookie, TF_DEFAULT_SELECTION, 1, &selected, &fetched)) && fetched)
    {
        range.Attach(selected.range);
    }
    return range;
}

bool sameCaret(ITfRange* selected, ITfRange* previous, TfEditCookie cookie)
{
    if (!selected || !previous)
    {
        return false;
    }
    BOOL empty = FALSE;
    LONG order = 0;
    return SUCCEEDED(selected->IsEmpty(cookie, &empty)) && empty &&
           SUCCEEDED(selected->CompareStart(cookie, previous, TF_ANCHOR_START, &order)) && order == 0;
}

bool sensitiveScope(ITfContext* context, ITfRange* range, TfEditCookie cookie)
{
    if (const HWND focus = GetFocus())
    {
        wchar_t className[64]{};
        GetClassNameW(focus, className, static_cast<int>(std::size(className)));
        if ((_wcsicmp(className, L"Edit") == 0 || _wcsnicmp(className, L"RichEdit", 8) == 0) &&
            (GetWindowLongPtrW(focus, GWL_STYLE) & ES_PASSWORD))
        {
            return true;
        }
    }
    ComPtr<ITfReadOnlyProperty> property;
    if (FAILED(context->GetAppProperty(GUID_PROP_INPUTSCOPE, &property)))
    {
        return false;
    }
    VARIANT value{};
    bool sensitive = false;
    if (SUCCEEDED(property->GetValue(cookie, range, &value)) && value.vt == VT_UNKNOWN && value.punkVal)
    {
        ComPtr<ITfInputScope> scope;
        if (SUCCEEDED(value.punkVal->QueryInterface(IID_PPV_ARGS(&scope))))
        {
            InputScope* values = nullptr;
            UINT count = 0;
            if (SUCCEEDED(scope->GetInputScopes(&values, &count)) && values)
            {
                for (UINT i = 0; i < count; ++i)
                {
                    switch (values[i])
                    {
                    case IS_PASSWORD:
                    case IS_NUMERIC_PASSWORD:
                    case IS_NUMERIC_PIN:
                    case IS_ALPHANUMERIC_PIN:
                    case IS_ALPHANUMERIC_PIN_SET:
                    case IS_NUMBER:
                    case IS_DIGITS:
                    case IS_NUMBER_FULLWIDTH:
                    case IS_TELEPHONE_FULLTELEPHONENUMBER:
                        sensitive = true;
                    }
                }
            }
            CoTaskMemFree(values);
        }
    }
    VariantClear(&value);
    return sensitive;
}

bool disabled(ITfContext* context)
{
    ComPtr<ITfCompartmentMgr> manager;
    if (FAILED(context->QueryInterface(IID_PPV_ARGS(&manager))))
    {
        return false;
    }
    for (const GUID* id : {&GUID_COMPARTMENT_KEYBOARD_DISABLED, &GUID_COMPARTMENT_EMPTYCONTEXT})
    {
        ComPtr<ITfCompartment> compartment;
        VARIANT value{};
        if (FAILED(manager->GetCompartment(*id, &compartment)))
        {
            continue;
        }
        const bool blocked = SUCCEEDED(compartment->GetValue(&value)) && value.vt == VT_I4 && value.lVal != 0;
        VariantClear(&value);
        if (blocked)
        {
            return true;
        }
    }
    return false;
}

class Service final : public ITfTextInputProcessorEx,
                      public ITfCompartmentEventSink,
                      public ITfDisplayAttributeProvider,
                      public ITfKeyEventSink,
                      public ITfThreadMgrEventSink,
                      public ITfThreadFocusSink,
                      public ITfCompositionSink
{
  public:
    explicit Service(const Profile& profile) : profile_(profile)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(ITfTextInputProcessor) || iid == __uuidof(ITfTextInputProcessorEx))
        {
            *result = static_cast<ITfTextInputProcessorEx*>(this);
        }
        else if (iid == __uuidof(ITfCompartmentEventSink))
        {
            *result = static_cast<ITfCompartmentEventSink*>(this);
        }
        else if (iid == __uuidof(ITfDisplayAttributeProvider))
        {
            *result = static_cast<ITfDisplayAttributeProvider*>(this);
        }
        else if (iid == __uuidof(ITfKeyEventSink))
        {
            *result = static_cast<ITfKeyEventSink*>(this);
        }
        else if (iid == __uuidof(ITfThreadMgrEventSink))
        {
            *result = static_cast<ITfThreadMgrEventSink*>(this);
        }
        else if (iid == __uuidof(ITfThreadFocusSink))
        {
            *result = static_cast<ITfThreadFocusSink*>(this);
        }
        else if (iid == __uuidof(ITfCompositionSink))
        {
            *result = static_cast<ITfCompositionSink*>(this);
        }
        else
        {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return ++references_;
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = --references_;
        if (!remaining)
        {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Activate(ITfThreadMgr* manager, TfClientId client) override
    {
        return ActivateEx(manager, client, 0);
    }

    HRESULT STDMETHODCALLTYPE ActivateEx(ITfThreadMgr* manager, TfClientId client, DWORD flags) override
    {
        if (!manager || manager_)
        {
            return E_INVALIDARG;
        }
        ComPtr<ITfThreadMgrEx> extended;
        DWORD activeFlags{};
        if (SUCCEEDED(manager->QueryInterface(IID_PPV_ARGS(&extended))) &&
            SUCCEEDED(extended->GetActiveFlags(&activeFlags)))
        {
            flags |= activeFlags;
        }
        if (flags & TF_TMAE_SECUREMODE)
        {
            return E_NOTIMPL;
        }
        uiOnly_ = (flags & TF_TMAE_UIELEMENTENABLEDONLY) != 0;
        immersive_ = (flags & TF_TMF_IMMERSIVEMODE) != 0;
        try
        {
            dataDirectory_ = modulePath().parent_path() / L"data";
            mergedDictionary_.clear();
            skinDirectory_.clear();
            const auto local = immersive_ ? std::filesystem::path{} : userDirectory();
            if (!local.empty())
            {
                mergedDictionary_ =
                    local / L"dictionaries" / baseDictionaries[static_cast<size_t>(profile_.scheme)][0].file;
            }
            refreshDictionary();
            if (!dictionary_)
            {
                return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            }
            std::filesystem::path learning;
            if (!local.empty())
            {
                learning = local / L"assoc" / (profile_.scheme == Scheme::Pinyin ? L"pinyin.sqlite3" : L"wubi.sqlite3");
                skinDirectory_ = local / L"skins";
            }
            if (!immersive_)
            {
                retryLearning();
            }
            settings_ = loadSettings(profile_.scheme);
            learning_.emplace_back(dataDirectory_ / L"association.txt", std::move(learning), settings_.dictionarySize);
            applySettings();
            skin_.load(skinDirectory_);
            manager_ = manager;
            manager_.As(&ui_);
            if (SUCCEEDED(manager_.As(&languageBar_)))
            {
                modeButton_ = Make<ModeButton>(profile_);
                if (modeButton_)
                {
                    modeButton_->update(chinese_);
                    modeButton_->toggle = [this]
                    {
                        statusClick(this, StatusButton::Language, nullptr);
                    };
                    if (FAILED(languageBar_->AddItem(modeButton_.Get())))
                    {
                        modeButton_.Reset();
                    }
                }
            }
            client_ = client;
            ComPtr<ITfCompartmentMgr> compartments;
            if (SUCCEEDED(manager_.As(&compartments)))
            {
                open_.connect(compartments.Get(), GUID_COMPARTMENT_KEYBOARD_OPENCLOSE, this);
                conversion_.connect(compartments.Get(), GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION, this);
            }
            ComPtr<ITfCategoryMgr> categories;
            if (SUCCEEDED(
                    CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&categories))))
            {
                categories->RegisterGUID(preeditAttribute, &attributeAtom_);
            }
            BOOL focused = FALSE;
            if (SUCCEEDED(manager_->IsThreadFocus(&focused)))
            {
                threadFocused_ = focused != FALSE;
            }
            HRESULT hr = manager_.As(&source_);
            if (SUCCEEDED(hr))
            {
                hr = source_->AdviseSink(__uuidof(ITfThreadMgrEventSink), static_cast<ITfThreadMgrEventSink*>(this),
                                         &focusCookie_);
            }
            if (SUCCEEDED(hr))
            {
                hr = source_->AdviseSink(__uuidof(ITfThreadFocusSink), static_cast<ITfThreadFocusSink*>(this),
                                         &threadFocusCookie_);
            }
            if (SUCCEEDED(hr))
            {
                hr = manager_.As(&keys_);
            }
            if (SUCCEEDED(hr))
            {
                hr = keys_->AdviseKeyEventSink(client_, this, TRUE);
                keysAdvised_ = SUCCEEDED(hr);
            }
            if (FAILED(hr))
            {
                Deactivate();
            }
            return hr;
        }
        catch (...)
        {
            Deactivate();
            return E_FAIL;
        }
    }

    HRESULT STDMETHODCALLTYPE Deactivate() override
    {
        const HRESULT cancelled = boundary();
        foreground_ = false;
        if (modeButton_)
        {
            modeButton_->toggle = {};
            languageBar_->RemoveItem(modeButton_.Get());
            modeButton_.Reset();
        }
        languageBar_.Reset();
        open_.disconnect();
        conversion_.disconnect();
        attributeAtom_ = TF_INVALID_GUIDATOM;
        threadFocused_ = false;
        hideStatus();
        hideCandidates();
        ui_.Reset();
        if (keysAdvised_)
        {
            keys_->UnadviseKeyEventSink(client_);
        }
        keysAdvised_ = false;
        if (focusCookie_ != TF_INVALID_COOKIE)
        {
            source_->UnadviseSink(focusCookie_);
        }
        focusCookie_ = TF_INVALID_COOKIE;
        if (threadFocusCookie_ != TF_INVALID_COOKIE)
        {
            source_->UnadviseSink(threadFocusCookie_);
        }
        threadFocusCookie_ = TF_INVALID_COOKIE;
        keys_.Reset();
        source_.Reset();
        manager_.Reset();
        client_ = TF_CLIENTID_NULL;
        HRESULT result = FAILED(cancelled) ? cancelled : S_OK;
        if (!learning_.empty())
        {
            if (saveLearning(learning_.front().association))
            {
                learning_.clear();
            }
            else
            {
                std::scoped_lock lock(deferredLearningMutex);
                deferredLearning.splice(deferredLearning.end(), learning_);
                result = E_FAIL;
            }
        }
        wubi_.reset();
        wubiExtension_.reset();
        dictionary_.reset();
        eatenKeys_.fill(false);
        return result;
    }

    HRESULT STDMETHODCALLTYPE OnChange(REFGUID id) override
    {
        if (!foreground_ || publishing_)
        {
            return S_OK;
        }
        const bool previous = chinese_;
        if (id == GUID_COMPARTMENT_KEYBOARD_OPENCLOSE)
        {
            setLanguage(open_.read(chinese_) != 0);
        }
        else if (id == GUID_COMPARTMENT_KEYBOARD_INPUTMODE_CONVERSION)
        {
            const LONG mode = conversion_.read(modeBits());
            setLanguage((mode & TF_CONVERSIONMODE_NATIVE) != 0);
            fullWidth_ = (mode & TF_CONVERSIONMODE_FULLSHAPE) != 0;
            chinesePunctuation_ = (mode & TF_CONVERSIONMODE_SYMBOL) != 0;
        }
        if (chinese_ != previous)
        {
            boundary();
        }
        updateStatus();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumDisplayAttributeInfo(IEnumTfDisplayAttributeInfo** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = Microsoft::WRL::Make<AttributeEnum>().Detach();
        return *result ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE GetDisplayAttributeInfo(REFGUID id, ITfDisplayAttributeInfo** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (id != preeditAttribute)
        {
            return E_INVALIDARG;
        }
        *result = Microsoft::WRL::Make<PreeditInfo>().Detach();
        return *result ? S_OK : E_OUTOFMEMORY;
    }

    HRESULT STDMETHODCALLTYPE OnSetFocus(BOOL foreground) override
    {
        foreground_ = foreground != FALSE;
        if (!foreground)
        {
            boundary();
            eatenKeys_.fill(false);
        }
        else
        {
            reloadSettings();
        }
        updateStatus();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnSetFocus(ITfDocumentMgr* document, ITfDocumentMgr*) override
    {
        boundary();
        eatenKeys_.fill(false);
        updateStatus(document);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnSetThreadFocus() override
    {
        threadFocused_ = true;
        reloadSettings();
        updateStatus();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnKillThreadFocus() override
    {
        threadFocused_ = false;
        boundary();
        eatenKeys_.fill(false);
        updateStatus();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnInitDocumentMgr(ITfDocumentMgr*) override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnUninitDocumentMgr(ITfDocumentMgr*) override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPushContext(ITfContext*) override
    {
        boundary();
        updateStatus();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPopContext(ITfContext*) override
    {
        boundary();
        updateStatus();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnCompositionTerminated(TfEditCookie, ITfComposition* composition) override
    {
        if (composition_.Get() == composition)
        {
            clearComposition();
            resetHistory();
        }
        for (const auto& pending : pendingCancellations_)
        {
            if (pending->composition.Get() == composition)
            {
                pending->done = true;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnTestKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override
    {
        if (!eaten)
        {
            return E_POINTER;
        }
        *eaten = FALSE;
        const auto side = modifierSide(key, flags);
        if (!side || (pendingModifier_ && pendingModifier_ != side))
        {
            pendingModifier_ = 0;
        }
        if (!context || learning_.empty() || showingSettings_)
        {
            return S_OK;
        }
        if (cancelEraseText_ || (context_.Get() != context && context_))
        {
            boundary();
        }
        if (cancelEraseText_ || FAILED(retryCancellations(context)) ||
            std::ranges::any_of(pendingCancellations_,
                                [context](const auto& pending)
                                {
                                    return !pending->done && pending->context.Get() == context;
                                }))
        {
            return S_OK;
        }
        if (disabled(context))
        {
            boundary();
            hideStatus();
            return S_OK;
        }
        const bool active = !code_.empty();
        const bool handleModifier = side && (selects(side) || switches(side)) && !altOrWinDown() &&
                                    !(GetKeyState(isCtrl(side) ? VK_SHIFT : VK_CONTROL) & 0x8000);
        *eaten = modeShortcut(key) || handleModifier || (key < eatenKeys_.size() && side && eatenKeys_[key]) ||
                 (chinese_ &&
                  (letter(key) || (active && !modifier(key)) || (wubi_ && startsEnglish(asciiCharacter(key, flags))) ||
                   (settings_.chineseNumbers && digitKey(key) && !shortcuts() && !(GetKeyState(VK_SHIFT) & 0x8000)))) ||
                 ((fullWidth_ || chinesePunctuation_) && directCharacter(asciiCharacter(key, flags)) != 0);
        if (!*eaten && !modifier(key))
        {
            if (key == VK_BACK && undoUntil_ && GetTickCount64() <= undoUntil_ && lastContext_.Get() == context &&
                !shortcuts())
            {
                learning_.front().association.undoNewWord();
            }
            undoUntil_ = 0;
            afterDigit_ = digitKey(key) && !shortcuts() && !(GetKeyState(VK_SHIFT) & 0x8000);
            resetHistory();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnTestKeyUp(ITfContext*, WPARAM key, LPARAM, BOOL* eaten) override
    {
        if (!eaten)
        {
            return E_POINTER;
        }
        *eaten = key < eatenKeys_.size() && eatenKeys_[key];
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnKeyUp(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override
    {
        const auto result = OnTestKeyUp(context, key, flags, eaten);
        if (key < eatenKeys_.size())
        {
            eatenKeys_[key] = false;
        }
        const auto side = modifierSide(key, flags);
        if (side && side == pendingModifier_)
        {
            pendingModifier_ = 0;
            if (SUCCEEDED(result) && *eaten && context && (!context_ || context_.Get() == context) &&
                !disabled(context))
            {
                try
                {
                    edit(client_, context, TF_ES_SYNC,
                         [this, context, side](TfEditCookie cookie)
                         {
                             if (selects(side))
                             {
                                 return keyDown(context, side, 0, cookie);
                             }
                             if (switches(side))
                             {
                                 if (composition_)
                                 {
                                     auto hr = finish(cookie, settings_.commitOnSwitch ? rawCode() : L"");
                                     if (FAILED(hr))
                                     {
                                         return hr;
                                     }
                                 }
                                 setLanguage(!chinese_, !isCtrl(side));
                                 resetHistory();
                                 updateStatus();
                             }
                             return S_OK;
                         });
                }
                catch (...)
                {
                }
            }
        }
        return result;
    }

    HRESULT STDMETHODCALLTYPE OnKeyDown(ITfContext* context, WPARAM key, LPARAM flags, BOOL* eaten) override
    {
        const HRESULT test = OnTestKeyDown(context, key, flags, eaten);
        if (FAILED(test) || !*eaten)
        {
            return test;
        }
        *eaten = FALSE;
        try
        {
            if (const auto button = modeShortcut(key))
            {
                if (!(flags & (1L << 30)))
                {
                    statusClick(this, *button, nullptr);
                }
                *eaten = TRUE;
            }
            else if (const auto side = modifierSide(key, flags))
            {
                if (!(flags & (1L << 30)) && !(key < eatenKeys_.size() && eatenKeys_[key]))
                {
                    pendingModifier_ = side;
                }
                *eaten = TRUE;
            }
            else
            {
                *eaten = edit(client_, context, TF_ES_SYNC,
                              [this, context, key, flags](TfEditCookie cookie)
                              {
                                  return keyDown(context, key, flags, cookie);
                              }) == S_OK;
            }
        }
        catch (...)
        {
        }
        if (*eaten && key < eatenKeys_.size())
        {
            eatenKeys_[key] = true;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPreservedKey(ITfContext*, REFGUID, BOOL* eaten) override
    {
        if (!eaten)
        {
            return E_POINTER;
        }
        *eaten = FALSE;
        return S_OK;
    }

  private:
    std::filesystem::path auxiliaryDirectory() const
    {
        return skinDirectory_.empty() ? std::filesystem::path{} : skinDirectory_.parent_path() / L"fzm";
    }

    std::filesystem::path editFile(BaseDictionarySource source) const
    {
        if (mergedDictionary_.empty())
        {
            return {};
        }
        auto file = mergedDictionary_.parent_path() / baseDictionaries[1][static_cast<size_t>(source)].file;
        file.replace_extension(L"edits");
        return file;
    }

    void refreshWubiExtension()
    {
        if (!wubi_ || !settings_.wanxiangExtension)
        {
            wubiExtension_.reset();
            return;
        }
        const auto source = selectedSource(Scheme::Wubi, mergedDictionary_);
        wubiExtension_ =
            Dictionary::load(dictionaryPath(dataDirectory_, wubiExtensionFile(source)), Scheme::Wubi, wubiExtension_);
    }

    void refreshDictionary()
    {
        auto next = dictionaryFor(profile_.scheme, dataDirectory_, mergedDictionary_);
        if (next == dictionary_)
        {
            return;
        }
        wubi_.reset();
        dictionary_ = std::move(next);
        if (dictionary_ && profile_.scheme == Scheme::Wubi)
        {
            const auto source = selectedSource(profile_.scheme, mergedDictionary_);
            wubi_.emplace(*dictionary_, editFile(source));
            refreshWubiExtension();
        }
    }

    bool horizontalCandidates() const
    {
        return profile_.scheme == Scheme::Pinyin ? settings_.horizontal : settings_.layout != 2;
    }

    void applySettings()
    {
        if (profile_.scheme == Scheme::Pinyin)
        {
            chinese_ = !settings_.initialEnglish;
            fullWidth_ = settings_.fullWidth;
            chinesePunctuation_ = settings_.chinesePunctuation;
            punctuationBeforeShift_.reset();
            auxiliary_.clear();
        }
        if (!learning_.empty())
        {
            if (profile_.scheme == Scheme::Pinyin)
            {
                learning_.front().association.configure(settings_);
            }
            else
            {
                learning_.front().association.useUserDictionary(!settings_.noUserDictionary);
                refreshWubiExtension();
            }
        }
    }

    void reloadSettings()
    {
        const auto settings = loadSettings(profile_.scheme);
        // Layout alone does not invalidate a composition or reset temporary input modes.
        settings_.horizontal = settings.horizontal;
        settings_.layout = settings.layout;
        if (settings_ != settings)
        {
            boundary();
            settings_ = settings;
            applySettings();
        }
        else if (!settings_.keepFocus)
        {
            applySettings();
        }
    }

    static WPARAM modifierSide(WPARAM key, LPARAM flags)
    {
        if (key == VK_CONTROL)
        {
            return flags & (1L << 24) ? VK_RCONTROL : VK_LCONTROL;
        }
        if (isCtrl(key))
        {
            return key;
        }
        if (key == VK_SHIFT)
        {
            return ((flags >> 16) & 0xff) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        }
        return key == VK_LSHIFT || key == VK_RSHIFT ? key : 0;
    }

    static bool isCtrl(WPARAM key)
    {
        return key == VK_LCONTROL || key == VK_RCONTROL;
    }

    static size_t modifierRow(WPARAM key)
    {
        return key == VK_LSHIFT || key == VK_LCONTROL ? 1 : 2;
    }

    bool selects(WPARAM key) const
    {
        return !settings_.noShiftSelection &&
               (isCtrl(key) ? settings_.selectionKey == 1
                            : settings_.selectionKey == 0 || settings_.selectionKey == 3) &&
               !code_.empty() && pageRows()[modifierRow(key)];
    }

    bool switches(WPARAM key) const
    {
        if (settings_.switchKey >= 3)
        {
            constexpr WPARAM sides[]{VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL};
            return key == sides[settings_.switchKey - 3];
        }
        return settings_.switchKey == (isCtrl(key) ? 1 : 0);
    }

    void setLanguage(bool chinese, bool viaShift = false)
    {
        if (chinese_ == chinese)
        {
            return;
        }
        if (punctuationBeforeShift_)
        {
            chinesePunctuation_ = *punctuationBeforeShift_;
            punctuationBeforeShift_.reset();
        }
        else if (viaShift)
        {
            punctuationBeforeShift_ = chinesePunctuation_;
            chinesePunctuation_ = chinese;
        }
        chinese_ = chinese;
    }

    static char digitKey(WPARAM key)
    {
        if (key >= '0' && key <= '9')
        {
            return static_cast<char>(key);
        }
        return key >= VK_NUMPAD0 && key <= VK_NUMPAD9 ? static_cast<char>('0' + key - VK_NUMPAD0) : '\0';
    }

    static bool modifier(WPARAM key)
    {
        return key == VK_SHIFT || key == VK_LSHIFT || key == VK_RSHIFT || key == VK_CONTROL || key == VK_LCONTROL ||
               key == VK_RCONTROL || key == VK_MENU || key == VK_LMENU || key == VK_RMENU || key == VK_LWIN ||
               key == VK_RWIN || key == VK_CAPITAL;
    }

    static bool altOrWinDown()
    {
        return (GetKeyState(VK_MENU) & 0x8000) || (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
    }

    static bool shortcuts()
    {
        return (GetKeyState(VK_CONTROL) & 0x8000) || altOrWinDown();
    }

    static std::optional<StatusButton> modeShortcut(WPARAM key)
    {
        if (key == VK_SPACE && (GetKeyState(VK_SHIFT) & 0x8000) && !shortcuts())
        {
            return StatusButton::Width;
        }
        if (key == VK_OEM_PERIOD && (GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_SHIFT) & 0x8000) &&
            !altOrWinDown())
        {
            return StatusButton::Punctuation;
        }
        return std::nullopt;
    }

    bool startsEnglish(wchar_t c) const
    {
        return code_.empty() &&
               ((settings_.quickEnglish && c == L';') || (settings_.capitalEnglish && c >= L'A' && c <= L'Z'));
    }

    bool englishCode(std::string_view code) const
    {
        return (settings_.vEnglish && code.starts_with('v')) || (wubi_ && code.starts_with(';'));
    }

    static bool letter(WPARAM key)
    {
        return key >= 'A' && key <= 'Z' && !shortcuts() && !(GetKeyState(VK_SHIFT) & 0x8000) &&
               !(GetKeyState(VK_CAPITAL) & 1);
    }

    static wchar_t wideAscii(wchar_t value)
    {
        if (value == L' ')
        {
            return L'\u3000';
        }
        if (value >= L'!' && value <= L'~')
        {
            return value + 0xfee0;
        }
        return value;
    }

    static wchar_t asciiCharacter(WPARAM key, LPARAM flags)
    {
        if (shortcuts())
        {
            return 0;
        }
        BYTE keys[256]{};
        if (!GetKeyboardState(keys))
        {
            return 0;
        }
        const auto layout = GetKeyboardLayout(0);
        auto scan = static_cast<UINT>((flags >> 16) & 0xff);
        if (!scan)
        {
            scan = MapVirtualKeyExW(static_cast<UINT>(key), MAPVK_VK_TO_VSC, layout);
        }
        wchar_t value[8]{};
        // Leave dead-key state for the application's eventual TranslateMessage call.
        if (ToUnicodeEx(static_cast<UINT>(key), scan, keys, value, ARRAYSIZE(value), 4, layout) != 1 ||
            value[0] < L' ' || value[0] > L'~')
        {
            return 0;
        }
        return value[0];
    }

    wchar_t directCharacter(wchar_t ascii) const
    {
        if (!ascii)
        {
            return 0;
        }
        if ((afterDigit_ || numberComposition()) &&
            (settings_.afterNumber == 1 || (settings_.afterNumber == 2 && ascii == L'.')) && iswpunct(ascii))
        {
            return ascii;
        }
        if (chinesePunctuation_)
        {
            constexpr std::wstring_view english = L"!(),.:;?[]\\^_`<>";
            constexpr std::wstring_view chinese = L"！（），。：；？【】、…—·《》";
            const auto index = english.find(ascii);
            if (index != english.npos)
            {
                return chinese[index];
            }
            if (ascii == L'"')
            {
                return doubleQuoteOpen_ ? L'”' : L'“';
            }
            if (ascii == L'\'')
            {
                return singleQuoteOpen_ ? L'’' : L'‘';
            }
        }
        return fullWidth_ ? wideAscii(ascii) : 0;
    }

    void recordPunctuation(wchar_t character)
    {
        if (character == L'“' || character == L'”')
        {
            doubleQuoteOpen_ = character == L'“';
        }
        if (character == L'‘' || character == L'’')
        {
            singleQuoteOpen_ = character == L'‘';
        }
    }

    std::wstring rawCode() const
    {
        if (wubi_ && englishCode(code_))
        {
            return std::wstring(code_.begin() + 1, code_.end());
        }
        std::wstring raw(code_.begin(), code_.end());
        if (fullWidth_)
        {
            std::ranges::transform(raw, raw.begin(), wideAscii);
        }
        return raw;
    }

    void resetHistory()
    {
        if (!learning_.empty())
        {
            learning_.front().association.resetContext();
        }
        lastCaret_.Reset();
        lastContext_.Reset();
    }

    void clearComposition()
    {
        composition_.Reset();
        cancelEraseText_.reset();
        context_.Reset();
        code_.clear();
        segments_.clear();
        normal_.clear();
        predicted_.clear();
        preeditCaret_.Reset();
        selected_ = 0;
        page_ = 0;
        pendingModifier_ = 0;
        auxReady_ = false;
        singleOnly_ = false;
        hideCandidates();
    }

    struct PendingCancellation
    {
        ComPtr<ITfContext> context;
        ComPtr<ITfComposition> composition;
        bool eraseText;
        bool done{};
    };

    HRESULT retryCancellations(ITfContext* only = nullptr) noexcept
    {
        if (retryingCancellations_)
        {
            return S_OK;
        }
        retryingCancellations_ = true;
        HRESULT result = S_OK;
        try
        {
            for (const auto& pending : pendingCancellations_)
            {
                // A queued edit session also owns this cancellation.
                if (pending->done || pending.use_count() > 1 || (only && pending->context.Get() != only))
                {
                    continue;
                }
                const HRESULT hr = edit(client_, pending->context.Get(), TF_ES_ASYNCDONTCARE,
                                        [pending](TfEditCookie cookie)
                                        {
                                            if (pending->done)
                                            {
                                                return S_OK;
                                            }
                                            const HRESULT cancelled =
                                                cancelPreedit(pending->composition.Get(), cookie, pending->eraseText);
                                            if (SUCCEEDED(cancelled))
                                            {
                                                pending->done = true;
                                            }
                                            return cancelled;
                                        });
                if (FAILED(hr) && SUCCEEDED(result))
                {
                    result = hr;
                }
            }
        }
        catch (...)
        {
            result = E_FAIL;
        }
        pendingCancellations_.remove_if(
            [](const auto& pending)
            {
                return pending->done;
            });
        retryingCancellations_ = false;
        return result;
    }

    HRESULT boundary(bool eraseText = true) noexcept
    {
        pendingModifier_ = 0;
        afterDigit_ = false;
        undoUntil_ = 0;
        resetHistory();
        if (composition_ && context_)
        {
            const bool clearText = cancelEraseText_.value_or(eraseText);
            try
            {
                pendingCancellations_.push_back(
                    std::make_shared<PendingCancellation>(context_, composition_, clearText));
            }
            catch (...)
            {
                cancelEraseText_ = clearText;
                hideCandidates();
                return E_OUTOFMEMORY;
            }
            clearComposition();
        }
        return retryCancellations();
    }

    struct Segment
    {
        std::wstring text;
        size_t end;
    };

    static std::wstring selectedText(const std::vector<Segment>& segments)
    {
        std::wstring text;
        for (const auto& segment : segments)
        {
            text += segment.text;
        }
        return text;
    }

    static std::wstring preedit(std::string_view code, const std::vector<Segment>& segments)
    {
        auto text = selectedText(segments);
        code.remove_prefix(segments.empty() ? 0 : segments.back().end);
        text.append(code.begin(), code.end());
        return text;
    }

    HRESULT setComposition(ITfContext* context, ITfRange* initial, TfEditCookie cookie, std::wstring_view text)
    {
        ComPtr<ITfRange> range;
        const bool starting = !composition_;
        if (starting)
        {
            ComPtr<ITfContextComposition> manager;
            HRESULT hr = context->QueryInterface(IID_PPV_ARGS(&manager));
            if (FAILED(hr))
            {
                return hr;
            }
            hr = manager->StartComposition(cookie, initial, this, &composition_);
            if (FAILED(hr) || !composition_)
            {
                return FAILED(hr) ? hr : E_FAIL;
            }
            context_ = context;
        }
        auto composition = composition_;
        HRESULT hr = composition->GetRange(&range);
        if (SUCCEEDED(hr))
        {
            hr = range->SetText(cookie, 0, text.data(), static_cast<LONG>(text.size()));
        }
        if (FAILED(hr))
        {
            if (starting && composition_.Get() == composition.Get())
            {
                if (SUCCEEDED(composition->EndComposition(cookie)))
                {
                    if (composition_.Get() == composition.Get())
                    {
                        clearComposition();
                    }
                }
                else
                {
                    boundary(false);
                }
            }
            return hr;
        }
        if (composition_.Get() != composition.Get())
        {
            return E_UNEXPECTED;
        }
        ComPtr<ITfProperty> property;
        if (attributeAtom_ != TF_INVALID_GUIDATOM && SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE, &property)))
        {
            VARIANT value{};
            value.vt = VT_I4;
            value.lVal = static_cast<LONG>(attributeAtom_);
            property->SetValue(cookie, range.Get(), &value);
        }
        setCaret(context, range.Get(), cookie, preeditCaret_);
        return S_OK;
    }

    static void setCaret(ITfContext* context, ITfRange* range, TfEditCookie cookie, ComPtr<ITfRange>& result)
    {
        result.Reset();
        ComPtr<ITfRange> caret;
        if (FAILED(range->Clone(&caret)) || FAILED(caret->Collapse(cookie, TF_ANCHOR_END)))
        {
            return;
        }
        TF_SELECTION selected{caret.Get(), {TF_AE_NONE, FALSE}};
        if (SUCCEEDED(context->SetSelection(cookie, 1, &selected)))
        {
            result = std::move(caret);
        }
    }

    HRESULT finish(TfEditCookie cookie, std::wstring_view text, bool updateCaret = true)
    {
        if (!composition_)
        {
            return E_UNEXPECTED;
        }
        auto composition = composition_;
        auto context = context_;
        ComPtr<ITfRange> range;
        HRESULT hr = composition->GetRange(&range);
        if (FAILED(hr))
        {
            return hr;
        }
        hr = range->SetText(cookie, 0, text.data(), static_cast<LONG>(text.size()));
        if (FAILED(hr))
        {
            return hr;
        }
        ComPtr<ITfProperty> property;
        if (attributeAtom_ != TF_INVALID_GUIDATOM && SUCCEEDED(context->GetProperty(GUID_PROP_ATTRIBUTE, &property)))
        {
            property->Clear(cookie, range.Get());
        }
        if (updateCaret)
        {
            setCaret(context.Get(), range.Get(), cookie, lastCaret_);
            // Keep a local reference across callbacks from EndComposition.
            lastContext_ = context.Get();
        }
        hr = composition->EndComposition(cookie);
        if (SUCCEEDED(hr))
        {
            clearComposition();
        }
        return hr;
    }

    size_t candidatesPerPage() const
    {
        return settings_.noDigitSelection ? 3 : settings_.candidatesPerPage;
    }

    size_t subsequentCapacity() const
    {
        return settings_.noDigitSelection ? 3 : settings_.otherPage;
    }

    size_t pageCount() const
    {
        if (normal_.size() <= candidatesPerPage())
        {
            return 1;
        }
        return 2 + (normal_.size() - candidatesPerPage() - 1) / subsequentCapacity();
    }

    std::array<const Candidate*, pageSize + 3> pageRows() const
    {
        return pageRows(page_);
    }

    std::array<const Candidate*, pageSize + 3> pageRows(size_t page) const
    {
        std::array<const Candidate*, pageSize + 3> rows{};
        const auto capacity = page == 0 ? candidatesPerPage() : subsequentCapacity();
        const size_t first = page == 0 ? 0 : candidatesPerPage() + (page - 1) * capacity;
        for (size_t i = first; i < std::min(first + capacity, normal_.size()); ++i)
        {
            if (!normal_[i].text.empty())
            {
                rows[i - first] = &normal_[i];
            }
        }
        if (page == 0 && !settings_.noDigitSelection)
        {
            size_t index = capacity;
            const size_t end = std::min(rows.size(), capacity + 3);
            if (index == end)
            {
                return rows;
            }
            bool hasLearned = false;
            for (const auto& prediction : predicted_)
            {
                if (std::ranges::find(normal_, prediction.text, &Candidate::text) != normal_.end())
                {
                    continue;
                }
                if (index < end)
                {
                    rows[index++] = &prediction;
                    hasLearned |= prediction.learnedPrediction;
                }
                else if (prediction.learnedPrediction)
                {
                    rows[end - 1] = &prediction;
                    break;
                }
                if (index == end && hasLearned)
                {
                    break;
                }
            }
        }
        return rows;
    }

    bool numberComposition() const
    {
        return !code_.empty() && code_.front() >= '0' && code_.front() <= '9';
    }

    bool fourCodeFrequency(std::string_view code) const
    {
        return profile_.scheme == Scheme::Wubi && settings_.fourCodeFrequency && code.size() == 4;
    }

    HRESULT choose(TfEditCookie cookie, const Candidate& candidate)
    {
        auto context = context_;
        const auto code = code_.substr(0, code_.find(';'));
        if (profile_.scheme == Scheme::Pinyin && !candidate.spelling.empty())
        {
            auto segments = segments_;
            const auto offset = segments.empty() ? 0 : segments.back().end;
            segments.push_back({candidate.text, offset + candidate.spelling.size()});
            return refresh(context.Get(), nullptr, cookie, code, std::move(segments));
        }
        // finish clears the candidate lists on success.
        auto item = candidate;
        const bool composed = !segments_.empty() || (profile_.scheme == Scheme::Pinyin && item.custom);
        for (auto it = segments_.rbegin(); it != segments_.rend(); ++it)
        {
            item.text.insert(0, it->text);
            item.tokens.insert(item.tokens.begin(), it->text);
        }
        const bool number = numberComposition();
        const bool repeat = segments_.empty() && settings_.repeatSymbols && !symbolGroup(code_).empty();
        const HRESULT hr = finish(cookie, item.text);
        if (SUCCEEDED(hr) && repeat)
        {
            auto caret = selection(context.Get(), cookie);
            if (caret)
            {
                refresh(context.Get(), caret.Get(), cookie, code);
            }
            return hr;
        }
        if (SUCCEEDED(hr) && !number && !learning_.empty())
        {
            try
            {
                learning_.front().association.commit(item.text, code, item.tokens, item.prediction,
                                                     fourCodeFrequency(code), composed);
                if (settings_.undoWord && item.text.size() > 1)
                {
                    undoUntil_ = GetTickCount64() + 3000;
                }
            }
            catch (...)
            {
                resetHistory();
            }
        }
        return hr;
    }

    void loadAuxiliary()
    {
        auto read = [&](const std::filesystem::path& path, bool custom)
        {
            std::error_code error;
            if (std::filesystem::file_size(path, error) > 4 * 1024 * 1024 || error)
            {
                return;
            }
            std::ifstream input(path);
            std::string line;
            while (std::getline(input, line))
            {
                if (line.starts_with("\xef\xbb\xbf"))
                {
                    line.erase(0, 3);
                }
                wchar_t ch{};
                if (line.size() < 4 ||
                    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line.data(), 3, &ch, 1) != 1 || ch < 0x3400 ||
                    ch > 0x9fff)
                {
                    continue;
                }
                auto& entry = auxiliary_[ch];
                if (!custom)
                {
                    auto last = line.rfind('\t');
                    if (last == line.npos)
                    {
                        continue;
                    }
                    entry.strokes = line.substr(last + 1);
                    if (!settings_.customAux && last > 4)
                    {
                        entry.radicals.push_back(line.substr(4, last - 4));
                    }
                }
                else
                {
                    std::istringstream codes(line.substr(3));
                    std::string value;
                    while (entry.radicals.size() < 16 && codes >> value)
                    {
                        if (value.size() <= 16 && value.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == value.npos)
                        {
                            entry.radicals.push_back(value);
                        }
                    }
                }
            }
        };
        read(dataDirectory_ / L"pinyin-aux.txt", false);
        if (settings_.customAux && !auxiliaryDirectory().empty())
        {
            read(auxiliaryDirectory() / settings_.auxFile, true);
        }
    }

    bool matchesAuxiliary(std::wstring_view word, std::string_view code) const
    {
        if (word.size() > 1 && code.size() > word.size())
        {
            return false;
        }
        for (size_t i = 0; i < code.size(); ++i)
        {
            auto it = auxiliary_.find(word[i]);
            if (it == auxiliary_.end())
            {
                return false;
            }
            const auto& entry = it->second;
            auto part = word.size() == 1 ? code : code.substr(i, 1);
            auto strokes = std::string(part);
            bool digits = false;
            for (auto& ch : strokes)
            {
                const auto index = std::string_view("67890").find(ch);
                if (index != std::string_view::npos)
                {
                    digits = true;
                    ch = "hspdz"[index];
                }
                else if (ch == 'n')
                {
                    ch = 'd';
                }
            }
            if ((settings_.noStrokes || !entry.strokes.starts_with(strokes)) &&
                (digits || std::ranges::none_of(entry.radicals,
                                                [part](const auto& radical)
                                                {
                                                    return radical.starts_with(part);
                                                })))
            {
                return false;
            }
            if (word.size() == 1)
            {
                break;
            }
        }
        return true;
    }

    std::wstring_view symbolGroup(std::string_view code) const
    {
        if (!settings_.symbolGroups || profile_.scheme != Scheme::Pinyin)
        {
            return {};
        }
        if (code == "osz")
        {
            return L"①②③④⑤⑥⑦⑧⑨⑩";
        }
        if (code == "osx")
        {
            return L"±×÷≈≠≤≥∞∑√∫";
        }
        if (code == "ojt")
        {
            return L"←↑→↓↔↕↖↗↘↙";
        }
        if (code == "obd")
        {
            return L"，。！？；：“”‘’、…—";
        }
        return {};
    }

    void arrange(std::vector<Candidate>& items, std::string_view code, std::string_view aux, bool singleOnly)
    {
        if (!aux.empty() && auxiliary_.empty())
        {
            loadAuxiliary();
        }
        size_t longCount = 0;
        std::erase_if(items,
                      [&](const Candidate& item)
                      {
                          if ((singleOnly || (settings_.auxSingle && !aux.empty())) && item.text.size() != 1)
                          {
                              return true;
                          }
                          if (!aux.empty() && !matchesAuxiliary(item.text, aux))
                          {
                              return true;
                          }
                          return item.longWord && settings_.longCount && ++longCount > settings_.longCount;
                      });
        auto ordinary = std::stable_partition(items.begin(), items.end(),
                                              [](const Candidate& item)
                                              {
                                                  return !item.longWord;
                                              });
        auto position = items.begin() + std::min<ptrdiff_t>(ordinary - items.begin(), settings_.longPosition - 1);
        std::rotate(position, ordinary, items.end());
        if (settings_.symbols && aux.empty() && !singleOnly)
        {
            static constexpr std::pair<std::string_view, wchar_t> symbols[]{
                {"jh", L'。'},  {"dh", L'，'},     {"wh", L'？'}, {"th", L'！'}, {"fh", L'；'},
                {"mh", L'：'},  {"dunhao", L'、'}, {"slh", L'…'}, {"pzh", L'—'}, {"du", L'°'},
                {"rmb", L'￥'}, {"dg", L'√'},      {"ch", L'×'}};
            for (auto [name, symbol] : symbols)
            {
                if (code == name)
                {
                    items.insert(items.begin() + std::min<ptrdiff_t>(1, items.size()),
                                 Candidate{std::wstring(1, symbol)});
                }
            }
        }
        if (settings_.limitPages || settings_.separate)
        {
            const auto limit = candidatesPerPage() + (settings_.phrasePages - 1) * subsequentCapacity();
            size_t count = 0;
            if (settings_.limitPages)
            {
                std::erase_if(items,
                              [&](const Candidate& item)
                              {
                                  return item.text.size() > 1 && ++count > limit;
                              });
            }
            if (settings_.separate)
            {
                auto first = std::stable_partition(items.begin(), items.end(),
                                                   [](const Candidate& item)
                                                   {
                                                       return item.text.size() > 1;
                                                   });
                const auto phrases = static_cast<size_t>(first - items.begin());
                if (phrases && first != items.end())
                {
                    const auto padding =
                        phrases <= candidatesPerPage()
                            ? candidatesPerPage() - phrases
                            : (subsequentCapacity() - (phrases - candidatesPerPage()) % subsequentCapacity()) %
                                  subsequentCapacity();
                    items.insert(first, padding, Candidate{});
                }
            }
        }
    }

    HRESULT refresh(ITfContext* context, ITfRange* initial, TfEditCookie cookie, std::string code)
    {
        return refresh(context, initial, cookie, std::move(code), segments_);
    }

    HRESULT refresh(ITfContext* context, ITfRange* initial, TfEditCookie cookie, std::string code,
                    std::vector<Segment> segments)
    {
        if (!mergedDictionary_.empty())
        {
            refreshDictionary();
        }
        if (!dictionary_ || learning_.empty())
        {
            return S_FALSE;
        }
        const bool number = code.front() >= '0' && code.front() <= '9';
        const auto split = code.find(';');
        const auto offset = segments.empty() ? 0 : segments.back().end;
        const bool changingSegment = segments.size() != segments_.size();
        const auto spelling = std::string_view(code).substr(0, split).substr(offset);
        const auto aux = split == code.npos ? std::string_view{} : std::string_view(code).substr(split + 1);
        const auto group = symbolGroup(code);
        std::vector<Candidate> candidates;
        std::vector<Candidate> predictions;
        if (number)
        {
            candidates = chineseNumberCandidates(code);
            if (settings_.arabicFirst)
            {
                candidates.insert(candidates.begin(), Candidate{std::wstring(code.begin(), code.end())});
            }
        }
        else if (!group.empty())
        {
            for (auto ch : group)
            {
                candidates.push_back({std::wstring(1, ch)});
            }
        }
        else if (englishCode(code))
        {
            candidates.push_back({std::wstring(code.begin() + 1, code.end())});
        }
        else
        {
            auto& association = learning_.front().association;
            if (wubi_ && code_.empty())
            {
                wubi_->reload();
            }
            candidates = wubi_ ? wubi_->decode(spelling, settings_.charset, settings_, wubiExtension_.get())
                               : dictionary_->decode(spelling, settings_.charset, settings_);
            association.rerank(spelling, candidates, candidatesPerPage(), fourCodeFrequency(spelling));
            if (profile_.scheme == Scheme::Pinyin)
            {
                arrange(candidates, spelling, aux, singleOnly_ && !changingSegment);
            }
            else if (wubi_)
            {
                wubi_->arrange(spelling, candidates, settings_);
            }
            if (segments.empty() && !settings_.noDigitSelection && !singleOnly_ && split == code.npos &&
                candidatesPerPage() < 9 && (!wubi_ || settings_.phrases))
            {
                predictions = code_.empty() ? association.predictions() : predicted_;
                if (code_.empty())
                {
                    std::erase_if(predictions,
                                  [&](const Candidate& candidate)
                                  {
                                      return !inCharacterSet(candidate.text, settings_.charset);
                                  });
                }
            }
        }
        const auto display = std::string_view(code).substr(wubi_ && englishCode(code) && code.size() > 1 ? 1 : 0);
        const HRESULT hr = setComposition(context, initial, cookie, preedit(display, segments));
        if (FAILED(hr))
        {
            return hr;
        }
        code_ = std::move(code);
        if (changingSegment)
        {
            singleOnly_ = auxReady_ = false;
        }
        segments_ = std::move(segments);
        normal_ = std::move(candidates);
        predicted_ = std::move(predictions);
        if (candidateElement_)
        {
            candidateElement_->sourcePages.clear();
        }
        page_ = selected_ = 0;
        if (normal_.empty() && !predicted_.empty())
        {
            selected_ = candidatesPerPage();
        }
        const bool collision = settings_.collisionSound && normal_.size() > 1 && normal_[1].spelling == code_;
        if (collision || (normal_.empty() && predicted_.empty() && !settings_.muteErrors && !code_.ends_with('\'')))
        {
            if (!settings_.wave || !PlaySoundW(collision ? L"SystemAsterisk" : L"SystemExclamation", nullptr,
                                               SND_ALIAS | SND_ASYNC | SND_NODEFAULT))
            {
                MessageBeep(collision ? MB_ICONASTERISK : MB_ICONWARNING);
            }
        }
        show(context, cookie);
        return S_OK;
    }

    HRESULT keyDown(ITfContext* context, WPARAM key, LPARAM flags, TfEditCookie cookie)
    {
        auto caret = selection(context, cookie);
        if (!caret)
        {
            return S_FALSE;
        }
        if (sensitiveScope(context, caret.Get(), cookie))
        {
            if (composition_)
            {
                finish(cookie, L"", false);
            }
            resetHistory();
            hideStatus();
            return S_FALSE;
        }
        if (composition_ && preeditCaret_ && !sameCaret(caret.Get(), preeditCaret_.Get(), cookie))
        {
            if (FAILED(finish(cookie, L"", false)))
            {
                return S_FALSE;
            }
            resetHistory();
            caret = selection(context, cookie);
            if (!caret)
            {
                return S_FALSE;
            }
        }
        if (code_.empty() && (lastContext_.Get() != context || !sameCaret(caret.Get(), lastCaret_.Get(), cookie)))
        {
            resetHistory();
        }

        undoUntil_ = 0;
        const bool number = numberComposition();
        const auto ascii = asciiCharacter(key, flags);
        const wchar_t character = directCharacter(ascii);
        afterDigit_ = false;
        if (key == VK_LSHIFT || key == VK_RSHIFT || isCtrl(key))
        {
            if (!selects(key))
            {
                return S_FALSE;
            }
            return choose(cookie, *pageRows()[modifierRow(key)]);
        }
        if (chinese_ && wubi_ && startsEnglish(ascii))
        {
            std::string code = ";";
            if (ascii != L';')
            {
                code += static_cast<char>(ascii);
            }
            return refresh(context, caret.Get(), cookie, std::move(code));
        }
        if (wubi_ && !number && !code_.empty() && !englishCode(code_) && (GetKeyState(VK_CONTROL) & 0x8000) &&
            !altOrWinDown() && key >= '1' && key <= '9')
        {
            const size_t index =
                page_ ? candidatesPerPage() + (page_ - 1) * subsequentCapacity() + key - '1' : key - '1';
            if (!(flags & (1L << 30)) && index && index < normal_.size() && pageRows()[key - '1'] == &normal_[index] &&
                normal_[index].spelling == code_)
            {
                if (wubi_->promote(code_, normal_, index, settings_.moveOne))
                {
                    return refresh(context, caret.Get(), cookie, code_);
                }
                if (!settings_.muteErrors)
                {
                    MessageBeep(MB_ICONWARNING);
                }
            }
            return S_OK;
        }
        if (englishCode(code_) && !shortcuts())
        {
            if (key == VK_RETURN || (key == VK_SPACE && !settings_.vSpaces))
            {
                resetHistory();
                return finish(cookie, std::wstring(code_.begin() + 1, code_.end()));
            }
            if (ascii)
            {
                if (code_.size() >= 64)
                {
                    return S_OK;
                }
                return refresh(context, caret.Get(), cookie, code_ + static_cast<char>(ascii));
            }
        }
        if (profile_.scheme == Scheme::Pinyin && !code_.empty() && !number && !shortcuts())
        {
            const auto digit = digitKey(key);
            const bool plain = !(GetKeyState(VK_SHIFT) & 0x8000);
            const auto stroke = std::string_view("67890").find(digit);
            const bool direct =
                plain && settings_.strokeDigits && !settings_.noStrokes && stroke != std::string_view::npos;
            if (direct || (auxReady_ && letter(key)))
            {
                auto code = code_;
                if (!code.contains(';'))
                {
                    code += ';';
                }
                if (code.size() >= 64)
                {
                    return S_OK;
                }
                code += direct ? digit : static_cast<char>(key - 'A' + 'a');
                return refresh(context, caret.Get(), cookie, std::move(code));
            }
            if ((plain && digit == '0' && settings_.zeroAux) ||
                (key == VK_TAB && plain && settings_.tabSingle && !singleOnly_))
            {
                singleOnly_ = true;
                auxReady_ = true;
                return refresh(context, caret.Get(), cookie, code_);
            }
            if (ascii == L'\'' && !settings_.punctuationSelection && !code_.contains(';'))
            {
                if (code_.size() >= 64 || code_.back() == '\'')
                {
                    return S_OK;
                }
                return refresh(context, caret.Get(), cookie, code_ + '\'');
            }
        }
        if (const char digit = digitKey(key); digit && chinese_ && settings_.chineseNumbers &&
                                              (code_.empty() || number) && !shortcuts() &&
                                              !(GetKeyState(VK_SHIFT) & 0x8000))
        {
            if (code_.size() == 64)
            {
                return S_OK;
            }
            if (code_.empty())
            {
                resetHistory();
            }
            return refresh(context, caret.Get(), cookie, code_ + digit);
        }
        if (chinese_ && letter(key))
        {
            const size_t maxLength = profile_.scheme == Scheme::Wubi ? 4 : 64;
            if (number || code_.size() == maxLength)
            {
                HRESULT hr;
                if (!number && !normal_.empty() && (profile_.scheme == Scheme::Pinyin || normal_.front().score >= 1))
                {
                    hr = choose(cookie, normal_.front());
                }
                else
                {
                    hr = finish(cookie, rawCode());
                    resetHistory();
                }
                if (FAILED(hr))
                {
                    return hr;
                }
                caret = selection(context, cookie);
                if (!caret)
                {
                    return S_FALSE;
                }
            }
            auto code = code_;
            code.push_back(static_cast<char>(key - 'A' + 'a'));
            return refresh(context, caret.Get(), cookie, std::move(code));
        }
        if (code_.empty())
        {
            if (!character)
            {
                return S_FALSE;
            }
            ComPtr<ITfInsertAtSelection> insertion;
            const HRESULT hr = context->QueryInterface(IID_PPV_ARGS(&insertion));
            if (FAILED(hr))
            {
                return hr;
            }
            resetHistory();
            ComPtr<ITfRange> inserted;
            const HRESULT written = insertion->InsertTextAtSelection(cookie, 0, &character, 1, &inserted);
            if (written == S_OK)
            {
                recordPunctuation(character);
                if (inserted)
                {
                    ComPtr<ITfRange> end;
                    setCaret(context, inserted.Get(), cookie, end);
                }
            }
            return written;
        }
        if (!shortcuts())
        {
            const auto rows = pageRows();
            const auto digit = digitKey(key);
            const bool shifted = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (!number && !shifted && !settings_.noDigitSelection && digit >= '1' && digit <= '9')
            {
                if (const auto* candidate = rows[digit - '1'])
                {
                    if (settings_.selectAux && !auxReady_ && !code_.contains(';') && symbolGroup(code_).empty())
                    {
                        selected_ = digit - '1';
                        auxReady_ = true;
                        show(context, cookie);
                        return S_OK;
                    }
                    return choose(cookie, *candidate);
                }
            }
            if ((settings_.punctuationSelection && (ascii == L';' || ascii == L'\'')) ||
                (!number && settings_.commaSelection && (ascii == L',' || ascii == L'.')))
            {
                if (const auto* candidate = rows[ascii == L';' || ascii == L',' ? 1 : 2])
                {
                    return choose(cookie, *candidate);
                }
            }
            const bool previousPage = key == VK_PRIOR || (settings_.tabPages && key == VK_TAB && shifted) ||
                                      (settings_.brackets && ascii == L'[') ||
                                      (settings_.minusEquals && ascii == L'-') ||
                                      (settings_.commaPeriod && ascii == L',');
            const bool nextPage = key == VK_NEXT || (settings_.tabPages && key == VK_TAB && !shifted) ||
                                  (settings_.brackets && ascii == L']') || (settings_.minusEquals && ascii == L'=') ||
                                  (settings_.commaPeriod && ascii == L'.');
            if ((previousPage || nextPage) && !number)
            {
                auxReady_ = profile_.scheme == Scheme::Pinyin && (key == VK_TAB || settings_.pageAux);
                if (nextPage && page_ + 1 < pageCount())
                {
                    ++page_;
                }
                if (previousPage && page_ > 0)
                {
                    --page_;
                }
                selected_ = normal_.empty() && !predicted_.empty() ? candidatesPerPage() : 0;
                show(context, cookie);
                return S_OK;
            }
            switch (key)
            {
            case VK_ESCAPE:
                return finish(cookie, L"");
            case VK_RETURN:
            {
                if (!settings_.enterCode && !number)
                {
                    return rows[selected_] ? choose(cookie, *rows[selected_]) : finish(cookie, L"");
                }
                const HRESULT hr = finish(cookie, rawCode());
                resetHistory();
                return hr;
            }
            case VK_SPACE:
                if (rows[selected_])
                {
                    return choose(cookie, *rows[selected_]);
                }
                break;
            case VK_BACK:
                if (singleOnly_ && !code_.contains(';'))
                {
                    singleOnly_ = auxReady_ = false;
                    return refresh(context, caret.Get(), cookie, code_);
                }
                auxReady_ = false;
                if (!segments_.empty() && !code_.contains(';'))
                {
                    auto segments = segments_;
                    segments.pop_back();
                    return refresh(context, caret.Get(), cookie, code_, std::move(segments));
                }
                if (code_.size() == 1 || (wubi_ && englishCode(code_) && code_.size() == 2))
                {
                    return finish(cookie, L"");
                }
                {
                    const bool lastAux = !englishCode(code_) && code_[code_.size() - 2] == ';';
                    return refresh(context, caret.Get(), cookie, code_.substr(0, code_.size() - (lastAux ? 2 : 1)));
                }
            case VK_UP:
            case VK_DOWN:
                for (auto i = static_cast<int>(selected_) + (key == VK_UP ? -1 : 1);
                     i >= 0 && i < static_cast<int>(rows.size()); i += key == VK_UP ? -1 : 1)
                {
                    if (rows[i])
                    {
                        selected_ = i;
                        break;
                    }
                }
                show(context, cookie);
                return S_OK;
            }
        }
        auto raw = rawCode();
        if (settings_.pushPunctuation && iswpunct(ascii))
        {
            if (auto selected = pageRows()[selected_]; selected && (wubi_ || selected->spelling.empty()))
            {
                raw = selectedText(segments_) + selected->text;
            }
        }
        if (character)
        {
            raw += character;
        }
        const HRESULT hr = finish(cookie, raw);
        if (hr == S_OK)
        {
            recordPunctuation(character);
        }
        resetHistory();
        return character ? hr : S_FALSE;
    }

    LONG modeBits() const
    {
        return (chinese_ ? TF_CONVERSIONMODE_NATIVE : 0) | (fullWidth_ ? TF_CONVERSIONMODE_FULLSHAPE : 0) |
               (chinesePunctuation_ ? TF_CONVERSIONMODE_SYMBOL : 0);
    }

    void updateStatus(ITfDocumentMgr* document = nullptr) noexcept
    {
        if (foreground_ && !publishing_)
        {
            publishing_ = true;
            constexpr LONG mask = TF_CONVERSIONMODE_NATIVE | TF_CONVERSIONMODE_FULLSHAPE | TF_CONVERSIONMODE_SYMBOL;
            conversion_.write(client_, (conversion_.read(0) & ~mask) | modeBits());
            open_.write(client_, chinese_);
            if (modeButton_)
            {
                modeButton_->update(chinese_);
            }
            publishing_ = false;
        }
        try
        {
            if (foreground_ && threadFocused_ && manager_ && !immersive_ && !uiOnly_)
            {
                ComPtr<ITfDocumentMgr> focused;
                if (!document && SUCCEEDED(manager_->GetFocus(&focused)))
                {
                    document = focused.Get();
                }
                ComPtr<ITfContext> context;
                if (document && SUCCEEDED(document->GetTop(&context)) && context && !disabled(context.Get()))
                {
                    ComPtr<ITfContextView> view;
                    HWND owner = nullptr;
                    if (SUCCEEDED(context->GetActiveView(&view)))
                    {
                        view->GetWnd(&owner);
                    }
                    if (!owner)
                    {
                        owner = GetFocus();
                    }
                    if (owner)
                    {
                        if (ui_ && !statusElement_)
                        {
                            statusElement_ = Make<StatusElement>(profile_.id, profile_.chinese);
                            if (!statusElement_)
                            {
                                return;
                            }
                            statusElement_->visibility = [this](bool show)
                            {
                                if (show)
                                {
                                    updateStatus();
                                }
                                else
                                {
                                    skin_.hideStatus();
                                }
                            };
                            auto element = statusElement_;
                            auto manager = ui_;
                            element->update(manager.Get(), false);
                            if (statusElement_.Get() != element.Get() || !element->allowed)
                            {
                                return;
                            }
                        }
                        else if (statusElement_ && !statusElement_->allowed)
                        {
                            return;
                        }
                        skin_.load(skinDirectory_);
                        skin_.showStatus(owner, profile_.scheme, profile_.chinese, chinese_, fullWidth_,
                                         chinesePunctuation_, horizontalCandidates(), statusClick, this,
                                         mergedDictionary_.empty() ? nullptr : dictionaryMenu);
                        return;
                    }
                }
            }
        }
        catch (...)
        {
        }
        hideStatus();
    }

    void hideStatus()
    {
        skin_.hideStatus();
        if (auto element = std::move(statusElement_))
        {
            element->end(ui_.Get());
        }
    }

    void hideCandidates()
    {
        skin_.hideCandidates();
        if (auto element = std::move(candidateElement_))
        {
            element->end(ui_.Get());
            element->document.Reset();
        }
    }

    static BaseDictionaryMenu dictionaryMenu(void* context) noexcept
    try
    {
        const auto& service = *static_cast<Service*>(context);
        BaseDictionaryMenu menu;
        menu.selected = selectedSource(service.profile_.scheme, service.mergedDictionary_);
        for (size_t i = 0; i < menu.available.size(); ++i)
        {
            std::error_code error;
            menu.available[i] = std::filesystem::is_regular_file(
                baseDictionaryPath(service.profile_.scheme, static_cast<BaseDictionarySource>(i),
                                   service.dataDirectory_),
                error);
        }
        return menu;
    }
    catch (...)
    {
        return {};
    }

    static void statusClick(void* context, StatusButton button, HWND window) noexcept
    {
        auto& service = *static_cast<Service*>(context);
        ComPtr<ITfTextInputProcessorEx> keepAlive(&service);
        try
        {
            switch (button)
            {
            case StatusButton::Language:
                service.setLanguage(!service.chinese_);
                service.boundary();
                break;
            case StatusButton::Width:
                service.fullWidth_ = !service.fullWidth_;
                break;
            case StatusButton::Punctuation:
                service.chinesePunctuation_ = !service.chinesePunctuation_;
                break;
            case StatusButton::Horizontal:
            case StatusButton::Vertical:
                if (!saveCandidateLayout(service.profile_.scheme, button == StatusButton::Horizontal,
                                         service.settings_))
                {
                    MessageBoxW(window, L"无法保存候选窗口布局。", service.profile_.chinese, MB_ICONERROR);
                }
                break;
            case StatusButton::Skin:
            case StatusButton::CellDictionary:
            {
                const auto exe = service.dataDirectory_.parent_path() / browserExecutable;
                auto command = std::format(L"\"{}\" {} {}", exe.native(),
                                           service.profile_.scheme == Scheme::Pinyin ? L"pinyin" : L"wubi",
                                           button == StatusButton::Skin ? L"skin" : L"dict");
                STARTUPINFOW startup{sizeof(startup)};
                PROCESS_INFORMATION process{};
                if (!exe.is_absolute() || !CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                                                          nullptr, exe.parent_path().c_str(), &startup, &process))
                {
                    MessageBoxW(window, L"无法打开资源窗口。请检查安装文件。", service.profile_.chinese, MB_ICONERROR);
                    break;
                }
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
                break;
            }
            case StatusButton::Settings:
                if (!service.showingSettings_)
                {
                    const auto source = selectedSource(service.profile_.scheme, service.mergedDictionary_);
                    const auto base = baseDictionaryPath(service.profile_.scheme, source, service.dataDirectory_);
                    CellDictionaryPage dictionaries{base, service.mergedDictionary_, service.profile_.scheme, source};
                    // A modal sheet can outlive the active TSF context.
                    const auto dictionary =
                        service.profile_.scheme == Scheme::Wubi
                            ? dictionaryFor(service.profile_.scheme, service.dataDirectory_, service.mergedDictionary_)
                            : nullptr;
                    std::optional<WubiTable> table;
                    if (dictionary)
                    {
                        table.emplace(*dictionary, service.editFile(source));
                        if (!table->reload())
                        {
                            MessageBoxW(window, L"无法读取五笔码表改动，请检查文件。", L"五笔减减设置", MB_ICONERROR);
                            break;
                        }
                    }
                    service.showingSettings_ = true;
                    try
                    {
                        showSettings(GetAncestor(window, GA_ROOTOWNER), service.auxiliaryDirectory(), dictionaries,
                                     table ? &*table : nullptr);
                    }
                    catch (...)
                    {
                        service.showingSettings_ = false;
                        throw;
                    }
                    service.showingSettings_ = false;
                    service.reloadSettings();
                    if (dictionaries.changed && service.manager_)
                    {
                        service.boundary();
                        service.refreshDictionary();
                    }
                }
                break;
            default:
                if (!service.showingSettings_ && !service.mergedDictionary_.empty())
                {
                    const auto source = static_cast<BaseDictionarySource>(
                        static_cast<unsigned>(button) - static_cast<unsigned>(StatusButton::FirstDictionary));
                    if (source >= BaseDictionarySource::Count)
                    {
                        break;
                    }
                    const auto base = baseDictionaryPath(service.profile_.scheme, source, service.dataDirectory_);
                    if (base.empty())
                    {
                        break;
                    }
                    if (selectBaseDictionary(base, service.mergedDictionary_, service.profile_.scheme, source))
                    {
                        service.boundary();
                        service.refreshDictionary();
                    }
                    else
                    {
                        MessageBoxW(GetAncestor(window, GA_ROOTOWNER), L"无法切换基础码表。请检查码表文件后重试。",
                                    L"基础码表", MB_OK | MB_ICONERROR);
                    }
                }
                break;
            case StatusButton::ResetSkin:
                resetSkin(window, service.skinDirectory_);
                break;
            }
            service.updateStatus();
            if ((button == StatusButton::Horizontal || button == StatusButton::Vertical ||
                 button == StatusButton::Settings || button == StatusButton::ResetSkin) &&
                service.context_)
            {
                auto editContext = service.context_;
                edit(service.client_, editContext.Get(), TF_ES_SYNC,
                     [&](TfEditCookie cookie)
                     {
                         service.show(editContext.Get(), cookie);
                         return S_OK;
                     });
            }
        }
        catch (...)
        {
        }
    }

    bool publishCandidates(ITfContext* context)
    {
        if (!ui_)
        {
            return !uiOnly_;
        }
        if (!candidateElement_)
        {
            candidateElement_ = Make<CandidateElement>();
            if (!candidateElement_)
            {
                return false;
            }
            context->GetDocumentMgr(&candidateElement_->document);
            candidateElement_->visibility = [this](bool visible)
            {
                if (!visible)
                {
                    skin_.hideCandidates();
                }
                else if (context_)
                {
                    auto current = context_;
                    edit(client_, current.Get(), TF_ES_SYNC,
                         [&](TfEditCookie cookie)
                         {
                             drawCandidates(current.Get(), cookie);
                             return S_OK;
                         });
                }
            };
        }
        auto element = candidateElement_;
        // Keep host pagination across selection changes, including predictions on the first page.
        if (element->sourcePages.empty())
        {
            element->items.clear();
            for (size_t page = 0; page < pageCount(); ++page)
            {
                element->sourcePages.push_back(static_cast<UINT>(element->items.size()));
                for (const auto* row : pageRows(page))
                {
                    if (row)
                    {
                        element->items.push_back(row->text);
                    }
                }
            }
            element->pages = element->sourcePages;
        }
        const auto rows = pageRows();
        element->selection =
            element->sourcePages.at(page_) + static_cast<UINT>(std::count_if(rows.begin(), rows.begin() + selected_,
                                                                             [](const auto* row)
                                                                             {
                                                                                 return row != nullptr;
                                                                             }));
        auto manager = ui_;
        element->update(manager.Get(), uiOnly_);
        return element->allowed && candidateElement_.Get() == element.Get();
    }

    void show(ITfContext* context, TfEditCookie cookie) noexcept
    try
    {
        const auto rows = pageRows();
        if (std::ranges::all_of(rows,
                                [](const Candidate* candidate)
                                {
                                    return !candidate;
                                }))
        {
            hideCandidates();
            return;
        }
        if (publishCandidates(context))
        {
            drawCandidates(context, cookie);
        }
        else
        {
            skin_.hideCandidates();
        }
    }
    catch (...)
    {
        hideCandidates();
    }

    void drawCandidates(ITfContext* context, TfEditCookie cookie)
    {
        const auto rows = pageRows();
        if (!preeditCaret_)
        {
            return;
        }
        ComPtr<ITfContextView> view;
        if (FAILED(context->GetActiveView(&view)))
        {
            return;
        }
        RECT caret{};
        BOOL clipped = FALSE;
        if (FAILED(view->GetTextExt(cookie, preeditCaret_.Get(), &caret, &clipped)) ||
            (caret.left == 0 && caret.top == 0 && caret.right == 0 && caret.bottom == 0))
        {
            GUITHREADINFO info{sizeof(info)};
            if (!GetGUIThreadInfo(GetCurrentThreadId(), &info) || !info.hwndCaret ||
                !MapWindowPoints(info.hwndCaret, nullptr, reinterpret_cast<POINT*>(&info.rcCaret), 2))
            {
                if (FAILED(view->GetScreenExt(&caret)))
                {
                    skin_.hideCandidates();
                    return;
                }
                caret.bottom = caret.top;
            }
            else
            {
                caret = info.rcCaret;
            }
        }
        HWND owner = nullptr;
        view->GetWnd(&owner);
        auto text = preedit(code_, segments_);
        if (wubi_ && englishCode(code_))
        {
            text = L"英文  " + text.substr(1);
        }
        if (!settings_.hideTips && auxReady_ && !code_.contains(';'))
        {
            text += L"  辅助码";
        }
        if (!settings_.hideTips && pageCount() > 1)
        {
            text += std::format(L"  {}/{}", page_ + 1, pageCount());
        }
        std::vector<SkinLine> lines{{std::move(text), SkinText::Code}};
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const auto* candidate = rows[i];
            if (!candidate)
            {
                continue;
            }
            auto role = i == selected_ ? SkinText::Selected : SkinText::Normal;
            if (candidate->prediction)
            {
                role = SkinText::Prediction;
            }
            const auto marker = !settings_.hideMarker && i == selected_ ? L'▶' : L' ';
            auto label = settings_.noDigitSelection || numberComposition()
                             ? std::format(L"{} {}", marker, candidate->text)
                             : std::format(L"{} {}. {}", marker, i + 1, candidate->text);
            if (settings_.highlightShort && !candidate->shortCode.empty())
            {
                label += L" ◆";
            }
            if (settings_.codeHints)
            {
                const auto& hint = candidate->shortCode.empty() ? candidate->spelling : candidate->shortCode;
                if (!hint.empty() && hint != code_)
                {
                    label += L" [" + std::wstring(hint.begin(), hint.end()) + L"]";
                }
            }
            lines.push_back({std::move(label), role});
        }
        skin_.showCandidates(owner, caret, lines, horizontalCandidates(), immersive_ || settings_.followCaret,
                             !immersive_ && settings_.topmost, settings_.layout == 0, settings_.fontSize);
    }

    ModuleReference moduleReference_;
    std::atomic_ulong references_{1};
    const Profile& profile_;
    ComPtr<ITfThreadMgr> manager_;
    ComPtr<ITfSource> source_;
    ComPtr<ITfKeystrokeMgr> keys_;
    ComPtr<ITfUIElementMgr> ui_;
    ComPtr<ITfLangBarItemMgr> languageBar_;
    ComPtr<ModeButton> modeButton_;
    ComPtr<CandidateElement> candidateElement_;
    ComPtr<StatusElement> statusElement_;
    bool uiOnly_{};
    bool immersive_{};
    ModeCompartment open_;
    ModeCompartment conversion_;
    bool publishing_{};
    TfGuidAtom attributeAtom_{TF_INVALID_GUIDATOM};
    ComPtr<ITfComposition> composition_;
    ComPtr<ITfContext> context_;
    std::list<std::shared_ptr<PendingCancellation>> pendingCancellations_;
    std::optional<bool> cancelEraseText_;
    bool retryingCancellations_{};
    ComPtr<ITfContext> lastContext_;
    ComPtr<ITfRange> lastCaret_;
    ComPtr<ITfRange> preeditCaret_;
    TfClientId client_{TF_CLIENTID_NULL};
    DWORD focusCookie_{TF_INVALID_COOKIE};
    DWORD threadFocusCookie_{TF_INVALID_COOKIE};
    bool keysAdvised_{};
    bool threadFocused_{};
    bool foreground_{};
    bool chinese_{true};
    bool fullWidth_{};
    bool chinesePunctuation_{true};
    std::optional<bool> punctuationBeforeShift_;
    bool doubleQuoteOpen_{};
    bool singleQuoteOpen_{};
    bool showingSettings_{};
    InputSettings settings_;
    std::filesystem::path dataDirectory_;
    std::filesystem::path mergedDictionary_;
    std::shared_ptr<const Dictionary> dictionary_;
    std::shared_ptr<const Dictionary> wubiExtension_;
    std::optional<WubiTable> wubi_;
    std::list<LearningSession> learning_;
    std::string code_;
    std::vector<Segment> segments_;
    std::vector<Candidate> normal_;
    std::vector<Candidate> predicted_;
    size_t selected_{};
    size_t page_{};
    bool afterDigit_{};
    bool auxReady_{};
    bool singleOnly_{};
    ULONGLONG undoUntil_{};
    struct AuxCodes
    {
        std::string strokes;
        std::vector<std::string> radicals;
    };
    std::map<wchar_t, AuxCodes> auxiliary_;
    WPARAM pendingModifier_{};
    SkinWindows skin_;
    std::filesystem::path skinDirectory_;
    std::array<bool, 256> eatenKeys_{};
};

} // namespace

HRESULT createService(const Profile& profile, REFIID iid, void** result)
try
{
    auto* service = new (std::nothrow) Service(profile);
    if (!service)
    {
        return E_OUTOFMEMORY;
    }
    const HRESULT hr = service->QueryInterface(iid, result);
    service->Release();
    return hr;
}
catch (const std::bad_alloc&)
{
    return E_OUTOFMEMORY;
}

} // namespace ime
