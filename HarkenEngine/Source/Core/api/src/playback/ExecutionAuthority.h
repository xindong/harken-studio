#pragma once

#include "harken/core/PlayablePropertyCut.h"
#include "harken/core/RuntimeWorkIndex.h"
#include "harken/core/TimelinePlanner.h"
#include "harken/core/TransportEpochOwner.h"
#include "harken/media/StreamManager.h"

namespace harken {
// Entry-neutral read-only authority used by Runtime convergence tests and the
// future execution adapters. It deliberately carries existing world views by
// reference; it does not own or mutate selection, playback, or ABI state.
enum class PlayableExecutionAuthorityKind : std::uint8_t {
    CurrentWorld = 0,
    FrozenWorld = 1,
    Pack = 2,
};

enum class PlayableExecutionResolveStatus : std::uint8_t {
    Ok = 0,
    InvalidRequest = 1,
    AuthorityUnavailable = 2,
    UnknownPlayable = 3,
    FingerprintMismatch = 4,
    UnsupportedPlayable = 5,
};

struct PlayableExecutionRequest {
    PlayableRefV1 root{};
};

struct PlayableExecutionCanonicalResult {
    PlayableExecutionResolveStatus status =
        PlayableExecutionResolveStatus::InvalidRequest;
    PlayableRefV1 root{};
    PlayableKindV1 kind = PlayableKindV1::Sound;
    VnObjectId stableId{};
    std::uint64_t programSemanticFingerprint = 0;
    std::uint64_t authorityIdentity = 0;
    ProgramSourceIdentityV1 source{};
    std::uint32_t initialClosureCapabilities = 0;
};

class PlayableExecutionAuthority {
public:
    static PlayableExecutionAuthority Current(
        const PlayableWorldViewV1& world) noexcept {
        return {PlayableExecutionAuthorityKind::CurrentWorld, &world, nullptr};
    }
    static PlayableExecutionAuthority Frozen(
        const PlayableWorldViewV1& world) noexcept {
        return {PlayableExecutionAuthorityKind::FrozenWorld, &world, nullptr};
    }
    static PlayableExecutionAuthority Pack(
        const PackPlaybackView& world) noexcept {
        return {PlayableExecutionAuthorityKind::Pack, nullptr, &world};
    }

    PlayableExecutionAuthorityKind Kind() const noexcept { return kind_; }
    std::uint64_t Identity() const noexcept {
        return world_ != nullptr ? world_->generation
             : pack_ != nullptr ? pack_->CompositeGeneration()
                                : 0;
    }

    PlayableExecutionCanonicalResult Resolve(
        const PlayableExecutionRequest& request) const noexcept {
        PlayableExecutionCanonicalResult result{};
        result.root = request.root;
        result.kind = request.root.kind;
        result.stableId = request.root.stableId;
        result.programSemanticFingerprint =
            request.root.expectedProgramSemanticFingerprint;
        result.authorityIdentity = Identity();
        if (request.root.stableId == VnObjectId{} ||
            request.root.expectedProgramSemanticFingerprint == 0) {
            result.status = PlayableExecutionResolveStatus::InvalidRequest;
            return result;
        }
        if (world_ == nullptr && pack_ == nullptr) {
            result.status = PlayableExecutionResolveStatus::AuthorityUnavailable;
            return result;
        }

        const auto contentKind = [&]() noexcept
            -> playableproperties::ContentPropertyKindV1 {
            switch (request.root.kind) {
            case PlayableKindV1::Sound:
                return playableproperties::ContentPropertyKindV1::Sound;
            case PlayableKindV1::Container:
                return playableproperties::ContentPropertyKindV1::Container;
            case PlayableKindV1::Track:
                return playableproperties::ContentPropertyKindV1::Track;
            case PlayableKindV1::Segment:
                return playableproperties::ContentPropertyKindV1::Segment;
            }
            return playableproperties::ContentPropertyKindV1::Layer;
        };
        if (request.root.kind != PlayableKindV1::Sound &&
            request.root.kind != PlayableKindV1::Container &&
            request.root.kind != PlayableKindV1::Track &&
            request.root.kind != PlayableKindV1::Segment) {
            result.status = PlayableExecutionResolveStatus::UnsupportedPlayable;
            return result;
        }

        const auto sameRef = [](const PlayableRefV1& a,
                                const PlayableRefV1& b) noexcept {
            return a.kind == b.kind && a.stableId == b.stableId &&
                   a.expectedProgramSemanticFingerprint ==
                       b.expectedProgramSemanticFingerprint &&
                   a.contentRevision == b.contentRevision &&
                   a.routeStableId == b.routeStableId &&
                   a.compatibilityFingerprint == b.compatibilityFingerprint;
        };
        result.source = world_ != nullptr ? world_->ProgramSource()
            : pack_->ResolveProgramSource(contentKind(), request.root.stableId);
        result.initialClosureCapabilities = world_ != nullptr
            ? world_->InitialClosureCapabilities()
            : pack_->InitialClosureCapabilities(request.root.kind, request.root.stableId);
        const auto property = [&]() noexcept
            -> const PlayablePropertyProgramViewV1* {
            if (world_ != nullptr) {
                for (std::uint32_t i = 0; i < world_->propertyCount; ++i) {
                    const auto& candidate = world_->properties[i];
                    if (candidate.contentPropertyKind == contentKind() &&
                        candidate.stableId == request.root.stableId) {
                        return &candidate;
                    }
                }
                return nullptr;
            }
            return pack_->ResolveProperty(contentKind(), request.root.stableId);
        }();
        if (request.root.kind == PlayableKindV1::Sound ||
            request.root.kind == PlayableKindV1::Container) {
            if (property == nullptr) {
                result.status = PlayableExecutionResolveStatus::UnknownPlayable;
                return result;
            }
            PlayableRefV1 canonicalRef{};
            canonicalRef.kind = request.root.kind;
            canonicalRef.stableId = property->stableId;
            canonicalRef.expectedProgramSemanticFingerprint =
                property->programSemanticFingerprint;
            canonicalRef.contentRevision = property->contentRevision;
            canonicalRef.routeStableId = property->routeStableId;
            canonicalRef.compatibilityFingerprint =
                property->compatibilityFingerprint;
            if (!sameRef(canonicalRef, request.root)) {
                result.status = PlayableExecutionResolveStatus::FingerprintMismatch;
                return result;
            }
            result.root.kind = request.root.kind;
            result.root.stableId = property->stableId;
            result.root.expectedProgramSemanticFingerprint =
                property->programSemanticFingerprint;
            result.root.contentRevision = property->contentRevision;
            result.root.routeStableId = property->routeStableId;
            result.root.compatibilityFingerprint =
                property->compatibilityFingerprint;
            result.status = PlayableExecutionResolveStatus::Ok;
            return result;
        }

        const PlayableRefV1* canonical = nullptr;
        if (request.root.kind == PlayableKindV1::Track) {
            if (world_ != nullptr) {
                for (std::uint32_t i = 0; i < world_->trackScheduleCount; ++i) {
                    const auto& row = world_->trackSchedules[i];
                    if (row.rootDefinition.stableId == request.root.stableId) {
                        canonical = &row.rootDefinition;
                        break;
                    }
                }
            } else if (const auto row =
                           pack_->ResolveTrack(request.root.stableId, 0)) {
                canonical = &row->rootDefinition;
            }
        } else {
            if (world_ != nullptr) {
                for (std::uint32_t i = 0; i < world_->segmentScheduleCount; ++i) {
                    const auto& row = world_->segmentSchedules[i];
                    if (row.rootDefinition.stableId == request.root.stableId) {
                        canonical = &row.rootDefinition;
                        break;
                    }
                }
            } else if (const auto row =
                           pack_->ResolveSegment(request.root.stableId, 0)) {
                canonical = &row->rootDefinition;
            }
        }
        if (canonical == nullptr) {
            result.status = PlayableExecutionResolveStatus::UnknownPlayable;
            return result;
        }
        if (!sameRef(*canonical, request.root)) {
            result.status = PlayableExecutionResolveStatus::FingerprintMismatch;
            return result;
        }
        result.root = *canonical;
        result.status = PlayableExecutionResolveStatus::Ok;
        return result;
    }

private:
    PlayableExecutionAuthority(PlayableExecutionAuthorityKind kind,
                               const PlayableWorldViewV1* world,
                               const PackPlaybackView* pack) noexcept
        : kind_(kind), world_(world), pack_(pack) {}

    PlayableExecutionAuthorityKind kind_ =
        PlayableExecutionAuthorityKind::CurrentWorld;
    const PlayableWorldViewV1* world_ = nullptr;
    const PackPlaybackView* pack_ = nullptr;
};

// Adapter-facing entry point. Keeping this symbol in the API translation unit
// makes the convergence seam explicit without exposing a public C ABI.
PlayableExecutionCanonicalResult ResolvePlayableExecutionEntry(
    const PlayableExecutionAuthority& authority,
    const PlayableExecutionRequest& request) noexcept;
} // namespace harken
