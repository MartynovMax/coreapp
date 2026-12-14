#pragma once

#include "core/base/core_platform.hpp"
#include "core/base/core_types.hpp"
#if CORE_PLATFORM_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif CORE_PLATFORM_MACOS
#include <mach/mach.h>
#elif CORE_PLATFORM_LINUX
#include <cstdio>
#include <unistd.h>
#endif

namespace core::bench {

// Current process-wide resident bytes. Zero means unavailable.
inline u64 ResidentBytes() noexcept {
#if CORE_PLATFORM_WINDOWS
    PROCESS_MEMORY_COUNTERS counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        return counters.WorkingSetSize;
#elif CORE_PLATFORM_MACOS
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
                  reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        return info.resident_size;
#elif CORE_PLATFORM_LINUX
    if (auto* file = std::fopen("/proc/self/statm", "r")) {
        unsigned long long pages = 0;
        int read = std::fscanf(file, "%*s %llu", &pages);
        std::fclose(file);
        long pageSize = sysconf(_SC_PAGESIZE);
        if (read == 1 && pageSize > 0) return pages * pageSize;
    }
#endif
    return 0;
}

} // namespace core::bench
