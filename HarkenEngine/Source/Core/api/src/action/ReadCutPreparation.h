#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

struct NativeReadCutPreparation {
    harken::Engine* engine;
    harken::LogicCommitCoordinator::PreparedIssue issue;
    harken::VariableReadCutRef cut{};
    harken::HeldCurrentSliceToken calendar;
    harken::VariableNativeStartIdentity identity{};
    harken::VariableReadCutReader reader{};
    std::uint64_t frame = 0;
    bool committed = false;

    ~NativeReadCutPreparation() {
        if (committed || !cut.Valid()) return;
        if (identity.cut.Valid())
            (void)engine->variables.CancelPreparedNativeReadCut(identity);
        if (calendar.IsHeld())
            (void)engine->variables.CancelNativeReadCutCalendar(cut, &calendar);
        const bool released = engine->variables.ReleaseReadCut(cut);
        assert(released);
        (void)released;
    }

    bool Capture(VnEmitterHandle emitter) {
        if (engine->logicCommits.PrepareIssue(&issue) !=
                harken::LogicCommitCoordinator::IssueStatus::Issued) return false;
        frame = engine->variables.EarliestReadCutFrame(*engine);
        if (!engine->variables.CaptureReadCut(emitter, frame, issue.Sequence(), 0, &cut)) return false;
        reader = engine->variables.ReadCutReader(cut);
        return true;
    }

    bool ReadBinding(VnBindingId id) {
        const auto* def = engine->bindings.Find(id);
        if (def == nullptr || def->sourceKind != harken::BindingSourceKind::Variable) return true;
        float input = 0;
        return reader.Read(def->variableId, &input) != harken::VariableReadCutValueStatus::Failed;
    }

    bool CapturePending(const harken::PendingStartRecord& rec) {
        bool needed = false;
        const auto isVariable = [&](VnBindingId id) {
            const auto* def = engine->bindings.Find(id);
            return def != nullptr && def->sourceKind == harken::BindingSourceKind::Variable;
        };
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            needed = needed || isVariable(rec.pinnedBindings[i].bindingId);
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            needed = needed || isVariable(rec.recipeBindingIds[i]);
        if (!needed) return true;
        if (!Capture(engine->emitters.IsLive(rec.emitterHandle) ? rec.emitterHandle : 0u)) return false;
        for (std::uint32_t i = 0; i < rec.pinnedBindingCount; ++i)
            if (!ReadBinding(rec.pinnedBindings[i].bindingId)) return false;
        for (std::uint32_t i = 0; i < rec.recipeBindingCount; ++i)
            if (!ReadBinding(rec.recipeBindingIds[i])) return false;
        return true;
    }

    const harken::VariableReadCutReader* Reader() const noexcept {
        return cut.Valid() ? &reader : nullptr;
    }

    bool PrepareSources() {
        return !cut.Valid() || !engine->variables.ReadCutHasSources(cut) ||
            (engine->variables.ReserveNativeReadCutCalendar(cut, frame, &calendar) &&
             engine->variables.PrepareReadCutSources(*engine, cut));
    }

    bool BindVoice(VnVoiceHandle render) {
        return !cut.Valid() ||
            (engine->variables.PublishReadCut(cut, frame) != harken::VariableReadCutStatus::Failed &&
             engine->variables.PrepareNativeReadCut(cut, render, frame, &identity) &&
             engine->voices.BindPreparedNativeReadCut(render, identity));
    }

    void Commit() {
        if (!cut.Valid()) return;
        const bool receiptCommitted = engine->variables.CommitNativeReadCut(identity);
        assert(receiptCommitted);
        (void)receiptCommitted;
        engine->logicCommits.ConsumePreparedIssue(std::move(issue));
        committed = true;
    }

    void ReleaseCalendar() {
        if (!calendar.IsHeld()) return;
        const bool released = engine->timelinePool.ReleaseHeldCurrentSlice(&calendar);
        assert(released);
        (void)released;
    }
};

} // namespace harken_api
