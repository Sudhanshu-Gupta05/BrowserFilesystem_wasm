#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include "memguard/PressureHandler.hpp"
#include <windows.h>
#include <psapi.h>

namespace memguard {

// Uses GlobalMemoryStatusEx to get the current available physical RAM,
// mirroring the Windows path in UVMCore.
uint64_t platformFreeBytes() {
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (!GlobalMemoryStatusEx(&ms)) return 0;
    return static_cast<uint64_t>(ms.ullAvailPhys);
}

} // namespace memguard
#endif // _WIN32
