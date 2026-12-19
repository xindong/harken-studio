#pragma once

#include "Common/PackFoundationFixture.h"
#include "Common/TestUtil.h"
#include "harken/core/MusicProgramCodec.h"
#include "harken/core/VariableExecutionFingerprint.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/media/RuntimeMedia.h"

#include <bit>

namespace harkentest::musicpack {
using namespace harken;
namespace m = harken::music;
using Property = playableproperties::ContentPropertyKindV1;

inline std::uint64_t PackId(const std::string& suffix) {
    const auto path = "01234567-89ab-cdef-0123-456789abcdef/" + suffix;
    return Fnv1a64(path.data(), path.size());
}

inline bool AddPartition(packfoundation::ImageBuilder& image, ContainerWorldInstallViewV1 world,
                         std::uint64_t id, std::uint64_t revision) {
    using namespace packfoundation;
    const auto bus = DefaultRuntimeBusFixture();
    world.capacity.maxVariableDefinitions = kHardVariableDefinitionCapacity;
    world.identity.capabilityMask = detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
    const bool musicBody = world.sourceBodyVintage == kCurrentWorldBodyVintageV22;
    world.identity.runtimeSemanticFingerprint = musicBody ? ComputeCurrentWorldFingerprintV8(world)
                                                          : ComputeCurrentWorldFingerprintV7(world);
    std::vector<std::uint8_t> body;
    if (!(musicBody ? EncodeCurrentWorldBodyV22(world, body) : EncodeCurrentWorldBodyV21(world, body)))
        return false;
    PackCanonicalPartitionHeader header{};
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = world.sourceBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = id;
    header.partitionRevision = revision;
    header.ownedDefinitionCount = world.variableCount + world.playablePropertyCount + world.actionCount;
    ApplyCanonicalBusTriple(&header, bus.triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + header.headerBytes, body.data(), body.size());
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, revision, revision, header.ownedDefinitionCount, body.size(), bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    return true;
}

struct Fixture {
    VnObjectId project{0x0102030405060708, 0x090a0b0c0d0e0f10};
    VnObjectId actionId = ObjectId(packfoundation::kActionBase);
    VnObjectId variableId = ObjectId(9900), rootId = ObjectId(9901), soundId = ObjectId(9903);
    VnObjectId trackId = ObjectId(9902), clipId = ObjectId(9904);
    std::uint64_t initId = PackId("Init"), contentId = PackId("action_" + ObjectIdString(actionId));
    std::uint64_t revision = 1;
    std::vector<std::uint8_t> init, content;
    std::vector<float> samples;
    bool streamed = false;
    VariableDefinitionV1 variable = MakeVariableDefinition(variableId, VariableKindV1::Smooth, 0, 1, 0);
    std::vector<PlayablePropertyProgramViewV1> properties;
    std::vector<PlayableOccurrencePropertyViewV1> occurrences;
    m::MusicProgramStorage music;

    PlayableRefV1 AddProperty(PlayableKindV1 kind, VnObjectId id, std::uint64_t contentRevision = 1) {
        auto& p = properties.emplace_back();
        p.contentPropertyKind = static_cast<Property>(1 + static_cast<m::U32>(kind));
        p.authoredStableOrder = static_cast<m::U32>(properties.size());
        p.stableId = id;
        p.contentRevision = contentRevision;
        p.routeStableId = VN_BUS_MASTER;
        p.compatibilityFingerprint = 1;
        p.payload.presentMask = kResolvedSectionGroupPropertyMaskV1 | 1u;
        p.payload.values[3].bits = 1;
        p.payload.values[6].objectId = VN_BUS_MASTER;
        p.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
        p.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
        p.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(p);
        return {kind, 0, id, p.programSemanticFingerprint, contentRevision, p.routeStableId, 1};
    }
    void AddOccurrence(const PlayableRefV1& parent, const PlayableRefV1& child, m::U32 ordinal = 0) {
        auto& o = occurrences.emplace_back();
        o.parentKind = static_cast<Property>(1 + static_cast<m::U32>(parent.kind));
        o.parentStableId = parent.stableId;
        o.stableOccurrenceOrdinal = ordinal;
        o.parentProgramSemanticFingerprint = parent.expectedProgramSemanticFingerprint;
        o.childPlayable = child;
        o.payload.values[3].bits = 1;
        o.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
        o.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
        o.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(o);
    }
    PlayableRefV1 AddSound(std::vector<float> planar, bool stream) {
        samples = std::move(planar);
        streamed = stream;
        const auto frames = samples.size() / 2;
        const float* planes[] = {samples.data(), samples.data() + frames};
        std::uint64_t mediaRevision = 0;
        EXPECT_TRUE(ComputeMediaPcmContentRevisionV1(48000, 2, frames, planes, 1, &mediaRevision));
        return AddProperty(PlayableKindV1::Sound, soundId, mediaRevision);
    }
    void MakeMatch(std::vector<float> planar, bool stream = false) {
        const auto sound = AddSound(std::move(planar), stream);
        const auto root = AddProperty(PlayableKindV1::Container, rootId);
        AddOccurrence(root, sound);
        music.nodes.push_back({root, {}, 0, {0, 1}, 0});
        music.children.push_back({0, sound});
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Match;
        c.response = m::Response::Live;
        c.rows = {0, 2};
        c.axes = {0, 1};
        music.axes.push_back({0, 0, variableId});
        music.rows.push_back({0, 0, 0, 0});
        music.rows.push_back({1, 1});
        music.rows[0].conditions = {0, 1};
        music.rows[1].conditions = {1, 1};
        music.matchCells = {{DiscreteCellKindV1::Exact, 0}, {DiscreteCellKindV1::Exact, 1}};
    }
    void MakeSegment(std::vector<float> planar, bool stream = false) {
        const auto sound = AddSound(std::move(planar), stream);
        const auto track = AddProperty(PlayableKindV1::Track, trackId);
        const auto root = AddProperty(PlayableKindV1::Segment, rootId);
        AddOccurrence(track, sound);
        music.nodes = {{root, {}, 0, {0, 1}, 0}, {track, rootId, 0, {1, 1}, 0}};
        music.children = {{0, track}, {0, sound}};
        music.segments.push_back({{0, 960, 960}, {}});
        music.tracks.push_back({m::absent, {0, 1}});
        music.clips.push_back({clipId, 1, 2, 0, 0, 0, 0, 960});
    }

    bool BuildInit() {
        using namespace packfoundation;
        ImageBuilder builder(HK_PACK_KIND_INIT);
        ContainerWorldInstallViewV1 world{};
        world.identity.projectId = project;
        world.sourceBodyVintage = kCurrentWorldBodyVintageV21;
        world.variables = &variable;
        world.variableCount = 1;
        if (!AddPartition(builder, world, initId, 1)) return false;
        std::uint64_t execution = 0;
        if (!ComputeVariableExecutionFingerprintV1(variable.variableId, static_cast<std::uint8_t>(variable.kind),
                1, 3, variable.rangeMin, variable.rangeMax, variable.defaultValue, nullptr, 0, &execution)) return false;
        std::vector<std::uint8_t> policy(kPackBytes<HkPackVariablePolicyHeader> +
            kPackBytes<HkPackVariablePolicyRow> + kPackBytes<HkPackVariableAnchorCount> +
            kPackBytes<HkPackVariableLabelHeader>, 0);
        SerializePackRow<HkPackVariablePolicyHeader>(PackVariablePolicyHeader{1}, policy.data());
        auto* p = policy.data() + kPackBytes<HkPackVariablePolicyHeader>;
        SerializePackRow<HkPackVariablePolicyRow>(PackVariablePolicyRow{variable.variableId, 3, execution}, p);
        p += kPackBytes<HkPackVariablePolicyRow>;
        SerializePackRow<HkPackVariableAnchorCount>(PackVariableAnchorHeader{0}, p);
        p += kPackBytes<HkPackVariableAnchorCount>;
        SerializePackRow<HkPackVariableLabelHeader>(PackVariableLabelHeader{
            ComputeVariableLabelMappingFingerprintV1(variable.variableId, {}), 0}, p);
        builder.AddEntry(HK_PACK_ENTRY_KIND_VARIABLE_POLICY_OVERLAY, 0, std::move(policy));
        builder.AddEntry(HK_PACK_ENTRY_KIND_BUS_DEFINITION_SNAPSHOT, 1, DefaultRuntimeBusFixture().snapshot);
        init = builder.Build();
        return true;
    }
    bool Build() {
        using namespace packfoundation;
        if (!BuildInit() || music.nodes.empty()) return false;
        auto view = music.View();
        // Fixture nodes are in parent-before-child order.
        for (auto it = music.nodes.rbegin(); it != music.nodes.rend(); ++it) {
            for (auto& child : std::span(music.children).subspan(it->children.first, it->children.count)) {
                if (const auto* target = FindNode(view, child.target.stableId))
                    child.expectedMusicFingerprint = target->programFingerprint;
            }
            it->programFingerprint = ComputeMusicProgramFingerprint(view, *it);
        }
        const auto& root = music.nodes.front().self;
        ActionStepProgramViewV1 step{};
        step.target.kind = static_cast<ActionTargetKindV1>(root.kind);
        step.target.stableId = root.stableId;
        step.target.expectedProgramSemanticFingerprint = root.expectedProgramSemanticFingerprint;
        SetAbsoluteTime(&step.delay);
        SetAbsoluteTime(&step.fade);
        SetAbsoluteTime(&step.cooldown);
        ActionProgramViewV1 program{};
        program.actionStableId = actionId;
        program.steps = &step;
        program.stepCount = program.expandedStepOccurrenceCount = program.expandedFiringCount = 1;
        program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
        ContainerWorldInstallViewV1 world{};
        world.identity.projectId = project;
        world.sourceBodyVintage = kCurrentWorldBodyVintageV22;
        world.musicProgram = &view;
        world.playableProperties = properties.data();
        world.playablePropertyCount = static_cast<m::U32>(properties.size());
        world.playableOccurrences = occurrences.empty() ? nullptr : occurrences.data();
        world.playableOccurrenceCount = static_cast<m::U32>(occurrences.size());
        world.actions = &program;
        world.actionCount = 1;
        ImageBuilder builder(HK_PACK_KIND_CANONICAL_CONTENT);
        if (!AddPartition(builder, world, contentId, revision)) return false;
        builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
            DependencyPayload(initId, 1, DefaultRuntimeBusFixture().triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
        if (!streamed) {
            builder.AddMedia(soundId, samples, {}, 2);
        } else {
            std::vector<std::uint8_t> bytes;
            const RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, samples.size() / 2};
            if (BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
                    samples.size() * sizeof(float)}, bytes) != VN_OK) return false;
            std::vector<std::uint8_t> ref(sizeof(HkPackSoundMediaReference));
            StoreObjectId(ref.data(), soundId);
            StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, location), HK_PACK_MEDIA_LOCATION_EMBEDDED);
            StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, loadMode), HK_PACK_MEDIA_LOAD_STREAM);
            builder.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, soundId, std::move(ref));
            builder.AddEmbeddedRuntimeMedia(soundId, bytes,
                LoadLE64(bytes.data() + offsetof(HkRuntimeMediaHeader, metadataHash)));
        }
        content = builder.Build();
        return true;
    }
};

inline VnResult Activate(Fixture& f, VnCanonicalPackSetActivationReportV1& report,
                         const char* contentPath = nullptr) {
    VnCanonicalPackSetMemberV2 members[2]{};
    VnCanonicalPackSetMemberResultV1 results[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        auto& source = member.source;
        results[i].structSize = sizeof(results[i]);
        source.structSize = sizeof(source);
        source.packStableId = i ? f.contentId : f.initId;
        source.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
        if (i && contentPath) {
            source.utf8Path = contentPath;
            continue;
        }
        source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        source.providerUserData = i ? &f.content : &f.init;
        source.provide = [](void* context, std::uint64_t, const char*, std::uint32_t, std::uint64_t,
                            VnPackByteSpan* span) -> VnResult {
            auto& bytes = *static_cast<std::vector<std::uint8_t>*>(context);
            *span = {sizeof(*span), 0, bytes.data(), bytes.size()};
            return VN_OK;
        };
        source.release = [](void*, std::uint64_t, VnPackByteSpan) {};
    }
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.setRevision = 1;
    desc.memberCount = desc.outputMemberCapacity = 2;
    desc.memberStructSize = sizeof(members[0]);
    desc.members = members;
    desc.outputMemberStructSize = sizeof(results[0]);
    desc.outputMembers = results;
    report.structSize = sizeof(report);
    return Vn_ActivateCanonicalPackSetV2(&desc, &report);
}
} // namespace harkentest::musicpack
