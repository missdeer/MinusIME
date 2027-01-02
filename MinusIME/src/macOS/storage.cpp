#include "storage.h"
#include "dictionary_paths.h"

#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <iconv.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdexcept>

namespace ime
{
namespace fs = std::filesystem;
namespace
{
struct Descriptor
{
    int fd;
    ~Descriptor()
    {
        if (fd >= 0)
        {
            close(fd);
        }
    }
};

FileHandle openFile(const fs::path& path, int flags)
{
    auto file = std::make_unique<Descriptor>();
    file->fd = open(path.c_str(), flags | O_CLOEXEC, 0600);
    if (file->fd < 0)
    {
        return {};
    }
    return FileHandle(file.release());
}
int descriptor(void* file)
{
    return static_cast<Descriptor*>(file)->fd;
}

class Converter
{
  public:
    Converter(const char* to, const char* from) : handle_(iconv_open(to, from))
    {
    }
    ~Converter()
    {
        if (handle_ != iconv_t(-1))
        {
            iconv_close(handle_);
        }
    }
    Converter(const Converter&) = delete;
    Converter& operator=(const Converter&) = delete;
    size_t convert(const void* data, size_t length, void* buffer, size_t capacity)
    {
        if (handle_ == iconv_t(-1))
        {
            return 0;
        }
        char* input = const_cast<char*>(static_cast<const char*>(data));
        char* output = static_cast<char*>(buffer);
        size_t remaining = capacity;
        if (iconv(handle_, &input, &length, &output, &remaining) != 0 || length)
        {
            return 0;
        }
        return capacity - remaining;
    }

  private:
    iconv_t handle_;
};
} // namespace
fs::path dictionaryPath(const fs::path& data, const Unit* name)
{
    return name ? data / name : fs::path{};
}
void CloseFile::operator()(void* file) const noexcept
{
    delete static_cast<Descriptor*>(file);
}
FileHandle openReadOnly(const fs::path& path)
{
    return openFile(path, O_RDONLY);
}
FileHandle openSources(const fs::path& path)
{
    auto file = openReadOnly(path);
    if (!file && fs::exists(path))
    {
        throw std::runtime_error("Cannot read dictionary");
    }
    return file;
}
FileHandle lockFile(const fs::path& path, bool)
{
    auto file = openFile(path, O_WRONLY | O_CREAT | O_NOFOLLOW);
    if (!file || flock(descriptor(file.get()), LOCK_EX | LOCK_NB))
    {
        return {};
    }
    return file;
}
bool sameFile(void* left, void* right)
{
    struct stat a{}, b{};
    return fstat(descriptor(left), &a) == 0 && fstat(descriptor(right), &b) == 0 && a.st_dev == b.st_dev &&
           a.st_ino == b.st_ino;
}
int64_t fileSize(void* file)
{
    struct stat info{};
    return fstat(descriptor(file), &info) == 0 && S_ISREG(info.st_mode) ? info.st_size : -1;
}
void readBytes(void* file, void* data, uint32_t size)
{
    auto* p = static_cast<char*>(data);
    while (size)
    {
        const auto n = read(descriptor(file), p, size);
        if (n <= 0)
        {
            throw std::runtime_error("Cannot read dictionary");
        }
        p += n;
        size -= static_cast<uint32_t>(n);
    }
}
void seekFile(void* file, int64_t offset, bool fromEnd)
{
    if (lseek(descriptor(file), offset, fromEnd ? SEEK_END : SEEK_CUR) < 0)
    {
        throw std::runtime_error("Cannot seek dictionary");
    }
}
std::pair<detail::MappedView, size_t> mapReadOnly(FileHandle file, size_t minimum)
{
    const auto size = fileSize(file.get());
    if (size < static_cast<int64_t>(minimum) || size > UINT32_MAX)
    {
        return {};
    }
    const auto length = static_cast<size_t>(size);
    auto* bytes = static_cast<char*>(mmap(nullptr, length, PROT_READ, MAP_PRIVATE, descriptor(file.get()), 0));
    if (bytes == MAP_FAILED)
    {
        return {};
    }
    return {detail::MappedView(bytes, detail::Unmap{file.release(), length}), length};
}
void detail::Unmap::operator()(const void* view) const noexcept
{
    munmap(const_cast<void*>(view), length);
    CloseFile{}(file);
}
bool moveNew(const fs::path& tmp, const fs::path& destination)
{
    return renamex_np(tmp.c_str(), destination.c_str(), RENAME_EXCL) == 0;
}
bool publish(const fs::path& tmp, const fs::path& merged)
{
    auto output = openFile(tmp, O_WRONLY | O_NOFOLLOW);
    return output && fsync(descriptor(output.get())) == 0 && rename(tmp.c_str(), merged.c_str()) == 0;
}
bool publish(const fs::path& path, const std::string& bytes, bool replace)
{
    const fs::path tmp = path.native() + ".tmp";
    auto output = openFile(tmp, O_WRONLY | O_CREAT | O_EXCL);
    if (!output)
    {
        return false;
    }
    const int fd = descriptor(output.get());
    const bool ok = write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()) && fsync(fd) == 0 &&
                    (replace ? rename(tmp.c_str(), path.c_str()) == 0 : moveNew(tmp, path));
    if (!ok)
    {
        unlink(tmp.c_str());
    }
    return ok;
}
Text utf16(std::string_view bytes)
{
    thread_local Converter converter("UTF-16LE", "UTF-8");
    Text text(bytes.size(), 0);
    text.resize(converter.convert(bytes.data(), bytes.size(), text.data(), text.size() * 2) / 2);
    return text;
}
std::string utf8(TextView text)
{
    thread_local Converter converter("UTF-8", "UTF-16LE");
    std::string bytes(text.size() * 3, 0);
    bytes.resize(converter.convert(text.data(), text.size() * 2, bytes.data(), bytes.size()));
    return bytes;
}
bool sameName(TextView a, TextView b)
{
    const auto name = [](TextView text)
    {
        return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), text.size() * 2,
                                       kCFStringEncodingUTF16LE, false);
    };
    auto left = name(a), right = name(b);
    const bool match = left && right && CFStringCompare(left, right, kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    if (left)
    {
        CFRelease(left);
    }
    if (right)
    {
        CFRelease(right);
    }
    return match;
}
bool inCharacterSet(TextView text, CharacterSet charset)
{
    if (charset == CharacterSet::Unrestricted || text.empty())
    {
        return true;
    }
    thread_local Converter gbk("GBK", "UTF-16LE"), gb2312("GB2312", "UTF-16LE"), extended("GB18030", "UTF-16LE");
    auto& converter = charset == CharacterSet::GB18030 ? extended : charset == CharacterSet::GBK ? gbk : gb2312;
    std::string bytes(text.size() * 4, 0);
    return converter.convert(text.data(), text.size() * 2, bytes.data(), bytes.size()) != 0;
}
} // namespace ime
