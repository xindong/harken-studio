#pragma once

#include "ServiceStorage.h"

namespace harken {
struct Engine;
struct EnginePlayableServiceRow;

enum class OriginalPlayableServicePackDuty : std::uint8_t {
    Unbound, WorldNoPack, OriginalScratchOwns, OriginalDeferredRecordOwns,
    OriginalInvocationOwns, Released
};
class OriginalPlayableServiceLifetimePin;
class OriginalPlayableServiceLifetimeHolder {
public:
    OriginalPlayableServiceLifetimeHolder() noexcept = default;
    OriginalPlayableServiceLifetimeHolder(const OriginalPlayableServiceLifetimeHolder&) = delete;
    OriginalPlayableServiceLifetimeHolder& operator=(const OriginalPlayableServiceLifetimeHolder&) = delete;
    OriginalPlayableServiceLifetimeHolder(OriginalPlayableServiceLifetimeHolder&&) noexcept = default;
    OriginalPlayableServiceLifetimeHolder& operator=(OriginalPlayableServiceLifetimeHolder&&) noexcept = default;
    bool Valid() const noexcept { return engine_ != nullptr && reference_.Valid() && baseline_.Valid(); }
    bool Borrow(OriginalPlayableServiceLifetimePin* out) const noexcept;
    EnginePlayableServiceReference FactoryReference() const noexcept { return reference_; }
    OriginalPlayableServicePackDuty OriginalPackDuty() const noexcept { return packDuty_; }
    PackPartitionLease OriginalPackDutyLease() const noexcept { return packDutyLease_; }
    bool HasOriginalWorldNoPackDuty() const noexcept {
        return packDuty_ == OriginalPlayableServicePackDuty::WorldNoPack;
    }
    std::uint64_t OriginalWorldNoPackGeneration() const noexcept { return worldNoPackGeneration_; }
    VnObjectId OriginalWorldNoPackProject() const noexcept { return worldNoPackProject_; }
    const ActionObjectRefV1& OriginalWorldNoPackTarget() const noexcept { return worldNoPackTarget_; }
private:
    friend struct Engine;
    friend struct detail::EngineOriginalServiceStorageTestAccess;
    Engine* engine_ = nullptr;
    EnginePlayableServiceRow* service_ = nullptr;
    EnginePlayableStartRow* invocation_ = nullptr;
    EnginePlayableServiceReference reference_{};
    EngineActionPlayStorage* preparingStorage_ = nullptr;
    std::uint64_t preparingStorageGeneration_ = 0;
    EnginePlayablePartitionPool::OriginalStoragePin baseline_;
    OriginalPlayableServicePackDuty packDuty_ = OriginalPlayableServicePackDuty::Unbound;
    const EngineOriginalPackIdentityLease* packDutyOwner_ = nullptr;
    PackPartitionLease packDutyLease_{};
    std::size_t packDutyNativeRow_ = SIZE_MAX;
    std::uint64_t packDutyNativeToken_ = 0;
    std::uint64_t packDutyNativeIncarnation_ = 0;
    ActionDeferredRecordToken packDutyDeferredRecord_{};
    std::uint64_t worldNoPackGeneration_ = 0;
    VnObjectId worldNoPackProject_{};
    std::uint64_t worldNoPackFingerprint_ = 0;
    ActionObjectRefV1 worldNoPackTarget_{};
    void ClearIdentity() noexcept {
        engine_ = nullptr;
        service_ = nullptr;
        invocation_ = nullptr;
        reference_ = {};
        preparingStorage_ = nullptr;
        preparingStorageGeneration_ = 0;
        packDuty_ = OriginalPlayableServicePackDuty::Unbound;
        packDutyOwner_ = nullptr;
        packDutyLease_ = {};
        packDutyNativeRow_ = SIZE_MAX;
        packDutyNativeToken_ = 0;
        packDutyNativeIncarnation_ = 0;
        packDutyDeferredRecord_ = {};
        worldNoPackGeneration_ = 0;
        worldNoPackProject_ = {};
        worldNoPackFingerprint_ = 0;
        worldNoPackTarget_ = {};
    }
};
class OriginalPlayableServiceLifetimePin {
public:
    OriginalPlayableServiceLifetimePin() noexcept = default;
    OriginalPlayableServiceLifetimePin(const OriginalPlayableServiceLifetimePin&) = delete;
    OriginalPlayableServiceLifetimePin& operator=(const OriginalPlayableServiceLifetimePin&) = delete;
    OriginalPlayableServiceLifetimePin(OriginalPlayableServiceLifetimePin&& other) noexcept {
        *this = std::move(other);
    }
    OriginalPlayableServiceLifetimePin& operator=(OriginalPlayableServiceLifetimePin&& other) noexcept {
        if (this != &other) {
            Return();
            engine_ = other.engine_;
            original_ = other.original_;
            reference_ = other.reference_;
            partition_ = other.partition_;
            storage_ = std::move(other.storage_);
            other.engine_ = nullptr;
            other.original_ = nullptr;
            other.reference_ = {};
            other.partition_ = {};
        }
        return *this;
    }
    ~OriginalPlayableServiceLifetimePin() { Return(); }
    bool Valid() const noexcept;
    bool Borrow(OriginalPlayableServiceLifetimePin* out) const noexcept;
    EnginePlayableServiceReference FactoryReference() const noexcept {
        return Valid() ? reference_ : EnginePlayableServiceReference{};
    }
    void Return() noexcept {
        engine_ = nullptr;
        original_ = nullptr;
        reference_ = {};
        partition_ = {};
        storage_.Return();
    }
private:
    friend struct Engine;
    Engine* engine_ = nullptr;
    const OriginalPlayableServiceLifetimeHolder* original_ = nullptr;
    EnginePlayableServiceReference reference_{};
    EnginePlayablePartitionToken partition_{};
    EnginePlayablePartitionPool::OriginalStoragePin storage_;
};

struct EngineScheduleSourceRetention {
    OriginalPlayableServiceLifetimePin service;
};
} // namespace harken
