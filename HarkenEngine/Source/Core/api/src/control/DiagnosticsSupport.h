#pragma once

#include "../Engine.h"
#include "../HarkenApiInternal.h"
#include "../PlayableRuntime.h"
#include "../playback/ChildHandoff.h"

namespace harken_api {

void FormatLogRecord(const harken::LogRecord& record, char* out,
                     std::size_t capacity);

void CancelPendingEffectSeeds(harken::Engine& engine,
                              harken::PendingStartRecord& rec);

bool PreparePendingEffectSeeds(harken::Engine& engine,
                               harken::PendingStartRecord& rec,
                               VnVoiceHandle renderHandle);

harken::TraceCallScribe TraceStateful(harken::Engine* engine,
                                     std::uint16_t callId) noexcept;

void JournalCanonicalPackVintage2(
    harken::TraceCallScribe& trace, const harken::Engine& engine,
    std::uint64_t packStableId, std::uint64_t contentRevision,
    std::uint64_t expectedContentHash, std::uint32_t providerTag,
    const std::vector<harken::PackDependencyEdge>* incomingEdges,
    VnPackHandle returnedHandle, bool recordReturnedHandle) noexcept;

void RecordCurrentWorldLoadTrace(
    harken::Engine* engine, const char* utf8Path, VnResult result,
    const VnCurrentWorldLoadReport& report,
    harken::TraceCurrentWorldImageTagV1 imageTag,
    harken::TraceCurrentWorldCaptureDispositionV1 disposition,
    bool observedLengthKnown, bool wholeArtifactHashKnown,
    std::uint64_t observedFileBytes, std::uint64_t wholeArtifactHash,
    const std::uint8_t* capturedPrefix, std::size_t capturedPrefixBytes,
    const std::uint8_t* capturedSuffix = nullptr,
    std::size_t capturedSuffixBytes = 0) noexcept;

} // namespace harken_api
