#if defined(__EMSCRIPTEN__)
#include "memguard/PressureHandler.hpp"
#include <emscripten/heap.h>

namespace memguard {

// Estimates available WASM heap as max configured memory minus currently
// allocated heap size. Mirrors platformFreeBytes() on native platforms.
uint64_t platformFreeBytes() {
    return static_cast<uint64_t>(emscripten_get_heap_max()) -
           static_cast<uint64_t>(emscripten_get_heap_size());
}

} // namespace memguard
#endif // __EMSCRIPTEN__
