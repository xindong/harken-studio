#include "HeapProbe.h"

#include <cstdlib>
#include <mach-o/dyld-interposing.h>

namespace {
using Sink = void (*)(heap_probe::Type) noexcept;
constinit std::atomic<Sink> sink{};

void* ProbeMalloc(std::size_t n) {
    if (auto notify = sink.load(std::memory_order_acquire)) notify(heap_probe::Type::Malloc);
    return std::malloc(n);
}
void* ProbeRealloc(void* p, std::size_t n) {
    if (auto notify = sink.load(std::memory_order_acquire)) notify(heap_probe::Type::Realloc);
    return std::realloc(p, n);
}
void ProbeFree(void* p) {
    if (auto notify = sink.load(std::memory_order_acquire)) notify(heap_probe::Type::Free);
    std::free(p);
}
DYLD_INTERPOSE(ProbeMalloc, malloc)
DYLD_INTERPOSE(ProbeRealloc, realloc)
DYLD_INTERPOSE(ProbeFree, free)
} // namespace

extern "C" __attribute__((visibility("default"))) void SetTestHeapSink(Sink listener) noexcept {
    sink.store(listener, std::memory_order_release);
}
