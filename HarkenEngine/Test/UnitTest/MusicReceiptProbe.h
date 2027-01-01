#pragma once

#include "AllocationProbe.h"
#include "container/MusicRuntime.h"
#include <gtest/gtest.h>

namespace harkentest::musichost {

// Calibrate on a successful service pass, then fail exactly the allocation
// that inserts the next key. The service can allocate again after the miss.
template<class Service>
void ProbeHistoryInsertion(harken::music::SelectionHistory& history, std::size_t prefix,
    std::size_t& insertion, Service service) {
    struct Watch {
        harken::music::SelectionHistory& history;
        std::size_t prefix, failAt, before = 0;
    } watch{history, prefix, insertion};
    ASSERT_EQ(0u, history.committed.capacity());
    allocation_probe::count = allocation_probe::bytes = 0;
    allocation_probe::countContext = &watch;
    allocation_probe::countIf = [](void* context) noexcept {
        auto& probe = *static_cast<Watch*>(context);
        if (probe.history.committed.size() != probe.prefix ||
            (probe.failAt && allocation_probe::count >= probe.failAt)) return false;
        probe.before = allocation_probe::bytes;
        return true;
    };
    allocation_probe::failAt = insertion;
    allocation_probe::enabled = true;
    service();
    allocation_probe::enabled = false;
    allocation_probe::countIf = nullptr;
    allocation_probe::countContext = nullptr;
    const auto missed = allocation_probe::failAt;
    allocation_probe::failAt = 0;
    ASSERT_EQ(0u, missed);
    const auto bytes = allocation_probe::bytes - watch.before;
    ::testing::Test::RecordProperty(insertion ? "refused_bytes" : "inserted_bytes", std::to_string(bytes));
    ::testing::Test::RecordProperty("committed_prefix", std::to_string(prefix));
    if (!insertion) {
        EXPECT_EQ(history.committed.capacity() * sizeof(history.committed.front()), bytes);
        ASSERT_GT(history.committed.size(), prefix);
        insertion = allocation_probe::count;
        ASSERT_GT(insertion, 0u);
    } else {
        EXPECT_EQ(insertion, allocation_probe::count);
        EXPECT_EQ(prefix, history.committed.size());
    }
}

} // namespace harkentest::musichost
