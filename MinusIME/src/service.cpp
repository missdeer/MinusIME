#include "server.h"
#include "settings.h"
#include "skin.h"

#include <initguid.h>
#include <inputscope.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <functional>
#include <format>
#include <list>
#include <mutex>
#include <new>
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

constexpr const wchar_t* baseNames[][static_cast<size_t>(BaseDictionarySource::Count)]{
    {L"pinyin.v1.dict", L"qq_pinyin.v1.dict", L"sogou_pinyin.v1.dict", L"baidu_pinyin.v1.dict"},
    {L"wubi.v1.dict", L"qq_wubi86.v1.dict", L"sogou_wubi86.v1.dict", L"baidu_wubi.v1.dict"},
};

std::filesystem::path baseDictionaryPath(Scheme scheme, BaseDictionarySource source, const std::filesystem::path& data)
{
    const auto name = baseNames[static_cast<size_t>(scheme)][static_cast<size_t>(source)];
    if (data.parent_path().filename() == L"x86")
    {
        // Both DLLs in the dual-architecture package map the native package's files.
        const auto shared = data.parent_path().parent_path() / L"x64" / L"data" / name;
        std::error_code error;
        if (std::filesystem::is_regular_file(shared, error))
        {
            return shared;
        }
    }
    return data / name;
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
    const auto source = merged.empty() ? BaseDictionarySource::Rime
                                       : selectedBaseDictionary(merged).value_or(BaseDictionarySource::Rime);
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

    LearningSession(const std::filesystem::path& corpus, std::filesystem::path userFile)
        : association(corpus, std::move(userFile))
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

std::filesystem::path userDirectory()
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)))
    {
        return {};
    }
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> local(raw, CoTaskMemFree);
    return std::filesystem::path(local.get()) / L"MinusIME";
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
        if (flags & (TF_TMAE_SECUREMODE | TF_TMAE_UIELEMENTENABLEDONLY))
        {
            return E_NOTIMPL;
        }
        try
        {
            dataDirectory_ = modulePath().parent_path() / L"data";
            const auto local = userDirectory();
            if (!local.empty())
            {
                mergedDictionary_ = local / L"dictionaries" / baseNames[static_cast<size_t>(profile_.scheme)][0];
            }
            dictionary_ = dictionaryFor(profile_.scheme, dataDirectory_, mergedDictionary_);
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
            retryLearning();
            learning_.emplace_back(dataDirectory_ / L"association.txt", std::move(learning));
            reloadSettings();
            skin_.load(skinDirectory_);
            manager_ = manager;
            client_ = client;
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
        threadFocused_ = false;
        skin_.hideStatus();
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
        dictionary_.reset();
        eatenKeys_.fill(false);
        return result;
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
        const auto shift = shiftKey(key, flags);
        if (!shift || (pendingShift_ && pendingShift_ != shift))
        {
            pendingShift_ = 0;
        }
        if (!context || learning_.empty())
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
            skin_.hideStatus();
            return S_OK;
        }
        const bool active = !code_.empty();
        const bool selectWithShift = shift && active && !settings_.noShiftSelection && !shortcuts() &&
                                     pageRows()[shift == VK_LSHIFT ? 1 : 2] != nullptr;
        *eaten = selectWithShift || (key < eatenKeys_.size() && shift && eatenKeys_[key]) ||
                 (chinese_ &&
                  (letter(key) || (active && !modifier(key)) ||
                   (settings_.chineseNumbers && digitKey(key) && !shortcuts() && !(GetKeyState(VK_SHIFT) & 0x8000)))) ||
                 ((fullWidth_ || chinesePunctuation_) && directCharacter(asciiCharacter(key, flags)) != 0);
        if (!*eaten && !modifier(key))
        {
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
        const auto shift = shiftKey(key, flags);
        if (shift && shift == pendingShift_)
        {
            pendingShift_ = 0;
            if (SUCCEEDED(result) && *eaten && context && context_.Get() == context && !shortcuts())
            {
                try
                {
                    edit(client_, context, TF_ES_SYNC,
                         [this, context, shift](TfEditCookie cookie)
                         {
                             return keyDown(context, shift, 0, cookie);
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
            if (const auto shift = shiftKey(key, flags))
            {
                if (!(flags & (1L << 30)) && !(key < eatenKeys_.size() && eatenKeys_[key]))
                {
                    pendingShift_ = shift;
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
    void reloadSettings()
    {
        const auto settings = loadSettings(profile_.scheme);
        if (settings_ != settings)
        {
            boundary();
            settings_ = settings;
        }
        if (!learning_.empty())
        {
            learning_.front().association.useUserDictionary(!settings_.noUserDictionary);
        }
    }

    static WPARAM shiftKey(WPARAM key, LPARAM flags)
    {
        if (key == VK_SHIFT)
        {
            return ((flags >> 16) & 0xff) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
        }
        return key == VK_LSHIFT || key == VK_RSHIFT ? key : 0;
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

    static bool shortcuts()
    {
        return (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000) ||
               (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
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
        normal_.clear();
        predicted_.clear();
        preeditCaret_.Reset();
        selected_ = 0;
        page_ = 0;
        pendingShift_ = 0;
        skin_.hideCandidates();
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
        pendingShift_ = 0;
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
                skin_.hideCandidates();
                return E_OUTOFMEMORY;
            }
            clearComposition();
        }
        return retryCancellations();
    }

    HRESULT setComposition(ITfContext* context, ITfRange* initial, TfEditCookie cookie, std::string_view code)
    {
        const std::wstring text(code.begin(), code.end());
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

    size_t pageCount() const
    {
        const auto capacity = candidatesPerPage();
        return std::max<size_t>(1, (normal_.size() + capacity - 1) / capacity);
    }

    std::array<const Candidate*, pageSize + 3> pageRows() const
    {
        std::array<const Candidate*, pageSize + 3> rows{};
        const auto capacity = candidatesPerPage();
        const size_t first = page_ * capacity;
        for (size_t i = first; i < std::min(first + capacity, normal_.size()); ++i)
        {
            rows[i - first] = &normal_[i];
        }
        if (page_ == 0 && !settings_.noDigitSelection)
        {
            size_t index = capacity;
            const size_t end = capacity + 3;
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
        // finish clears the candidate lists on success.
        const auto item = candidate; // NOLINT(performance-unnecessary-copy-initialization)
        const auto code = code_;
        const bool number = numberComposition();
        const HRESULT hr = finish(cookie, item.text);
        if (SUCCEEDED(hr) && !number && !learning_.empty())
        {
            try
            {
                learning_.front().association.commit(item.text, code, item.tokens, item.prediction,
                                                     fourCodeFrequency(code));
            }
            catch (...)
            {
                resetHistory();
            }
        }
        return hr;
    }

    HRESULT refresh(ITfContext* context, ITfRange* initial, TfEditCookie cookie, std::string code)
    {
        if (!mergedDictionary_.empty())
        {
            dictionary_ = dictionaryFor(profile_.scheme, dataDirectory_, mergedDictionary_);
        }
        if (!dictionary_ || learning_.empty())
        {
            return S_FALSE;
        }
        const bool number = code.front() >= '0' && code.front() <= '9';
        auto candidates = number ? chineseNumberCandidates(code) : dictionary_->decode(code, settings_.charset);
        std::vector<Candidate> predictions;
        if (!number)
        {
            auto& association = learning_.front().association;
            association.rerank(code, candidates, candidatesPerPage(), fourCodeFrequency(code));
            if (!settings_.noDigitSelection)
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
        const HRESULT hr = setComposition(context, initial, cookie, code);
        if (FAILED(hr))
        {
            return hr;
        }
        code_ = std::move(code);
        normal_ = std::move(candidates);
        predicted_ = std::move(predictions);
        page_ = selected_ = 0;
        if (normal_.empty() && !predicted_.empty())
        {
            selected_ = candidatesPerPage();
        }
        if (normal_.empty() && predicted_.empty() && !settings_.muteErrors)
        {
            MessageBeep(MB_ICONWARNING);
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
            skin_.hideStatus();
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

        const bool number = numberComposition();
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
        const auto ascii = asciiCharacter(key, flags);
        const wchar_t character = directCharacter(ascii);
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
                    return choose(cookie, *candidate);
                }
            }
            if (key == VK_LSHIFT || key == VK_RSHIFT)
            {
                const auto* candidate = rows[key == VK_LSHIFT ? 1 : 2];
                return candidate && !settings_.noShiftSelection ? choose(cookie, *candidate) : S_FALSE;
            }
            if (settings_.punctuationSelection && (ascii == L';' || ascii == L'\''))
            {
                if (const auto* candidate = rows[ascii == L';' ? 1 : 2])
                {
                    return choose(cookie, *candidate);
                }
            }
            const bool previousPage = key == VK_PRIOR || (key == VK_TAB && shifted) ||
                                      (settings_.minusEquals && ascii == L'-') ||
                                      (settings_.commaPeriod && ascii == L',');
            const bool nextPage = key == VK_NEXT || (key == VK_TAB && !shifted) ||
                                  (settings_.minusEquals && ascii == L'=') || (settings_.commaPeriod && ascii == L'.');
            if ((previousPage || nextPage) && !number)
            {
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
                if (code_.size() == 1)
                {
                    return finish(cookie, L"");
                }
                return refresh(context, caret.Get(), cookie, code_.substr(0, code_.size() - 1));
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

    void updateStatus(ITfDocumentMgr* document = nullptr) noexcept
    {
        try
        {
            if (foreground_ && threadFocused_ && manager_)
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
                        skin_.load(skinDirectory_);
                        skin_.showStatus(owner, profile_.chinese, chinese_, fullWidth_, chinesePunctuation_,
                                         horizontal_, statusClick, this,
                                         mergedDictionary_.empty() ? nullptr : dictionaryMenu);
                        return;
                    }
                }
            }
        }
        catch (...)
        {
        }
        skin_.hideStatus();
    }

    static BaseDictionaryMenu dictionaryMenu(void* context) noexcept
    try
    {
        const auto& service = *static_cast<Service*>(context);
        BaseDictionaryMenu menu;
        menu.selected = selectedBaseDictionary(service.mergedDictionary_).value_or(BaseDictionarySource::Rime);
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
                service.chinese_ = !service.chinese_;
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
                service.horizontal_ = button == StatusButton::Horizontal;
                break;
            case StatusButton::Settings:
                if (!service.showingSettings_)
                {
                    service.showingSettings_ = true;
                    showSettings(GetAncestor(window, GA_ROOTOWNER), service.profile_);
                    service.showingSettings_ = false;
                    service.reloadSettings();
                }
                break;
            case StatusButton::Dictionaries:
                if (!service.showingSettings_ && !service.mergedDictionary_.empty())
                {
                    const auto source =
                        selectedBaseDictionary(service.mergedDictionary_).value_or(BaseDictionarySource::Rime);
                    const auto base = baseDictionaryPath(service.profile_.scheme, source, service.dataDirectory_);
                    service.showingSettings_ = true;
                    service.boundary();
                    showCellDictionaries(GetAncestor(window, GA_ROOTOWNER), base, service.mergedDictionary_,
                                         service.profile_, source);
                    service.showingSettings_ = false;
                    if (service.manager_)
                    {
                        service.dictionary_ =
                            dictionaryFor(service.profile_.scheme, service.dataDirectory_, service.mergedDictionary_);
                    }
                }
                break;
            case StatusButton::RimeDictionary:
            case StatusButton::QqDictionary:
            case StatusButton::SogouDictionary:
            case StatusButton::BaiduDictionary:
                if (!service.showingSettings_ && !service.mergedDictionary_.empty())
                {
                    const auto source = static_cast<BaseDictionarySource>(
                        static_cast<unsigned>(button) - static_cast<unsigned>(StatusButton::RimeDictionary));
                    const auto base = baseDictionaryPath(service.profile_.scheme, source, service.dataDirectory_);
                    if (selectBaseDictionary(base, service.mergedDictionary_, service.profile_.scheme, source))
                    {
                        service.boundary();
                        service.dictionary_ =
                            dictionaryFor(service.profile_.scheme, service.dataDirectory_, service.mergedDictionary_);
                    }
                    else
                    {
                        MessageBoxW(GetAncestor(window, GA_ROOTOWNER), L"无法切换基础码表。请检查码表文件后重试。",
                                    L"基础码表", MB_OK | MB_ICONERROR);
                    }
                }
                break;
            case StatusButton::Skin:
                if (service.selectingSkin_)
                {
                    return;
                }
                service.selectingSkin_ = true;
                try
                {
                    selectSkin(window, service.skinDirectory_);
                }
                catch (...)
                {
                    service.selectingSkin_ = false;
                    throw;
                }
                service.selectingSkin_ = false;
                break;
            }
            service.updateStatus();
            if ((button == StatusButton::Horizontal || button == StatusButton::Vertical ||
                 button == StatusButton::Skin) &&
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
            skin_.hideCandidates();
            return;
        }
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
        std::wstring text(code_.begin(), code_.end());
        if (pageCount() > 1)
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
            const auto marker = i == selected_ ? L'▶' : L' ';
            auto label = settings_.noDigitSelection || numberComposition()
                             ? std::format(L"{} {}", marker, candidate->text)
                             : std::format(L"{} {}. {}", marker, i + 1, candidate->text);
            lines.push_back({std::move(label), role});
        }
        skin_.showCandidates(owner, caret, lines, horizontal_);
    }
    catch (...)
    {
        skin_.hideCandidates();
    }

    ModuleReference moduleReference_;
    std::atomic_ulong references_{1};
    const Profile& profile_;
    ComPtr<ITfThreadMgr> manager_;
    ComPtr<ITfSource> source_;
    ComPtr<ITfKeystrokeMgr> keys_;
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
    bool doubleQuoteOpen_{};
    bool singleQuoteOpen_{};
    bool horizontal_{};
    bool selectingSkin_{};
    bool showingSettings_{};
    InputSettings settings_;
    std::filesystem::path dataDirectory_;
    std::filesystem::path mergedDictionary_;
    std::shared_ptr<const Dictionary> dictionary_;
    std::list<LearningSession> learning_;
    std::string code_;
    std::vector<Candidate> normal_;
    std::vector<Candidate> predicted_;
    size_t selected_{};
    size_t page_{};
    WPARAM pendingShift_{};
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
