#include "storage.h"
#include "dictionary_paths.h"
#include <windows.h>
#include <cstring>
#include <stdexcept>

namespace ime
{
namespace fs = std::filesystem;
std::filesystem::path dictionaryPath(const std::filesystem::path& data, const wchar_t* name)
{
    if (!name)
    {
        return {};
    }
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

void CloseFile::operator()(void* file) const noexcept
{
    CloseHandle(file);
}
FileHandle openReadOnly(const std::filesystem::path& path)
{
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    return {file == INVALID_HANDLE_VALUE ? nullptr : file, CloseFile{}};
}

bool sameFile(HANDLE left, HANDLE right)
{
    BY_HANDLE_FILE_INFORMATION a{}, b{};
    return GetFileInformationByHandle(left, &a) && GetFileInformationByHandle(right, &b) &&
           a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh &&
           a.nFileIndexLow == b.nFileIndexLow;
}

std::pair<detail::MappedView, size_t> mapReadOnly(FileHandle file, size_t minimum)
{
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < static_cast<LONGLONG>(minimum) ||
        size.QuadPart > UINT32_MAX)
    {
        return {};
    }
    const FileHandle mapping(CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr), CloseFile{});
    if (!mapping)
    {
        return {};
    }
    const auto* bytes = static_cast<const char*>(MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0));
    if (!bytes)
    {
        return {};
    }
    return {detail::MappedView(bytes, detail::Unmap{file.release()}), static_cast<size_t>(size.QuadPart)};
}

std::wstring utf16(std::string_view text)
{
    if (text.size() > INT_MAX)
    {
        return {};
    }
    const int length = static_cast<int>(text.size());
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, nullptr, 0);
    std::wstring result(size, L'\0');
    if (size)
    {
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), length, result.data(), size);
    }
    return result;
}

void detail::Unmap::operator()(const void* view) const noexcept
{
    UnmapViewOfFile(view);
    CloseHandle(file);
}

bool inCharacterSet(std::wstring_view text, CharacterSet charset)
{
    if (charset == CharacterSet::Unrestricted || text.empty())
    {
        return true;
    }
    if (charset == CharacterSet::GB18030)
    {
        return WideCharToMultiByte(54936, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                   nullptr, nullptr) > 0;
    }
    BOOL usedDefault = FALSE;
    return WideCharToMultiByte((charset == CharacterSet::GB2312 || charset == CharacterSet::Common) ? 20936 : 936,
                               WC_NO_BEST_FIT_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr,
                               &usedDefault) != 0 &&
           !usedDefault;
}

FileHandle openFile(const std::filesystem::path& file, DWORD access, DWORD share, DWORD disposition)
{
    const auto handle = CreateFileW(file.c_str(), access, share, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
    return {handle == INVALID_HANDLE_VALUE ? nullptr : handle, CloseFile{}};
}

void readBytes(HANDLE file, void* data, uint32_t size)
{
    DWORD read = 0;
    if (!ReadFile(file, data, size, &read, nullptr) || read != size)
    {
        throw std::runtime_error("Cannot read dictionary");
    }
}

void seekFile(HANDLE file, LONGLONG offset, bool fromEnd)
{
    LARGE_INTEGER distance;
    distance.QuadPart = offset;
    if (!SetFilePointerEx(file, distance, nullptr, fromEnd ? FILE_END : FILE_CURRENT))
    {
        throw std::runtime_error("Cannot read dictionary");
    }
}

FileHandle openSources(const std::filesystem::path& merged)
{
    auto file = openFile(merged, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (!file)
    {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        {
            return file;
        }
        throw std::runtime_error("Cannot read dictionary");
    }
    return file;
}

bool publish(const std::filesystem::path& temporary, const std::filesystem::path& merged)
{
    {
        const auto output = openFile(temporary, GENERIC_WRITE, 0, OPEN_EXISTING);
        if (!output || !FlushFileBuffers(output.get()))
        {
            return false;
        }
    }
    const auto file = openFile(temporary, DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (!file)
    {
        return false;
    }
    const auto destination = std::filesystem::absolute(merged).native();
    const auto nameBytes = destination.size() * sizeof(wchar_t);
    auto buffer = std::make_unique<std::byte[]>(sizeof(FILE_RENAME_INFO) + nameBytes);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.get());
    // An already mapped dictionary must remain readable until its host reloads it.
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    info->FileNameLength = static_cast<DWORD>(nameBytes);
    std::memcpy(buffer.get() + offsetof(FILE_RENAME_INFO, FileName), destination.data(), nameBytes);
    return SetFileInformationByHandle(file.get(), FileRenameInfoEx, info,
                                      static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + nameBytes)) != FALSE;
}

bool publish(const fs::path& file, const std::string& bytes, bool replace)
{
    const fs::path tmp = file.native() + L".tmp";
    HANDLE handle = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    DWORD written{};
    const bool ok = WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                    written == bytes.size() && FlushFileBuffers(handle);
    if (CloseHandle(handle) && ok && MoveFileExW(tmp.c_str(), file.c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0))
    {
        return true;
    }
    DeleteFileW(tmp.c_str());
    return false;
}

int64_t fileSize(void* file)
{
    LARGE_INTEGER size{};
    return GetFileSizeEx(file, &size) ? size.QuadPart : -1;
}
FileHandle lockFile(const fs::path& path, bool transient)
{
    if (!transient)
    {
        return openFile(path, GENERIC_WRITE, 0, OPEN_ALWAYS);
    }
    const auto handle =
        CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    return {handle == INVALID_HANDLE_VALUE ? nullptr : handle, CloseFile{}};
}
bool moveNew(const fs::path& temporary, const fs::path& destination)
{
    return MoveFileW(temporary.c_str(), destination.c_str()) != FALSE;
}
bool sameName(TextView a, TextView b)
{
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}
std::string utf8(TextView text)
{
    if (text.size() > INT_MAX)
    {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string result(n, 0);
    if (n)
    {
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), n,
                            nullptr, nullptr);
    }
    return result;
}
} // namespace ime
