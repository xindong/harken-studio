#ifndef HARKEN_STUDIO_BUILD_MUSIC_PROGRAM_H
#define HARKEN_STUDIO_BUILD_MUSIC_PROGRAM_H

#include "harken_studio_build/World.h"

#include <harken_pack/PackMusicBody.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

namespace harken::studio::build {

// The tables of a V22 partition, in the published row layout.
struct MusicProgram {
    std::vector<HkPackBodyMusicNode> nodes;
    std::vector<HkPackBodyMusicChild> children;
    std::vector<HkPackBodyMusicSegment> segments;
    std::vector<HkPackBodyMusicTrack> tracks;
    std::vector<HkPackBodyMusicBounds> trackBounds;
    std::vector<HkPackBodyMusicClip> clips;
    std::vector<HkPackBodyMusicContainer> containers;
    std::vector<HkPackBodyMusicSelectionRow> rows;
    std::vector<HkPackBodyMusicAxis> axes;
    std::vector<HkPackBodyMusicMatchCell> matchCells;
    std::vector<HkPackBodyMusicBlendCell> blendCells;
    std::vector<HkPackBodyMusicRule> rules;
    std::vector<HkPackBodyMusicGainCurve> curves;
    std::vector<HkPackBodyMusicCurvePoint> points;
    std::vector<HkPackBodyMusicCurveHandlePair> handles;
    std::vector<HkPackBodyMusicSegmentContext> isolatedContexts;
    std::vector<HkPackBodyMusicIsolatedStemBinding> isolatedStems;
    std::vector<HkPackObjectId> ancestors;
};

// One authored definition is a program with a single node. Its references name only the kind and
// the identity of their targets, because fingerprints depend on what is published with them.
using MusicDefinitions = std::map<harken::studio::types::ObjectId, MusicProgram>;

struct MusicDefinitionIdentity {
    harken::studio::types::ObjectId id{};
    std::uint64_t fingerprint = 0;
    std::uint64_t stemFingerprint = 0;
};

// Builds the program of every Container, Track and Segment among the properties, which are sorted
// as in a partition. On failure relatedId is the definition that is missing or cannot be resolved.
bool BuildMusicProgram(const MusicDefinitions& definitions,
                       std::span<const PlayablePropertyProgramViewV1> properties,
                       MusicProgram* out, harken::studio::types::ObjectId* relatedId);

const HkPackBodyMusicNode* FindMusicNode(const MusicProgram& program,
                                         harken::studio::types::ObjectId id) noexcept;
MusicDefinitionIdentity MusicDefinitionAt(const MusicProgram& program, std::size_t index) noexcept;
std::uint64_t ComputeMusicProgramFingerprint(const MusicProgram& program,
                                             const HkPackBodyMusicNode& node) noexcept;
std::uint64_t ComputeMusicTimingFingerprint(const HkPackBodyMusicSegmentContext& context) noexcept;

// Checks what a reader relies on: table ranges, identities and fingerprints.
bool ValidateMusicPartition(const ContainerWorldInstallViewV1& world) noexcept;

bool AppendMusicBody(const MusicProgram& program, std::vector<std::uint8_t>& out);
bool ReadMusicBody(std::span<const std::uint8_t> bytes, MusicProgram* out, std::size_t* consumed);

} // namespace harken::studio::build

#endif // HARKEN_STUDIO_BUILD_MUSIC_PROGRAM_H
