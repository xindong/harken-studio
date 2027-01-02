#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "Engine.h"
#include "ProjectGenerationTransaction.h"
#include "harken/core/CurrentWorldCodec.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/detail/CurrentWorldValidation.h"

#include <gtest/gtest.h>
#include <array>
#include <limits>

namespace {
using namespace harken;

struct SignalWorld {
    std::array<SignalRelationV1, 2> relations{};
    std::array<SignalReceiverV1, 2> receivers{};
    ContainerWorldInstallViewV1 world{};
    SignalWorld() {
        world.sourceBodyVintage = kCurrentWorldBodyVintageV20;
        for (std::uint32_t i = 0; i < 2; ++i) {
            receivers[i].target.stableId = harkentest::ObjectId(i + 1);
            relations[i].stableId = harkentest::ObjectId(i + 10);
            relations[i].source.stableId = harkentest::ObjectId(2 - i);
            relations[i].target = receivers[i].target;
        }
        world.signalRelations = relations.data();
        world.signalRelationCount = 2;
        world.signalReceivers = receivers.data();
        world.signalReceiverCount = 2;
        Refresh();
    }
    void Refresh() {
        world.identity.capabilityMask = detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
        world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV7(world);
    }
};

TEST(CurrentWorldSignal, V20OwnsRoundtripTablesAndFingerprintIncludesEveryConfiguration) {
    SignalWorld f;
    EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(f.world), WorldInstallStatus::Ok);
    std::vector<std::uint8_t> bytes, again;
    ASSERT_TRUE(EncodeCurrentWorldBodyV20(f.world, bytes));
    CurrentWorldBodyImage image;
    ASSERT_TRUE(image.Decode(bytes.data(), bytes.size(), 20, CurrentWorldDecodeMode::StrictArtifact));
    const auto* view = image.ProductionView();
    ASSERT_NE(view, nullptr);
    ASSERT_EQ(view->signalRelationCount, 2u);
    ASSERT_EQ(view->signalReceiverCount, 2u);
    ASSERT_TRUE(EncodeCurrentWorldBodyV20(*view, again));
    EXPECT_EQ(again, bytes);
    EXPECT_NE(view->signalRelations, f.relations.data());
    EXPECT_NE(view->signalReceivers, f.receivers.data());
    const auto original = ComputeCurrentWorldFingerprintV7(*view);
    f.relations[0].sendGainDb = -6;
    EXPECT_NE(original, ComputeCurrentWorldFingerprintV7(f.world));
    f.relations[0].sendGainDb = 0;
    f.receivers[0].attackMs = 10;
    EXPECT_NE(original, ComputeCurrentWorldFingerprintV7(f.world));
    EXPECT_EQ(original, ComputeCurrentWorldFingerprintV7(*view));
    ASSERT_TRUE(EncodeCurrentWorldArtifactV1(*view, bytes));
    CurrentWorldArtifactHeaderV1 header;
    ASSERT_EQ(InspectCurrentWorldArtifactHeaderV1(bytes.data(), bytes.size(), bytes.size(), header),
              CurrentWorldLoadStatusV1::Ok);
    EXPECT_EQ(header.bodyVintage, 20u);
    CurrentWorldBodyImage artifact;
    ASSERT_EQ(DecodeCurrentWorldArtifactBodyV1(header,
        bytes.data() + kCurrentWorldArtifactHeaderBytes,
        bytes.size() - kCurrentWorldArtifactHeaderBytes, artifact), CurrentWorldLoadStatusV1::Ok);
    EXPECT_EQ(artifact.ProductionView()->signalRelationCount, 2u);
}

TEST(CurrentWorldSignal, V21MatchesStudioBytesAndFingerprintsWithoutChangingReplayOrDirectWorld) {
    // Studio PackBuild at 12676eda0, indexed by variable and signal presence.
    constexpr std::uint64_t expected[] = {0xd1053916ff7e4f9dull, 0xa7508d89e2cb9c7dull,
                                          0x3153a79e040abd39ull, 0x8e957d6823bb0169ull};
    const auto variable = harkentest::MakeVariableDefinition(
        harkentest::ObjectId(27), VariableKindV1::Smooth, 0, 1, 0.5f);
    for (unsigned mask = 0; mask < 4; ++mask) {
        SCOPED_TRACE(mask);
        SignalWorld fixture;
        auto& world = fixture.world;
        if (!(mask & 2)) world = {};
        if (mask & 1) {
            world.variables = &variable;
            world.variableCount = 1;
        }
        world.sourceBodyVintage = kCurrentWorldBodyVintageV21;
        fixture.Refresh();
        EXPECT_EQ(expected[mask], world.identity.runtimeSemanticFingerprint);
        EXPECT_EQ(ValidateCurrentWorldV1(world), WorldInstallStatus::InvalidFormat);
        EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(world), WorldInstallStatus::Ok);
        // Construct the new wire layout from V20 at fixed offsets, independently of its reader.
        auto previous = world;
        previous.sourceBodyVintage = kCurrentWorldBodyVintageV20;
        std::vector<std::uint8_t> reference, bytes;
        ASSERT_TRUE(EncodeCurrentWorldBodyV20(previous, reference));
        ASSERT_GE(reference.size(), 392u + 8u);
        reference.erase(reference.begin() + 228, reference.begin() + 232);
        if (!(mask & 1)) reference.erase(reference.begin() + 40, reference.begin() + 44);
        if (!(mask & 2)) reference.resize(reference.size() - 8);
        ASSERT_TRUE(EncodeCurrentWorldBodyV21(world, bytes));
        EXPECT_EQ(reference, bytes);
        if (!mask) EXPECT_EQ(384u, bytes.size());
        CurrentWorldBodyImage image;
        auto decode = [&] {
            return image.Decode(bytes.data(), bytes.size(), 21, CurrentWorldDecodeMode::StrictPackPartition);
        };
        ASSERT_TRUE(decode());
        const auto* view = image.ProductionView();
        EXPECT_EQ(kHardVariableDefinitionCapacity, view->capacity.maxVariableDefinitions);
        EXPECT_EQ(expected[mask], ComputeCurrentWorldFingerprintV7(*view));
        EXPECT_FALSE(image.Decode(bytes.data(), bytes.size(), 21, CurrentWorldDecodeMode::StrictArtifact));
        EXPECT_FALSE(image.Decode(bytes.data(), bytes.size(), 21, CurrentWorldDecodeMode::ReplayCurrentAttempt));
        bytes.pop_back();
        EXPECT_FALSE(decode());
        bytes = reference;
        bytes.push_back(0);
        EXPECT_FALSE(decode());
        bytes = reference;
        bytes[32] ^= 1;
        EXPECT_FALSE(decode());
        bytes = reference;
        bytes[33] ^= 8;
        EXPECT_FALSE(decode());
        if (mask & 1) {
            bytes = reference;
            const auto tooMany = kHardVariableDefinitionCapacity + 1u;
            std::memcpy(bytes.data() + 40, &tooMany, sizeof(tooMany));
            EXPECT_FALSE(decode());
        }
        EXPECT_EQ(view, image.ProductionView());
    }
}

TEST(CurrentWorldSignal, TruncatedOrOversizedTablesPreservePreviousDecodedImage) {
    SignalWorld f;
    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(EncodeCurrentWorldBodyV20(f.world, bytes));
    CurrentWorldBodyImage image;
    ASSERT_TRUE(image.Decode(bytes.data(), bytes.size(), 20, CurrentWorldDecodeMode::StrictArtifact));
    const auto* prior = image.ProductionView();
    const auto suffix = bytes.size() - 8 - 2 * 104 - 2 * 56;
    for (std::size_t n = suffix; n < bytes.size(); ++n) {
        EXPECT_FALSE(image.Decode(bytes.data(), n, 20, CurrentWorldDecodeMode::StrictArtifact));
        EXPECT_EQ(image.ProductionView(), prior);
    }
    for (std::size_t n = 0; n < 8; ++n) bytes[suffix + n] = 0xff;
    EXPECT_FALSE(image.Decode(bytes.data(), bytes.size(), 20, CurrentWorldDecodeMode::StrictArtifact));
    EXPECT_EQ(image.ProductionView(), prior);
}

TEST(CurrentWorldSignal, OldBodiesCannotSilentlyDiscardSignalTablesOrEnableMusic) {
    SignalWorld f;
    std::vector<std::uint8_t> bytes;
    for (const auto vintage : {18u, 19u}) {
        f.world.sourceBodyVintage = vintage;
        EXPECT_FALSE(vintage == 18 ? EncodeCurrentWorldShippingBody(f.world, bytes)
                                  : EncodeCurrentWorldBodyV19(f.world, bytes));
    }
    ContainerWorldInstallViewV1 empty;
    empty.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV5(empty);
    ASSERT_TRUE(EncodeCurrentWorldShippingBody(empty, bytes));
    CurrentWorldBodyImage image;
    ASSERT_TRUE(image.Decode(bytes.data(), bytes.size(), 18, CurrentWorldDecodeMode::StrictArtifact));
    EXPECT_EQ(image.ProductionView()->signalRelationCount, 0u);
    EXPECT_EQ(image.ProductionView()->signalReceiverCount, 0u);
    EXPECT_EQ(ComputeCurrentWorldFingerprintV5(*image.ProductionView()),
              empty.identity.runtimeSemanticFingerprint);
    empty.sourceBodyVintage = 19;
    empty.identity.capabilityMask = kWorldCapabilityEntryScheduling;
    empty.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV6(empty);
    EXPECT_EQ(ValidateCurrentWorldV1(empty), WorldInstallStatus::Ok);
    ASSERT_TRUE(EncodeCurrentWorldBodyV19(empty, bytes));
    ASSERT_TRUE(image.Decode(bytes.data(), bytes.size(), 19, CurrentWorldDecodeMode::StrictArtifact));
    EXPECT_EQ(image.ProductionView()->signalReceiverCount, 0u);
    empty.sourceBodyVintage = 20;
    empty.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV7(empty);
    EXPECT_EQ(ValidateCurrentWorldV1(empty), WorldInstallStatus::InvalidFormat);
}

TEST(CurrentWorldSignal, RejectsDuplicateTargetsUnknownConsumersAndInvalidParameters) {
    SignalWorld f;
    const auto rejected = [&] {
        f.Refresh();
        EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(f.world), WorldInstallStatus::InvalidWorld);
    };
    f.receivers[1].target = f.receivers[0].target;
    rejected();
    f.receivers[1].target = f.relations[1].target;
    f.relations[1].stableId = f.relations[0].stableId;
    rejected();
    f.relations[1].stableId = harkentest::ObjectId(11);
    f.relations[0].consumer = static_cast<SignalConsumerKindV1>(2);
    rejected();
    f.relations[0].consumer = SignalConsumerKindV1::Ducking;
    f.receivers[0].algorithm = 2;
    rejected();
    f.receivers[0].algorithm = 1;
    for (const auto value : {-97.0f, 25.0f, std::numeric_limits<float>::quiet_NaN()}) {
        f.relations[0].sendGainDb = value;
        rejected();
    }
    f.relations[0].sendGainDb = 0;
    f.receivers[0].releaseMs = 5001;
    rejected();
    f.receivers[0].releaseMs = 1;
    f.receivers[0].attackMs = .09f;
    rejected();
    f.receivers[0].attackMs = .1f;
    f.relations[0].sendGainDb = -96;
    f.relations[1].sendGainDb = 24;
    f.Refresh();
    EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(f.world), WorldInstallStatus::Ok);
}

TEST(CurrentWorldSignal, MissingContentAndReceiverRequireFinalClosureValidation) {
    SignalWorld f;
    f.relations[0].source.kind = SignalEndpointKindV1::Sound;
    f.relations[0].source.expectedPropertyFingerprint = 123;
    f.Refresh();
    EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(f.world), WorldInstallStatus::Ok);
    EXPECT_EQ(ValidateCurrentWorldV1(f.world), WorldInstallStatus::InvalidWorld);
    f.relations[0].source.kind = SignalEndpointKindV1::Bus;
    f.relations[0].source.expectedPropertyFingerprint = 0;
    f.world.signalReceiverCount = 1;
    f.Refresh();
    EXPECT_EQ(detail::ValidateCurrentWorldPartitionLocalV1(f.world), WorldInstallStatus::Ok);
    EXPECT_EQ(ValidateCurrentWorldV1(f.world), WorldInstallStatus::InvalidWorld);
}

TEST(CurrentWorldSignal, DirectInstallIsAtomicIdempotentAndPreservesLiveTopology) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxBuses = 4;
    config.topologyPlanPoolCapacity = 8;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    SignalWorld fixture;
    for (const auto& receiver : fixture.receivers)
        ASSERT_EQ(Vn_CreateBus(receiver.target.stableId, VN_BUS_MASTER), VN_OK);
    const auto source = fixture.receivers[0].target.stableId;
    ASSERT_EQ(Vn_SetBusOutputLayout(source, VN_CHANNEL_LAYOUT_MONO), VN_OK);
    // Exercise publication with a working receiver; unused definitions may stay cold.
    ASSERT_EQ(Vn_SetBusFaderPoint(fixture.receivers[0].target.stableId, engine.config.fxSlotsPerBus), VN_OK);
    engine.nullBackend.Pump(1);
    const auto before = engine.commands.FreeSlots();
    const auto installed = InstallContainerWorldV1(engine, fixture.world);
    ASSERT_EQ(installed.status, WorldInstallStatus::Ok);
    EXPECT_EQ(engine.commands.FreeSlots(), before - 1);
    ASSERT_NE(engine.acceptedSignalPlan, nullptr);
    auto* first = engine.acceptedSignalPlan.get();
    const auto generation = engine.variables.CurrentWorldGeneration();
    const auto playbackFingerprint = engine.variables.CurrentPlayableWorld().identity.runtimeSemanticFingerprint;
    CommandRecord filler{};
    filler.opcode = kOpcodeSetBusVolume;
    filler.payload.setBusVolume.busIndex = 0;
    while (engine.commands.TryPush(filler)) {}
    const auto retry = InstallContainerWorldV1(engine, fixture.world);
    EXPECT_EQ(retry.status, WorldInstallStatus::Ok);
    EXPECT_TRUE(retry.idempotent);
    fixture.relations[0].sendGainDb = -6;
    fixture.Refresh();
    EXPECT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Backpressure);
    EXPECT_EQ(engine.variables.CurrentWorldGeneration(), generation);
    EXPECT_EQ(engine.acceptedSignalPlan.get(), first);
    engine.nullBackend.Pump(8);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    EXPECT_EQ(engine.buses.InstalledSignals(), engine.buses.AcceptedActivitySignals());
    EXPECT_EQ(engine.buses.InstalledSignals()->ContentIdentity(), first->ContentIdentity());
    EXPECT_EQ(engine.buses.InstalledSignals()->RelationCount(), first->RelationCount());
    EXPECT_TRUE(engine.buses.InstalledSignals()->SameMembership(*first));
    const auto bus = engine.buses.FindIndex(source);
    EXPECT_EQ(engine.buses.BusOutputLayout(bus), static_cast<std::uint32_t>(VN_CHANNEL_LAYOUT_MONO));
    VariableServiceV1::PreparedCurrentWorldImageV1 stale;
    ASSERT_EQ(engine.variables.PrepareCurrentWorldImageV1(fixture.world, stale), WorldInstallStatus::Ok);
    EXPECT_TRUE(stale.PreservesContent());
    EXPECT_FALSE(stale.Idempotent());
    const auto changed = InstallContainerWorldV1(engine, fixture.world);
    ASSERT_EQ(changed.status, WorldInstallStatus::Ok);
    EXPECT_FALSE(changed.idempotent);
    EXPECT_EQ(changed.resultGeneration, generation);
    EXPECT_EQ(engine.variables.CurrentPlayableWorld().identity.runtimeSemanticFingerprint, playbackFingerprint);
    auto content = fixture.world;
    content.identity.capabilityMask &= ~kWorldCapabilitySignalRelations;
    EXPECT_EQ(playbackFingerprint, ComputeCurrentWorldFingerprintV5(content));
    EXPECT_FALSE(engine.variables.CanCommitPreparedCurrentWorldImageV1(stale));
    auto* second = engine.acceptedSignalPlan.get();
    ASSERT_NE(first, second);
    EXPECT_EQ(second->WorldIdentity(), first->WorldIdentity());
    ASSERT_EQ(Vn_CreateBus(harkentest::ObjectId(99), VN_BUS_MASTER), VN_OK);
    engine.nullBackend.Pump(2);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    EXPECT_EQ(engine.buses.InstalledSignals(), engine.buses.AcceptedActivitySignals());
    EXPECT_EQ(engine.buses.InstalledSignals()->ContentIdentity(), second->ContentIdentity());
    EXPECT_EQ(engine.buses.InstalledSignals()->RelationCount(), second->RelationCount());
    EXPECT_TRUE(engine.buses.InstalledSignals()->SameMembership(*second));
    for (const auto& expected : second->Relations()) {
        const auto relations = engine.buses.InstalledSignals()->Relations();
        const auto found = std::find_if(relations.begin(), relations.end(),
            [&](const auto& relation) { return relation.stableId == expected.stableId; });
        ASSERT_NE(found, relations.end());
        EXPECT_FLOAT_EQ(found->level, expected.level);
        const auto source = engine.buses.InstalledSignals()->NodeDefinition(found->source);
        const auto target = engine.buses.InstalledSignals()->NodeDefinition(found->target);
        EXPECT_EQ(source.stableId, second->NodeDefinition(expected.source).stableId);
        EXPECT_EQ(source.kind, second->NodeDefinition(expected.source).kind);
        const auto receiver = second->NodeDefinition(expected.target);
        EXPECT_EQ(target.stableId, receiver.stableId);
        EXPECT_EQ(target.kind, receiver.kind);
        EXPECT_EQ(target.receiver, receiver.receiver);
        EXPECT_FLOAT_EQ(target.attackMs, receiver.attackMs);
        EXPECT_FLOAT_EQ(target.releaseMs, receiver.releaseMs);
    }
    const auto current = engine.variables.CurrentWorldGeneration();
    fixture.relations[0].source.stableId = harkentest::ObjectId(999);
    fixture.Refresh();
    EXPECT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::InvalidWorld);
    EXPECT_EQ(engine.variables.CurrentWorldGeneration(), current);
    EXPECT_EQ(engine.acceptedSignalPlan.get(), second);
    fixture.relations[0].source.stableId = fixture.receivers[1].target.stableId;
    fixture.world.signalRelations = nullptr;
    fixture.world.signalRelationCount = 0;
    fixture.world.signalReceivers = nullptr;
    fixture.world.signalReceiverCount = 0;
    fixture.Refresh();
    ASSERT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Ok);
    EXPECT_EQ(engine.variables.CurrentWorldGeneration(), generation);
    engine.nullBackend.Pump(2);
    EXPECT_EQ(engine.buses.InstalledSignals(), nullptr);
    fixture.world.signalRelations = fixture.relations.data();
    fixture.world.signalRelationCount = 2;
    fixture.world.signalReceivers = fixture.receivers.data();
    fixture.world.signalReceiverCount = 2;
    fixture.Refresh();
    ASSERT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Ok);
    EXPECT_EQ(engine.variables.CurrentWorldGeneration(), generation);
    auto changedContent = fixture.world;
    changedContent.identity.projectId = harkentest::ObjectId(700);
    changedContent.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV7(changedContent);
    EXPECT_FALSE(engine.variables.SignalOnlyWorld(changedContent));
    ASSERT_EQ(Vn_Term(), VN_OK);
    session.Release();
    harkentest::EngineSession restarted(config);
    ASSERT_EQ(restarted.InitResult(), VN_OK);
    for (const auto& receiver : fixture.receivers)
        ASSERT_EQ(Vn_CreateBus(receiver.target.stableId, VN_BUS_MASTER), VN_OK);
    restarted.Engine()->nullBackend.Pump(1);
    ASSERT_EQ(InstallContainerWorldV1(*restarted.Engine(), fixture.world).status, WorldInstallStatus::Ok);
    EXPECT_EQ(restarted.Engine()->variables.CurrentPlayableWorld().identity.runtimeSemanticFingerprint,
              playbackFingerprint);
}

TEST(CurrentWorldSignal, ReservedWriteRejectsJointReplacementWithoutPublishingItsSignalPlan) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxBuses = 4;
    config.topologyPlanPoolCapacity = 8;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    SignalWorld fixture;
    for (const auto& receiver : fixture.receivers)
        ASSERT_EQ(Vn_CreateBus(receiver.target.stableId, VN_BUS_MASTER), VN_OK);
    auto definition = harkentest::MakeVariableDefinition(
        harkentest::ObjectId(70), VariableKindV1::Smooth, -1, 1, 0);
    fixture.world.variables = &definition;
    fixture.world.variableCount = 1;
    fixture.Refresh();
    const auto installed = InstallContainerWorldV1(engine, fixture.world);
    ASSERT_EQ(installed.status, WorldInstallStatus::Ok);
    engine.nullBackend.Pump(2);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    const auto original = engine.acceptedSignalPlan;
    ASSERT_NE(original, nullptr);
    const auto signals = engine.acceptedSignalRevision;
    const auto topology = engine.acceptedBusTopologyRevision;
    const auto free = engine.commands.FreeSlots();
    const auto generation = installed.resultGeneration;
    const auto observation = ObserveVariableCallAt(generation, engine.variables.CurrentTransportEpoch(),
        engine.config.blockFrames, engine.timelinePool.WindowStartFrame(), engine.timelinePool.PublishCutoffFrame());
    PreparedVariableWriteToken write;
    ASSERT_EQ(VN_OK, engine.variables.PrepareGlobalWrite(
        definition.variableId, 0.75f, observation, 0, &write).result);

    // The bank can still refuse after the topology command has been reserved.
    auto next = definition;
    next.defaultValue = -0.5f;
    fixture.world.variables = &next;
    fixture.relations[0].sendGainDb = -6;
    fixture.Refresh();
    ASSERT_FALSE(engine.variables.SignalOnlyWorld(fixture.world));
    for (unsigned i = 0; i <= config.topologyPlanPoolCapacity; ++i) {
        const auto refused = InstallContainerWorldV1(engine, fixture.world);
        ASSERT_EQ(refused.status, WorldInstallStatus::Backpressure);
        EXPECT_EQ(refused.priorGeneration, generation);
        EXPECT_EQ(refused.resultGeneration, 0u);
        EXPECT_EQ(engine.variables.CurrentWorldGeneration(), generation);
        EXPECT_EQ(engine.acceptedSignalPlan, original);
        EXPECT_EQ(engine.acceptedSignalRevision, signals);
        EXPECT_EQ(engine.acceptedBusTopologyRevision, topology);
        EXPECT_EQ(engine.commands.FreeSlots(), free);
        EXPECT_FALSE(engine.variables.AdmissionClosed());
    }
    engine.variables.CancelPreparedWrite(&write);
    ASSERT_EQ(Vn_SetValue(definition.variableId, 0.25f), VN_OK);
    ASSERT_NO_FATAL_FAILURE(harkentest::AdvanceVariableWrite(&engine));
    float value = 0;
    ASSERT_TRUE(engine.variables.CurrentValue(definition.variableId, &value));
    EXPECT_FLOAT_EQ(value, 0.25f);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    EXPECT_EQ(engine.buses.InstalledSignals()->ContentIdentity(), original->ContentIdentity());

    engine.nullBackend.Pump(1);
    ASSERT_EQ(Vn_Update(), VN_OK);
    const auto retry = InstallContainerWorldV1(engine, fixture.world);
    ASSERT_EQ(retry.status, WorldInstallStatus::Ok);
    EXPECT_EQ(retry.resultGeneration, generation + 1);
    EXPECT_TRUE(InstallContainerWorldV1(engine, fixture.world).idempotent);
    EXPECT_EQ(engine.acceptedSignalRevision, signals + 1);
    EXPECT_EQ(engine.acceptedBusTopologyRevision, topology + 1);
    ASSERT_TRUE(engine.variables.CurrentValue(next.variableId, &value));
    EXPECT_FLOAT_EQ(value, next.defaultValue);
    engine.nullBackend.Pump(1);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    EXPECT_NE(engine.acceptedSignalPlan, original);
    EXPECT_EQ(engine.buses.InstalledSignals()->ContentIdentity(), engine.acceptedSignalPlan->ContentIdentity());
}

TEST(CurrentWorldSignal, FeedbackGainHistorySurvivesBusSleepAndWake) {
    for (unsigned gainKind = 0; gainKind < 3; ++gainKind) {
        SCOPED_TRACE(gainKind);
        std::vector<float> reference;
        for (bool sleep : {false, true}) {
            SCOPED_TRACE(sleep);
            harkentest::EngineSession session(harkentest::MakeNullConfig(2, 64, 48000));
            ASSERT_EQ(session.InitResult(), VN_OK);
            auto& engine = *session.Engine();
            engine.buses.SetAutomaticSleepEnabledForTest(sleep);
            SignalWorld fixture;
            fixture.world.signalRelationCount = fixture.world.signalReceiverCount = 1;
            fixture.Refresh();
            const auto child = fixture.receivers[0].target.stableId;
            const auto parent = fixture.relations[0].source.stableId;
            ASSERT_EQ(Vn_CreateBus(parent, VN_BUS_MASTER), VN_OK);
            engine.nullBackend.Pump(1);
            ASSERT_EQ(Vn_CreateBus(child, parent), VN_OK);
            engine.nullBackend.Pump(1);
            ASSERT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Ok);
            const auto setGain = [&](float db) {
                if (gainKind == 0) return Vn_SetBusVolume(parent, db, 0);
                if (gainKind == 1) return Vn_SetBusOutputVolume(parent, db, 0);
                VnGainDesc effect{};
                effect.structSize = sizeof(effect);
                effect.gainDb = db;
                return Vn_SetBusEffect(parent, 0, VN_EFFECT_GAIN,
                    reinterpret_cast<const VnEffectDesc*>(&effect));
            };
            ASSERT_EQ(setGain(12), VN_OK);
            engine.nullBackend.Pump(32);
            ASSERT_EQ(setGain(0), VN_OK);
            engine.nullBackend.Pump(32);
            const auto parentRef = engine.buses.FindRef(parent);
            ASSERT_NE(engine.buses.BusState(parentRef.index), nullptr);
            const auto history = [&] {
                const auto& bus = *engine.buses.BusState(parentRef.index);
                return gainKind == 0 ? bus.signalGainHistory : gainKind == 1
                    ? bus.signalOutputHistory : bus.signalSlotHistory[0];
            };
            const double expected = history();
            ASSERT_GT(expected, 3.9);
            for (unsigned block = 0; block < 1600; ++block) {
                engine.nullBackend.Pump(1);
                ASSERT_EQ(Vn_Update(), VN_OK);
            }
            ASSERT_EQ(engine.buses.AcceptedWorkRef(parentRef).Valid(), !sleep);
            auto pcm = harkentest::MakeDC(8192, .125f);
            const auto desc = harkentest::MonoDesc(pcm, 48000);
            const auto sound = harkentest::ObjectId(771);
            ASSERT_EQ(Vn_RegisterPCM(sound, &desc), VN_OK);
            auto play = harkentest::MakePlayDesc(sound);
            play.busId = child;
            VnVoiceHandle voice = 0;
            ASSERT_EQ(harkentest::PlayRaw(&play, &voice), VN_OK);
            harkentest::Capture captured;
            harkentest::PumpAndCapture(&engine, 64, captured);
            ASSERT_NE(engine.buses.BusState(parentRef.index), nullptr);
            EXPECT_DOUBLE_EQ(history(), expected);
            ASSERT_TRUE(std::any_of(captured.left.begin(), captured.left.end(), [](float value) { return value != 0; }));
            if (!sleep) reference = captured.left;
            else EXPECT_EQ(captured.left, reference);
            EXPECT_EQ(engine.buses.ActivityFallbackCount(), 0u);
        }
    }
}

TEST(CurrentWorldSignal, PairedPublicationCarriesSignalsInItsSingleTopologyCommand) {
    auto config = harkentest::MakeNullConfig(2, 64, 48000);
    config.maxBuses = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    SignalWorld fixture;
    for (const auto& receiver : fixture.receivers)
        ASSERT_EQ(Vn_CreateBus(receiver.target.stableId, VN_BUS_MASTER), VN_OK);
    // Exercise publication with a working receiver; unused definitions may stay cold.
    ASSERT_EQ(Vn_SetBusFaderPoint(fixture.receivers[0].target.stableId, engine.config.fxSlotsPerBus), VN_OK);
    engine.nullBackend.Pump(1);
    ProjectGenerationInstallViewV1 view;
    view.token = {11, 2, 3, 4};
    view.ownerId = 77; view.ownerRevision = 1;
    view.compiledWorld = fixture.world;
    PreparedProjectGenerationV1 prepared;
    ASSERT_EQ(PrepareProjectGenerationV1(engine, view, prepared).status, ProjectGenerationPrepareStatusV1::Ok);
    EXPECT_EQ(engine.acceptedSignalPlan, nullptr);
    const auto free = engine.commands.FreeSlots();
    // A prepared world must recheck backing at promotion, not rely on the
    // capacity observed when it was prepared.
    engine.mixer.ArenaForTests().SetCapacityForTests(1);
    EXPECT_EQ(CommitPreparedProjectGenerationV1(engine, prepared).status, ProjectGenerationCommitStatusV1::Backpressure);
    EXPECT_EQ(engine.commands.FreeSlots(), free);
    EXPECT_EQ(engine.acceptedSignalPlan, nullptr);
    engine.mixer.ArenaForTests().RestoreCapacityForTests();
    ASSERT_EQ(CommitPreparedProjectGenerationV1(engine, prepared).status, ProjectGenerationCommitStatusV1::Ok);
    ASSERT_NE(engine.acceptedSignalPlan, nullptr);
    EXPECT_EQ(engine.commands.FreeSlots(), free - 1);
    engine.nullBackend.Pump(1);
    ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
    EXPECT_EQ(engine.buses.InstalledSignals(), engine.buses.AcceptedActivitySignals());
    EXPECT_EQ(engine.buses.InstalledSignals()->ContentIdentity(), engine.acceptedSignalPlan->ContentIdentity());
    EXPECT_EQ(engine.buses.InstalledSignals()->RelationCount(), engine.acceptedSignalPlan->RelationCount());
    EXPECT_TRUE(engine.buses.InstalledSignals()->SameMembership(*engine.acceptedSignalPlan));
}

TEST(CurrentWorldSignal, MasterTailAndUnrenderedCommandsRootNewSignalDependencies) {
    for (unsigned mode = 0; mode != 3; ++mode) {
        SCOPED_TRACE(mode);
        auto config = harkentest::MakeNullConfig(2, 64, 48000);
        harkentest::EngineSession session(config);
        ASSERT_EQ(session.InitResult(), VN_OK);
        auto& engine = *session.Engine();
        const auto target = harkentest::ObjectId(42);
        ASSERT_EQ(VN_OK, Vn_CreateBus(target, VN_BUS_MASTER));
        engine.nullBackend.Pump(2);
        BusTree::WorkObservation fact;
        const auto master = engine.buses.RefAt(0);
        const auto work = engine.buses.AcceptedWorkRef(master);
        ASSERT_TRUE(engine.buses.CaptureWorkObservation(master, work, fact));
        ASSERT_TRUE(fact.localRecoveryReady);
        if (mode == 1) {
            VnFeedbackDelayDesc delay{};
            delay.structSize = sizeof(delay);
            delay.delayMs = 50; delay.feedback = .5f; delay.wet = 1; delay.dry = 0;
            ASSERT_EQ(VN_OK, Vn_SetBusEffect(VN_BUS_MASTER, 0, VN_EFFECT_FEEDBACK_DELAY,
                reinterpret_cast<const VnEffectDesc*>(&delay)));
            auto pcm = harkentest::MakeDC(64, .25f);
            const auto desc = harkentest::MonoDesc(pcm, 48000);
            ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(43), &desc));
            const auto play = harkentest::MakePlayDesc(harkentest::ObjectId(43));
            VnVoiceHandle voice = 0;
            ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
            engine.nullBackend.Pump(4);
            ASSERT_EQ(VN_OK, Vn_Update());
            ASSERT_TRUE(engine.buses.CaptureWorkObservation(master, work, fact));
            ASSERT_FALSE(fact.physicalVoice);
            ASSERT_GT(fact.outputTailFrames, 0u);
        } else if (mode == 2) {
            ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, -3, 100));
            ASSERT_TRUE(engine.buses.CaptureWorkObservation(master, work, fact));
            ASSERT_TRUE(fact.localRecoveryReady);
            ASSERT_LT(fact.commandFrontier, engine.commands.PublishedHead());
        }
        SignalWorld fixture;
        fixture.receivers[0].target.stableId = target;
        fixture.relations[0].source.stableId = VN_BUS_MASTER;
        fixture.relations[0].target = fixture.receivers[0].target;
        fixture.world.signalRelationCount = fixture.world.signalReceiverCount = 1;
        fixture.Refresh();
        ASSERT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Ok);
        engine.nullBackend.Pump(1);
        ASSERT_NE(engine.buses.InstalledSignals(), nullptr);
        EXPECT_EQ(engine.buses.InstalledSignals()->RelationCount(), mode == 0 ? 0u : 1u);
        EXPECT_EQ(engine.buses.WorkingPlaneCount(), mode == 0 ? 1u : 2u);
        EXPECT_EQ(engine.buses.ActivityFallbackCount(), 0u);
    }
}

TEST(CurrentWorldSignal, PendingPlanBackingIsReleasedOnlyAfterRetirementDrain) {
    auto config = harkentest::MakeNullConfig(64, 64, 48000);
    config.maxBuses = 4;
    harkentest::EngineSession session(config);
    ASSERT_EQ(session.InitResult(), VN_OK);
    auto& engine = *session.Engine();
    std::array<SignalRenderNodeInput, 64> nodes{};
    auto owner = SignalRenderPlan::Prepare({2, 64, 48000, VN_CHANNEL_LAYOUT_STEREO}, nodes, {}, {});
    ASSERT_NE(owner, nullptr);
    ASSERT_TRUE(engine.mixer.PrepareSignalBacking(*owner));
    const auto old = engine.topologyPlans.Acquire();
    ASSERT_NE(old, kInvalidTopologyPlanIndex);
    engine.topologyPlans.SetSignals(old, std::move(owner));
    const auto newer = engine.topologyPlans.Acquire();
    ASSERT_NE(newer, kInvalidTopologyPlanIndex);
    // The latest empty plan does not make an older queued plan disappear.
    engine.mixer.ArenaForTests().SetCapacityForTests(4096);
    EXPECT_FALSE(engine.mixer.PrepareVoiceBacking(64));
    engine.topologyPlans.Retire(old);
    EXPECT_FALSE(engine.mixer.PrepareVoiceBacking(64));
    engine.topologyPlans.DrainRetire();
    EXPECT_TRUE(engine.mixer.PrepareVoiceBacking(64));
    engine.mixer.ArenaForTests().RestoreCapacityForTests();
    engine.topologyPlans.Recycle(newer);
}

TEST(CurrentWorldSignal, HighBusIdentityOnlyPreparesScratchForWorkingSignalNodes) {
    std::size_t firstCommit = 0;
    for (const auto count : {32u, 512u}) {
        SCOPED_TRACE(count);
        harkentest::EngineSession session(harkentest::MakeNullConfig(2, 64, 48000));
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        for (std::uint32_t i = 1; i < count; ++i) {
            ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(10000 + i), VN_BUS_MASTER));
            engine.nullBackend.Pump(1);
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, -3, 100));
        SignalWorld fixture;
        fixture.receivers[0].target.stableId = harkentest::ObjectId(10000 + count - 1);
        fixture.relations[0].source.stableId = VN_BUS_MASTER;
        fixture.relations[0].target = fixture.receivers[0].target;
        fixture.world.signalRelationCount = fixture.world.signalReceiverCount = 1;
        fixture.Refresh();
        ASSERT_EQ(InstallContainerWorldV1(engine, fixture.world).status, WorldInstallStatus::Ok);
        const auto before = engine.mixer.Arena().OverflowCount();
        engine.nullBackend.Pump(1);
        const auto* signals = engine.buses.InstalledSignals();
        ASSERT_NE(nullptr, signals);
        EXPECT_EQ(1u, signals->RelationCount());
        EXPECT_EQ(2u, signals->BusNodeCount());
        EXPECT_EQ(2u, engine.buses.WorkingPlaneCount());
        EXPECT_GE(signals->RoutingBusSlotBound(), count);
        EXPECT_EQ(0u, engine.buses.ActivityFallbackCount());
        EXPECT_EQ(before, engine.mixer.Arena().OverflowCount());
        const auto committed = engine.mixer.Arena().CommittedBytes();
        if (firstCommit == 0) firstCommit = committed;
        EXPECT_EQ(firstCommit, committed);
    }
}

} // namespace
