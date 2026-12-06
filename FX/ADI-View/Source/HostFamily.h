#pragma once
#include <cstdint>
#include <span>
#include <string>

namespace adi::view
{
struct ProcessIdentity
{
    std::uint64_t pid {}, parent {}, born {};
    std::string executable;
};
// Nearest first. An unrecognised standalone host gets its own identity.
std::string selectHostFamily(std::span<const ProcessIdentity> ancestry);
std::string currentHostFamily();
}
