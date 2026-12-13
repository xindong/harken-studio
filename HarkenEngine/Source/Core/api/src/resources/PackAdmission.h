#pragma once

#include "../playback/PlaybackTypes.h"

namespace harken {
struct CanonicalSetScope {
    explicit CanonicalSetScope(Engine& value) : engine(value) { engine.canonicalPackSetBusy = true; }
    ~CanonicalSetScope() noexcept { engine.canonicalPackSetBusy = false; }
    Engine& engine;
};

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
