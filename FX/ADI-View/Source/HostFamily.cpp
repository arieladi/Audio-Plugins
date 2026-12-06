#include "HostFamily.h"
#include <algorithm>
#include <array>
#include <string_view>
#include <vector>
#ifdef _WIN32
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
 #include <tlhelp32.h>
#elif defined(__APPLE__)
 #include <libproc.h>
 #include <unistd.h>
#else
 #include <fstream>
 #include <sstream>
 #include <unistd.h>
#endif

namespace adi::view
{
namespace
{
bool hostExecutable(std::string name)
{
    const auto separator = name.find_last_of("/\\");
    if (separator != std::string::npos) name.erase(0, separator + 1);
    for (char& ch : name)
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    if (name.ends_with(".exe")) name.resize(name.size() - 4);
    for (const auto exact : {"adi", "bitwig studio", "bitwigstudio", "live", "reaper", "studio one",
                             "logic pro", "fl64", "fl studio", "protools", "waveform", "audiopluginhost"})
        if (name == exact) return true;
    for (const std::string_view family : {"cubase", "nuendo", "ableton live", "studio one"})
    {
        if (!name.starts_with(family)) continue;
        auto rest = std::string_view(name).substr(family.size());
        while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
        if (rest.empty()) return true;
        if (rest.front() < '0' || rest.front() > '9') continue;
        while (!rest.empty() && ((rest.front() >= '0' && rest.front() <= '9') || rest.front() == '.'))
            rest.remove_prefix(1);
        if (rest.empty() || rest == " suite" || rest == " standard" || rest == " intro" || rest == " lite") return true;
    }
    return false;
}
}

std::string selectHostFamily(std::span<const ProcessIdentity> ancestry)
{
    if (ancestry.empty() || !ancestry.front().pid || !ancestry.front().born) return {};
    const auto* chosen = &ancestry.front();
    const ProcessIdentity* child = nullptr;
    for (const auto& item : ancestry)
    {
        // A recycled parent PID belongs to another process.
        if (!item.pid || !item.born || (child && (child->parent != item.pid || item.born > child->born))) break;
        if (hostExecutable(item.executable)) { chosen = &item; break; }
        child = &item;
    }
    return std::to_string(chosen->pid) + "-" + std::to_string(chosen->born);
}

std::string currentHostFamily()
{
    std::vector<ProcessIdentity> ancestry;
#ifdef _WIN32
    // One process snapshot for this module load. Verify process creation times
    // with live handles before accepting any parent/child relationship.
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    std::vector<PROCESSENTRY32W> entries;
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        PROCESSENTRY32W item {};
        item.dwSize = sizeof(item);
        if (Process32FirstW(snapshot,&item))
            do { entries.push_back(item); } while (Process32NextW(snapshot,&item));
        CloseHandle(snapshot);
    }
    auto pid = GetCurrentProcessId();
    for (int depth = 0; pid && depth < 32; ++depth)
    {
        const auto it = std::find_if(entries.begin(),entries.end(),[pid](const auto& row){ return row.th32ProcessID==pid; });
        const auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
        FILETIME created {}, end {}, kernel {}, user {};
        if (!handle) break;
        const auto ok = GetProcessTimes(handle,&created,&end,&kernel,&user);
        CloseHandle(handle);
        if (!ok) break;
        const auto born = (std::uint64_t(created.dwHighDateTime)<<32) | created.dwLowDateTime;
        std::string name;
        if (it != entries.end())
            for (const auto ch : it->szExeFile) { if (!ch) break; name += ch <= 127 ? static_cast<char>(ch) : '?'; }
        const auto parent = it == entries.end() ? DWORD{} : it->th32ParentProcessID;
        ancestry.push_back({pid,parent,born,name});
        if (pid == parent) break;
        pid = parent;
    }
#elif defined(__APPLE__)
    int pid = static_cast<int>(getpid());
    for (int depth = 0; pid > 0 && depth < 32; ++depth)
    {
        proc_bsdinfo info {};
        if (proc_pidinfo(pid,PROC_PIDTBSDINFO,0,&info,sizeof(info)) != sizeof(info)) break;
        std::array<char, PROC_PIDPATHINFO_MAXSIZE> path {};
        proc_pidpath(pid,path.data(),static_cast<std::uint32_t>(path.size()));
        ancestry.push_back({static_cast<std::uint64_t>(pid),info.pbi_ppid,
                            info.pbi_start_tvsec * 1000000ull + info.pbi_start_tvusec,path.data()});
        pid = static_cast<int>(info.pbi_ppid);
    }
#else
    auto pid = static_cast<std::uint64_t>(getpid());
    for (int depth = 0; pid && depth < 32; ++depth)
    {
        std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
        std::string row;
        if (!std::getline(stat,row)) break;
        const auto first = row.find('('), last = row.rfind(')');
        if (first==row.npos || last==row.npos || last<=first) break;
        std::istringstream fields(row.substr(last+1));
        std::string field;
        std::uint64_t parent {}, born {};
        if (!(fields >> field >> parent)) break;
        for (int n = 5; n < 22; ++n) fields >> field;
        if (!(fields >> born)) break;
        ancestry.push_back({pid,parent,born,row.substr(first+1,last-first-1)});
        pid = parent;
    }
#endif
    return selectHostFamily(ancestry);
}
}
