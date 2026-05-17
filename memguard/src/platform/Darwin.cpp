#if defined(__APPLE__)
#include "memguard/PressureHandler.hpp"
#include <mach/mach.h>
#include <mach/mach_host.h>
#include <sys/types.h>
#include <sys/sysctl.h>

namespace memguard {

// Queries free physical RAM using Mach's host_statistics64, mirroring
// UVMCore's PSFreeMem() on Apple platforms.
uint64_t platformFreeBytes() {
    mach_port_t            host   = mach_host_self();
    vm_statistics64_data_t vmstat;
    mach_msg_type_number_t count  = HOST_VM_INFO64_COUNT;

    kern_return_t kr = host_statistics64(host, HOST_VM_INFO64,
                                         reinterpret_cast<host_info64_t>(&vmstat),
                                         &count);
    if (kr != KERN_SUCCESS) return 0;

    // free_count includes pages on the speculative (prefetch) list.
    // inactive_count holds pages that are cold but still reclaimable.
    // We add both to mirror what Photoshop's PSFreeMem() does.
    vm_size_t pageSize = 0;
    host_page_size(host, &pageSize);

    uint64_t free = static_cast<uint64_t>(vmstat.free_count +
                                          vmstat.inactive_count) * pageSize;
    return free;
}

} // namespace memguard
#endif // __APPLE__
