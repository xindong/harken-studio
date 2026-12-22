#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"

namespace harken_api {

enum class PendingVariableGroupSelectionResult : std::uint8_t { Published, Waiting, Refused };

class PendingSelectionCensusPublication {
public:
    PendingSelectionCensusPublication(harken::Engine& engine,
        harken::EngineImmediateEntryAttempt& attempt) noexcept
        : engine_(engine), attempt_(attempt), cells_(attempt.selectionPublicationCells), generation_(attempt.generation),
          root_(attempt.selectionCensusRoot), producerCount_(attempt.selectionProducerCount) {}
    PendingSelectionCensusPublication(const PendingSelectionCensusPublication&) = delete;
    PendingSelectionCensusPublication& operator=(const PendingSelectionCensusPublication&) = delete;

    bool Prepare() noexcept {
        if (prepared_ || producerCount_ > cells_.size()) return false;
        if (producerCount_ == 0) {
            prepared_ = root_ == 0 && attempt_.selectionCensusGeneration == 0;
            return prepared_;
        }
        if (!engine_.PreparePendingSelectionCensusCommitInputs(attempt_, &count_) || count_ == 0)
            return false;
        std::fill_n(cells_.begin(), producerCount_, harken::EngineSelectionPublicationCell{});
        std::uint32_t captured = 0;
        for (std::uint32_t index = 0; index < producerCount_; ++index) {
            const auto& cell = attempt_.selectionProducers[index];
            if (cell.returned) continue;
            auto* owner = engine_.ResolvePendingSelectionCensusProducer(cell);
            if (owner == nullptr || captured == count_) return false;
            for (std::uint32_t previous = 0; previous < captured; ++previous)
                if (cells_[previous].owner == owner) return false;
            if (!cell.variableControl) {
                auto& storage = engine_.actionPlayStorage[cell.token.slot];
                if (storage.initialSelection.preparation.mode == harken::EngineSelectionPreparationMode::PendingInitial) {
                    if (storage.initialVariableService != &engine_.variables ||
                        !engine_.variables.CanTransferReadCutToTimelineUses(storage.initialVariableCut)) return false;
                    cells_[captured].cutStorage = &storage;
                    cells_[captured].cut = storage.initialVariableCut;
                }
            }
            cells_[captured++].owner = owner;
        }
        prepared_ = captured == count_ && ValidateInputs();
        return prepared_;
    }

    bool Apply() noexcept {
        if (!prepared_ || !ValidateInputs()) return false;
        if (count_ == 0) { prepared_ = false; return true; }
        // Publication has succeeded. No selection writer runs between this recheck and commit.
        if (engine_.selectionMemory.CommitPendingBatches(attempt_.selectionCommitInputs.data(), count_) !=
                harken::SelectionMemoryStatusV1::Ok) return false;
        // Core invalidates the tokens; the original wrappers must be captured before that happens.
        for (std::uint32_t index = 0; index < count_; ++index)
            if (!cells_[index].owner->ReturnAfterCommit()) return false;
        for (std::uint32_t index = 0; index < count_; ++index) {
            auto& cell = cells_[index];
            if (cell.cutStorage == nullptr) continue;
            if (!engine_.variables.TransferReadCutToTimelineUses(cell.cut)) return false;
            cell.cutStorage->initialVariableCut = {};
            cell.cutStorage->initialVariableService = nullptr;
        }
        for (auto& input : attempt_.selectionCommitInputs) input = {};
        prepared_ = false;
        return true;
    }

private:
    bool ValidateInputs() noexcept {
        if (attempt_.generation != generation_ || attempt_.selectionCensusRoot != root_ ||
            attempt_.selectionProducerCount != producerCount_) return false;
        if (producerCount_ == 0)
            return count_ == 0 && root_ == 0 && attempt_.selectionCensusGeneration == 0;
        if (!engine_.MatchesPendingSelectionCensus(attempt_)) return false;
        std::uint32_t captured = 0;
        for (std::uint32_t index = 0; index < producerCount_; ++index) {
            const auto& cell = attempt_.selectionProducers[index];
            if (cell.returned) continue;
            if (captured == count_ || engine_.ResolvePendingSelectionCensusProducer(cell) != cells_[captured].owner)
                return false;
            const auto& saved = cells_[captured];
            const auto current = saved.owner->CommitInput();
            if (saved.cutStorage != nullptr &&
                (saved.cutStorage != &engine_.actionPlayStorage[cell.token.slot] ||
                 saved.cutStorage->initialVariableService != &engine_.variables ||
                 saved.cutStorage->initialVariableCut != saved.cut ||
                 !engine_.variables.CanTransferReadCutToTimelineUses(saved.cut))) return false;
            const auto& original = attempt_.selectionCommitInputs[captured++];
            if (current.batch == nullptr || current.batch != original.batch ||
                current.revision != original.revision) return false;
        }
        return captured == count_ && engine_.selectionMemory.CanCommitPendingBatches(
            attempt_.selectionCommitInputs.data(), count_) == harken::SelectionMemoryStatusV1::Ok;
    }

    harken::Engine& engine_;
    harken::EngineImmediateEntryAttempt& attempt_;
    std::span<harken::EngineSelectionPublicationCell> cells_;
    std::uint64_t generation_ = 0;
    harken::ActionFiringHandle root_ = 0;
    std::uint32_t producerCount_ = 0;
    std::uint32_t count_ = 0;
    bool prepared_ = false;
};

struct PendingPrivateVcRootPublicationProof {
    explicit PendingPrivateVcRootPublicationProof(harken::Engine& owner) noexcept : engine(owner) {}
    ~PendingPrivateVcRootPublicationProof() {
        while (activationCount != 0)
            engine.initialRootActivationPublicationProofs[--activationCount].Release();
    }
    harken::Engine& engine;
    harken::PrivateImmediateLanePublicationProof lane;
    harken::TimelineArmTable::BoundArmPublicationProof arms;
    harken::ImmediateEntryAttemptGate::PublicationProof gate;
    harken::PrivateImmediateLaneGroupsPublicationProof groups;
    std::uint32_t activationCount = 0;
};

enum class DirectPendingStartResult : std::uint8_t { Waiting, Filed, Refused };

} // namespace harken_api
