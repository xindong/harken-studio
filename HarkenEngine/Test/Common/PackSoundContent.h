#pragma once

#include "Common/PackFoundationFixture.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/media/RuntimeMedia.h"
#include <gtest/gtest.h>
#include <array>
#include <bit>

namespace harkentest::packsound {

struct RuntimeMediaReferenceFixture {
    VnObjectId mediaId;
    bool external;
    bool streamed;
    const std::vector<std::uint8_t>& bytes;
    VnObjectId secondSound{};
    VnObjectId secondAction{};
    std::string_view language{};
    VnObjectId secondExternalMediaId{};
    bool spatialized = false;
    std::uint64_t delayNs = 0;
    enum class Pair { None, ResidentFirst, ResidentLast, Streams };
    Pair pair = Pair::None;
    std::uint64_t nextPairDelayNs = 0;
    std::uint64_t stopDelayNs = 0;
    std::uint64_t secondStopDelayNs = 0;
    bool separateStop = false;
    VnObjectId stopParent{};
    std::uint64_t postDelayNs = 0;
    float volumeDb = 0.f;
    std::uint32_t loopCount = 1;
    std::uint32_t firstPairSkipBasisPoints = 0;
};

// Content pack whose action plays one Sound backed by its own stereo media.
inline std::vector<std::uint8_t> BuildSoundContent(VnObjectId project, VnObjectId action, VnObjectId sound,
                                            std::uint64_t initPackId, std::uint64_t id, std::uint64_t revision,
                                            bool streamed, const std::vector<float>& samples,
                                            std::uint64_t providerId = 0, bool leadingMedia = false,
                                            std::uint64_t encodedRevision = 0,
                                            const std::vector<std::uint8_t>* encoded = nullptr,
                                            std::size_t leadingFrames = 4096, float leadingSample = 0.125f,
                                            const RuntimeMediaReferenceFixture* runtimeMedia = nullptr,
                                            std::uint32_t authoredStableOrder = 0,
                                            std::span<const std::uint8_t> limits = {}) {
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
    property.payload.values[0].bits = std::bit_cast<std::uint32_t>(runtimeMedia ? runtimeMedia->volumeDb : 0.f);
    if (runtimeMedia && runtimeMedia->loopCount != 1)
        property.payload.presentMask |= HK_PACK_PROPERTY_BIT(HK_PACK_PROPERTY_LOOP_COUNT);
    property.payload.values[3].bits = runtimeMedia ? runtimeMedia->loopCount : 1;
    property.payload.values[6].objectId = VN_BUS_MASTER;
    property.payload.values[HK_PACK_PROPERTY_SPATIAL_IS3D_ENABLED - 1].bits = runtimeMedia && runtimeMedia->spatialized;
    property.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
    property.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
    std::vector<std::uint8_t> streamBytes;
    RuntimeMediaReferenceFixture streamRef{sound, false, true, streamBytes};
    if (streamed && !runtimeMedia) {
        const RuntimeMediaInfo info{48000, 2, encoded ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT : HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const auto source = encoded ? std::span<const std::uint8_t>(*encoded)
            : std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        EXPECT_EQ(VN_OK, BuildRuntimeMedia(info, source, streamBytes));
        runtimeMedia = &streamRef;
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
    if (runtimeMedia && runtimeMedia->delayNs) {
        step.delay.numerator = runtimeMedia->delayNs;
        program.directFeatureMask = program.transitiveFeatureMask = 1u;
    }
    program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
    std::array properties{property, property};
    std::array programs{program, program, program};
    auto secondStep = step;
    const bool twoSounds = runtimeMedia && runtimeMedia->secondSound != VnObjectId{};
    if (twoSounds) {
        properties[1].stableId = runtimeMedia->secondSound;
        properties[1].authoredStableOrder = properties[0].authoredStableOrder + 1;
        properties[1].programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(properties[1]);
        secondStep.target.stableId = runtimeMedia->secondSound;
        secondStep.target.expectedProgramSemanticFingerprint = properties[1].programSemanticFingerprint;
        programs[1].actionStableId = runtimeMedia->secondAction;
        programs[1].steps = &secondStep;
        programs[1].programSemanticFingerprint = ComputeActionProgramFingerprintV1(programs[1]);
    }
    using Pair = RuntimeMediaReferenceFixture::Pair;
    const auto pair = runtimeMedia ? runtimeMedia->pair : Pair::None;
    std::array pairedSteps{step, secondStep, secondStep, secondStep};
    if (pair != Pair::None) {
        EXPECT_TRUE(twoSounds);
        if (pair == Pair::ResidentFirst) std::swap(pairedSteps[0], pairedSteps[1]);
        pairedSteps[0].playSkipBasisPoints = runtimeMedia->firstPairSkipBasisPoints;
        pairedSteps[1].authoredEventIndex = 1;
        programs[0].steps = pairedSteps.data();
        programs[0].expandedStepOccurrenceCount = programs[0].stepCount = 2;
        if (runtimeMedia->nextPairDelayNs) {
            pairedSteps[1] = pairedSteps[0];
            for (unsigned i = 0; i < pairedSteps.size(); ++i) {
                pairedSteps[i].authoredEventIndex = i;
                if (i > 1) pairedSteps[i].delay.numerator = runtimeMedia->nextPairDelayNs;
            }
            programs[0].directFeatureMask = programs[0].transitiveFeatureMask = 1u;
            programs[0].expandedStepOccurrenceCount = programs[0].stepCount = 4;
        }
        programs[0].programSemanticFingerprint = ComputeActionProgramFingerprintV1(programs[0]);
    }
    const bool timedStop = runtimeMedia && (runtimeMedia->stopDelayNs || runtimeMedia->separateStop);
    if (timedStop) {
        EXPECT_EQ(0u, runtimeMedia->nextPairDelayNs);
        const auto index = runtimeMedia->separateStop ? 0u : pair == Pair::None ? 1u : 2u;
        pairedSteps[index] = step;
        pairedSteps[index].opcode = ActionOpcodeV1::Stop;
        pairedSteps[index].authoredEventIndex = index;
        pairedSteps[index].delay.numerator = runtimeMedia->stopDelayNs;
        programs[0].steps = pairedSteps.data();
        programs[0].expandedStepOccurrenceCount = programs[0].stepCount = index + 1;
        if (runtimeMedia->secondStopDelayNs) {
            pairedSteps[index + 1] = pairedSteps[index];
            pairedSteps[index + 1].authoredEventIndex = index + 1;
            pairedSteps[index + 1].delay.numerator = runtimeMedia->secondStopDelayNs;
            programs[0].expandedStepOccurrenceCount = programs[0].stepCount = index + 2;
        }
        programs[0].directFeatureMask = programs[0].transitiveFeatureMask =
            runtimeMedia->stopDelayNs || runtimeMedia->secondStopDelayNs ? 1u : 0u;
        programs[0].programSemanticFingerprint = ComputeActionProgramFingerprintV1(programs[0]);
        programs[1].actionStableId = runtimeMedia->secondAction;
        programs[1].programSemanticFingerprint = ComputeActionProgramFingerprintV1(programs[1]);
    }
    const bool nestedStop = timedStop && runtimeMedia->stopParent != VnObjectId{};
    auto post = step;
    if (nestedStop) {
        post.opcode = ActionOpcodeV1::PostAction;
        post.target.kind = ActionTargetKindV1::Action;
        post.target.stableId = programs[0].actionStableId;
        post.target.expectedProgramSemanticFingerprint = programs[0].programSemanticFingerprint;
        post.delay.numerator = runtimeMedia->postDelayNs;
        auto& parent = programs[2];
        parent.actionStableId = runtimeMedia->stopParent;
        parent.steps = &post;
        parent.directFeatureMask = runtimeMedia->postDelayNs ? 1u : 0u;
        parent.transitiveFeatureMask = parent.directFeatureMask | programs[0].transitiveFeatureMask;
        parent.expandedStepOccurrenceCount = 1 + programs[0].expandedStepOccurrenceCount;
        parent.expandedFiringCount = 2;
        parent.programSemanticFingerprint = ComputeActionProgramFingerprintV1(parent);
    }
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = project;
    world.identity.capabilityMask = kWorldCapabilityActionDefinitions | kWorldCapabilityPlayableProperties;
    world.actions = programs.data();
    world.actionCount = nestedStop ? 3 : twoSounds || timedStop ? 2 : 1;
    world.playableProperties = properties.data();
    world.playablePropertyCount = twoSounds ? 2 : 1;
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
    if (!limits.empty()) image.AddEntry(HK_PACK_ENTRY_KIND_VOICE_LIMITS, VnObjectId{},
        {limits.begin(), limits.end()}, HK_PACK_VOICE_LIMITS_VINTAGE);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, revision, revision, header.ownedDefinitionCount, body.size(), bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(initPackId, 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    if (runtimeMedia) {
        std::vector<std::uint8_t> ref(sizeof(HkPackSoundMediaReference) + runtimeMedia->language.size());
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, languageBytes), static_cast<std::uint32_t>(runtimeMedia->language.size()));
        std::copy(runtimeMedia->language.begin(), runtimeMedia->language.end(), ref.begin() + sizeof(HkPackSoundMediaReference));
        StoreObjectId(ref.data(), runtimeMedia->mediaId);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, location),
                  runtimeMedia->external ? HK_PACK_MEDIA_LOCATION_EXTERNAL : HK_PACK_MEDIA_LOCATION_EMBEDDED);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, loadMode),
                  runtimeMedia->streamed ? HK_PACK_MEDIA_LOAD_STREAM : HK_PACK_MEDIA_LOAD_RESIDENT);
        if (pair == Pair::ResidentFirst || pair == Pair::ResidentLast) {
            auto embedded = ref;
            StoreObjectId(embedded.data(), runtimeMedia->secondSound);
            StoreLE32(embedded.data() + offsetof(HkPackSoundMediaReference, location), HK_PACK_MEDIA_LOCATION_EMBEDDED);
            StoreLE32(embedded.data() + offsetof(HkPackSoundMediaReference, loadMode), HK_PACK_MEDIA_LOAD_RESIDENT);
            image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, runtimeMedia->secondSound, std::move(embedded));
            image.AddEmbeddedRuntimeMedia(runtimeMedia->secondSound, runtimeMedia->bytes,
                LoadLE64(runtimeMedia->bytes.data() + offsetof(HkRuntimeMediaHeader, metadataHash)));
        } else if (twoSounds) {
            if (runtimeMedia->secondExternalMediaId != VnObjectId{}) StoreObjectId(ref.data(), runtimeMedia->secondExternalMediaId);
            image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, runtimeMedia->secondSound, ref);
            StoreObjectId(ref.data(), runtimeMedia->mediaId);
        }
        image.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, sound, std::move(ref));
        if (!runtimeMedia->external) {
            image.AddEmbeddedRuntimeMedia(runtimeMedia->mediaId, runtimeMedia->bytes,
                LoadLE64(runtimeMedia->bytes.data() + offsetof(HkRuntimeMediaHeader, metadataHash)));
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
