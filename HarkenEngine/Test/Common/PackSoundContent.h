#pragma once

#include "Common/PackFoundationFixture.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/media/SmfMedia.h"
#include <gtest/gtest.h>
#include <array>
#include <bit>

namespace harkentest::packsound {

struct SmfReferenceFixture {
    VnObjectId mediaId;
    bool external;
    bool streamed;
    const std::vector<std::uint8_t>& bytes;
    VnObjectId secondSound{};
    VnObjectId secondAction{};
    std::string_view language{};
    VnObjectId secondExternalMediaId{};
    bool spatialized = false;
};

// Content pack whose action plays one Sound backed by its own stereo media.
inline std::vector<std::uint8_t> BuildSoundContent(VnObjectId project, VnObjectId action, VnObjectId sound,
                                            std::uint64_t initPackId, std::uint64_t id, std::uint64_t revision,
                                            bool streamed, const std::vector<float>& samples,
                                            std::uint64_t providerId = 0, bool leadingMedia = false,
                                            std::uint64_t encodedRevision = 0,
                                            const std::vector<std::uint8_t>* encoded = nullptr,
                                            std::size_t leadingFrames = 4096, float leadingSample = 0.125f,
                                            const SmfReferenceFixture* smf = nullptr,
                                            std::uint32_t authoredStableOrder = 0) {
    using namespace harken;
    using namespace harkentest::packfoundation;
    const auto bus = DefaultRuntimeBusFixture();
    const auto frames = samples.size() / 2;
    const float* planes[] = {samples.data(), samples.data() + frames};
    std::uint64_t mediaRevision = 0;
    EXPECT_TRUE(ComputeMediaPcmContentRevisionV1(48000, 2, frames, planes, 1, &mediaRevision));
    if (encodedRevision) mediaRevision = encodedRevision;
    PlayablePropertyProgramViewV1 property{};
    property.stableId = sound;
    property.authoredStableOrder = authoredStableOrder;
    property.contentPropertyKind = playableproperties::ContentPropertyKindV1::Sound;
    property.contentRevision = mediaRevision;
    property.routeStableId = VN_BUS_MASTER;
    property.compatibilityFingerprint = 1;
    property.payload.presentMask = kResolvedSectionGroupPropertyMaskV1 | 1u;
    property.payload.values[3].bits = 1;
    property.payload.values[6].objectId = VN_BUS_MASTER;
    property.payload.values[HK_PACK_PROPERTY_SPATIAL_IS3D_ENABLED - 1].bits = smf && smf->spatialized;
    property.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
    property.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
    std::vector<std::uint8_t> streamBytes;
    SmfReferenceFixture streamRef{sound, false, true, streamBytes};
    if (streamed && !smf) {
        const SmfInfo info{48000, 2, encoded ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT : HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const auto source = encoded ? std::span<const std::uint8_t>(*encoded)
            : std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        EXPECT_EQ(VN_OK, BuildSmfMedia(info, source, streamBytes));
        smf = &streamRef;
    }
    property.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(property);
    ActionStepProgramViewV1 step{};
    step.target.kind = ActionTargetKindV1::Sound;
    step.target.stableId = sound;
    step.target.expectedProgramSemanticFingerprint = property.programSemanticFingerprint;
    SetAbsoluteTime(&step.delay);
    SetAbsoluteTime(&step.fade);
    SetAbsoluteTime(&step.cooldown);
    ActionProgramViewV1 program{};
    program.actionStableId = action;
    program.steps = &step;
    program.stepCount = 1;
    program.expandedStepOccurrenceCount = 1;
    program.expandedFiringCount = 1;
    program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
    std::array properties{property, property};
    std::array programs{program, program};
    auto secondStep = step;
    const bool twoSounds = smf && smf->secondSound != VnObjectId{};
    if (twoSounds) {
        properties[1].stableId = smf->secondSound;
        properties[1].authoredStableOrder = properties[0].authoredStableOrder + 1;
        properties[1].programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(properties[1]);
        secondStep.target.stableId = smf->secondSound;
        secondStep.target.expectedProgramSemanticFingerprint = properties[1].programSemanticFingerprint;
        programs[1].actionStableId = smf->secondAction;
        programs[1].steps = &secondStep;
        programs[1].programSemanticFingerprint = ComputeActionProgramFingerprintV1(programs[1]);
    }
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = project;
    world.identity.capabilityMask = kWorldCapabilityActionDefinitions | kWorldCapabilityPlayableProperties;
    world.actions = programs.data();
    world.actionCount = twoSounds ? 2 : 1;
    world.playableProperties = properties.data();
    world.playablePropertyCount = world.actionCount;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV4(world);
    std::vector<std::uint8_t> body;
    EXPECT_TRUE(EncodeCurrentWorldShippingBody(world, body));
    PackCanonicalPartitionHeader header{};
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = kCanonicalDefinitionPartitionBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = id;
    header.partitionRevision = revision;
    header.ownedDefinitionCount = world.actionCount + world.playablePropertyCount;
    ApplyCanonicalBusTriple(&header, bus.triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + header.headerBytes, body.data(), body.size());
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, revision, revision, header.ownedDefinitionCount, body.size(), bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(initPackId, 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    if (smf) {
        std::vector<std::uint8_t> ref(sizeof(HkPackSoundMediaReference) + smf->language.size());
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, languageBytes), static_cast<std::uint32_t>(smf->language.size()));
        std::copy(smf->language.begin(), smf->language.end(), ref.begin() + sizeof(HkPackSoundMediaReference));
        StoreObjectId(ref.data(), smf->mediaId);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, location),
                  smf->external ? HK_PACK_MEDIA_LOCATION_EXTERNAL : HK_PACK_MEDIA_LOCATION_EMBEDDED);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, loadMode),
                  smf->streamed ? HK_PACK_MEDIA_LOAD_STREAM : HK_PACK_MEDIA_LOAD_RESIDENT);
        if (twoSounds) {
            if (smf->secondExternalMediaId != VnObjectId{}) StoreObjectId(ref.data(), smf->secondExternalMediaId);
            image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, smf->secondSound, ref);
            StoreObjectId(ref.data(), smf->mediaId);
        }
        image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, sound, std::move(ref));
        if (!smf->external) {
            image.AddEmbeddedSmf(smf->mediaId, smf->bytes,
                LoadLE64(smf->bytes.data() + offsetof(HkSmfHeader, metadataHash)));
        }
        return image.Build();
    }
    // An unrelated media blob ahead of the Sound's moves its file offset.
    if (leadingMedia) image.AddMedia(harkentest::ObjectId(8399), std::vector<float>(leadingFrames, leadingSample));
    if (providerId == 0) {
        if (encoded) image.AddVorbis(sound, *encoded, frames, 2);
        else image.AddMedia(sound, samples, {}, 2);
        return image.Build();
    }
    PackDependencyEdge edge;
    edge.prerequisitePackStableId = providerId;
    edge.edgeKind = HK_PACK_DEPENDENCY_EDGE_KIND_CONTENT;
    edge.required01 = 1;
    std::vector<std::uint8_t> payload(kPackBytes<HkPackDependencyEdge>, 0);
    SerializePackRow<HkPackDependencyEdge>(edge, payload.data());
    const auto index = image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
                                      std::move(payload), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    image.SetRelationOrdinal(index, 1);
    return image.Build();
}

} // namespace harkentest::packsound
