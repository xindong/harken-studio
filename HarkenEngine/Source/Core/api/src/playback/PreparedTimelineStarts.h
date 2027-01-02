#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "ChildHandoff.h"
#include "PreparationContracts.h"
#include "VoiceInstallPlan.h"

namespace harken_api {

class PreparedTimelineStarts {
public:
    explicit PreparedTimelineStarts(harken::Engine& engine) noexcept
        : PreparedTimelineStarts(engine, engine.timelineStartScratch) {}
    PreparedTimelineStarts(harken::Engine& engine, harken::EngineTimelineStartScratch& storage) noexcept
        : engine_(engine), storage_(storage), queueEvents_(storage.queueEvents),
          starts_(storage.starts), transactions_(storage.transactions), extraCommands_(storage.extraCommands) {
        if (storage_.occupied) {
            permanentFailure_ = !storage_.retryCleanup.active;
            if (permanentFailure_) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        storage_.occupied = true;
        ownsScratch_ = true;
        for (auto& start : starts_) start = {};
        for (auto& transaction : transactions_) transaction = {};
    }
    ~PreparedTimelineStarts() {
        if (!ownsScratch_) return;
        if (!committed_) Cancel();
        if (nativeSchedule_ != nullptr && !NativeScheduleTransitionCancellationComplete(*nativeSchedule_)) return;
        storage_.occupied = false;
    }
    PreparedTimelineStarts(const PreparedTimelineStarts&) = delete;
    PreparedTimelineStarts& operator=(const PreparedTimelineStarts&) = delete;

    harken::EnginePreparedTimelineVoiceStart* At(std::uint32_t index) noexcept {
        return ownsScratch_ && index < starts_.size() ? &starts_[index] : nullptr;
    }

    bool ReserveQueuePrograms(harken::EnginePlayableServiceRow& row,
        harken::QueueScheduleShape shape) noexcept {
        if (!ownsScratch_) return false;
        queueBank_ = ReserveQueueProgramBank(engine_, shape);
        if (queueBank_ != nullptr) {
            if (!row.queueMode || !row.QueueFiling().queueDecision.Valid()) return true;
            if (row.queueInstance.slot >= engine_.originalQueueLifetimeHolders.size() ||
                !queueBank_->continuationLane.Begin(engine_.queueInstances, row.queueInstance,
                    engine_.originalQueueLifetimeHolders[row.queueInstance.slot], engine_.decisions, row.QueueFiling().queueDecision,
                    engine_.immediateActionLane, engine_.timelinePool, shape.events)) return false;
            queueRow_ = &row;
            return true;
        }
        row.Invocation().actionTerminalResult = VN_BACKPRESSURE;
        row.Invocation().actionTerminalReason = harken::ActionTerminalReason::Capacity;
        return false;
    }

    harken::EngineQueueProgramBank* QueueBank() const noexcept { return queueBank_; }

    bool FinalizeQueuePlacement() noexcept {
        return queueRow_ != nullptr && queueBank_ != nullptr &&
            queueBank_->continuationLane.PreparePlacement(
                queueEvents_.data(), queueEventCount_);
    }

    bool PrepareQueueProgram(harken::ProgramView& program) noexcept {
        auto* frozen = queueBank_ == nullptr ? nullptr : FreezeQueueProgram(engine_, *queueBank_, program);
        return frozen != nullptr && PrepareProgram(*frozen);
    }

    bool PrepareDecision(harken::PlayableInstanceHandle root, std::uint64_t onset,
                         harken::DecisionToken decision) noexcept {
        if (!ownsScratch_) return false;
        return PrepareInheritedAuthoredStopDecision(engine_, root, onset, decision, decisionStop_);
    }

    bool PrepareDecisions(harken::PlayableInstanceHandle root, std::uint64_t onset,
                          const harken::PreparedDecisionReservation* decisions,
                          std::uint32_t count) noexcept {
        if (!ownsScratch_) return false;
        for (std::uint32_t index = 0; index < count; ++index) {
            if (!decisions[index].Valid()) {
                permanentFailure_ = true;
                return false;
            }
            if (!PrepareDecision(root, onset, decisions[index].Token())) return false;
        }
        return true;
    }

    bool PrepareControlArm(std::uint32_t slot, std::uint32_t generation,
                           std::uint64_t onset, std::uint64_t deadline,
                           harken::ProgramGeneration program,
                           const harken::TimelineSemanticTarget& target,
                           harken::ParentAudioGroupRef parent, std::uint16_t member,
                           harken::TimelineArmToken* out) noexcept {
        if (!ownsScratch_ || out == nullptr || controlCount_ == controls_.size() ||
            !engine_.timelineArms.PrepareGrouped(slot, generation, onset, deadline,
                program, target, parent, member, &controls_[controlCount_])) return false;
        *out = controls_[controlCount_++];
        return true;
    }

    bool PrepareArmGroup(harken::DecisionToken decision, const harken::TimelineArmToken* members,
                         std::uint16_t count, harken::ArmGroupToken* out) noexcept {
        if (!ownsScratch_ || out == nullptr || armGroup_.Valid() ||
            !engine_.armGroups.Prepare(decision, members, count, &armGroup_)) return false;
        *out = armGroup_;
        return true;
    }

    bool PrepareProgram(const harken::ProgramView& program) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (!ownsScratch_) return false;
        if (transactionCount_ == transactions_.size()) {
            failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            return false;
        }
        if (program.events == nullptr || program.eventCount == 0 || program.eventCount > 2u) {
            permanentFailure_ = true;
            return false;
        }
        std::array<harken::ScheduledEventInput, 2> events{};
        for (std::uint32_t index = 0; index < program.eventCount; ++index) {
            const auto& source = program.events[index];
            if (source.frameOffsetFromEntry < 0) {
                permanentFailure_ = true;
                return false;
            }
            const auto offset = static_cast<std::uint64_t>(source.frameOffsetFromEntry);
            if (offset > UINT64_MAX - program.entryAnchorFrame) {
                failureCategory_ = VN_RUNTIME_FAULT_GENERATION_EXHAUSTED;
                permanentFailure_ = true;
                return false;
            }
            auto& event = events[index];
            event.executeFrame = program.entryAnchorFrame + offset;
            event.logicCommitSequence = source.logicCommitSequence;
            event.executionOrdinal = source.executionOrdinal;
            event.eventIndex = source.eventIndex;
            event.transactionOrdinal = source.transactionOrdinal;
            event.subeventPhase = source.subeventPhase;
            event.payload = source.payload;
            event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
            event.frontier = source.frontier;
            event.armToken = source.armToken;
        }
        harken::TransactionRequest request{};
        request.transactionId = program.transactionId;
        request.transportEpoch = engine_.timelinePool.Epoch();
        request.ownerInstanceHandle = program.ownerInstance;
        request.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
        request.occurrence = program.occurrence;
        request.program = program.runtimeProgram;
        request.armToken = program.armToken;
        request.events = events.data();
        request.eventCount = program.eventCount;
        if (queueRow_ != nullptr) {
            if (program.eventCount > queueEvents_.size() - queueEventCount_) {
                failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
                return false;
            }
            for (std::uint32_t index = 0; index < program.eventCount; ++index) {
                const auto& source = events[index];
                auto& event = queueEvents_[queueEventCount_++];
                event = {};
                event.timeDomain = harken::ImmediateLaneTimeDomain::FixedAbsoluteFrame;
                event.fixedFrame = source.executeFrame;
                event.event.executeFrame = source.executeFrame;
                event.event.logicCommitSequence = source.logicCommitSequence;
                event.event.executionOrdinal = source.executionOrdinal;
                event.event.eventIndex = source.eventIndex;
                event.event.transactionOrdinal = source.transactionOrdinal;
                event.event.subeventPhase = source.subeventPhase;
                event.event.rowSequence = queueEventCount_;
                event.event.payload = source.payload;
                event.event.authoredFadeOutCandidate = source.authoredFadeOutCandidate;
                event.event.transactionId = program.transactionId;
                event.event.program = program.runtimeProgram;
                event.event.armToken = source.armToken.Valid() ? source.armToken : program.armToken;
                event.event.frozenTxnValid = true;
                event.event.ownerInstanceHandle = program.ownerInstance;
                event.event.ownerInstanceScheduleEpoch = program.ownerInstanceScheduleEpoch;
            }
            return true;
        }
        const auto result = engine_.timelinePool.PrepareTransactionBatch(
                &request, 1, engine_.timelinePool.PublishCutoffFrame(),
                &transactions_[transactionCount_]);
        if (result != harken::ReserveRefusal::None) {
            failureCategory_ = RuntimeFaultForReserveRefusal(result);
            permanentFailure_ = !harken::IsTransientReserveRefusal(result) &&
                result != harken::ReserveRefusal::OutsideWindow;
            return false;
        }
        ++transactionCount_;
        return true;
    }

    bool PrepareGroup(const harken::ScheduleGroupSliceInput& group) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (!ownsScratch_) return false;
        if (groupCount_ == groups_.size()) {
            failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            return false;
        }
        if (queueRow_ != nullptr) return queueBank_->continuationLane.ReserveGroup(group, engine_.timelineArms);
        const auto result = engine_.timelinePool.PrepareScheduleGroupSlice(
                group, engine_.timelineArms, &groups_[groupCount_]);
        if (result != harken::ScheduleGroupReserveStatus::Committed) {
            if (result == harken::ScheduleGroupReserveStatus::PageGroupCapacity ||
                result == harken::ScheduleGroupReserveStatus::MemberCapacity)
                failureCategory_ = VN_RUNTIME_FAULT_CAPACITY;
            permanentFailure_ = result != harken::ScheduleGroupReserveStatus::OutsideWindow &&
                result != harken::ScheduleGroupReserveStatus::PageGroupCapacity &&
                result != harken::ScheduleGroupReserveStatus::MemberCapacity;
            return false;
        }
        groupFrames_[groupCount_] = group.executeFrame;
        groupSlices_[groupCount_] = group.sliceIndex;
        ++groupCount_;
        return true;
    }

    bool PrepareServiceFrontier(harken::EnginePlayableServiceRow& row,
        harken::DecisionToken decision, harken::LogicCommitSequence sequence,
        harken::TransitionInstanceToken transition = {}, harken::EngineSourceExit* sourceExit = nullptr) noexcept {
        if (!row.frontierLifetimeEntry.Valid()) return !row.queueMode || row.variableControlInstance.Valid();
        if (!ownsScratch_ || frontierRow_ != nullptr || groupCount_ == 0 ||
            !row.frontierLifetimePin.Valid() || !decision.Valid()) return false;
        frontierRow_ = &row;
        frontierDecision_ = decision;
        frontierTransition_ = transition;
        frontierSourceExit_ = sourceExit;
        const auto* program = engine_.decisions.PrepareFrontierControlProgram(decision, row.identity.generation);
        if (program == nullptr) return false;
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            harken::EventTemplate event{};
            event.logicCommitSequence = sequence;
            event.eventIndex = UINT32_MAX;
            event.transactionOrdinal = groupSlices_[index];
            event.subeventPhase = 20;
            harken::ProgramView control{};
            control.ownerInstance = row.ownerInstance;
            control.ownerInstanceScheduleEpoch = row.ownerEpoch;
            control.transactionId = sequence;
            control.entryAnchorFrame = groupFrames_[index];
            control.events = &event;
            control.eventCount = 1;
            control.runtimeProgram = {program->generation, program};
            frontierControlTransactions_[index] = transactionCount_;
            if (!PrepareProgram(control)) return false;
        }
        return true;
    }

    bool ReserveCommands(bool* backpressure = nullptr) noexcept {
        if (backpressure != nullptr) *backpressure = false;
        if (!ownsScratch_) return false;
        if (commandsReserved_) return true;
        commandCount_ = extraCommandCount_;
        for (const auto& start : starts_) {
            if (!start.prepared) continue;
            if (!harken::ValidatePreparedTimelineVoiceStartRoutingV1(engine_, start) ||
                start.commandCount > engine_.playLedBatchScratch.size() - commandCount_) return false;
            commandCount_ += start.commandCount;
        }
        if (commandCount_ == 0) return true;
        commandsReserved_ = AdmitCommandBatch(engine_, commandCount_) &&
            engine_.commands.ReserveBatch(commandCount_, &commands_);
        if (!commandsReserved_) {
            if (backpressure != nullptr) *backpressure = AtomicBatchFitsCapacities(engine_, commandCount_);
            return false;
        }
        std::copy_n(extraCommands_.begin(), extraCommandCount_, engine_.playLedBatchScratch.begin());
        std::uint32_t offset = extraCommandCount_;
        for (const auto& start : starts_) {
            if (!start.prepared) continue;
            std::copy_n(start.commands.begin(), start.commandCount,
                engine_.playLedBatchScratch.begin() + offset);
            offset += start.commandCount;
        }
        if (!PrepareVoiceCommandBatch(engine_, &commands_,
                {engine_.playLedBatchScratch.data(), commandCount_})) {
            engine_.commands.CancelReservedBatch(&commands_);
            commandsReserved_ = false;
            return false;
        }
        return true;
    }

    bool AddCommand(const harken::CommandRecord& command) noexcept {
        if (!ownsScratch_ || commandsReserved_ || extraCommandCount_ == extraCommands_.size()) return false;
        extraCommands_[extraCommandCount_++] = command;
        return true;
    }

    void SetNativeQueueConditional(const harken::FrontierQueueConditionalIdentity& identity) noexcept {
        frontierQueueConditional_ = identity;
    }

    bool PermanentFailure() const noexcept { return permanentFailure_; }
    VnRuntimeFaultCategory FailureCategory() const noexcept { return failureCategory_; }
    bool Published() const noexcept { return committed_; }
    void PublishQueueOnInstallation() noexcept { automaticQueuePublication_ = true; }

    void AttachPreparedTree(harken::EngineActionPlayScratch& scratch, bool& published) noexcept {
        preparedTree_ = &scratch.playableTreeExecutor;
        preparedTreeOwners_ = &scratch;
        treePublished_ = &published;
    }

    void AttachNativeSchedule(NativeScheduleTransitionPreparation& native) noexcept {
        nativeSchedule_ = &native;
        DelegateNativeScheduleTransitionCancellation(native);
    }

    bool PrepareCommit(harken::LogicCommitSequence sequence,
                bool ownerCancelsStartsOnFailure = false) noexcept {
        if (privateCommitted_) return preparedSequence_ == sequence;
        if (!ownsScratch_ || committed_ || (commandCount_ != 0 && !commandsReserved_)) return false;
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.FreezePreparedTransactionBatch(transactions_[index], sequence)) return false;
        }
        if (preparedTree_ != nullptr && !preparedTree_->Commit(engine_.playableInstances, sequence)) return false;
        for (auto& start : starts_) {
            if (start.prepared && !CommitPreparedTimelineVoiceStart(
                    engine_, &start, sequence, nullptr, ownerCancelsStartsOnFailure)) {
                return false;
            }
        }
        for (; committedControlCount_ < controlCount_; ++committedControlCount_) {
            if (!engine_.timelineArms.CommitPrepared(controls_[committedControlCount_])) return false;
        }
        if (armGroup_.Valid()) {
            if (!engine_.armGroups.CommitPrepared(armGroup_)) return false;
            armGroupCommitted_ = true;
        }
        if (!CommitPreparedAuthoredStop(engine_, decisionStop_, sequence)) return false;
        if (queueRow_ != nullptr) {
            if (!queueBank_->continuationLane.Prepare(queueEvents_.data(), queueEventCount_,
                    engine_.timelineArms, queueRow_->QueueFiling().queueConditional)) return false;
            const auto lane = queueBank_->continuationLane.Handle();
            queueRow_->QueuePayload().queuePreparedPages = {lane.slot + 1u, lane.generation};
            if (automaticQueuePublication_) {
                if (!engine_.originalSourceSubmissions.PrepareContinuationPublication(starts_[0].arm,
                        engine_.preparedVoiceCommandBatchProof, engine_.armGroups, armGroup_,
                        queueBank_->continuationLane)) return false;
                harken::DecisionParticipantRef participant{harken::DecisionParticipantKind::QueueInstance,
                    queueRow_->queueInstance.slot, queueRow_->queueInstance.generation};
                harken::DecisionCommitPayload payload{};
                payload.participants = &participant;
                payload.participantCount = 1;
                payload.pages = queueRow_->QueuePayload().queuePreparedPages;
                payload.armGroup = armGroup_;
                if (!engine_.decisions.Commit(queueRow_->QueueFiling().queueDecision, payload)) return false;
                queueRow_->QueueFiling().queueDecisionCommitted = true;
            }
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!engine_.timelinePool.CommitPreparedScheduleGroupSlice(
                    &groups_[index], &committedGroups_[index], true)) return false;
        }
        privateCommitted_ = true;
        preparedSequence_ = sequence;
        return true;
    }

    bool Commit(harken::LogicCommitSequence sequence,
                bool ownerCancelsStartsOnFailure = false) noexcept {
        failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
        if (committed_ || !PrepareCommit(sequence, ownerCancelsStartsOnFailure)) return false;
        if (!BindServiceFrontier()) return false;
        if (frontierSourceExit_ != nullptr &&
            (!engine_.decisions.AcquireFuturePin(frontierDecision_, &frontierSourceExit_->lifetime) ||
             !engine_.timelinePool.AcquireScheduleGroupReader(frontierGroups_[0], &frontierSourceExit_->reader) ||
             !engine_.decisions.CaptureFrontierSliceDependency(frontierSourceExit_->lifetime,
                 frontierSourceExit_->reader, engine_.timelinePool, frontierSourceExit_->control.source,
                 &frontierSourceExit_->control.dependency))) return false;
        if (frontierSourceExit_ != nullptr) frontierSourceExit_->targetAdmission = frontierGroups_[groupCount_ - 1u];
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.CommitPreparedTransactionBatch(
                    &transactions_[index], sequence, true)) {
                return false;
            }
        }
        // All rejectable owner commits precede the first consumer-visible head.
        if (preparedTreeOwners_ != nullptr) {
            auto& scratch = *preparedTreeOwners_;
            for (std::uint32_t index = 0; index < scratch.frontierServiceCount; ++index) {
                auto* service = engine_.ResolvePlayableService(scratch.storage.frontierServices[index].service);
                if (service == nullptr || !engine_.playablePartitions.Publish(service->partition, service->identity))
                    return false;
                service->actionPrepared = false;
            }
            if (scratch.frontierOwnerBatchRegistered &&
                !scratch.storage.ownerLedger.Transfer(scratch.storage.generation)) return false;
        }
        if (nativeSchedule_ != nullptr) {
            for (std::uint32_t index = 0; index < transactionCount_; ++index)
                if (!engine_.timelinePool.CanReleasePreparedTransactionPublication(transactions_[index])) return false;
            for (std::uint32_t index = 0; index < groupCount_; ++index)
                if (!engine_.timelinePool.CanReleaseCommittedScheduleGroupSliceOwnership(committedGroups_[index])) return false;
            if (!CanPublishNativeScheduleTransition(*nativeSchedule_)) return false;
        }
        committed_ = true;
        if (nativeSchedule_ != nullptr && !PublishNativeScheduleTransition(*nativeSchedule_)) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return false;
        }
        if (treePublished_ != nullptr) *treePublished_ = true;
        if (commandsReserved_) {
            PublishVoiceCommandBatch(engine_, &commands_,
                {engine_.playLedBatchScratch.data(), commandCount_});
            commandsReserved_ = false;
        }
        for (std::uint32_t index = 0; index < transactionCount_; ++index) {
            if (!engine_.timelinePool.ReleasePreparedTransactionPublication(&transactions_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!engine_.timelinePool.ReleaseCommittedScheduleGroupSliceOwnership(&committedGroups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        if (queueBank_ != nullptr) {
            queueBank_->groups[0] = armGroup_;
            queueBank_->published = true;
            if (automaticQueuePublication_ && !queueBank_->continuationLane.Publish()) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return false;
            }
        }
        return true;
    }

    void RetainRetryCleanup(const harken::EngineImmediateRetryCleanup& cleanup) noexcept {
        storage_.retryCleanup = cleanup;
        storage_.retryCleanup.active = true;
        ownsScratch_ = false;
    }

    void Cancel(bool retainStartFailure = false) noexcept {
        if (!ownsScratch_ || committed_) return;
        for (const auto& start : starts_)
            if (start.arm.Valid()) engine_.originalSourceSubmissions.CancelUnpublishedContinuationPublication(start.arm);
        if (queueBank_ != nullptr && queueBank_->chain.original.Valid() &&
            !engine_.QueueConditionalEnded(queueBank_->chain.original)) {
            if (!engine_.queueInstances.RollbackUnpublishedConditional(queueBank_->chain.original,
                    queueBank_->continuationLane)) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                return;
            }
        }
        if (queueBank_ != nullptr) {
            queueBank_->chain.original.Release();
            (void)queueBank_->chain.sourceReader.Release(engine_.mixer.BlocksRendered());
        }
        if (queueBank_ != nullptr && !queueBank_->continuationLane.Retire(engine_.mixer.BlocksRendered())) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        if (!ReleaseServiceFrontier()) {
            engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            return;
        }
        for (auto& transaction : transactions_) {
            if (transaction.Valid() &&
                !engine_.timelinePool.CancelPreparedTransactionBatch(&transaction)) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
        }
        for (std::uint32_t index = groupCount_; index-- > 0;) {
            if (groups_[index].Valid() &&
                !engine_.timelinePool.CancelPreparedScheduleGroupSlice(&groups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
            if (committedGroups_[index].Valid() &&
                !engine_.timelinePool.RollbackCommittedScheduleGroupSlice(&committedGroups_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (nativeSchedule_ != nullptr) return;
            }
        }
        if (commandsReserved_) {
            engine_.commands.CancelReservedBatch(&commands_);
            commandsReserved_ = false;
        }
        // The exact transaction and group originals above have all returned.
        // Native Sources in other scratch owners can now cancel against the
        // same unpublished command reservation before the Decision is released.
        if (nativeSchedule_ != nullptr && !CancelNativeScheduleTransition(*nativeSchedule_)) return;
        for (auto& start : starts_) {
            if (start.prepared) {
                if (!CancelPreparedTimelineVoiceStart(engine_, &start) && !retainStartFailure)
                    engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            } else if (start.renderHandle != 0) {
                const bool released = RollbackCommittedTimelineVoiceStart(engine_, &start);
                if (!released && !retainStartFailure) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
                if (released || !retainStartFailure) start = {};
            }
        }
        if (!CancelPreparedAuthoredStop(engine_, decisionStop_)) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
        if (armGroup_.Valid()) {
            const bool cancelled = armGroupCommitted_
                ? engine_.armGroups.CancelBeforePublication(armGroup_)
                : engine_.armGroups.CancelPrepared(armGroup_);
            if (!cancelled) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            if (cancelled && queueRow_ != nullptr &&
                queueRow_->QueueFiling().queueArmGroup.slot == armGroup_.slot &&
                queueRow_->QueueFiling().queueArmGroup.generation == armGroup_.generation) {
                queueRow_->QueueFiling().queueArmGroup = {};
            }
            armGroup_ = {};
        }
        for (std::uint32_t index = controlCount_; index-- > 0;) {
            if (index < committedControlCount_) {
                (void)AbortTimelineArm(engine_, controls_[index]);
            } else if (!engine_.timelineArms.CancelPrepared(controls_[index])) {
                engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
            }
            controls_[index] = {};
        }
        controlCount_ = 0;
        committedControlCount_ = 0;
        // The stable Engine holder owns the factory baseline and reservation.
        // Unpublished cleanup rejects external loans before consuming those originals.
        assert(queueBank_ == nullptr || !engine_.OriginalQueueBankHasExternalOwners(*queueBank_));
        const bool bankCancelled = CancelQueueProgramBank(engine_, queueBank_);
        assert(bankCancelled);
        if (!bankCancelled) engine_.RequireRecreation(VN_RUNTIME_FAULT_INTERNAL_STATE);
    }

private:
    bool BindServiceFrontier() noexcept {
        if (frontierRow_ == nullptr) return true;
        auto& row = *frontierRow_;
        const bool nativeQueue = row.queueMode && !row.variableControlInstance.Valid();
        harken::VariableControlActivationProof side{};
        harken::QueueInstanceSnapshot queue{};
        if (nativeQueue && !frontierQueueConditional_.Valid()) {
            if (!engine_.queueInstances.Capture(row.queueInstance, &queue) || queue.pendingVersion == 0 ||
                !row.QueueFiling().queueConditional.Valid()) return false;
        } else if (!nativeQueue && !engine_.variableControlInstances.ProveActivation(row.variableControlInstance, frontierDecision_, &side))
            return false;
        const auto owner = engine_.playableInstances.Classify(row.ownerInstance);
        const auto parent = engine_.playableInstances.Classify(owner.parent);
        const auto& entry = row.frontierLifetimeEntry;
        const harken::FrontierOwnerIdentity identity{row.ownerInstance, row.ownerEpoch,
            owner.parent, owner.parent == 0 ? 0 : parent.scheduleEpoch,
            entry.owner.invocation, entry.owner.invocationEpoch, row.identity.slot, row.identity.generation};
        auto& captures = engine_.timelineGroupCaptureScratch;
        const auto count = engine_.timelinePool.CaptureLiveScheduleGroups(captures.data(), captures.size());
        if (!owner.live || count > captures.size()) return false;
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            for (std::size_t captured = 0; captured < count; ++captured) {
                const auto& group = captures[captured].identity;
                if (group.decision.slot == frontierDecision_.slot &&
                    group.decision.generation == frontierDecision_.generation &&
                    group.sliceIndex == groupSlices_[index]) frontierGroups_[index] = group;
            }
            if (!frontierGroups_[index].Exact()) return false;
            harken::ConsumedEvent control{};
            if (!engine_.timelinePool.CapturePreparedTransactionEvent(
                    transactions_[frontierControlTransactions_[index]], 0, 0, &control)) return false;
            harken::FrontierGroupBinding binding{};
            binding.role = harken::FrontierGroupRole::Future;
            binding.entry = entry;
            binding.operation.kind = harken::FrontierOperationKind::Genuine;
            binding.operation.owner = identity;
            binding.operation.order = {control.executeFrame, control.logicCommitSequence, control.executionOrdinal,
                control.eventIndex, control.transactionOrdinal, control.subeventPhase, control.rowSequence};
            binding.operation.group = frontierGroups_[index];
            binding.operation.transport = engine_.timelinePool.Epoch();
            binding.operation.world = row.Invocation().worldGeneration;
            binding.operation.program = control.program.program;
            binding.operation.programGeneration = control.program.programGeneration;
            if (nativeQueue) binding.queueConditional = frontierQueueConditional_.Valid() ? frontierQueueConditional_ :
                harken::FrontierQueueConditionalIdentity{row.queueInstance.slot, row.queueInstance.generation,
                    queue.logicMirror.version, queue.pendingVersion, row.QueuePayload().queueCurrentOccurrence,
                    row.QueueFiling().queueSuccessorOccurrence};
            else binding.variableSide = {side.instance.slot, side.instance.generation, static_cast<std::uint8_t>(side.side),
                side.sideGeneration, side.bank.slot, side.bank.generation};
            if (frontierTransition_.Valid()) {
                harken::TransitionInstanceSnapshot transition{};
                if (!engine_.transitionInstances.Capture(frontierTransition_, &transition)) return false;
                binding.transition = {frontierTransition_.slot, frontierTransition_.generation, transition.audibleFrame};
            }
            if (frontierSourceExit_ != nullptr) {
                binding.sourceExit = &frontierSourceExit_->control;
                if (nativeQueue) binding.queuePageReceiver = &frontierSourceExit_->queueReceiver;
            }
            if (!engine_.timelinePool.BindScheduleGroupFrontier(frontierGroups_[index], binding)) return false;
            frontierBound_[index] = true;
            harken::SchedulePageGroupView group{};
            if (!engine_.timelinePool.ResolveScheduleGroupSliceProducer(frontierGroups_[index], &group) ||
                !(nativeQueue ? engine_.queueInstances.BindFrontierConditional(row.queueInstance, *group.frontier, engine_.timelinePool)
                    : engine_.variableControlInstances.BindFrontierSide(side.instance, *group.frontier, engine_.timelinePool)) ||
                !engine_.decisions.BindFrontierDecision(frontierDecision_, *group.frontier, engine_.timelinePool)) return false;
            if (frontierTransition_.Valid()) {
                if (!engine_.transitionInstances.BindFrontier(frontierTransition_, *group.frontier, engine_.timelinePool)) return false;
                frontierTransitionBound_ = true;
            }
            {
                for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                    const auto admissionSlice = groupCount_ == 2 && member >= group.sourceControlCount ? 1u : 0u;
                    if (index != admissionSlice) continue;
                    const auto arm = group.members[member];
                    if (arm.slot >= engine_.initialFrontierArmPins.size()) return false;
                    auto& owned = engine_.initialFrontierArmPins[arm.slot];
                    if (owned.pin.Valid() || !engine_.timelineArms.PinFrontierReader(arm, &owned.pin)) return false;
                    owned.arm = arm;
                    owned.entry = entry;
                    if (!engine_.timelineArms.BindFrontierAdmission(arm, *group.frontier, *group.lease)) return false;
                }
            }
            std::uint32_t eventCount = 0;
            for (std::uint32_t transaction = 0; transaction < transactionCount_; ++transaction) {
                harken::ConsumedEvent event{};
                for (std::uint32_t ordinal = 0; ordinal < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                         transactions_[transaction], 0, ordinal, &event); ++ordinal)
                    if (event.executeFrame == groupFrames_[index]) ++eventCount;
            }
            for (std::uint32_t transaction = 0; transaction < transactionCount_; ++transaction) {
                harken::ConsumedEvent event{};
                for (std::uint32_t ordinal = 0; ordinal < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                         transactions_[transaction], 0, ordinal, &event); ++ordinal) {
                    const bool dependent = event.executeFrame != groupFrames_[index];
                    if (dependent) {
                        if (event.executeFrame <= groupFrames_[index] ||
                            std::find(groupFrames_.begin(), groupFrames_.begin() + groupCount_, event.executeFrame) !=
                                groupFrames_.begin() + groupCount_) continue;
                        bool ownsAdmission = false;
                        for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                            const auto admissionSlice = groupCount_ == 2 && member >= group.sourceControlCount ? 1u : 0u;
                            const auto arm = group.members[member];
                            ownsAdmission = ownsAdmission || (index == admissionSlice &&
                                arm.slot == event.armToken.slot && arm.generation == event.armToken.generation &&
                                arm.renderSlot == event.armToken.renderSlot && arm.renderGeneration == event.armToken.renderGeneration);
                        }
                        if (!ownsAdmission) continue;
                    }
                    harken::FrontierEventBinding eventBinding{};
                    eventBinding.kind = dependent ? harken::FrontierOperationKind::Dependent : binding.operation.kind;
                    eventBinding.entry = entry;
                    eventBinding.owner = identity;
                    if (!dependent) eventBinding.group = frontierGroups_[index];
                    eventBinding.transport = binding.operation.transport;
                    eventBinding.world = binding.operation.world;
                    eventBinding.operationOrdinal = groupSlices_[index];
                    eventBinding.operationEventCount = eventCount;
                    if (dependent) {
                        eventBinding.operationEventCount = 0;
                        harken::ConsumedEvent sibling{};
                        for (std::uint32_t item = 0; item < 2 && engine_.timelinePool.CapturePreparedTransactionEvent(
                                 transactions_[transaction], 0, item, &sibling); ++item)
                            if (sibling.executeFrame == event.executeFrame &&
                                harken::Engine::SameOriginalSingleArm(sibling.armToken, event.armToken))
                                ++eventBinding.operationEventCount;
                    }
                    if (!engine_.timelinePool.BindPreparedTransactionEventFrontier(
                            transactions_[transaction], 0, ordinal, eventBinding)) return false;
                }
            }
        }
        return true;
    }

    bool ReleaseServiceFrontier() noexcept {
        if (frontierRow_ == nullptr) return true;
        if (frontierSourceExit_ != nullptr) {
            if (frontierSourceExit_->reader.Valid() && !frontierSourceExit_->reader.Release(0)) return false;
            if (frontierSourceExit_->lifetime.Valid() && !frontierSourceExit_->lifetime.Release()) return false;
        }
        for (std::uint32_t index = 0; index < groupCount_; ++index) {
            if (!frontierBound_[index]) continue;
            harken::SchedulePageGroupView group{};
            if (!engine_.timelinePool.ResolveScheduleGroupSliceProducer(frontierGroups_[index], &group)) return false;
            for (std::uint32_t member = 0; member < group.memberCount; ++member) {
                auto& owned = engine_.initialFrontierArmPins[group.members[member].slot];
                if (!owned.pin.Valid()) continue;
                if (!(owned.entry == frontierRow_->frontierLifetimeEntry) || !owned.pin.Release(0)) return false;
                owned.arm = {};
                owned.entry = {};
            }
            if (!engine_.timelinePool.DetachScheduleGroupFrontier(frontierGroups_[index], 0)) return false;
            frontierBound_[index] = false;
        }
        if (frontierTransitionBound_) {
            if (!engine_.transitionInstances.ReleaseFrontierBinding(frontierTransition_)) return false;
            frontierTransitionBound_ = false;
        }
        return !engine_.decisions.HasFrontierDecisionBinding(frontierDecision_) ||
            engine_.decisions.ReleaseFrontierDecisionBinding(frontierDecision_);
    }

    harken::Engine& engine_;
    harken::EngineTimelineStartScratch& storage_;
    harken::EnginePlayableServiceRow* queueRow_ = nullptr;
    decltype(harken::EngineTimelineStartScratch::queueEvents)& queueEvents_;
    std::uint32_t queueEventCount_ = 0;
    harken::PlayableTreeExecutor* preparedTree_ = nullptr;
    harken::EngineActionPlayScratch* preparedTreeOwners_ = nullptr;
    bool* treePublished_ = nullptr;
    NativeScheduleTransitionPreparation* nativeSchedule_ = nullptr;
    harken::EnginePlayableServiceRow* frontierRow_ = nullptr;
    harken::DecisionToken frontierDecision_{};
    harken::TransitionInstanceToken frontierTransition_{};
    harken::EngineSourceExit* frontierSourceExit_ = nullptr;
    harken::FrontierQueueConditionalIdentity frontierQueueConditional_{};
    bool frontierTransitionBound_ = false;
    std::array<std::uint64_t, 2> groupFrames_{};
    std::array<std::uint16_t, 2> groupSlices_{};
    std::array<std::uint32_t, 2> frontierControlTransactions_{};
    std::array<harken::ScheduleGroupSliceIdentity, 2> frontierGroups_{};
    std::array<bool, 2> frontierBound_{};
    harken::EngineQueueProgramBank* queueBank_ = nullptr;
    bool permanentFailure_ = false;
    VnRuntimeFaultCategory failureCategory_ = VN_RUNTIME_FAULT_INTERNAL_STATE;
    bool automaticQueuePublication_ = false;
    bool ownsScratch_ = false;
    decltype(harken::EngineTimelineStartScratch::starts)& starts_;
    harken::EnginePreparedAuthoredStop decisionStop_{};
    std::array<harken::TimelineArmToken, harken::kMaxKnownScheduleLeaves> controls_{};
    std::uint32_t controlCount_ = 0;
    std::uint32_t committedControlCount_ = 0;
    harken::ArmGroupToken armGroup_{};
    bool armGroupCommitted_ = false;
    decltype(harken::EngineTimelineStartScratch::transactions)& transactions_;
    std::array<harken::PreparedScheduleGroupSlice, 2> groups_{};
    std::array<harken::CommittedScheduleGroupSlice, 2> committedGroups_{};
    std::uint32_t transactionCount_ = 0;
    std::uint32_t groupCount_ = 0;
    harken::CommandQueue::BatchReservation commands_{};
    decltype(harken::EngineTimelineStartScratch::extraCommands)& extraCommands_;
    std::uint32_t extraCommandCount_ = 0;
    std::uint32_t commandCount_ = 0;
    bool commandsReserved_ = false;
    bool committed_ = false;
    bool privateCommitted_ = false;
    harken::LogicCommitSequence preparedSequence_ = 0;
};

} // namespace harken_api
