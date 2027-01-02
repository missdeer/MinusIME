#pragma once
#include "engine.h"

namespace ime
{
inline Text fileName(const std::filesystem::path& path)
{
#ifdef _WIN32
    return path.filename().native();
#else
    return path.filename().u16string();
#endif
}
struct CloseFile
{
    void operator()(void* file) const noexcept;
};
using FileHandle = std::unique_ptr<void, CloseFile>;
FileHandle openReadOnly(const std::filesystem::path& path);
FileHandle openSources(const std::filesystem::path& path);
FileHandle lockFile(const std::filesystem::path& path, bool transient);
bool sameFile(void* left, void* right);
std::pair<detail::MappedView, size_t> mapReadOnly(FileHandle file, size_t minimum);
int64_t fileSize(void* file);
void readBytes(void* file, void* data, uint32_t size);
void seekFile(void* file, int64_t offset, bool fromEnd);
bool publish(const std::filesystem::path& temporary, const std::filesystem::path& merged);
bool publish(const std::filesystem::path& file, const std::string& bytes, bool replace);
bool moveNew(const std::filesystem::path& temporary, const std::filesystem::path& destination);
} // namespace ime
