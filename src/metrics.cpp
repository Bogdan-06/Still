#include "metrics.hpp"
#include <psapi.h>
#include <algorithm>
#include <cwchar>

namespace still {
namespace {
uint64_t ticks(FILETIME value) {
    return (uint64_t(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}
}
std::vector<DWORD> process_ids(const Com<ICoreWebView2Environment>& environment) {
    std::vector<DWORD> ids{GetCurrentProcessId()};
    auto version = environment.as<ICoreWebView2Environment8>();
    Com<ICoreWebView2ProcessInfoCollection> items;
    if (version && SUCCEEDED(version->GetProcessInfos(items.put())) && items) {
        UINT32 count{};
        items->get_Count(&count);
        for (UINT32 index = 0; index < count; ++index) {
            Com<ICoreWebView2ProcessInfo> row;
            INT32 pid{};
            if (SUCCEEDED(items->GetValueAtIndex(index, row.put())) && row &&
                SUCCEEDED(row->get_ProcessId(&pid)) && pid > 0) ids.push_back(static_cast<DWORD>(pid));
        }
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    return ids;
}
ProcessSample sample_processes(std::vector<DWORD> ids) {
    ProcessSample sample;
    sample.time = Clock::now();
    for (DWORD pid : ids) {
        std::unique_ptr<void, decltype(&CloseHandle)> process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid), CloseHandle);
        PROCESS_MEMORY_COUNTERS_EX memory{};
        memory.cb = sizeof(memory);
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!process || !GetProcessMemoryInfo(process.get(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
            sizeof(memory)) || !GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) {
            ++sample.missed;
            continue;
        }
        sample.processes.emplace(pid, ProcessSample::Process{
            memory.WorkingSetSize, memory.PrivateUsage, ticks(kernel) + ticks(user), ticks(created)});
        sample.working += memory.WorkingSetSize;
        sample.private_commit += memory.PrivateUsage;
    }
    return sample;
}
double ProcessSample::cpu(const ProcessSample& older) const {
    if (older.time == Clock::time_point{}) return -1;
    auto elapsed = std::chrono::duration<double>(time - older.time).count();
    if (elapsed <= 0) return -1;
    uint64_t total{};
    for (const auto& [pid, process] : processes) {
        auto past = older.processes.find(pid);
        if (past != older.processes.end() && past->second.born == process.born &&
            process.cpu_100ns >= past->second.cpu_100ns)
            total += process.cpu_100ns - past->second.cpu_100ns;
    }
    return (double(total) / 100000.0) / elapsed /
        std::max<DWORD>(1, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
}
std::wstring mib(uint64_t bytes) {
    wchar_t text[40]{};
    swprintf(text, std::size(text), L"%.1f MiB", double(bytes) / 1048576.0);
    return text;
}
} // namespace still
