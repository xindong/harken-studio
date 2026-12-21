#ifndef HARKEN_TEST_VARIABLE_OUTCOME_CAPTURE_H
#define HARKEN_TEST_VARIABLE_OUTCOME_CAPTURE_H

#include "Engine.h"
#include "schedule/TimelineWorker.h"

#include <cassert>
#include <cstddef>
#include <deque>

namespace harkentest {

class VariableOutcomeCapture {
public:
    // Observe the current engine without taking over its timeline worker.
    VariableOutcomeCapture() {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        auto* engine = harken::detail::EngineForCurrentOperation();
        assert(engine != nullptr);
        if (engine) Attach(*engine);
    }

    explicit VariableOutcomeCapture(harken::Engine& engine, std::size_t capacity = 0)
        : limit_(capacity) {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        if (harken::detail::EngineForCurrentOperation() != &engine) standalone_ = &engine;
        Attach(engine);
    }

    ~VariableOutcomeCapture() {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        if (auto* engine = AttachedEngine()) {
            engine->variableOutcomeSink = nullptr;
            engine->variableOutcomeSinkContext = nullptr;
        }
    }

    VariableOutcomeCapture(const VariableOutcomeCapture&) = delete;
    VariableOutcomeCapture& operator=(const VariableOutcomeCapture&) = delete;

    bool Pop(harken::VariableOutcomeRecord* out) {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        if (auto* engine = AttachedEngine()) engine->CompleteVariableOperation();
        if (out == nullptr || records_.empty()) return false;
        *out = records_.front();
        records_.pop_front();
        return true;
    }

    bool Overflowed() const noexcept {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        return overflowed_;
    }
    std::size_t Count() const noexcept {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        return records_.size();
    }

private:
    void Attach(harken::Engine& engine) noexcept {
        assert(engine.variableOutcomeSink == nullptr);
        engine.variableOutcomeSinkContext = this;
        engine.variableOutcomeSink = &Capture;
    }

    harken::Engine* AttachedEngine() const noexcept {
        auto* engine = standalone_ ? standalone_ : harken::detail::EngineForCurrentOperation();
        return engine && engine->variableOutcomeSinkContext == this ? engine : nullptr;
    }

    static void Capture(void* context, const harken::VariableOutcomeRecord& record) noexcept {
        auto& capture = *static_cast<VariableOutcomeCapture*>(context);
        if (capture.limit_ != 0 && capture.limit_ == capture.records_.size()) {
            capture.overflowed_ = true;
            return;
        }
        try { capture.records_.push_back(record); }
        catch (const std::bad_alloc&) { capture.overflowed_ = true; }
    }

    harken::Engine* standalone_ = nullptr;
    std::size_t limit_ = 0;
    std::deque<harken::VariableOutcomeRecord> records_;
    bool overflowed_ = false;
};

} // namespace harkentest

#endif
