#include "LocalMapping.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace adi::view
{
namespace
{
bool validToken(std::string_view token)
{
    return !token.empty() && token.size() <= 120 && std::all_of(token.begin(), token.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '-';
    });
}

struct ModuleEntry
{
    std::weak_ptr<std::byte> data;
    std::size_t size;
};

// Used only by the control threads of peers which cannot create the session
// directory. A reader's own handle keeps its view alive after the writer exits.
std::shared_ptr<std::byte> moduleMap(std::string_view key, std::size_t size, bool creating)
{
    static std::mutex mutex;
    static std::unordered_map<std::string, ModuleEntry> entries;
    const std::lock_guard lock(mutex);
    const std::string name(key);
    auto found = entries.find(name);
    if (found != entries.end())
        if (auto storage = found->second.data.lock())
            return !creating && found->second.size == size ? storage : nullptr;
    if (!creating) return {};
    std::erase_if(entries, [](const auto& entry) { return entry.second.data.expired(); });
    constexpr auto alignment = std::align_val_t{64};
    auto* bytes = static_cast<std::byte*>(::operator new(size, alignment, std::nothrow));
    if (!bytes) return {};
    std::shared_ptr<std::byte> storage(bytes, [](std::byte* p){ ::operator delete(p, std::align_val_t{64}); });
    std::memset(bytes, 0, size);
    entries[name] = {storage, size};
    return storage;
}
}

LocalMapping LocalMapping::create(std::string_view key, std::size_t size, MappingScope scope)
{ return map(key, size, true, scope); }
LocalMapping LocalMapping::open(std::string_view key, std::size_t size, MappingScope scope)
{ return map(key, size, false, scope); }

LocalMapping LocalMapping::map(std::string_view key, std::size_t size, bool creating, MappingScope scope)
{
    LocalMapping result;
    if (!validToken(key) || !size || size > 64u * 1024u * 1024u) return result;
    if (scope == MappingScope::module)
    {
        result.moduleStorage = moduleMap(key, size, creating);
        if (result.moduleStorage)
        {
            result.address = result.moduleStorage.get();
            result.length = size;
        }
        return result;
    }
#ifdef _WIN32
    const auto name = std::wstring(L"Local\\ADI-View-") + std::wstring(key.begin(), key.end());
    if (creating)
    {
        result.handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                            static_cast<DWORD>(size), name.c_str());
        if (result.handle && GetLastError() == ERROR_ALREADY_EXISTS) return {};
    }
    else
        result.handle = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
    if (!result.handle) return {};
    auto* pointer = MapViewOfFile(result.handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size);
    if (!pointer) return {};
#else
    // macOS POSIX shared-memory names allow only 31 characters. The token is
    // a random endpoint identity or the host-family registry identity.
    std::uint64_t keyHash = 14695981039346656037ull;
    for (const auto ch : key) keyHash = (keyHash ^ static_cast<unsigned char>(ch)) * 1099511628211ull;
    char scopedName[32] {};
    std::snprintf(scopedName, sizeof scopedName, "/adiv%08x%016llx",
                  static_cast<unsigned>(geteuid()), static_cast<unsigned long long>(keyHash));
    const std::string name(scopedName);
    const auto flags = O_RDWR | (creating ? O_CREAT | O_EXCL : 0);
    result.handle = shm_open(name.c_str(), flags, S_IRUSR | S_IWUSR);
    if (result.handle == -1) return {};
    if (creating)
    {
        result.unlinkName = name;
        if (ftruncate(result.handle, static_cast<off_t>(size)) != 0) return {};
    }
    struct stat state {};
    if (fstat(result.handle, &state) != 0 || state.st_uid != geteuid()) return {};
    const auto requested = static_cast<off_t>(size);
#ifdef __APPLE__
    // XNU rounds POSIX shared-memory object lengths up to the host page size.
    const auto page = static_cast<off_t>(sysconf(_SC_PAGESIZE));
    const auto maxSize = page > 0 ? ((requested + page - 1) / page) * page : requested;
    if (state.st_size < requested || state.st_size > maxSize) return {};
#else
    if (state.st_size != requested) return {};
#endif
    auto* pointer = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, result.handle, 0);
    if (pointer == MAP_FAILED) return {};
#endif
    result.address = static_cast<std::byte*>(pointer);
    result.length = size;
    return result;
}

LocalMapping::LocalMapping(LocalMapping&& other) noexcept { *this = std::move(other); }
LocalMapping& LocalMapping::operator=(LocalMapping&& other) noexcept
{
    if (this != &other)
    {
        close();
        address = std::exchange(other.address, nullptr);
        length = std::exchange(other.length, 0);
        moduleStorage = std::move(other.moduleStorage);
#ifdef _WIN32
        handle = std::exchange(other.handle, nullptr);
#else
        handle = std::exchange(other.handle, -1);
        unlinkName = std::move(other.unlinkName);
        other.unlinkName.clear();
#endif
    }
    return *this;
}

LocalMapping::~LocalMapping() { close(); }

void LocalMapping::close() noexcept
{
    if (moduleStorage)
    {
        moduleStorage.reset();
        address = nullptr;
        length = 0;
        return;
    }
#ifdef _WIN32
    if (address) UnmapViewOfFile(address);
    if (handle) CloseHandle(handle);
    handle = nullptr;
#else
    if (address) munmap(address,length);
    if (handle != -1) ::close(handle);
    if (!unlinkName.empty()) shm_unlink(unlinkName.c_str());
    handle = -1;
    unlinkName.clear();
#endif
    address = nullptr;
    length = 0;
}
}
