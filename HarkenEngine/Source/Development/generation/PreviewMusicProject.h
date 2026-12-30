#pragma once

#include <harken/HarkenDevelopment.h>

#include "PlayableRuntime.h"
#include "harken/core/PackComposition.h"
#include "harken/media/PackTable.h"
#include "harken/param/VariableService.h"

namespace harken {

struct Engine;

// One self-contained project uses the same indexed definitions and resource
// leases as a game. Studio registers the actual media between prepare and commit.
class PreviewMusicProject {
public:
    static bool Active(const Engine&) noexcept;
    static std::uint64_t WorldGeneration(const Engine&, std::uint64_t composite) noexcept;
    static PlayableStartResult Submit(Engine&, PlayableKindV1, VnObjectId, VnEmitterHandle,
                                      const MonitorRequestContext&, ActionOpcodeV1, const std::int64_t* position = nullptr,
                                      VnActionFiringHandle* outFiring = nullptr);
    VnPreviewPrepareStatus Prepare(Engine&, const std::shared_ptr<CurrentWorldBodyImage>&,
                                   std::uint64_t ownerId);
    WorldInstallStatus PrepareImage(VariableServiceV1& variables,
        VariableServiceV1::PreparedCurrentWorldImageV1& image, bool replace) const;
    VnPreviewCommitStatus Bind(Engine&, PackTable::RetiredReplace&);
    void Finish(Engine&, PackTable::RetiredReplace&, bool commit) noexcept;
private:
    PackComposition::PreparedCommit composition_;
    std::vector<PackEntry> sounds_;
    std::uint64_t base_ = 0;
    std::uint64_t priorWorld_ = 0;
    PackResourceRevisionToken token_ = 0;
};

} // namespace harken
