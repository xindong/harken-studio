#pragma once

#include "PackStaging.h"
#include "../schedule/TimelineWorker.h"

namespace harken {
const PackComposition::PublishedOwner* FindPublishedOwner(
    const PackComposition::PublishedView* published, VnPackHandle handle) noexcept;

struct CanonicalSetScope {
    explicit CanonicalSetScope(Engine& value) : engine(value) { engine.canonicalPackSetBusy = true; }
    ~CanonicalSetScope() noexcept { engine.canonicalPackSetBusy = false; }
    Engine& engine;
};

// The canonical busy flag pins the session. While staging, the caller has no
// outstanding variable operation, topology reservation or live registry borrow.
class PackPreparationWindow {
public:
    explicit PackPreparationWindow(Engine& engine) noexcept : worker_(detail::TimelineWorkerFor(engine)) {
        worker_->PruneOpens();
        detail::TimelineControlMutex().unlock();
    }
    ~PackPreparationWindow() {
        detail::TimelineControlMutex().lock();
        worker_->InvalidateOffer();
    }
    PackPreparationWindow(const PackPreparationWindow&) = delete;
    PackPreparationWindow& operator=(const PackPreparationWindow&) = delete;
private:
    detail::ActionTimelineWorker* worker_;
};

// Only independent input and its owners may cross this window. The caller
// holds canonical admission until all validation and publication have ended.
template<class Read>
VnResult PrepareSinglePackInput(Engine& engine, Read&& read) {
    const auto session = detail::PackPreparationSession(engine);
    if (!session || !engine.canonicalPackSetBusy) return read();

    const auto published = engine.packComposition.PublishedHandle();
    const auto generation = engine.packComposition.CompositeGeneration();
    const auto authority = engine.packComposition.Authority();
    const auto init = published ? published->initHandle : 0;
    const auto root = engine.mediaRoot;
    const auto activeRoot = engine.activeMediaRoot;
    const auto resourceLimit = engine.config.maxPackResourceBytes;
    const auto decodeLimit = engine.config.maxPackDecodeStagingBytes;
    VnResult result;
    {
        PackPreparationWindow window(engine);
        result = read();
    }
    if (result != VN_OK) return result;
    if (engine.runtimeRecreateRequired) return VN_RUNTIME_RECREATE_REQUIRED;
    if (engine.callbackFatalSticky) return VN_NOT_INITIALIZED;
    if (session != detail::PackPreparationSession(engine) || !engine.canonicalPackSetBusy ||
        engine.packComposition.Published() != published.get() ||
        engine.packComposition.CompositeGeneration() != generation ||
        engine.packComposition.Authority() != authority ||
        (published && published->initHandle != init) || engine.mediaRoot != root ||
        engine.activeMediaRoot != activeRoot || engine.config.maxPackResourceBytes != resourceLimit ||
        engine.config.maxPackDecodeStagingBytes != decodeLimit)
        return VN_BACKPRESSURE;
    return VN_OK;
}

VnResult PrepareAndApplyInitialPackLogic(
    Engine& engine, harken_api::PackStaging& staging,
    VnPackHandle* outHandle, VnPackHandle existingMediaHandle = 0,
    VnObjectId projectId = {});

void ReclaimRetiredAttenuationProfiles(Engine& engine) noexcept;

VnResult ActivateCanonicalPackSetV1(
    Engine& engine, const VnCanonicalPackSetActivationDescV1* desc,
    VnCanonicalPackSetActivationReportV1* outReport);

VnResult ActivateCanonicalPackSetV2(
    Engine& engine, const VnCanonicalPackSetActivationDescV2* input,
    VnCanonicalPackSetActivationReportV1* outReport);

VnResult UnloadCanonicalPackSetV1(Engine& engine,
                                  const VnCanonicalPackSetUnloadDescV1* desc);

void JournalCanonicalPackFileRef(TraceCallScribe& trace, const Engine& engine,
                                 const VnPackLoadDesc& load);

} // namespace harken
