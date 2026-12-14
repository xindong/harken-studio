#pragma once

namespace harken::detail {

// The API retains its single-caller contract. Serialize that caller with
// the engine's timeline producer, including nested calls from callbacks.
// The audio callback and monitor poller never enter this scope.
class TimelineControlScope {
public:
    TimelineControlScope() noexcept;
    ~TimelineControlScope();
    TimelineControlScope(const TimelineControlScope&) = delete;
    TimelineControlScope& operator=(const TimelineControlScope&) = delete;
};

bool OnTimelineWorker() noexcept;

} // namespace harken::detail
