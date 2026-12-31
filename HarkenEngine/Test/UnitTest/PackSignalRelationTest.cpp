#include "Common/ObjectIdTestSupport.h"
#include "UnitTest/CanonicalPackSetActivate.h"
#include "SignalPublication.h"
#include "harken/core/PackComposition.h"
#include "harken/core/detail/CurrentWorldValidation.h"
#include <gtest/gtest.h>
#include <array>
#include <span>

namespace {
using namespace harken;

PackComposition::CandidateOwner Candidate(std::uint64_t id,
    const ContainerWorldInstallViewV1& input, std::uint64_t dependency = 0,
    std::uint32_t vintage = kCurrentWorldBodyVintageV20) {
    auto world = input;
    world.sourceBodyVintage = vintage;
    world.identity.capabilityMask = detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
    world.identity.runtimeSemanticFingerprint = vintage == 19
        ? ComputeCurrentWorldFingerprintV6(world) : ComputeCurrentWorldFingerprintV7(world);
    EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(world), WorldInstallStatus::Ok);
    PackComposition::CandidateOwner owner;
    owner.packStableId = id;
    owner.contentHash = id;
    owner.handle = (UINT64_C(1) << 32) | id;
    owner.slotIndex = static_cast<std::uint32_t>(id);
    owner.contentRevision = owner.partitionRevision = owner.resourceRevision = 1;
    owner.hasPartition = true;
    owner.partitionBodyVintage = vintage;
    EXPECT_TRUE(vintage == 19 ? EncodeCurrentWorldBodyV19(world, owner.partitionBody)
        : EncodeCurrentWorldBodyV20(world, owner.partitionBody));
    owner.definitionBytes = owner.partitionBody.size();
    if (dependency) {
        PackDependencyEdge edge;
        edge.prerequisitePackStableId = dependency;
        edge.required01 = 1;
        edge.expectedPrerequisiteContentRevision = 1;
        owner.dependencyEdges.push_back(edge);
    }
    return owner;
}

PlayablePropertyProgramViewV1 SoundProperty() {
    PlayablePropertyProgramViewV1 p;
    p.stableId = harkentest::ObjectId(100);
    p.contentPropertyKind = playableproperties::ContentPropertyKindV1::Sound;
    p.contentRevision = 1;
    p.routeStableId = VN_BUS_MASTER;
    p.compatibilityFingerprint = 1;
    p.payload.presentMask = kResolvedSectionGroupPropertyMaskV1;
    p.payload.values[3].bits = 1;
    p.payload.values[6].objectId = VN_BUS_MASTER;
    p.payload.values[11].bits = p.payload.values[16].bits = 0x3f800000;
    p.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(p);
    return p;
}

TEST(PackSignalRelation, SourceMustBelongToDeclaredClosureAndMatchDefinition) {
    for (const auto providerVintage : {19u, 20u}) {
    SCOPED_TRACE(providerVintage);
    auto property = SoundProperty();
    ContainerWorldInstallViewV1 provider;
    provider.playableProperties = &property;
    provider.playablePropertyCount = 1;
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(200);
    relation.source = {SignalEndpointKindV1::Sound, 0, property.stableId,
                       property.programSemanticFingerprint, 0};
    relation.target = receiver.target;
    ContainerWorldInstallViewV1 consumer;
    consumer.signalRelations = &relation;
    consumer.signalRelationCount = 1;
    consumer.signalReceivers = &receiver;
    consumer.signalReceiverCount = 1;
    PackComposition composition{};
    ASSERT_EQ(composition.Commit({Candidate(1, provider, 0, providerVintage)}, nullptr, 0, 8, 0), VN_OK);
    const auto previous = composition.Published();
    const auto generation = composition.CompositeGeneration();
    PackComposition::PreparedCommit prepared;
    EXPECT_EQ(composition.PrepareCommit({Candidate(1, provider, 0, providerVintage), Candidate(2, consumer)},
        nullptr, 0, 8, 0, &prepared), VN_BAD_PACK);
    // Valid declared closure preserves the formal aggregate for publication.
    EXPECT_EQ(composition.PrepareCommit({Candidate(1, provider, 0, providerVintage), Candidate(2, consumer, 1)},
        nullptr, 0, 8, 0, &prepared), VN_OK);
    ++relation.source.expectedPropertyFingerprint;
    EXPECT_EQ(composition.PrepareCommit({Candidate(1, provider, 0, providerVintage), Candidate(2, consumer, 1)},
        nullptr, 0, 8, 0, &prepared), VN_BAD_PACK);
    EXPECT_EQ(composition.Published(), previous);
    EXPECT_EQ(composition.CompositeGeneration(), generation);
    }
}

TEST(PackSignalRelation, ReceiverConfigurationAlsoRequiresDeclaredClosure) {
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    ContainerWorldInstallViewV1 provider;
    provider.signalReceivers = &receiver;
    provider.signalReceiverCount = 1;
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(200);
    relation.source.stableId = harkentest::ObjectId(101);
    relation.target = receiver.target;
    ContainerWorldInstallViewV1 consumer;
    consumer.signalRelations = &relation;
    consumer.signalRelationCount = 1;
    PackComposition composition{};
    PackComposition::PreparedCommit prepared;
    EXPECT_EQ(composition.PrepareCommit({Candidate(1, provider), Candidate(2, consumer)},
        nullptr, 0, 8, 0, &prepared), VN_BAD_PACK);
    EXPECT_EQ(composition.PrepareCommit({Candidate(1, provider), Candidate(2, consumer, 1)},
        nullptr, 0, 8, 0, &prepared), VN_OK);
}

TEST(PackSignalRelation, PacksThatBringTheSameReceiverShareIt) {
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    std::array<SignalRelationV1, 3> relations;
    std::array<ContainerWorldInstallViewV1, 3> packs;
    for (unsigned i = 0; i < packs.size(); ++i) {
        relations[i].stableId = harkentest::ObjectId(200 + i);
        relations[i].source.stableId = harkentest::ObjectId(101);
        relations[i].target = receiver.target;
        packs[i].signalRelations = &relations[i];
        packs[i].signalRelationCount = 1;
        packs[i].signalReceivers = &receiver;
        packs[i].signalReceiverCount = 1;
    }
    PackComposition composition{};
    ASSERT_EQ(VN_OK, composition.Commit({Candidate(1, packs[0]), Candidate(2, packs[1]), Candidate(3, packs[2], 2)},
        nullptr, 0, 8, 0));
    ASSERT_EQ(1u, composition.Published()->signalReceivers.size());
    EXPECT_EQ(receiver.target, composition.Published()->signalReceivers.front().target);
    auto other = receiver;
    other.releaseMs = 50;
    packs[1].signalReceivers = &other;
    EXPECT_EQ(VN_BAD_PACK, composition.Commit({Candidate(1, packs[0]), Candidate(2, packs[1])}, nullptr, 0, 8, 0));
}

TEST(PackSignalRelation, ReplicatedSoundKeepsOneRouteAndRejectsConflictingOwners) {
    const auto sound = SoundProperty();
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    ContainerWorldInstallViewV1 init;
    init.signalReceivers = &receiver;
    init.signalReceiverCount = 1;
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(200);
    relation.source = {SignalEndpointKindV1::Sound, 0, sound.stableId, sound.programSemanticFingerprint, 0};
    relation.target = receiver.target;
    ContainerWorldInstallViewV1 copy;
    copy.playableProperties = &sound;
    copy.playablePropertyCount = 1;
    copy.signalRelations = &relation;
    copy.signalRelationCount = 1;
    const auto receiverOwner = Candidate(1, init);
    const auto first = Candidate(2, copy, 1);
    const auto second = Candidate(3, copy, 1);
    PackComposition composition{};
    ASSERT_EQ(VN_OK, composition.Commit({receiverOwner, first, second}, nullptr, 0, 8, 0));
    ASSERT_EQ(1u, composition.Published()->signalRelations.size());
    EXPECT_EQ(relation.stableId, composition.Published()->signalRelations.front().stableId);
    ASSERT_EQ(VN_OK, composition.Commit({receiverOwner, second}, nullptr, 0, 8, 0));
    ASSERT_EQ(1u, composition.Published()->signalRelations.size());
    const auto previous = composition.Published();
    ContainerWorldInstallViewV1 external;
    external.signalRelations = &relation;
    external.signalRelationCount = 1;
    EXPECT_EQ(VN_BAD_PACK, composition.Commit(
        {receiverOwner, first, second, Candidate(4, external, 2)}, nullptr, 0, 8, 0));
    relation.sendGainDb = -12;
    EXPECT_EQ(VN_BAD_PACK, composition.Commit({receiverOwner, first, Candidate(3, copy, 1)}, nullptr, 0, 8, 0));
    copy.signalRelations = nullptr;
    copy.signalRelationCount = 0;
    EXPECT_EQ(VN_BAD_PACK, composition.Commit({receiverOwner, first, Candidate(3, copy, 1)}, nullptr, 0, 8, 0));
    EXPECT_EQ(previous, composition.Published());
}
TEST(PackSignalRelation, LanguageVariantsDriveOneDuckingRouteWithExactOwnerProofs) {
    harkentest::EngineSession session(harkentest::MakeNullConfig(2, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& composition = engine.packComposition;
    SignalReceiverV1 receiver;
    receiver.target.stableId = VN_BUS_MASTER;
    ContainerWorldInstallViewV1 init;
    init.signalReceivers = &receiver;
    init.signalReceiverCount = 1;
    const auto receiverOwner = Candidate(1, init);
    auto sound = SoundProperty();
    SignalRelationV1 route;
    route.stableId = harkentest::ObjectId(200);
    route.source = {SignalEndpointKindV1::Sound, 0, sound.stableId, sound.programSemanticFingerprint, 0};
    route.target = receiver.target;
    ContainerWorldInstallViewV1 world;
    world.playableProperties = &sound; world.playablePropertyCount = 1;
    world.signalRelations = &route; world.signalRelationCount = 1;
    const auto firstFingerprint = sound.programSemanticFingerprint;
    const auto first = Candidate(2, world, 1);
    ++sound.contentRevision;
    sound.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(sound);
    ASSERT_NE(firstFingerprint, sound.programSemanticFingerprint);
    route.source.expectedPropertyFingerprint = sound.programSemanticFingerprint;
    const auto second = Candidate(3, world, 1);
    ASSERT_EQ(VN_OK, composition.Commit({receiverOwner, first, second}, nullptr, 0, 8, 0));
    const auto check = [&](const PreparedSignalPublication& plan, std::uint64_t owner, std::uint64_t fingerprint) {
        PlaybackPathRow row;
        row.rowKind = ResolvedPlayablePathRowKindV1::Definition;
        row.contentPropertyKind = playableproperties::ContentPropertyKindV1::Sound;
        row.stableId = sound.stableId;
        row.propertyFingerprint = fingerprint;
        row.source = {composition.CompositeGeneration(), owner, 1, 0, kCurrentWorldBodyVintageV20};
        std::array<std::uint32_t, 1> matched{};
        return plan.owner->MatchMember({&row, 1}, matched);
    };
    PreparedSignalPublication plan;
    ASSERT_EQ(WorldInstallStatus::Ok, PreparePackSignals(engine, composition.Published(), nullptr, plan));
    ASSERT_EQ(1u, plan.owner->RelationCount());
    EXPECT_EQ(1u, check(plan, 2, firstFingerprint));
    EXPECT_EQ(1u, check(plan, 3, sound.programSemanticFingerprint));
    EXPECT_EQ(0u, check(plan, 2, sound.programSemanticFingerprint));
    const auto live = composition.Lookup(sound.stableId);
    ASSERT_EQ(VN_OK, live.result);
    ASSERT_EQ(2u, live.lease.packStableId);
    ASSERT_EQ(VN_OK, composition.Commit({receiverOwner, second}, nullptr, 0, 8, 0));
    ASSERT_EQ(WorldInstallStatus::Ok, PreparePackSignals(engine, composition.Published(), nullptr, plan));
    EXPECT_EQ(1u, check(plan, 2, firstFingerprint));
    ASSERT_EQ(VN_OK, composition.ReleaseLease(live.lease));
    ASSERT_EQ(WorldInstallStatus::Ok, PreparePackSignals(engine, composition.Published(), nullptr, plan));
    EXPECT_EQ(0u, check(plan, 2, firstFingerprint));
    EXPECT_EQ(1u, check(plan, 3, sound.programSemanticFingerprint));
}
} // namespace

namespace {
struct SignalPackProvider {
    std::vector<std::uint8_t> bytes;
    static VnResult Read(void* context, std::uint64_t, const char*, std::uint32_t,
                         std::uint64_t, VnPackByteSpan* span) {
        auto& self = *static_cast<SignalPackProvider*>(context);
        *span = {sizeof(*span), 0, self.bytes.data(), self.bytes.size()};
        return VN_OK;
    }
    static void Release(void*, std::uint64_t, VnPackByteSpan) {}
};

std::vector<std::uint8_t> SignalContentPack(std::uint64_t revision, float sendDb, float attackMs = kDuckingDefaultAttackMs) {
    using namespace harkentest::packfoundation;
    const auto bus = Bus2RuntimeBusFixture();
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(1000);
    relation.source.stableId = VN_BUS_MASTER;
    relation.target.stableId = VN_OBJECT_ID(0, 2);
    relation.sendGainDb = sendDb;
    SignalReceiverV1 receiver;
    receiver.attackMs = attackMs;
    receiver.target = relation.target;
    ContainerWorldInstallViewV1 world;
    world.sourceBodyVintage = kCurrentWorldBodyVintageV20;
    world.capacity.maxActionDefinitions = 64;
    world.signalRelations = &relation; world.signalRelationCount = 1;
    world.signalReceivers = &receiver; world.signalReceiverCount = 1;
    world.identity.capabilityMask = kWorldCapabilitySignalRelations;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV7(world);
    std::vector<std::uint8_t> body;
    EXPECT_TRUE(EncodeCurrentWorldBodyV20(world, body));
    PackCanonicalPartitionHeader header;
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = kCurrentWorldBodyVintageV20;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = kResidentPackStableId;
    header.partitionRevision = revision;
    ApplyCanonicalBusTriple(&header, bus.triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::copy(body.begin(), body.end(), partition.begin() + header.headerBytes);
    ImageBuilder builder(HK_PACK_KIND_CANONICAL_CONTENT);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kResidentPackStableId,
        RequirementPayload(kResidentPackStableId, revision, revision, 0, body.size(), bus.triple));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, kResidentPackStableId, std::move(partition));
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(kInitPackStableId, 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    return builder.Build();
}

struct SignalPackSet {
    static constexpr std::uint32_t capacity = 7;
    std::array<SignalPackProvider, capacity> providers{};
    std::array<VnPackHandle, capacity> handles{};
    std::uint64_t revision = 0;

    SignalPackSet() {
        providers[0].bytes = harkentest::BuildMasterBus2InitBytes();
        providers[1].bytes = SignalContentPack(1, 0);
    }

    VnResult Publish(std::uint32_t count) {
        using namespace harkentest::packfoundation;
        if (count > capacity) return VN_INVALID_ARG;
        std::array<VnCanonicalPackSetMemberV2, capacity> members{};
        std::array<VnCanonicalPackSetMemberResultV1, capacity> rows{};
        for (std::uint32_t i = 0; i < count; ++i) {
            auto& member = members[i];
            member.structSize = sizeof(member);
            auto& source = member.source;
            source.structSize = sizeof(source);
            source.packKind = i == 0 ? VN_CANONICAL_PACK_SET_MEMBER_INIT : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
            source.packStableId = i == 0 ? kInitPackStableId : kResidentPackStableId + i - 1;
            source.expectedHandle = handles[i];
            rows[i].structSize = sizeof(rows[i]);
            if (i >= 2 && !handles[i]) {
                std::uint64_t bodyBytes{};
                providers[i].bytes = BuildContentWithInitDependency(source.packStableId, 1,
                    kInitPackStableId, 1, Bus2RuntimeBusFixture().triple, &bodyBytes);
            }
            member.operation = providers[i].bytes.empty() ? VN_PACK_MEMBER_KEEP : VN_PACK_MEMBER_CONTENT;
            if (member.operation == VN_PACK_MEMBER_KEEP) continue;
            source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
            source.providerUserData = &providers[i];
            source.provide = SignalPackProvider::Read;
            source.release = SignalPackProvider::Release;
        }
        VnCanonicalPackSetActivationDescV2 desc{};
        desc.structSize = sizeof(desc);
        desc.expectedCurrentInitHandle = handles[0];
        desc.baseSetRevision = revision;
        desc.setRevision = revision + 1;
        desc.memberCount = desc.outputMemberCapacity = count;
        desc.memberStructSize = sizeof(members[0]);
        desc.members = members.data();
        desc.outputMemberStructSize = sizeof(rows[0]);
        desc.outputMembers = rows.data();
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        const auto result = Vn_ActivateCanonicalPackSetV2(&desc, &report);
        if (result == VN_OK) {
            ++revision;
            for (std::uint32_t i = 0; i < capacity; ++i) {
                handles[i] = rows[i].handle;
                providers[i].bytes.clear();
            }
        }
        return result;
    }
};

TEST(PackSignalRelation, UnrelatedPackBurstDoesNotExhaustBusTopologyBeforeRender) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxPacks = 16;
    config.topologyPlanPoolCapacity = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    SignalPackSet packs;
    ASSERT_EQ(packs.Publish(2), VN_OK);
    session.Engine()->nullBackend.Pump(1);
    for (std::uint32_t count = 3; count <= SignalPackSet::capacity; ++count)
        ASSERT_EQ(packs.Publish(count), VN_OK) << count;
    for (std::uint32_t count = SignalPackSet::capacity - 1; count > 0; --count)
        ASSERT_EQ(packs.Publish(count), VN_OK) << count;
    session.Engine()->nullBackend.Pump(1);
    EXPECT_EQ(session.Engine()->buses.InstalledSignals(), nullptr);
}

TEST(PackSignalRelation, ReceiverChangesStillRequireCapacityAndRetryAfterRender) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.topologyPlanPoolCapacity = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    SignalPackSet packs;
    ASSERT_EQ(packs.Publish(2), VN_OK);
    engine.nullBackend.Pump(1);
    packs.providers[1].bytes = SignalContentPack(2, 0, 10);
    ASSERT_EQ(packs.Publish(2), VN_OK);
    ASSERT_NE(engine.acceptedSignalPlan, nullptr);
    const auto world = engine.acceptedSignalPlan->WorldIdentity();
    ASSERT_EQ(packs.Publish(3), VN_OK);
    packs.providers[1].bytes = SignalContentPack(3, 0, 20);
    EXPECT_EQ(packs.Publish(3), VN_BACKPRESSURE);
    const auto checkAttack = [&](float expected) {
        const auto& plan = engine.acceptedSignalPlan;
        ASSERT_NE(plan, nullptr);
        ASSERT_EQ(plan->RelationCount(), 1u);
        EXPECT_FLOAT_EQ(plan->NodeDefinition(plan->Relations().front().target).attackMs, expected);
    };
    checkAttack(10);
    engine.nullBackend.Pump(1);
    ASSERT_EQ(packs.Publish(3), VN_OK);
    checkAttack(20);
    EXPECT_EQ(engine.acceptedSignalPlan->WorldIdentity(), world);
}

TEST(PackSignalRelation, FullSetAndContentOnlyPublicationUseOneCommandAndClearOnUnload) {
    using namespace harkentest::packfoundation;
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxBuses = 4;
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    SignalPackProvider init{harkentest::BuildMasterBus2InitBytes()}, content{SignalContentPack(1, 0)};
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    for (auto& member : members) {
        member.structSize = sizeof(member); member.provide = SignalPackProvider::Read;
        member.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        member.release = SignalPackProvider::Release;
    }
    members[0].packStableId = kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].providerUserData = &init;
    members[1].packStableId = kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].providerUserData = &content;
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (auto& row : rows) row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    auto free = engine.commands.FreeSlots();
    ASSERT_EQ(harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(), report), VN_OK);
    ASSERT_NE(engine.acceptedSignalPlan, nullptr);
    EXPECT_EQ(engine.commands.FreeSlots(), free - 1);
    engine.nullBackend.Pump(1);
    ASSERT_NE(nullptr, engine.buses.InstalledSignals());
    EXPECT_EQ(engine.acceptedSignalPlan->ContentIdentity(), engine.buses.InstalledSignals()->ContentIdentity());
    EXPECT_EQ(0u, engine.buses.InstalledSignals()->RelationCount());
    ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_OBJECT_ID(0, 2), 0, 0));
    engine.nullBackend.Pump(1);
    EXPECT_EQ(engine.acceptedSignalPlan->RelationCount(), engine.buses.InstalledSignals()->RelationCount());
    EXPECT_TRUE(engine.buses.InstalledSignals()->SameMembership(*engine.acceptedSignalPlan));
    const auto identity = engine.acceptedSignalPlan->WorldIdentity();
    for (unsigned i = 0; i < 2; ++i) members[i].expectedHandle = rows[i].handle;
    content.bytes = SignalContentPack(2, -6);
    free = engine.commands.FreeSlots();
    ASSERT_EQ(harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(), report,
        report.initHandle, 1), VN_OK);
    EXPECT_EQ(engine.commands.FreeSlots(), free - 1);
    EXPECT_EQ(engine.acceptedSignalPlan->WorldIdentity(), identity);
    engine.nullBackend.Pump(1);
    ASSERT_NE(nullptr, engine.buses.InstalledSignals());
    EXPECT_EQ(engine.acceptedSignalPlan->ContentIdentity(), engine.buses.InstalledSignals()->ContentIdentity());
    EXPECT_EQ(engine.acceptedSignalPlan->RelationCount(), engine.buses.InstalledSignals()->RelationCount());
    EXPECT_TRUE(engine.buses.InstalledSignals()->SameMembership(*engine.acceptedSignalPlan));
    for (const auto& expected : engine.acceptedSignalPlan->Relations()) {
        const auto relations = engine.buses.InstalledSignals()->Relations();
        const auto found = std::find_if(relations.begin(), relations.end(),
            [&](const auto& relation) { return relation.stableId == expected.stableId; });
        ASSERT_NE(found, relations.end());
        EXPECT_FLOAT_EQ(found->level, expected.level);
        const auto source = engine.buses.InstalledSignals()->NodeDefinition(found->source);
        const auto target = engine.buses.InstalledSignals()->NodeDefinition(found->target);
        EXPECT_EQ(source.stableId, engine.acceptedSignalPlan->NodeDefinition(expected.source).stableId);
        EXPECT_EQ(source.kind, engine.acceptedSignalPlan->NodeDefinition(expected.source).kind);
        const auto receiver = engine.acceptedSignalPlan->NodeDefinition(expected.target);
        EXPECT_EQ(target.stableId, receiver.stableId);
        EXPECT_EQ(target.kind, receiver.kind);
        EXPECT_EQ(target.receiver, receiver.receiver);
        EXPECT_FLOAT_EQ(target.attackMs, receiver.attackMs);
        EXPECT_FLOAT_EQ(target.releaseMs, receiver.releaseMs);
    }
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = 2; unload.unloadRevision = 3;
    free = engine.commands.FreeSlots();
    ASSERT_EQ(Vn_UnloadCanonicalPackSetV1(&unload), VN_OK);
    EXPECT_EQ(engine.commands.FreeSlots(), free - 1);
    EXPECT_EQ(engine.acceptedSignalPlan, nullptr);
    engine.nullBackend.Pump(1);
    EXPECT_EQ(engine.buses.InstalledSignals(), nullptr);
}

TEST(PackSignalRelation, RetainedPreparedAndLiveLeasesKeepExactProofUntilLastRelease) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxTriggerDepth = 2;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    auto& composition = engine.packComposition;
    auto property = SoundProperty();
    SignalRelationV1 relation;
    relation.stableId = harkentest::ObjectId(200);
    relation.source = {SignalEndpointKindV1::Sound, 0, property.stableId, property.programSemanticFingerprint, 0};
    relation.target.stableId = VN_BUS_MASTER;
    SignalReceiverV1 receiver; receiver.target = relation.target;
    ContainerWorldInstallViewV1 world;
    world.playableProperties = &property; world.playablePropertyCount = 1;
    world.signalRelations = &relation; world.signalRelationCount = 1;
    world.signalReceivers = &receiver; world.signalReceiverCount = 1;
    ASSERT_EQ(composition.Commit({Candidate(1, world)}, nullptr, 0, 8, 0), VN_OK);
    PackIdentityLookup pending;
    ASSERT_EQ(composition.PrepareLookup(property.stableId, &pending), VN_OK);
    const auto live = composition.Lookup(property.stableId);
    ASSERT_EQ(live.result, VN_OK);
    auto successor = Candidate(1, world);
    successor.partitionRevision = 2;
    ASSERT_EQ(composition.Commit({successor}, nullptr, 0, 8, 0), VN_OK);
    PreparedSignalPublication signals;
    ASSERT_EQ(PreparePackSignals(engine, composition.Published(), nullptr, signals), WorldInstallStatus::Ok);
    PrivateSignalTopology topology(engine);
    ASSERT_TRUE(topology.Prepare(signals));
    CommitSignals(engine, signals); topology.Commit();
    engine.nullBackend.Pump(1);
    PlaybackPathRow row;
    row.rowKind = ResolvedPlayablePathRowKindV1::Definition;
    row.contentPropertyKind = playableproperties::ContentPropertyKindV1::Sound;
    row.stableId = property.stableId;
    row.propertyFingerprint = property.programSemanticFingerprint;
    row.source = {live.lease.compositeGeneration, live.lease.packStableId,
        live.lease.partitionRevision, live.lease.leaseToken, kCurrentWorldBodyVintageV20};
    std::array<std::uint32_t, 1> matched{};
    ASSERT_EQ(engine.acceptedSignalPlan->MatchMember({&row, 1}, matched), 1u);
    composition.AbandonPreparedLease(pending.lease);
    RefreshRetainedPackSignals(engine);
    ASSERT_EQ(engine.acceptedSignalPlan->MatchMember({&row, 1}, matched), 1u);
    ASSERT_EQ(composition.ReleaseLease(live.lease), VN_OK);
    RefreshRetainedPackSignals(engine);
    EXPECT_EQ(engine.acceptedSignalPlan->MatchMember({&row, 1}, matched), 0u);
    row.source.ownerRevision = 2;
    EXPECT_EQ(engine.acceptedSignalPlan->MatchMember({&row, 1}, matched), 1u);
    engine.nullBackend.Pump(1);
    ASSERT_NE(nullptr, engine.buses.InstalledSignals());
    EXPECT_EQ(engine.acceptedSignalPlan->ContentIdentity(), engine.buses.InstalledSignals()->ContentIdentity());
    EXPECT_EQ(0u, engine.buses.InstalledSignals()->RelationCount());
    ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, 0, 0));
    engine.nullBackend.Pump(1);
    EXPECT_EQ(engine.acceptedSignalPlan->RelationCount(), engine.buses.InstalledSignals()->RelationCount());
    EXPECT_EQ(engine.buses.InstalledSignals()->MatchMember({&row, 1}, matched), 1u);
    row.source.ownerRevision = 1;
    EXPECT_EQ(engine.buses.InstalledSignals()->MatchMember({&row, 1}, matched), 0u);
}
} // namespace
