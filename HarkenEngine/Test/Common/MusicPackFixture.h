#pragma once

#include "Common/PackFoundationFixture.h"
#include "Common/TestUtil.h"
#include "harken/core/MusicProgramCodec.h"
#include "harken/core/VariableExecutionFingerprint.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include "harken/media/RuntimeMedia.h"

#include <algorithm>
#include <bit>
#include <tuple>
#include <functional>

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
    std::function<void(packfoundation::ImageBuilder&)> configureContent;
    std::function<void(packfoundation::ImageBuilder&)> configureInit;
    VnObjectId project{0x0102030405060708, 0x090a0b0c0d0e0f10};
    VnObjectId actionId = ObjectId(packfoundation::kActionBase);
    VnObjectId variableId = ObjectId(9900), rootId = ObjectId(9901), soundId = ObjectId(9903);
    VnObjectId trackId = ObjectId(9902), clipId = ObjectId(9904);
    std::uint64_t initId = PackId("Init"), contentId = PackId("action_" + ObjectIdString(actionId));
    VnObjectId secondSoundId = ObjectId(9905);
    PcmLoopRegion soundLoop{};
    VnObjectId externalMediaId{};
    std::vector<std::uint8_t> externalBytes;
    std::uint64_t revision = 1;
    std::vector<std::uint8_t> init, content;
    std::vector<float> samples;
    bool streamed = false;
    VariableDefinitionV1 variable = MakeVariableDefinition(variableId, VariableKindV1::Smooth, 0, 1, 0);
    std::vector<PlayablePropertyProgramViewV1> properties;
    std::vector<PlayableOccurrencePropertyViewV1> occurrences;
    m::MusicProgramStorage music;
    std::vector<VariableDefinitionV1> variables; // Additional Init variables.
    std::vector<ActionStepProgramViewV1> steps;
    struct Media {
        VnObjectId id{};
        std::vector<float> planar;
        bool stream = false;
    };
    std::vector<Media> additionalMedia;
    std::vector<SignalRelationV1> relations;
    std::vector<SignalReceiverV1> receivers;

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
    static std::uint64_t MediaRevision(const std::vector<float>& planar) {
        const auto frames = planar.size() / 2;
        const float* planes[] = {planar.data(), planar.data() + frames};
        std::uint64_t hash = 0;
        EXPECT_TRUE(ComputeMediaPcmContentRevisionV1(48000, 2, frames, planes, 1, &hash));
        return hash;
    }
    PlayableRefV1 AddSound(VnObjectId id, std::vector<float> planar, bool stream = false) {
        const auto ref = AddProperty(PlayableKindV1::Sound, id, MediaRevision(planar));
        if (id == soundId) {
            samples = std::move(planar);
            streamed = stream;
        } else additionalMedia.push_back({id, std::move(planar), stream});
        return ref;
    }
    PlayableRefV1 AddSound(std::vector<float> planar, bool stream = false) {
        return AddSound(soundId, std::move(planar), stream);
    }
    static std::vector<float> Stereo(std::size_t frames, float left, float right) {
        std::vector<float> result(frames * 2, left);
        std::fill_n(result.begin() + frames, frames, right);
        return result;
    }
    static ActionStepProgramViewV1 Play(const PlayableRefV1& ref, std::uint64_t delayNs = 0) {
        ActionStepProgramViewV1 step{};
        step.target = {static_cast<ActionTargetKindV1>(ref.kind), 0, ref.stableId, ref.expectedProgramSemanticFingerprint};
        packfoundation::SetAbsoluteTime(&step.delay);
        packfoundation::SetAbsoluteTime(&step.fade);
        packfoundation::SetAbsoluteTime(&step.cooldown);
        step.delay.numerator = delayNs;
        return step;
    }
    static ActionStepProgramViewV1 Set(VnVariableId id, float value, std::uint64_t delayNs = 0) {
        auto step = Play({}, delayNs);
        step.opcode = ActionOpcodeV1::SetVariable;
        step.target = {ActionTargetKindV1::Variable, 0, id, 0};
        step.valueBits = std::bit_cast<std::uint32_t>(value);
        return step;
    }
    // Concurrent Clips double the active leaf count at every Track.
    void MakeNestedClips(m::U32 levels) {
        const auto sound = AddSound(Stereo(128, .25f, 0));
        auto& p = music;
        const m::U32 count = levels * 2 - 1;
        for (m::U32 i = 0; i < count; ++i) {
            const auto kind = i % 2 ? PlayableKindV1::Container : PlayableKindV1::Track;
            const auto self = AddProperty(kind, harkentest::ObjectId(25000 + i));
            p.nodes.push_back({self, i ? p.nodes.back().self.stableId : VnObjectId{}, 0, {i, 1}, i / 2});
        }
        for (m::U32 i = 0; i < count; ++i) {
            const auto target = i + 1 == count ? sound : p.nodes[i + 1].self;
            p.children.push_back({0, target});
            AddOccurrence(p.nodes[i].self, target, 0);
            if (i % 2) {
                p.containers.push_back({.rows = {i / 2, 1}});
                p.rows.push_back({0, 0, 0, 0});
                continue;
            }
            AddOccurrence(p.nodes[i].self, target, 1);
            p.trackBounds.push_back({0, 1000000, 1000000});
            p.tracks.push_back({i / 2, {i, 2}});
            for (m::U32 j = 0; j < 2; ++j)
                p.clips.push_back({harkentest::ObjectId(30000 + i + j), 1, i + j + 1, j, j, 0, 0, 1000000});
        }
        rootId = p.nodes.front().self.stableId;
    }
    void MakeTwoSounds(std::vector<float> a, std::vector<float> b, bool stream = false) {
        MakeMatch(std::move(a), stream);
        const auto second = AddSound(secondSoundId, std::move(b), stream);
        AddOccurrence(music.nodes.front().self, second, 1);
        music.children.push_back({1, second});
        music.nodes.front().children.count = 2;
        music.rows[1].childOrdinal = music.rows[1].occurrenceOrdinal = 1;
    }
    void MakeMatch(std::vector<float> planar, bool stream = false, m::U32 depth = 1) {
        const auto sound = AddSound(std::move(planar), stream);
        for (m::U32 i = 0; i < depth; ++i) {
            const auto self = AddProperty(PlayableKindV1::Container, i ? ObjectId(10000 + i) : rootId);
            const auto parent = i ? music.nodes.back().self.stableId : VnObjectId{};
            music.nodes.push_back({self, parent, 0, {i, 1}, i});
        }
        for (m::U32 i = 0; i < depth; ++i) {
            const auto child = i + 1 == depth ? sound : music.nodes[i + 1].self;
            AddOccurrence(music.nodes[i].self, child);
            music.children.push_back({0, child});
            auto& c = music.containers.emplace_back();
            c.mode = m::Mode::Match;
            c.response = m::Response::Live;
            c.rows = {2 * i, 2};
            c.axes = {i, 1};
            music.axes.push_back({0, 0, variableId});
            music.rows.push_back({0, 0, 0, 0});
            music.rows.push_back({1, 1});
            music.rows[2 * i].conditions = {2 * i, 1};
            music.rows[2 * i + 1].conditions = {2 * i + 1, 1};
            music.matchCells.push_back({DiscreteCellKindV1::Exact, 0});
            music.matchCells.push_back({DiscreteCellKindV1::Exact, 1});
        }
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
        auto definitions = variables;
        definitions.push_back(variable);
        std::sort(definitions.begin(), definitions.end(), [](const auto& a, const auto& b) {
            return a.variableId < b.variableId;
        });
        world.variables = definitions.data();
        world.variableCount = static_cast<m::U32>(definitions.size());
        if (!AddPartition(builder, world, initId, 1)) return false;
        std::vector<std::uint8_t> policy(kPackBytes<HkPackVariablePolicyHeader> + definitions.size() *
            (kPackBytes<HkPackVariablePolicyRow> + kPackBytes<HkPackVariableAnchorCount> +
             kPackBytes<HkPackVariableLabelHeader>), 0);
        SerializePackRow<HkPackVariablePolicyHeader>(PackVariablePolicyHeader{world.variableCount}, policy.data());
        auto* p = policy.data() + kPackBytes<HkPackVariablePolicyHeader>;
        for (const auto& def : definitions) {
            std::uint64_t execution = 0;
            if (!ComputeVariableExecutionFingerprintV1(def.variableId, static_cast<std::uint8_t>(def.kind),
                    1, 3, def.rangeMin, def.rangeMax, def.defaultValue, nullptr, 0, &execution)) return false;
            SerializePackRow<HkPackVariablePolicyRow>(PackVariablePolicyRow{def.variableId, 3, execution}, p);
            p += kPackBytes<HkPackVariablePolicyRow>;
        }
        for (std::size_t i = 0; i < definitions.size(); ++i) {
            SerializePackRow<HkPackVariableAnchorCount>(PackVariableAnchorHeader{0}, p);
            p += kPackBytes<HkPackVariableAnchorCount>;
        }
        for (const auto& def : definitions) {
            SerializePackRow<HkPackVariableLabelHeader>(PackVariableLabelHeader{
                ComputeVariableLabelMappingFingerprintV1(def.variableId, {}), 0}, p);
            p += kPackBytes<HkPackVariableLabelHeader>;
        }
        builder.AddEntry(HK_PACK_ENTRY_KIND_VARIABLE_POLICY_OVERLAY, 0, std::move(policy));
        builder.AddEntry(HK_PACK_ENTRY_KIND_BUS_DEFINITION_SNAPSHOT, 1, DefaultRuntimeBusFixture().snapshot);
        if (configureInit) configureInit(builder);
        init = builder.Build();
        return true;
    }
    bool AttachMedia(packfoundation::ImageBuilder& builder, VnObjectId id,
                     const std::vector<float>& data, bool stream, bool explicitRefs) {
        if (data.empty() || data.size() % 2) return false;
        if (!explicitRefs) {
            builder.AddMedia(id, data, {}, 2);
            return true;
        }
        std::vector<std::uint8_t> bytes;
        const auto loop = id == soundId ? soundLoop : PcmLoopRegion{};
        const RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, data.size() / 2,
                                    loop.startFrame, loop.endFrame};
        if (BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(data.data()),
                data.size() * sizeof(float)}, bytes) != VN_OK) return false;
        std::vector<std::uint8_t> ref(sizeof(HkPackSoundMediaReference));
        StoreObjectId(ref.data(), id);
        const bool external = id == externalMediaId;
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, location),
                  external ? HK_PACK_MEDIA_LOCATION_EXTERNAL : HK_PACK_MEDIA_LOCATION_EMBEDDED);
        StoreLE32(ref.data() + offsetof(HkPackSoundMediaReference, loadMode),
                  stream ? HK_PACK_MEDIA_LOAD_STREAM : HK_PACK_MEDIA_LOAD_RESIDENT);
        builder.AddEntry(HK_PACK_ENTRY_KIND_SOUND_MEDIA_REFERENCE, id, std::move(ref));
        if (external) externalBytes = std::move(bytes);
        else builder.AddEmbeddedRuntimeMedia(id, bytes,
            LoadLE64(bytes.data() + offsetof(HkRuntimeMediaHeader, metadataHash)));
        return true;
    }
    bool RefreshReferences() {
        std::sort(properties.begin(), properties.end(), [](const auto& a, const auto& b) {
            return std::pair(a.contentPropertyKind, a.stableId) < std::pair(b.contentPropertyKind, b.stableId);
        });
        std::sort(occurrences.begin(), occurrences.end(), [](const auto& a, const auto& b) {
            return std::tuple(a.parentKind, a.parentStableId, a.stableOccurrenceOrdinal) <
                   std::tuple(b.parentKind, b.parentStableId, b.stableOccurrenceOrdinal);
        });
        for (auto& p : properties) {
            if (p.contentPropertyKind == Property::Sound) {
                if (p.stableId == soundId && !samples.empty()) p.contentRevision = MediaRevision(samples);
                for (const auto& media : additionalMedia)
                    if (media.id == p.stableId) p.contentRevision = MediaRevision(media.planar);
            }
            p.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(p);
        }
        const auto refresh = [&](PlayableRefV1& ref) {
            const auto key = std::pair(static_cast<Property>(1 + static_cast<m::U32>(ref.kind)), ref.stableId);
            const auto p = std::lower_bound(properties.begin(), properties.end(), key, [](const auto& row, auto k) {
                return std::pair(row.contentPropertyKind, row.stableId) < k;
            });
            if (p != properties.end() && p->stableId == ref.stableId)
                ref = {ref.kind, 0, ref.stableId, p->programSemanticFingerprint, p->contentRevision,
                       p->routeStableId, p->compatibilityFingerprint};
        };
        for (auto& step : steps) {
            if (step.target.kind > ActionTargetKindV1::Segment) continue;
            PlayableRefV1 ref{static_cast<PlayableKindV1>(step.target.kind), 0, step.target.stableId,
                              step.target.expectedProgramSemanticFingerprint};
            refresh(ref);
            step.target.expectedProgramSemanticFingerprint = ref.expectedProgramSemanticFingerprint;
        }
        for (auto& row : occurrences) {
            PlayableRefV1 parent{static_cast<PlayableKindV1>(static_cast<m::U32>(row.parentKind) - 1),
                                 0, row.parentStableId};
            refresh(parent);
            row.parentProgramSemanticFingerprint = parent.expectedProgramSemanticFingerprint;
            refresh(row.childPlayable);
            row.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(row);
        }
        for (auto& child : music.children) refresh(child.target);
        for (auto& node : music.nodes) {
            refresh(node.self);
            node.programFingerprint = 0;
        }
        const auto view = music.View();
        std::size_t remaining = music.nodes.size();
        while (remaining) {
            const auto previous = remaining;
            for (auto it = music.nodes.rbegin(); it != music.nodes.rend(); ++it) {
                if (it->programFingerprint) continue;
                if (!it->children.Fits(music.children.size())) return false;
                bool ready = true;
                for (auto& child : std::span(music.children).subspan(it->children.first, it->children.count)) {
                    if (const auto* target = FindNode(view, child.target.stableId)) {
                        child.expectedMusicFingerprint = target->programFingerprint;
                        ready &= target->programFingerprint != 0;
                    }
                }
                if (!ready) continue;
                it->programFingerprint = ComputeMusicProgramFingerprint(view, *it);
                if (!it->programFingerprint) return false;
                --remaining;
            }
            if (previous == remaining) return false;
        }
        return true;
    }
    bool Build(bool refresh = true, const ActionProgramViewV1* extraAction = nullptr) {
        using namespace packfoundation;
        if (!BuildInit() || (refresh && !RefreshReferences())) return false;
        const auto view = music.View();
        auto events = steps;
        if (events.empty()) {
            const auto* root = FindNode(view, rootId);
            if (!root) return false;
            events.push_back(Play(root->self));
        }
        ActionProgramViewV1 program{};
        program.actionStableId = actionId;
        program.steps = events.data();
        program.stepCount = program.expandedStepOccurrenceCount = static_cast<m::U32>(events.size());
        program.expandedFiringCount = 1;
        for (m::U32 i = 0; i < events.size(); ++i) {
            auto& step = events[i];
            step.authoredEventIndex = i;
            if (step.delay.numerator) program.directFeatureMask |= 1u;
            if (step.quantizeTiming != ActionQuantizeTimingV1::Immediate ||
                step.quantizeReference.stableId != VnObjectId{}) program.directFeatureMask |= 2u;
            if (step.cooldown.numerator) program.directFeatureMask |= 4u;
            if (step.cooldownScope != ActionCooldownScopeV1::Global ||
                step.ifSilent != ActionIfSilentV1::Immediate) program.directFeatureMask |= 8u;
        }
        program.transitiveFeatureMask = program.directFeatureMask;
        program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
        ContainerWorldInstallViewV1 world{};
        world.identity.projectId = project;
        world.sourceBodyVintage = kCurrentWorldBodyVintageV22;
        world.musicProgram = &view;
        world.playableProperties = properties.data();
        world.playablePropertyCount = static_cast<m::U32>(properties.size());
        world.playableOccurrences = occurrences.empty() ? nullptr : occurrences.data();
        world.playableOccurrenceCount = static_cast<m::U32>(occurrences.size());
        world.signalRelations = relations.empty() ? nullptr : relations.data();
        world.signalRelationCount = static_cast<m::U32>(relations.size());
        world.signalReceivers = receivers.empty() ? nullptr : receivers.data();
        world.signalReceiverCount = static_cast<m::U32>(receivers.size());
        ActionProgramViewV1 actions[2]{program, {}};
        if (extraAction) actions[1] = *extraAction;
        world.actions = actions;
        world.actionCount = extraAction ? 2u : 1u;
        ImageBuilder builder(HK_PACK_KIND_CANONICAL_CONTENT);
        if (!AddPartition(builder, world, contentId, revision)) return false;
        builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
            DependencyPayload(initId, 1, DefaultRuntimeBusFixture().triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
        externalBytes.clear();
        const bool explicitRefs = streamed || soundLoop.endFrame || externalMediaId != VnObjectId{} ||
            std::any_of(additionalMedia.begin(), additionalMedia.end(),
                [](const Media& media) { return media.stream; });
        if (!samples.empty() && !AttachMedia(builder, soundId, samples, streamed, explicitRefs)) return false;
        for (const auto& media : additionalMedia)
            if (!AttachMedia(builder, media.id, media.planar, media.stream, explicitRefs)) return false;
        if (configureContent) configureContent(builder);
        content = builder.Build();
        return true;
    }
};

inline VnResult Activate(Fixture& f, VnCanonicalPackSetActivationReportV1& report,
                         const char* contentPath = nullptr, VnPackHandle* contentHandle = nullptr,
                         Fixture* additional = nullptr) {
    // Keep Init when swapping the entire content set as well as for an in-place revision.
    const bool replace = contentHandle && report.initHandle;
    VnCanonicalPackSetMemberV2 members[3]{};
    VnCanonicalPackSetMemberResultV1 results[3]{};
    const unsigned count = additional ? 3 : 2;
    const unsigned primary = additional && additional->contentId < f.contentId ? 2 : 1;
    for (unsigned i = 0; i < count; ++i) {
        auto& owner = i && i != primary ? *additional : f;
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = VN_PACK_MEMBER_CONTENT;
        auto& source = member.source;
        results[i].structSize = sizeof(results[i]);
        source.structSize = sizeof(source);
        source.packStableId = i ? owner.contentId : f.initId;
        source.packKind = i ? VN_CANONICAL_PACK_SET_MEMBER_CONTENT : VN_CANONICAL_PACK_SET_MEMBER_INIT;
        if (replace && (!i || i == primary)) {
            source.expectedHandle = i ? *contentHandle : report.initHandle;
            if (!i) {
                member.operation = VN_PACK_MEMBER_KEEP;
                continue;
            }
        }
        if (i == primary && contentPath) {
            source.utf8Path = contentPath;
            continue;
        }
        source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        source.providerUserData = i ? &owner.content : &f.init;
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
    desc.baseSetRevision = replace ? report.resultSetRevision : 0;
    desc.setRevision = desc.baseSetRevision + 1;
    desc.expectedCurrentInitHandle = replace ? report.initHandle : 0;
    desc.memberCount = desc.outputMemberCapacity = count;
    desc.memberStructSize = sizeof(members[0]);
    desc.members = members;
    desc.outputMemberStructSize = sizeof(results[0]);
    desc.outputMembers = results;
    VnCanonicalPackSetActivationReportV1 next{};
    next.structSize = sizeof(next);
    const auto status = Vn_ActivateCanonicalPackSetV2(&desc, &next);
    if (status == VN_OK) {
        report = next;
        if (contentHandle) *contentHandle = results[primary].handle;
    }
    return status;
}
} // namespace harkentest::musicpack
