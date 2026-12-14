#include "server.h"

#include <new>
#include <ranges>
#include <type_traits>
#include <utility>

using Microsoft::WRL::ComPtr;

namespace ime
{

std::filesystem::path modulePath()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size())
    {
        return {};
    }
    path.resize(length);
    return path;
}

namespace
{

#ifdef MINUSIME_SCHEME
constexpr std::array serverProfiles{profiles[static_cast<size_t>(Scheme::MINUSIME_SCHEME)]};
#else
constexpr auto& serverProfiles = profiles;
#endif

class Factory final : public IClassFactory
{
  public:
    explicit Factory(const Profile& profile) : profile_(profile)
    {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid != IID_IUnknown && iid != __uuidof(IClassFactory))
        {
            return E_NOINTERFACE;
        }
        *result = static_cast<IClassFactory*>(this);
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

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** result) override
    {
        if (!result)
        {
            return E_POINTER;
        }
        *result = nullptr;
        return outer ? CLASS_E_NOAGGREGATION : createService(profile_, iid, result);
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override
    {
        if (lock)
        {
            ++moduleReferences;
        }
        else
        {
            --moduleReferences;
        }
        return S_OK;
    }

  private:
    ModuleReference moduleReference_;
    std::atomic_ulong references_{1};
    const Profile& profile_;
};

std::wstring classKey(const Profile& profile)
{
    wchar_t id[39]{};
    StringFromGUID2(profile.clsid, id, static_cast<int>(std::size(id)));
    return std::wstring(L"Software\\Classes\\CLSID\\") + id;
}

struct RegistryValue
{
    using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)>;
    Key key{nullptr, RegCloseKey};
    std::wstring path;
    const wchar_t* name{};
    std::vector<BYTE> original;
    DWORD type{};
    bool created{};
    bool existed{};
    bool written{};

    HRESULT write(std::wstring target, const wchar_t* valueName, const wchar_t* value)
    {
        path = std::move(target);
        name = valueName;
        HKEY raw = nullptr;
        DWORD disposition = 0;
        auto status = RegCreateKeyExW(HKEY_LOCAL_MACHINE, path.c_str(), 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                                      nullptr, &raw, &disposition);
        if (status != ERROR_SUCCESS)
        {
            return HRESULT_FROM_WIN32(status);
        }
        key.reset(raw);
        created = disposition == REG_CREATED_NEW_KEY;

        DWORD size = 0;
        status = RegQueryValueExW(key.get(), name, nullptr, &type, nullptr, &size);
        if (status == ERROR_SUCCESS)
        {
            original.resize(size);
            status = RegQueryValueExW(key.get(), name, nullptr, &type, original.data(), &size);
            if (status != ERROR_SUCCESS || size > original.size())
            {
                return status == ERROR_SUCCESS ? HRESULT_FROM_WIN32(ERROR_MORE_DATA) : HRESULT_FROM_WIN32(status);
            }
            original.resize(size);
            existed = true;
        }
        else if (status != ERROR_FILE_NOT_FOUND)
        {
            return HRESULT_FROM_WIN32(status);
        }
        status = RegSetValueExW(key.get(), name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value),
                                static_cast<DWORD>((wcslen(value) + 1) * sizeof(wchar_t)));
        written = status == ERROR_SUCCESS;
        return HRESULT_FROM_WIN32(status);
    }

    void rollback() noexcept
    {
        if (written)
        {
            if (existed)
            {
                RegSetValueExW(key.get(), name, 0, type, original.data(), static_cast<DWORD>(original.size()));
            }
            else
            {
                RegDeleteValueW(key.get(), name);
            }
        }
        DWORD subkeys = 0, values = 0;
        if (created &&
            RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr,
                             nullptr, nullptr, nullptr) == ERROR_SUCCESS &&
            !subkeys && !values)
        {
            key.reset();
            RegDeleteKeyW(HKEY_LOCAL_MACHINE, path.c_str());
        }
    }
};

struct Registration
{
    static constexpr std::array requiredCategories{&GUID_TFCAT_TIP_KEYBOARD,
                                                   &GUID_TFCAT_TIPCAP_COMLESS,
                                                   &GUID_TFCAT_TIPCAP_INPUTMODECOMPARTMENT,
                                                   &GUID_TFCAT_DISPLAYATTRIBUTEPROVIDER,
                                                   &GUID_TFCAT_TIPCAP_UIELEMENTENABLED,
                                                   &GUID_TFCAT_TIPCAP_SYSTRAYSUPPORT,
                                                   &GUID_TFCAT_TIPCAP_IMMERSIVESUPPORT};

    ComPtr<ITfInputProcessorProfileMgr> manager;
    ComPtr<ITfCategoryMgr> categories;

    HRESULT init()
    {
        HRESULT hr =
            CoCreateInstance(CLSID_TF_InputProcessorProfiles, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manager));
        if (FAILED(hr))
        {
            return hr;
        }
        return CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&categories));
    }

    struct Install
    {
        std::array<RegistryValue, 3> values;
        bool newProfile{};
        std::array<bool, requiredCategories.size()> newCategories{};
    };

    HRESULT add(const Profile& profile, const std::wstring& dll, Install& changes)
    {
        ComPtr<IEnumTfInputProcessorProfiles> registered;
        HRESULT hr = manager->EnumProfiles(chineseSimplified, &registered);
        if (FAILED(hr))
        {
            return hr;
        }
        TF_INPUTPROCESSORPROFILE entry{};
        while ((hr = registered->Next(1, &entry, nullptr)) == S_OK)
        {
            if (entry.dwProfileType == TF_PROFILETYPE_INPUTPROCESSOR && entry.clsid == profile.clsid &&
                entry.guidProfile == profile.id)
            {
                break;
            }
        }
        if (FAILED(hr))
        {
            return hr;
        }
        const bool hasProfile = hr == S_OK;
        ComPtr<IEnumGUID> items;
        hr = categories->EnumCategoriesInItem(profile.clsid, &items);
        if (FAILED(hr))
        {
            return hr;
        }
        std::array<bool, requiredCategories.size()> registeredCategories{};
        GUID category{};
        while ((hr = items->Next(1, &category, nullptr)) == S_OK)
        {
            for (size_t i = 0; i < requiredCategories.size(); ++i)
            {
                if (category == *requiredCategories[i])
                {
                    registeredCategories[i] = true;
                }
            }
        }
        if (FAILED(hr))
        {
            return hr;
        }
        const auto key = classKey(profile);
        const auto server = key + L"\\InprocServer32";
        hr = changes.values[0].write(key, nullptr, profile.english);
        if (SUCCEEDED(hr))
        {
            hr = changes.values[1].write(server, nullptr, dll.c_str());
        }
        if (SUCCEEDED(hr))
        {
            hr = changes.values[2].write(server, L"ThreadingModel", L"Apartment");
        }
        if (SUCCEEDED(hr))
        {
            // Refresh the icon on upgrades without removing an existing profile on rollback.
            changes.newProfile = !hasProfile;
            const BOOL enabled = !hasProfile || (entry.dwFlags & TF_IPP_FLAG_ENABLED);
            hr = manager->RegisterProfile(profile.clsid, chineseSimplified, profile.id, profile.chinese,
                                          static_cast<ULONG>(wcslen(profile.chinese)), dll.c_str(),
                                          static_cast<ULONG>(dll.size()), static_cast<ULONG>(profile.scheme), nullptr,
                                          0, enabled, 0);
        }
        for (size_t i = 0; SUCCEEDED(hr) && i < requiredCategories.size(); ++i)
        {
            if (!registeredCategories[i])
            {
                hr = categories->RegisterCategory(profile.clsid, *requiredCategories[i], profile.clsid);
                changes.newCategories[i] = SUCCEEDED(hr);
            }
        }
        return hr;
    }

    void rollback(const Profile& profile, Install& changes) noexcept
    {
        for (size_t i = 0; i < requiredCategories.size(); ++i)
        {
            if (changes.newCategories[i])
            {
                categories->UnregisterCategory(profile.clsid, *requiredCategories[i], profile.clsid);
            }
        }
        if (changes.newProfile)
        {
            manager->UnregisterProfile(profile.clsid, chineseSimplified, profile.id, 0);
        }
        for (auto& value : changes.values | std::views::reverse)
        {
            value.rollback();
        }
    }

    HRESULT remove(const Profile& profile)
    {
        HRESULT hr = manager->UnregisterProfile(profile.clsid, chineseSimplified, profile.id, 0);
        if (hr == E_INVALIDARG)
        {
            hr = S_OK;
        }
        for (const GUID* category : requiredCategories)
        {
            const HRESULT removed = categories->UnregisterCategory(profile.clsid, *category, profile.clsid);
            if (SUCCEEDED(hr) && removed != E_INVALIDARG)
            {
                hr = removed;
            }
        }
        const auto status = RegDeleteTreeW(HKEY_LOCAL_MACHINE, classKey(profile).c_str());
        if (SUCCEEDED(hr) && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND)
        {
            hr = HRESULT_FROM_WIN32(status);
        }
        return hr;
    }
};

HRESULT registerServer(bool install)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
    {
        return init;
    }
    struct Apartment
    {
        HRESULT hr;
        ~Apartment()
        {
            if (SUCCEEDED(hr))
            {
                CoUninitialize();
            }
        }
    } apartment{init};

    Registration registration;
    HRESULT hr = registration.init();
    if (FAILED(hr))
    {
        return hr;
    }
    if (!install)
    {
        for (const auto& profile : serverProfiles)
        {
            const HRESULT removed = registration.remove(profile);
            if (FAILED(removed) && SUCCEEDED(hr))
            {
                hr = removed;
            }
        }
        return hr;
    }

    const auto dll = modulePath().native();
    if (dll.empty())
    {
        return E_FAIL;
    }
    struct InstallAttempt
    {
        Registration& registration;
        std::array<Registration::Install, std::size(serverProfiles)> changes;
        bool committed{};
        ~InstallAttempt()
        {
            if (!committed)
            {
                for (size_t i = changes.size(); i > 0; --i)
                {
                    registration.rollback(serverProfiles[i - 1], changes[i - 1]);
                }
            }
        }
    } attempt{registration, {}};
    for (size_t i = 0; i < attempt.changes.size(); ++i)
    {
        hr = registration.add(serverProfiles[i], dll, attempt.changes[i]);
        if (FAILED(hr))
        {
            return hr;
        }
    }
    attempt.committed = true;
    return S_OK;
}

} // namespace
} // namespace ime

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        ime::module = instance;
    }
    return TRUE;
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID iid, void** result)
{
    if (!result)
    {
        return E_POINTER;
    }
    *result = nullptr;
    for (const auto& profile : ime::serverProfiles)
    {
        if (clsid != profile.clsid)
        {
            continue;
        }
        auto* factory = new (std::nothrow) ime::Factory(profile);
        if (!factory)
        {
            return E_OUTOFMEMORY;
        }
        const HRESULT hr = factory->QueryInterface(iid, result);
        factory->Release();
        return hr;
    }
    return CLASS_E_CLASSNOTAVAILABLE;
}

extern "C" HRESULT __stdcall DllCanUnloadNow()
{
    return ime::moduleReferences.load() == 0 ? S_OK : S_FALSE;
}

extern "C" HRESULT __stdcall DllRegisterServer()
{
    try
    {
        return ime::registerServer(true);
    }
    catch (...)
    {
        return E_FAIL;
    }
}

extern "C" HRESULT __stdcall DllUnregisterServer()
{
    try
    {
        return ime::registerServer(false);
    }
    catch (...)
    {
        return E_FAIL;
    }
}
