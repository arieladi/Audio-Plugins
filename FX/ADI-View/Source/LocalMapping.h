#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace adi::view
{
enum class MappingScope { session, module };
// Control-thread owner of a mapped OS object. Both the creator and each
// consumer keep a handle, so a process exiting cannot invalidate another view.
class LocalMapping
{
public:
    LocalMapping() = default;
    ~LocalMapping();
    LocalMapping(const LocalMapping&) = delete;
    LocalMapping& operator=(const LocalMapping&) = delete;
    LocalMapping(LocalMapping&&) noexcept;
    LocalMapping& operator=(LocalMapping&&) noexcept;

    static LocalMapping create(std::string_view token, std::size_t bytes, MappingScope = MappingScope::session);
    static LocalMapping open(std::string_view token, std::size_t bytes, MappingScope = MappingScope::session);
    std::span<std::byte> memory() const noexcept { return {address, length}; }

private:
    static LocalMapping map(std::string_view, std::size_t, bool, MappingScope);
    void close() noexcept;
    std::byte* address {};
    std::size_t length {};
    std::shared_ptr<std::byte> moduleStorage;
#ifdef _WIN32
    void* handle {};
#else
    int handle {-1};
    std::string unlinkName;
#endif
};
}
