#include "harken/core/LogicAllocCheckpoint.h"
#include <harken/HarkenDevelopment.h>
#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"

#include <algorithm>
#include <array>

namespace {

using harkentest::Capture;
using harkentest::EngineSession;
using harkentest::MakeNullConfig;
using harkentest::PumpAndCapture;

constexpr std::uint32_t kBlockFrames = 256;
constexpr std::uint64_t kOwner = 0x425553544F504F4Cull;

VnBusTopologyBus Bus(VnBusId id, VnBusId parent) {
    VnBusTopologyBus row{};
    row.structSize = sizeof(row);
    row.busId = id;
    row.parentId = parent;
    return row;
}

VnBusTopologySend Send(VnBusId from, VnBusId to, float levelDb = 0.0f,
                       std::uint32_t rampMs = 0) {
    VnBusTopologySend row{};
    row.structSize = sizeof(row);
    row.fromBusId = from;
    row.toBusId = to;
    row.levelDb = levelDb;
    row.rampMs = rampMs;
    return row;
}

VnBusTopologyDesc Topology(std::uint64_t baseRevision,
                           std::uint64_t revision,
                           const VnBusTopologyBus* buses,
                           std::uint32_t busCount,
                           const VnBusTopologySend* sends = nullptr,
                           std::uint32_t sendCount = 0) {
    VnBusTopologyDesc desc{};
    desc.structSize = sizeof(desc);
    desc.ownerId = kOwner;
    desc.baseRevision = baseRevision;
    desc.revision = revision;
    desc.busCount = busCount;
    desc.busStructSize = sizeof(VnBusTopologyBus);
    desc.buses = buses;
    desc.sendCount = sendCount;
    desc.sendStructSize = sizeof(VnBusTopologySend);
    desc.sends = sends;
    return desc;
}

VnSnapshot Snapshot() {
    VnSnapshot snapshot{};
    snapshot.structSize = sizeof(snapshot);
    EXPECT_EQ(VN_OK, Vn_CaptureSnapshot(&snapshot));
    return snapshot;
}

void Pump(harken::Engine* engine) {
    Capture capture;
    PumpAndCapture(engine, 1, capture);
}

TEST(BusTopologySnapshot, OnePlanRevisionAndCanonicalRetry) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 8;
    config.busSendSlotsPerBus = 3;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER), Bus(harkentest::ObjectId(11), harkentest::ObjectId(10))};
    std::array sends{Send(harkentest::ObjectId(11), VN_BUS_MASTER, -6.0f, 20)};
    VnBusTopologyDesc desc =
        Topology(0, 1, buses.data(), buses.size(), sends.data(), sends.size());
    const std::uint64_t plansBefore = session.Engine()->topologyPlanCount;

    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plansBefore + 1, session.Engine()->topologyPlanCount);
    EXPECT_NE(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(10)));
    EXPECT_NE(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(11)));

    VnSnapshot accepted = Snapshot();
    EXPECT_EQ(1u, accepted.acceptedBusTopologyRevision);
    EXPECT_EQ(0u, accepted.installedBusTopologyRevision);

    std::reverse(buses.begin(), buses.end());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plansBefore + 1, session.Engine()->topologyPlanCount);

    Pump(session.Engine());
    const VnSnapshot installed = Snapshot();
    EXPECT_EQ(installed.acceptedBusTopologyRevision,
              installed.installedBusTopologyRevision);
}

TEST(BusTopologySnapshot,
     VariableOwnerBlocksAProspectiveSameGenerationSoloGainFlip) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 4;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER), Bus(harkentest::ObjectId(11), VN_BUS_MASTER)};
    VnBusTopologyDesc desc =
        Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    Pump(session.Engine());
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, Vn_SetBusSolo(harkentest::ObjectId(10), 1, 0));
    Pump(session.Engine());
    ASSERT_EQ(VN_OK, Vn_Update());

    harken::Engine* engine = session.Engine();
    const std::uint32_t busA = engine->buses.FindIndex(harkentest::ObjectId(10));
    const std::uint32_t busB = engine->buses.FindIndex(harkentest::ObjectId(11));
    ASSERT_NE(harken::kInvalidBusIndex, busA);
    ASSERT_NE(harken::kInvalidBusIndex, busB);
    ASSERT_EQ(0u, engine->buses.ParentOf(busB));
    const harken::VariableSliceRef owner{37u, 4u};
    ASSERT_TRUE(engine->busTargets.TryClaim(
        busB, harken::kBusTargetBusVolume, owner,
        engine->busTargets.TargetRevision(
            busB, harken::kBusTargetBusVolume)));
    buses[1].parentId = harkentest::ObjectId(10);
    desc.baseRevision = 1;
    desc.revision = 2;
    const std::uint64_t commandHead = engine->commands.PublishedHead();
    const std::uint64_t planCount = engine->topologyPlanCount;

    EXPECT_EQ(VN_BACKPRESSURE, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(0u, engine->buses.ParentOf(busB));
    EXPECT_EQ(1u, Snapshot().acceptedBusTopologyRevision);
    EXPECT_EQ(planCount, engine->topologyPlanCount);
    EXPECT_EQ(commandHead, engine->commands.PublishedHead());
    EXPECT_TRUE(engine->busTargets.ForeignClaim(
        busB, harken::kBusTargetBusVolume));

    engine->busTargets.ReleaseClaim(
        busB, harken::kBusTargetBusVolume, owner);
    EXPECT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(busA, engine->buses.ParentOf(busB));
    EXPECT_EQ(2u, Snapshot().acceptedBusTopologyRevision);
    EXPECT_EQ(planCount + 1u, engine->topologyPlanCount);
}

TEST(BusTopologySnapshot, ThreeHundredSendGraphAndLevelRevisionUseOneCommandEach) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 302;
    config.busSendSlotsPerBus = 1;
    config.commandQueueDepth = 2;
    config.topologyPlanPoolCapacity = 2;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    std::array<VnBusTopologyBus, 301> buses{};
    for (std::size_t i = 0; i < buses.size(); ++i) {
        buses[i] = Bus(harkentest::ObjectId(10 + i), VN_BUS_MASTER);
    }

    std::array<VnBusTopologySend, 300> sends{};
    for (std::size_t i = 0; i < sends.size(); ++i) {
        const VnBusId from = harkentest::ObjectId(10);
        sends[i] = Send(from, harkentest::ObjectId(11 + i), -3.0f, 10);
    }

    VnBusTopologyDesc desc =
        Topology(0, 1, buses.data(), buses.size(), sends.data(), sends.size());
    const std::uint64_t plansBefore = session.Engine()->topologyPlanCount;
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plansBefore + 1, session.Engine()->topologyPlanCount);

    Pump(session.Engine());
    const VnSnapshot installed = Snapshot();
    EXPECT_EQ(302u, installed.activeBusCount);
    EXPECT_EQ(1u, installed.installedBusTopologyRevision);

    for (VnBusTopologySend& send : sends) {
        send.levelDb = -12.0f;
        send.rampMs = 25;
    }
    desc.baseRevision = 1;
    desc.revision = 2;
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plansBefore + 2, session.Engine()->topologyPlanCount);

    Pump(session.Engine());
    EXPECT_EQ(2u, Snapshot().installedBusTopologyRevision);
}

TEST(BusTopologySnapshot, ReplacedParentDoesNotPassMuteOrSoloToItsSuccessor) {
    enum class Path { MutedParent, SoloParent, SoloChild };
    for (auto path : {Path::MutedParent, Path::SoloParent, Path::SoloChild}) {
        SCOPED_TRACE(static_cast<int>(path));
        const bool mute = path == Path::MutedParent;
        const bool below = path == Path::SoloChild;
        auto config = MakeNullConfig(2, kBlockFrames, 48000);
        config.maxBuses = mute ? 3 : 4;
        config.topologyPlanPoolCapacity = 4;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        const auto a = harkentest::ObjectId(10);
        const auto survivor = harkentest::ObjectId(11);
        const auto other = harkentest::ObjectId(12);
        const auto next = harkentest::ObjectId(20);
        std::array rows{Bus(a, VN_BUS_MASTER), Bus(survivor, a), Bus(other, VN_BUS_MASTER)};
        if (below) {
            rows[0].parentId = survivor;
            rows[1].parentId = VN_BUS_MASTER;
        }
        const auto count = mute ? 2u : 3u;
        auto original = Topology(0, 1, rows.data(), count);
        ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&original));
        Pump(&engine);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto old = engine.buses.FindRef(a);
        const auto kept = engine.buses.FindRef(survivor);
        ASSERT_TRUE(old.Valid());
        ASSERT_TRUE(kept.Valid());
        const auto samples = harkentest::MakeDC(kBlockFrames, 0.25f);
        const auto pcm = harkentest::MonoDesc(samples, 48000);
        const auto id = harkentest::ObjectId(101);
        ASSERT_EQ(VN_OK, Vn_RegisterPCM(id, &pcm));
        auto play = harkentest::MakePlayDesc(id);
        play.busId = survivor;
        play.loopCount = 0;
        VnVoiceHandle voice = 0;
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
        if (mute) {
            ASSERT_EQ(VN_OK, Vn_SetBusMute(a, 1, 0));
        } else {
            ASSERT_EQ(VN_OK, Vn_SetBusSolo(a, 1, 0));
            ASSERT_EQ(VN_OK, Vn_SetBusSolo(other, 1, 0));
        }
        auto checkBlock = [&](float expected) {
            Capture capture;
            PumpAndCapture(&engine, 1, capture);
            ASSERT_EQ(kBlockFrames, capture.left.size());
            ASSERT_EQ(kBlockFrames, capture.right.size());
            EXPECT_NEAR(expected, capture.left.back(), 1e-6f);
            EXPECT_NEAR(expected, capture.right.back(), 1e-6f);
            ASSERT_EQ(VN_OK, Vn_Update());
        };
        checkBlock(mute ? 0.f : .25f);
        rows[0].busId = next;
        if (!below) rows[1].parentId = next;
        auto replace = Topology(1, 2, rows.data(), count);
        if (!mute) {
            const harken::VariableSliceRef owner{37u, 4u};
            constexpr auto volume = harken::kBusTargetBusVolume;
            ASSERT_TRUE(engine.busTargets.TryClaim(kept.index, volume, owner,
                engine.busTargets.TargetRevision(kept.index, volume)));
            const auto head = engine.commands.PublishedHead();
            const auto plans = engine.topologyPlanCount;
            ASSERT_EQ(VN_BACKPRESSURE, Vn_ApplyBusTopology(&replace));
            EXPECT_EQ(head, engine.commands.PublishedHead());
            EXPECT_EQ(plans, engine.topologyPlanCount);
            EXPECT_EQ(1u, engine.acceptedBusTopologyRevision);
            EXPECT_EQ(old, engine.buses.FindRef(a));
            EXPECT_EQ(below ? 0u : old.index, engine.buses.ParentOf(kept.index));
            EXPECT_EQ(below ? kept.index : 0u, engine.buses.ParentOf(old.index));
            EXPECT_EQ(2u, engine.busSoloActiveCount);
            EXPECT_TRUE(engine.busTargets.ForeignClaim(kept.index, volume));
            engine.busTargets.ReleaseClaim(kept.index, volume, owner);
            checkBlock(.25f);
        }
        ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&replace));
        const auto current = engine.buses.FindRef(next);
        ASSERT_EQ(old.index, current.index);
        EXPECT_NE(old.generation, current.generation);
        EXPECT_EQ(kept, engine.buses.FindRef(survivor));
        EXPECT_EQ(0u, engine.busMuted[current.index]);
        EXPECT_EQ(0u, engine.busSoloed[current.index]);
        EXPECT_EQ(mute ? 0u : 1u, engine.busSoloActiveCount);
        ASSERT_EQ(VN_OK, Vn_SetBusMute(next, 0, 0));
        checkBlock(mute ? .25f : 0.f);
        if (!mute) {
            ASSERT_EQ(VN_OK, Vn_SetBusSolo(other, 0, 0));
            checkBlock(.25f);
        }
    }
}

TEST(BusTopologySnapshot, FullCapacityReplacementReusesGenerationalSlots) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 3;
    config.busSendSlotsPerBus = 2;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    std::array first{Bus(harkentest::ObjectId(10), VN_BUS_MASTER), Bus(harkentest::ObjectId(11), harkentest::ObjectId(10))};
    VnBusTopologyDesc firstDesc =
        Topology(0, 1, first.data(), first.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&firstDesc));
    Pump(session.Engine());
    const VnSnapshot before = Snapshot();

    std::array second{Bus(harkentest::ObjectId(20), VN_BUS_MASTER), Bus(harkentest::ObjectId(21), harkentest::ObjectId(20))};
    VnBusTopologyDesc secondDesc =
        Topology(1, 2, second.data(), second.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&secondDesc));
    EXPECT_EQ(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(10)));
    EXPECT_EQ(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(11)));
    EXPECT_NE(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(20)));
    EXPECT_NE(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(harkentest::ObjectId(21)));

    Pump(session.Engine());
    const VnSnapshot after = Snapshot();
    EXPECT_EQ(3u, after.busCount);
    EXPECT_EQ(3u, after.activeBusCount);
    EXPECT_EQ(session.Engine()->BusCapacity() - after.activeBusCount, after.freeBusSlotCount);
    EXPECT_EQ(before.busSlotReuseCount + 2, after.busSlotReuseCount);
    EXPECT_GT(after.busGenerations[1], before.busGenerations[1]);
    EXPECT_GT(after.busGenerations[2], before.busGenerations[2]);
}

TEST(BusTopologySnapshot, PureRemovalWaitsForAudioAcknowledgementBeforeSlotReuse) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 2;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
    auto install = Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&install));
    Pump(engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto index = engine->buses.FindIndex(harkentest::ObjectId(10));
    const auto generation = engine->buses.GenerationAt(index);

    auto remove = Topology(1, 2, nullptr, 0);
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&remove));
    const auto revision = engine->acceptedBusTopologyRevision;
    EXPECT_FALSE(engine->buses.AliveAt(index));
    EXPECT_EQ(revision, engine->buses.RetirementRevisionAt(index));
    ASSERT_NE(nullptr, engine->busControl.Retiring(index));
    EXPECT_EQ(generation, engine->busControl.Retiring(index)->bus.generation);
    EXPECT_EQ(kOwner, engine->busControl.Retiring(index)->ownerId);
    EXPECT_EQ(kOwner, engine->busControl.OwnerIds()[index]);
    ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(30), VN_BUS_MASTER));
    EXPECT_NE(index, engine->buses.FindIndex(harkentest::ObjectId(30)));
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(revision, engine->buses.RetirementRevisionAt(index));

    Pump(engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine->buses.RetirementRevisionAt(index));
    EXPECT_EQ(nullptr, engine->busControl.Retiring(index));
    EXPECT_EQ(0u, engine->busControl.OwnerIds()[index]);
    ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(20), VN_BUS_MASTER));
    EXPECT_EQ(index, engine->buses.FindIndex(harkentest::ObjectId(20)));
    EXPECT_GT(engine->buses.GenerationAt(index), generation);
}

TEST(BusTopologySnapshot, RetirementRefusalPreservesClaimsAndRetryRejectsStalePublication) {
    EngineSession session(MakeNullConfig(2, kBlockFrames));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
    auto install = Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&install));
    Pump(&engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto ref = engine.buses.FindRef(buses[0].busId);
    ASSERT_TRUE(ref.Valid());
    const auto& owners = engine.busControl.Owners();
    const auto it = std::find_if(owners.begin(), owners.end(),
        [](const auto& row) { return row.live && row.ownerId == kOwner; });
    ASSERT_NE(it, owners.end());
    const auto slot = static_cast<std::uint32_t>(it - owners.begin());
    const auto owner = *it;
    const auto holder = engine.busControl.Holders()[slot];
    const auto plans = engine.topologyPlans.InUse();
    const auto head = engine.commands.PublishedHead();
    const auto revision = engine.acceptedBusTopologyRevision;
    auto remove = Topology(1, 2, nullptr, 0);
    harken::detail::ArmLogicAllocFaultForTests(1, harken::detail::LogicAllocSite::BusOwnerStorage);
    const auto result = Vn_ApplyBusTopology(&remove);
    harken::detail::DisarmLogicAllocFaultForTests();
    ASSERT_EQ(VN_OUT_OF_MEMORY, result);
    EXPECT_EQ(plans, engine.topologyPlans.InUse());
    EXPECT_EQ(head, engine.commands.PublishedHead());
    EXPECT_EQ(revision, engine.acceptedBusTopologyRevision);
    EXPECT_TRUE(engine.busControl.MatchesOwner(slot, owner, holder));
    EXPECT_EQ(kOwner, engine.busControl.OwnerIds()[ref.index]);
    EXPECT_TRUE(engine.buses.LogicRefMatches(ref));
    EXPECT_EQ(nullptr, engine.busControl.Retiring(ref.index));
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&remove));
    EXPECT_FALSE(engine.busControl.PublishOwner(slot, owner, holder, owner, holder));
    EXPECT_EQ(2u, engine.busControl.Owners()[slot].currentRevision);
}

TEST(BusTopologySnapshot, LateRemovalCannotClearRecreatedBusOrRewindAcknowledgement) {
    auto config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 2;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto id = harkentest::ObjectId(10);
    ASSERT_EQ(VN_OK, Vn_CreateBus(id, VN_BUS_MASTER));
    Pump(&engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto old = engine.buses.FindRef(id);
    ASSERT_EQ(VN_OK, Vn_DestroyBus(id));
    const auto removal = engine.acceptedBusTopologyRevision;
    ASSERT_EQ(removal, engine.buses.RetirementRevisionAt(old.index));
    EXPECT_FALSE(engine.busControl.ResetSlot(old.index, old.generation, old.generation + 1));
    Pump(&engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(0u, engine.buses.RetirementRevisionAt(old.index));

    ASSERT_EQ(VN_OK, Vn_CreateBus(id, VN_BUS_MASTER));
    const auto current = engine.buses.FindRef(id);
    ASSERT_EQ(old.index, current.index);
    ASSERT_NE(old.generation, current.generation);
    VnGainDesc gain{};
    gain.structSize = sizeof(gain);
    gain.gainDb = -6.0f;
    ASSERT_EQ(VN_OK, Vn_SetBusEffect(id, 0, VN_EFFECT_GAIN, reinterpret_cast<const VnEffectDesc*>(&gain)));
    ASSERT_EQ(VN_OK, Vn_SetBusEffectBypass(id, 0, 1));
    Pump(&engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto acknowledged = engine.buses.InstalledGraphRevision();
    ASSERT_GT(acknowledged, removal);
    const auto effect = engine.BusEffectRefs(current.index)[0];
    ASSERT_EQ(VN_EFFECT_GAIN, effect.type);
    ASSERT_TRUE(engine.BusEffectBypass(current.index, 0));

    // Replay the previous generation's completion after the same index and ID are live again.
    engine.buses.AcknowledgeInstalledGraphRevision(removal);
    EXPECT_EQ(acknowledged, engine.buses.InstalledGraphRevision());
    EXPECT_FALSE(engine.buses.ReleaseRetiredSlot(old, removal));
    harken::ClearRetiredBusPropertiesV1(engine, old);
    engine.busControl.Assign(old, 77, 0);
    engine.busControl.PublishEffect(old, 0, {}, {});
    engine.busControl.SetBypass(old, 0, false);
    EXPECT_FALSE(engine.busControl.ResetSlot(current.index, current.generation, 0));
    EXPECT_FALSE(engine.busControl.ResetSlot(old.index, old.generation, current.generation + 1));
    EXPECT_FALSE(engine.busControl.ResetSlot(current.index, current.generation, current.generation));
    EXPECT_EQ(0u, engine.busControl.OwnerIds()[current.index]);
    EXPECT_EQ(current, engine.buses.FindRef(id));
    EXPECT_EQ(VN_EFFECT_GAIN, engine.busControl.Effects().Get(current.index, 0).type);
    const auto live = engine.BusEffectRefs(current.index)[0];
    EXPECT_EQ(effect.type, live.type);
    EXPECT_EQ(effect.generation, live.generation);
    EXPECT_EQ(effect.poolIndex, live.poolIndex);
    EXPECT_TRUE(engine.BusEffectBypass(current.index, 0));
}

TEST(BusTopologySnapshot, RetirementCensusFixtureRequiresExactPendingReferenceToDrain) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 2;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
    auto install = Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&install));
    Pump(engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto index = engine->buses.FindIndex(harkentest::ObjectId(10));
    const auto generation = engine->buses.GenerationAt(index);
    auto remove = Topology(1, 2, nullptr, 0);
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&remove));
    Pump(engine);

    ASSERT_TRUE(engine->pendingStarts.Emplace(0));
    auto& pending = engine->pendingStarts[0];
    ASSERT_FALSE(pending.active);
    pending.active = true;
    pending.busIndex = index;
    pending.busGeneration = generation;
    EXPECT_EQ(0u, harken::DrainTopologyRetirementsV1(*engine));
    EXPECT_NE(0u, engine->buses.RetirementRevisionAt(index));
    pending.busGeneration = generation + 1;
    EXPECT_EQ(1u, harken::DrainTopologyRetirementsV1(*engine));
    EXPECT_EQ(0u, engine->buses.RetirementRevisionAt(index));
    pending.active = false;
    EXPECT_EQ(0u, harken::DrainTopologyRetirementsV1(*engine));
}

TEST(BusTopologySnapshot, PublishedTimelineIdentityMigratesOffRemovedSlot) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 2;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
    auto install = Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&install));
    Pump(engine);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto index = engine->buses.FindIndex(harkentest::ObjectId(10));
    const auto generation = engine->buses.GenerationAt(index);
    ASSERT_TRUE(engine->pendingStarts.Emplace(0));
    ASSERT_TRUE(engine->parkRecords.Emplace(0));
    ASSERT_TRUE(engine->voices.PrepareSlotWorkingSet(0, 1));
    ASSERT_NE(0u, engine->timelineVoiceInstallIdentities.size());
    auto& pending = engine->pendingStarts[0];
    pending.active = true;
    pending.busIndex = index;
    pending.busGeneration = generation;
    pending.voiceSends = pending.voiceSends.WithSet({true, index, -2.0f, generation, 0});
    auto& parked = engine->parkRecords[0];
    parked.active = true;
    parked.facts.busIndex = index;
    parked.facts.busGeneration = generation;
    parked.voiceSends = parked.voiceSends.WithSet({true, index, -8.0f, generation, 0});
    auto& identity = engine->timelineVoiceInstallIdentities[0];
    identity.renderHandle = 1;
    identity.busIndex = index;
    identity.busGeneration = generation;
    identity.voiceSends = identity.voiceSends.WithSet({true, index, -4.0f, generation, 0});
    auto remove = Topology(1, 2, nullptr, 0);
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&remove));
    EXPECT_EQ(0u, identity.busIndex);
    EXPECT_EQ(engine->buses.GenerationAt(0), identity.busGeneration);
    EXPECT_EQ(nullptr, identity.voiceSends.Find(0));
    EXPECT_EQ(0u, pending.busIndex);
    EXPECT_EQ(nullptr, pending.voiceSends.Find(0));
    EXPECT_EQ(0u, parked.facts.busIndex);
    EXPECT_EQ(nullptr, parked.voiceSends.Find(0));
    EXPECT_NE(0u, engine->buses.RetirementRevisionAt(index));
    EXPECT_EQ(0u, harken::DrainTopologyRetirementsV1(*engine));
    pending.active = false;
    parked.active = false;
    Pump(engine);
    EXPECT_EQ(1u, harken::DrainTopologyRetirementsV1(*engine));
    EXPECT_EQ(0u, engine->buses.RetirementRevisionAt(index));
    identity = {};
}

TEST(BusTopologySnapshot, RemovedSourceMetersRetireForPureAndReusedSlots) {
    for (const bool reuse : {false, true}) {
        SCOPED_TRACE(reuse);
        VnConfig config = MakeNullConfig(2, kBlockFrames);
        config.maxBuses = 2;
        config.topologyPlanPoolCapacity = 4;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
        auto install = Topology(0, 1, buses.data(), buses.size());
        ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&install));
        Pump(engine);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto old = engine->buses.FindRef(harkentest::ObjectId(10));
        ASSERT_TRUE(old.Valid());
        ASSERT_EQ(VN_OK, harken::InstallMeterProbe(*engine, harkentest::ObjectId(8001), harkentest::ObjectId(10),
            VN_BUS_METER_TAP_POST_EFFECTS, 0, 0));
        auto* probe = engine->meterDetectors.Find(harkentest::ObjectId(8001));
        ASSERT_NE(nullptr, probe);
        buses[0].busId = harkentest::ObjectId(20);
        auto remove = Topology(1, 2, reuse ? buses.data() : nullptr, reuse ? 1 : 0);
        ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&remove));
        EXPECT_EQ(harken::MeterSystem::State::Withdrawing, probe->state);
        EXPECT_NE(0u, probe->withdrawalLogicSequence);
        EXPECT_EQ(old.generation, probe->identity.sourceBusGeneration);
        if (reuse) {
            EXPECT_EQ(old.index, engine->buses.FindIndex(harkentest::ObjectId(20)));
            EXPECT_GT(engine->buses.GenerationAt(old.index), old.generation);
            EXPECT_EQ(0u, engine->buses.RetirementRevisionAt(old.index));
        } else {
            EXPECT_NE(0u, engine->buses.RetirementRevisionAt(old.index));
            ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(30), VN_BUS_MASTER));
            EXPECT_NE(old.index, engine->buses.FindIndex(harkentest::ObjectId(30)));
        }
        for (std::uint32_t i = 0; i < 4; ++i) {
            Pump(engine);
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        EXPECT_EQ(harken::MeterSystem::State::Retired, probe->state);
        EXPECT_EQ(0u, engine->buses.RetirementRevisionAt(old.index));
        if (!reuse) EXPECT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(20), VN_BUS_MASTER));
    }
}

TEST(BusTopologySnapshot, RefusalsDoNotAdvanceOwnerOrGraphRevision) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 6;
    config.busSendSlotsPerBus = 2;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(50), VN_BUS_MASTER));
    Pump(session.Engine());

    const VnSnapshot before = Snapshot();
    const std::uint64_t plansBefore = session.Engine()->topologyPlanCount;
    std::array conflict{Bus(harkentest::ObjectId(50), VN_BUS_MASTER)};
    VnBusTopologyDesc conflictDesc =
        Topology(0, 1, conflict.data(), conflict.size());
    EXPECT_EQ(VN_IN_USE, Vn_ApplyBusTopology(&conflictDesc));
    EXPECT_EQ(plansBefore, session.Engine()->topologyPlanCount);
    EXPECT_EQ(before.acceptedBusTopologyRevision,
              Snapshot().acceptedBusTopologyRevision);

    std::array cycleBuses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER), Bus(harkentest::ObjectId(11), harkentest::ObjectId(10))};
    std::array cycleSends{Send(harkentest::ObjectId(10), harkentest::ObjectId(11))};
    VnBusTopologyDesc cycleDesc =
        Topology(0, 1, cycleBuses.data(), cycleBuses.size(),
                 cycleSends.data(), cycleSends.size());
    EXPECT_EQ(VN_SEND_CYCLE, Vn_ApplyBusTopology(&cycleDesc));
    EXPECT_EQ(plansBefore, session.Engine()->topologyPlanCount);

    cycleSends[0] = Send(harkentest::ObjectId(11), VN_BUS_MASTER, 800.0f);
    EXPECT_EQ(VN_INVALID_ARG, Vn_ApplyBusTopology(&cycleDesc));
    EXPECT_EQ(plansBefore, session.Engine()->topologyPlanCount);
    EXPECT_EQ(before.acceptedBusTopologyRevision,
              Snapshot().acceptedBusTopologyRevision);

    cycleSends[0].levelDb = -800.0f;
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&cycleDesc));
    EXPECT_EQ(plansBefore + 1, session.Engine()->topologyPlanCount);
}

TEST(BusTopologySnapshot, RevisionAndDescriptorValidationAreDeterministic) {
    VnConfig config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 5;
    config.topologyPlanPoolCapacity = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    std::array buses{Bus(harkentest::ObjectId(10), VN_BUS_MASTER)};
    VnBusTopologyDesc desc = Topology(0, 1, buses.data(), buses.size());
    ASSERT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    const std::uint64_t plans = session.Engine()->topologyPlanCount;

    buses[0].parentId = harkentest::ObjectId(999);
    EXPECT_EQ(VN_REVISION_CONFLICT, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plans, session.Engine()->topologyPlanCount);

    desc.baseRevision = 0;
    desc.revision = 2;
    EXPECT_EQ(VN_REVISION_CONFLICT, Vn_ApplyBusTopology(&desc));

    desc.baseRevision = 1;
    buses[0].parentId = VN_BUS_MASTER;
    buses[0].structSize = 0;
    EXPECT_EQ(VN_INVALID_ARG, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(plans, session.Engine()->topologyPlanCount);
}

} // namespace

TEST(BusTopologySnapshot, SparseStorageFailureRecyclesPlanAndKeepsAcceptedGraph) {
    auto config = MakeNullConfig(2, kBlockFrames);
    config.maxBuses = 10;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    std::array<VnBusTopologyBus, 9> buses{};
    std::array<VnBusTopologySend, 8> sends{};
    for (std::size_t i = 0; i < buses.size(); ++i) buses[i] = Bus(harkentest::ObjectId(10 + i), VN_BUS_MASTER);
    for (std::size_t i = 0; i < sends.size(); ++i) sends[i] = Send(buses[0].busId, buses[i + 1].busId);
    auto desc = Topology(0, 1, buses.data(), buses.size(), sends.data(), sends.size());
    const auto plans = engine->topologyPlans.InUse();
    const auto revision = engine->acceptedBusTopologyRevision;
    const auto commands = engine->commands.PublishedHead();
    for (std::size_t failure = 1; failure <= 15; ++failure) {
        SCOPED_TRACE(failure);
        harken::detail::ArmLogicAllocFaultForTests(failure, harken::detail::LogicAllocSite::BusSendStorage);
        const auto result = Vn_ApplyBusTopology(&desc);
        harken::detail::DisarmLogicAllocFaultForTests();
        ASSERT_NE(VN_OK, result);
        EXPECT_EQ(plans, engine->topologyPlans.InUse());
        EXPECT_EQ(revision, engine->acceptedBusTopologyRevision);
        EXPECT_EQ(commands, engine->commands.PublishedHead());
        EXPECT_TRUE(engine->busSends.Empty());
        EXPECT_EQ(1u, engine->buses.BusCount());
    }
    EXPECT_EQ(VN_OK, Vn_ApplyBusTopology(&desc));
    EXPECT_EQ(8u, engine->busSends.Count());
}
