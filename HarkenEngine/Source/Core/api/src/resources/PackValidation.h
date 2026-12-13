#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"
#include "../playback/PlaybackTypes.h"

namespace harken_api {

harken::PackTable::AlignedBuffer ReadPackFileAligned(const char* utf8Path,
                                                    std::uint64_t* outBytes,
                                                    std::uint64_t maxBytes = UINT64_MAX);

bool InitialPackVariableDependenciesBlocked(
    const harken::Engine& engine, const harken::PackLogicImage& image);

bool PendingPackVariableDependenciesBlocked(
    const harken::Engine& engine,
    const harken::PackPendingRevision& revision);

bool PackFaultHit(harken::PackStagingFault step);

void BuildPackLedgerContent(const harken::PackLogicImage& image,
                            std::vector<VnPackHandle>&& providers,
                            harken::PackLogicRecord* out);

VnResult CheckPackClosureAgainstLoadedState(
    harken::Engine& engine, const harken::PackLogicImage& image,
    VnPackHandle self, std::vector<VnPackHandle>& providers);

VnResult ValidatePackVoiceRecipes(const harken::Engine& engine,
                                  const harken::PackLogicImage& image,
                                  VnPackHandle replacingHandle = 0);

bool CombinedBusGraphAcyclic(const CombinedBusGraph& graph);

VnResult ValidatePackBusEffectAttachment(
    const harken::Engine& engine, const harken::PackLogicImage& image,
    const harken::PackBindingAttachmentEntry& attachment);

VnResult StagePackLogic(harken::Engine& engine, PackStaging& staging);

} // namespace harken_api
