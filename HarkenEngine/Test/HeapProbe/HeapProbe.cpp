#include "HeapProbe.h"
#include "harken/core/AllocGuard.h"
#include "harken/core/CpuClock.h"
#include "harken/render/RenderWorkerPool.h"

#include <cstdio>
#include <cstdlib>
#include <new>

namespace heap_probe {
namespace {
std::atomic<Window*> active{};
thread_local Lane* challenge{};
thread_local unsigned depth{};
constexpr const char* names[] = {
    "new", "newArray", "newAligned", "newAlignedArray",
    "delete", "deleteArray", "deleteAligned", "deleteAlignedArray",
    "malloc", "realloc", "free", "-"
};
constexpr const char* steps[] = {"challenge", "observe", "return", "work", "hit", "joined"};

void Controls(Lane& lane, unsigned types) {
    // Do not let the optimizer fold a malloc/free pair into an empty control.
    auto* volatile allocate = &std::malloc;
    auto* volatile resize = &std::realloc;
    auto* volatile release = &std::free;
    const auto run = [&](Type type, auto call) {
        ++lane.operations;
        lane.Append(Step::Challenge, type);
        challenge = &lane;
        call();
        challenge = nullptr;
        lane.Append(Step::Return, type);
    };
    constexpr auto align = std::align_val_t{64};
    void *a{}, *b{}, *c{}, *d{};
    run(Type::New, [&] { a = ::operator new(11); });
    run(Type::NewArray, [&] { b = ::operator new[](13); });
    run(Type::NewAligned, [&] { c = ::operator new(17, align); });
    run(Type::NewAlignedArray, [&] { d = ::operator new[](19, align); });
    run(Type::Delete, [&] { ::operator delete(a); });
    run(Type::DeleteArray, [&] { ::operator delete[](b); });
    run(Type::DeleteAligned, [&] { ::operator delete(c, align); });
    run(Type::DeleteAlignedArray, [&] { ::operator delete[](d, align); });
    if (types == kTypes) {
        void* p{};
        run(Type::Malloc, [&] { p = allocate(29); });
        if (!p) return;
        void* q{};
        run(Type::Realloc, [&] { q = resize(p, 71); });
        if (!q) {
            release(p);
            return;
        }
        run(Type::Free, [&] { release(q); });
    }
}
} // namespace

BackingCall::BackingCall() noexcept { ++depth; }
BackingCall::~BackingCall() { --depth; }

void Observe(Type event) noexcept {
    if (depth || !harken::memguard::IsAudioTagged()) return;
    if (challenge) {
        challenge->Append(Step::Observe, event);
        return;
    }
    auto* window = active.load(std::memory_order_acquire);
    if (!window) return;
    const auto index = harken::RenderWorkerPool::CurrentRenderThread();
    if (index >= window->count || window->lanes[index].tid != ThreadId()) {
        window->invalid.store(true);
        return;
    }
    auto& lane = window->lanes[index];
    ++lane.hits;
    lane.Append(Step::Hit, event);
}

void Lane::Append(Step step, Type type) noexcept {
    if (size == events.size()) {
        overflow = true;
        return;
    }
    events[size++] = {harken::CpuClockTicks(), ThreadId(), step, type, operations};
}

bool Lane::Controlled(unsigned types) const noexcept {
    if (!tid || overflow || operations != types || size < 3 * types) return false;
    for (unsigned i = 0; i < types; ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            const auto& event = events[3 * i + j];
            if (event.tid != tid || event.step != static_cast<Step>(j) ||
                event.type != static_cast<Type>(i) || event.operation != i + 1) return false;
        }
    }
    return true;
}

Window::Window(unsigned workers) noexcept
    : count(workers + 1) {
    if (workers >= lanes.size()) invalid.store(true);
}
Window::~Window() {
    auto* expected = this;
    active.compare_exchange_strong(expected, nullptr);
}

void Window::Visit() noexcept {
    const auto index = harken::RenderWorkerPool::CurrentRenderThread();
    if (invalid.load() || index >= count || !harken::memguard::IsAudioTagged()) {
        invalid.store(true);
        return;
    }
    auto& lane = lanes[index];
    if (!lane.tid && !opened) {
        lane.thread = std::this_thread::get_id();
        lane.tid = ThreadId();
        try {
            Controls(lane, types);
        } catch (...) {
            challenge = nullptr;
            invalid.store(true);
        }
    }
    if (lane.tid != ThreadId() || closed) {
        invalid.store(true);
        return;
    }
    if (opened && lane.work++ == 0) lane.Append(Step::Work);
}

bool Window::Ready() const noexcept {
    if (invalid.load() || kExpectCHeap != CHeapInstalled()) return false;
    for (unsigned i = 0; i < count; ++i) {
        const auto& lane = lanes[i];
        if (!lane.Controlled(types)) return false;
        for (unsigned j = 0; j < i; ++j) if (lane.tid == lanes[j].tid) return false;
    }
    return true;
}

bool Window::Open() noexcept {
    if (opened || !Ready()) return false;
    Window* empty = nullptr;
    opened = harken::CpuClockTicks();
    if (!active.compare_exchange_strong(empty, this)) {
        invalid.store(true);
        return false;
    }
    return true;
}

void Window::Joined(unsigned index, std::thread::id thread) noexcept {
    if (index == 0 || index >= count || !opened || closed || lanes[index].joined ||
        lanes[index].thread != thread) {
        invalid.store(true);
        return;
    }
    lanes[index].joined = true;
    lanes[index].Append(Step::Joined);
}

bool Window::Close() noexcept {
    auto* expected = this;
    if (!active.compare_exchange_strong(expected, nullptr)) return false;
    closed = harken::CpuClockTicks();
    if (!Ready() || !opened || closed <= opened) return false;
    for (unsigned i = 0; i < count; ++i) {
        const auto& lane = lanes[i];
        if (!lane.work || lane.hits || (i && !lane.joined)) return false;
    }
    return true;
}

void Window::Print(const char* scenario) const {
    std::printf("window %s pid=%u open=%llu close=%llu lanes=%u cHeap=%s invalid=%d\n",
        scenario, ProcessId(), static_cast<unsigned long long>(opened), static_cast<unsigned long long>(closed),
        count, types == kTypes ? "requested" : "not_covered", int(invalid.load()));
    for (unsigned i = 0; i < count && i < lanes.size(); ++i) {
        const auto& lane = lanes[i];
        std::printf("lane %u tid=%llu controls=%u verified=%d work=%u hits=%u joined=%d lost=%d\n",
            i, static_cast<unsigned long long>(lane.tid), lane.operations, int(lane.Controlled(types)),
            lane.work, lane.hits, int(lane.joined), int(lane.overflow));
        for (unsigned j = 0; j < lane.size; ++j) {
            const auto& e = lane.events[j];
            std::printf("event %u %u %llu %llu %s %s %u\n", i, j,
                static_cast<unsigned long long>(e.tick), static_cast<unsigned long long>(e.tid),
                steps[static_cast<unsigned>(e.step)], names[static_cast<unsigned>(e.type)], e.operation);
        }
    }
}
} // namespace heap_probe
