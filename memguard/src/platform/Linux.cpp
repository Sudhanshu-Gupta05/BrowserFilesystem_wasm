#if defined(__linux__)
#include "memguard/PressureHandler.hpp"
#include <cstdio>
#include <cstring>

namespace memguard {

// Reads MemAvailable from /proc/meminfo, mirroring the Android path in
// UVMCore (AdobePosix::PosixSystem::getAvailableMemoryInBytes).
// MemAvailable is the kernel's estimate of how much memory is available
// for starting new applications without swapping.
uint64_t platformFreeBytes() {
    FILE* f = fopen("/proc/meminfo", "r");
    if (!f) return 0;

    char   line[128];
    uint64_t available = 0;

    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "MemAvailable:", 13) == 0) {
            unsigned long long kbytes = 0;
            if (sscanf(line + 13, " %llu", &kbytes) == 1)
                available = kbytes * 1024ULL;
            break;
        }
    }
    fclose(f);
    return available;
}

} // namespace memguard
#endif // __linux__
