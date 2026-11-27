#pragma once
#include "native.hpp"
#include <map>

namespace still {
struct ProcessSample {
    struct Process { uint64_t working{}, private_commit{}, cpu_100ns{}, born{}; };
    std::map<DWORD, Process> processes;
    uint64_t working{}, private_commit{};
    size_t missed{};
    Clock::time_point time{};
    double cpu(const ProcessSample& older) const;
};
std::vector<DWORD> process_ids(const Com<ICoreWebView2Environment>& environment);
ProcessSample sample_processes(std::vector<DWORD> ids);
std::wstring mib(uint64_t bytes);
} // namespace still
