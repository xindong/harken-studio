#include "Common/ObjectIdTestSupport.h"
#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include "MonitorCaptureHubTestHooks.h"
#include "Engine.h"
#include "Common/PackFoundationFixture.h"
#include "UnitTest/CanonicalPackSetActivate.h"
#include "Common/TestUtil.h"
#include "Common/MonitorExecutionTestSupport.h"
#include "MonitorCaptureHub.h"
#include "harken/core/ActionFiringTable.h"
#include "harken/core/MonitorExecutionFact.h"
#include "MonitorRecordPack.h"
#include "harken/core/PlayableInstanceTable.h"
#include "harken/core/QueueRuntime.h"
#include "harken/core/TransitionInstancePool.h"
#include "harken/core/VariableControlRuntime.h"

#include <gtest/gtest.h>

#include "MonitorFixtureDecode.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <tuple>
#include <vector>

static_assert(sizeof(VnMonitorExecutionFactV1) == 432);
static_assert(harken::monitor::PackedRecordBytes(sizeof(VnMonitorExecutionFactV1)) == 752);
static_assert(harken::monitor::PackedRecordBytes(512) == 832);

#ifndef HARKEN_MONITOR_FIXTURE_DIR
#define HARKEN_MONITOR_FIXTURE_DIR "."
#endif

namespace {

VnMonitorSessionDesc MakeLifecycleDesc(std::uint64_t queueBytes = 65536) {
    VnMonitorSessionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask =
        VN_MONITOR_STREAM_EVENT | VN_MONITOR_STREAM_STATE;
    desc.requestedPermissionMask =
        VN_MONITOR_PERM_OBSERVE_EVENTS | VN_MONITOR_PERM_OBSERVE_STATE;
    desc.consumerQueueBytes = queueBytes;
    return desc;
}

struct PollArgs {
    std::vector<unsigned char> buffer;
    VnMonitorPollDesc desc{};
    VnMonitorPollResult result{};

    explicit PollArgs(std::uint64_t bytes = 65536)
        : buffer(static_cast<std::size_t>(bytes)) {
        desc.structSize = sizeof(desc);
        desc.buffer = buffer.data();
        desc.bufferBytes = buffer.size();
        result.structSize = sizeof(result);
    }
};

std::uint32_t ReadU32(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t ReadU64(const unsigned char* p) {
    return static_cast<std::uint64_t>(ReadU32(p)) |
           (static_cast<std::uint64_t>(ReadU32(p + 4)) << 32);
}

struct PackedRecord {
    VnObjectId stableId{};
    std::uint32_t recordKind = 0;
    std::uint32_t streamKind = 0;
    std::uint32_t entityKind = 0;
    std::uint32_t reason = 0;
    std::uint32_t eventClass = 0;
    std::uint64_t recordBytes = 0;
    std::uint64_t worldGeneration = 0;
    std::uint64_t executeFrame = 0;
    std::uint64_t instanceHandle = 0;
    std::uint64_t instanceGeneration = 0;
    std::uint64_t playableInstanceHandle = 0;
    std::uint64_t actionInstanceHandle = 0;
    std::uint64_t sourceSequence = 0;
};

std::vector<PackedRecord> ParseRecords(const PollArgs& poll) {
    std::vector<PackedRecord> out;
    const unsigned char* bytes = poll.buffer.data();
    std::uint64_t offset = 0;
    const std::uint64_t total = poll.result.bytesWritten;
    const std::uint32_t envelope = VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES;
    while (offset + envelope <= total) {
        PackedRecord rec;
        rec.recordKind = ReadU32(bytes + offset);
        rec.streamKind = ReadU32(bytes + offset + 12);
        rec.recordBytes = ReadU64(bytes + offset + 16);
        rec.sourceSequence = ReadU64(bytes + offset + 40);
        rec.worldGeneration = ReadU64(bytes + offset + 72);
        rec.executeFrame = ReadU64(bytes + offset + 128);
        rec.entityKind = ReadU32(bytes + offset + 156);
        rec.stableId = harken::ObjectIdFromBytes(
            std::span<const std::uint8_t, 16>(bytes + offset + 184, 16));
        rec.instanceHandle = ReadU64(bytes + offset + 200);
        rec.instanceGeneration = ReadU64(bytes + offset + 208);
        rec.actionInstanceHandle = ReadU64(bytes + offset + 216);
        rec.playableInstanceHandle = ReadU64(bytes + offset + 224);
        rec.reason = ReadU32(bytes + offset + 248);
        if (rec.recordBytes < envelope || offset + rec.recordBytes > total) {
            break;
        }
        if (rec.recordKind == VN_MONITOR_RECORD_EVENT &&
            rec.recordBytes >= envelope + sizeof(VnMonitorEventPayload)) {
            VnMonitorEventPayload payload{};
            std::memcpy(&payload, bytes + offset + envelope, sizeof(payload));
            rec.eventClass = payload.eventClass;
            if (rec.reason == 0) {
                rec.reason = payload.reason;
            }
        }
        out.push_back(rec);
        offset += rec.recordBytes;
    }
    return out;
}

std::uint32_t CountKind(const std::vector<PackedRecord>& records,
                        std::uint32_t recordKind, std::uint32_t eventClass,
                        std::uint32_t entityKind) {
    std::uint32_t count = 0;
    for (const PackedRecord& rec : records) {
        if (rec.recordKind == recordKind && rec.entityKind == entityKind &&
            (eventClass == 0 || rec.eventClass == eventClass)) {
            ++count;
        }
    }
    return count;
}

bool HasEnvelope(const PackedRecord& rec, std::uint64_t handle,
                 std::uint64_t generation) {
    return rec.instanceHandle == handle && rec.instanceGeneration == generation;
}

harken::QueueInstanceCreateRequest MakeQueueCreate() {
    harken::QueueInstanceCreateRequest create{};
    create.world = 7;
    create.rootInstance = 11;
    create.containerStableId = harkentest::ObjectId(13);
    create.programSemanticFingerprint = 17;
    create.childCount = 2;
    create.initial.version = 1;
    create.initial.cursor = 0;
    create.initial.currentChildOrdinal = 3;
    return create;
}

std::string FixturePath(const char* relative) {
    return std::string(HARKEN_MONITOR_FIXTURE_DIR) + "/" + relative;
}

} // namespace

TEST(MonitorObserve, LifecyclePlayableContainerEventsReachPoll) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    harken::monitor::StopDrainForTests();

    harken::PlayableInstanceTable table(4);
    const harken::PlayableInstanceHandle sound =
        table.Acquire(harken::PlayableKind::Sound, 0);
    ASSERT_NE(sound, 0u);
    harken::monitor::DrainOnceForTests();
    const harken::PlayableInstanceHandle container =
        table.Acquire(harken::PlayableKind::Container, 0);
    ASSERT_NE(container, 0u);
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(table.AdvanceLifecycle(
        sound, harken::PlayableLifecycle::LogicalComplete));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(table.AdvanceLifecycle(
        sound, harken::PlayableLifecycle::AudibleRetiring));
    harken::monitor::DrainOnceForTests();
    const std::uint64_t retiredGeneration = sound >> 32;
    ASSERT_TRUE(
        table.AdvanceLifecycle(sound, harken::PlayableLifecycle::Retired));
    harken::monitor::DrainOnceForTests();
    ASSERT_NE(0u, table.BumpScheduleEpoch(container));
    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_START,
                        VN_MONITOR_ENTITY_PLAYABLE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_START,
                        VN_MONITOR_ENTITY_CONTAINER),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT,
                        VN_MONITOR_EVENT_RESULT, VN_MONITOR_ENTITY_PLAYABLE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_STOP,
                        VN_MONITOR_ENTITY_PLAYABLE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_STATE_TOMBSTONE, 0,
                        VN_MONITOR_ENTITY_PLAYABLE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_REJECT,
                        VN_MONITOR_ENTITY_CONTAINER),
              1u);

    bool tombstoneOk = false;
    bool completeOk = false;
    for (const PackedRecord& rec : records) {
        if (rec.recordKind == VN_MONITOR_RECORD_STATE_TOMBSTONE &&
            HasEnvelope(rec, sound, retiredGeneration)) {
            tombstoneOk = true;
        }
        if (rec.recordKind == VN_MONITOR_RECORD_EVENT &&
            rec.eventClass == VN_MONITOR_EVENT_RESULT &&
            HasEnvelope(rec, sound, retiredGeneration)) {
            completeOk = true;
        }
    }
    EXPECT_TRUE(tombstoneOk);
    EXPECT_TRUE(completeOk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorObserve, ChildContentSurvivesRetirementAndSlotReuseInCapturedRecords) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();
    // This local table belongs to the synthetic world used by its metadata.
    harken::monitor::SetCurrentWorldGenerationForTests(7);
    VnMonitorSessionHandle session = 0;
    auto desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::PlayableInstanceTable table(2);
    harken::PreparedPlayableInstance parent;
    ASSERT_TRUE(table.PrepareAcquire(harken::PlayableKind::Container, 0, &parent));
    harken::PlayableRootMetadata owner{};
    owner.projectId = harkentest::ObjectId(42);
    owner.definitionKind = harken::PlayableKind::Container;
    owner.definitionStableId = harkentest::ObjectId(100);
    owner.worldGeneration = 7;
    owner.actionFiring = 99;
    ASSERT_TRUE(table.SetPreparedRootMetadata(parent, owner));
    ASSERT_TRUE(table.CommitPrepared(&parent));
    harken::monitor::DrainOnceForTests();

    std::array<std::uint64_t, 2> handles{};
    for (std::uint32_t index = 0; index < handles.size(); ++index) {
        harken::PreparedPlayableInstance child;
        ASSERT_TRUE(table.PrepareAcquire(harken::PlayableKind::Sound, parent.Handle(), &child));
        handles[index] = child.Handle();
        const harken::MonitorContentIdentity content{
            owner.projectId, harkentest::ObjectId(200 + index), 7, 300 + index, 400 + index};
        ASSERT_TRUE(table.SetPreparedContentIdentity(child, content));
        ASSERT_TRUE(table.CommitPrepared(&child));
        EXPECT_FALSE(table.SetPreparedContentIdentity(child, {}));
        harken::PlayableRootMetadata childOwner{};
        ASSERT_TRUE(table.CaptureRootMetadata(child.Handle(), &childOwner));
        EXPECT_EQ(0u, childOwner.actionFiring);
        harken::monitor::DrainOnceForTests();
        ASSERT_TRUE(table.AdvanceLifecycle(child.Handle(), harken::PlayableLifecycle::Retired));
        harken::MonitorContentIdentity retired{};
        EXPECT_FALSE(table.CaptureContentIdentity(child.Handle(), &retired));
        harken::monitor::DrainOnceForTests();
    }
    EXPECT_EQ(static_cast<std::uint32_t>(handles[0]), static_cast<std::uint32_t>(handles[1]));
    EXPECT_NE(handles[0], handles[1]);
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const auto records = ParseRecords(poll);
    for (std::uint32_t index = 0; index < handles.size(); ++index) {
        bool start = false;
        bool retired = false;
        for (const auto& record : records) {
            if (record.instanceHandle != handles[index]) continue;
            EXPECT_EQ(harkentest::ObjectId(200 + index), record.stableId);
            EXPECT_EQ(7u, record.worldGeneration);
            EXPECT_EQ(handles[index] >> 32, record.instanceGeneration);
            start |= record.recordKind == VN_MONITOR_RECORD_EVENT &&
                record.eventClass == VN_MONITOR_EVENT_START;
            retired |= record.recordKind == VN_MONITOR_RECORD_STATE_TOMBSTONE;
        }
        EXPECT_TRUE(start);
        EXPECT_TRUE(retired);
    }
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, EventSessionSealsOperationsAndOriginalDiagnostics) {
    std::vector<std::uint32_t> callbackCodes;
    auto config = harkentest::MakeNullConfig();
    config.logUserData = &callbackCodes;
    config.logCallback = [](void* context, std::uint32_t, std::uint32_t code, const char*) {
        static_cast<std::vector<std::uint32_t>*>(context)->push_back(code);
    };
    harkentest::EngineSession engine(config);
    ASSERT_EQ(VN_OK, engine.InitResult());
    ASSERT_EQ(VN_OK, Vn_Update());
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &handle));
    harken::monitor::StopDrainForTests();
    VnMonitorEventSessionStatus status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &status));
    EXPECT_EQ(VN_MONITOR_EVENT_SESSION_LIVE, status.state);
    EXPECT_NE(0u, status.monitorSessionEpoch);
    EXPECT_NE(0u, status.startedTimestampNs);

    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = harkentest::ObjectId(991337);
    VnActionFiringHandle firing = 0;
    const auto refused = Vn_PostAction(&post, &firing);
    ASSERT_NE(VN_OK, refused);
    EXPECT_EQ(0u, firing);
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    const auto timestamp = harken::LogTimestampNs();
    auto* runtime = harken::detail::ActiveEngine();
    ASSERT_NE(nullptr, runtime);
    runtime->logicLogRing.Push({VN_LOG_WARN, harken::kLogCodePackClosureRefused,
                                555, 9, timestamp});
    ASSERT_EQ(VN_OK, Vn_MonitorSealEventSession(handle));
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &status));
    EXPECT_EQ(VN_MONITOR_EVENT_SESSION_SEALED, status.state);
    ASSERT_EQ(VN_OK, Vn_StopAll(1));
    ASSERT_EQ(VN_OK, Vn_Update());
    harken::monitor::DrainOnceForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &poll.desc, &poll.result));
    std::vector<VnMonitorEventDetail> details;
    std::vector<VnMonitorDecodedRecord> legacyRecords(poll.result.recordsWritten);
    std::vector<std::uint8_t> skipped(poll.result.bytesWritten);
    auto legacyInput = poll.buffer;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;
         offset += ReadU64(legacyInput.data() + offset + 16)) {
        std::fill_n(legacyInput.data() + offset + 48, 8, 0);
    }
    const auto legacy = vn_monitor_decode_records(
        legacyInput.data(), poll.result.bytesWritten, legacyRecords.data(),
        static_cast<std::uint32_t>(legacyRecords.size()), skipped.data(), skipped.size());
    ASSERT_EQ(VN_OK, legacy.status);
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* bytes = poll.buffer.data() + offset;
        const auto size = ReadU64(bytes + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(bytes) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetail detail{};
            std::memcpy(&detail, bytes + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            details.push_back(detail);
        }
        offset += size;
    }
    ASSERT_EQ(3u, details.size());
    EXPECT_EQ(VN_MONITOR_OPERATION_POST_ACTION, details[0].code);
    EXPECT_EQ(refused, details[0].result);
    EXPECT_EQ(VN_LOG_ERROR, details[0].level);
    EXPECT_EQ(VN_MONITOR_OPERATION_STOP_ALL, details[1].code);
    EXPECT_EQ(VN_OK, details[1].result);
    EXPECT_EQ(VN_MONITOR_EVENT_CATEGORY_DIAGNOSTIC, details[2].category);
    EXPECT_EQ(harken::kLogCodePackClosureRefused, details[2].code);
    EXPECT_EQ(VN_LOG_WARN, details[2].level);
    EXPECT_EQ(timestamp, details[2].timestampNs);
    EXPECT_EQ(555u, details[2].arg0);
    EXPECT_NE(0u, details[2].textBytes);
    EXPECT_NE(callbackCodes.end(), std::find(callbackCodes.begin(), callbackCodes.end(),
                                            harken::kLogCodePackClosureRefused));
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &status));
    EXPECT_EQ(VN_MONITOR_EVENT_SESSION_DRAINED, status.state);
    EXPECT_EQ(0u, status.sourceDroppedRecords);
    EXPECT_EQ(0u, status.deliveryDroppedRecords);
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    EXPECT_EQ(VN_MONITOR_STALE_SESSION, Vn_MonitorGetEventSessionStatus(handle, &status));
}

TEST(MonitorObserve, EventDetailRetainsPlayableIdentityThroughRetirementAndReuse) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &session));
    harken::monitor::StopDrainForTests();
    harken::PlayableInstanceTable table(1);
    for (const auto world : {7u, 8u}) {
        harken::PreparedPlayableInstance prepared;
        ASSERT_TRUE(table.PrepareAcquire(harken::PlayableKind::Sound, 0, &prepared));
        harken::PlayableRootMetadata identity;
        identity.projectId = VnObjectId{world, 37};
        identity.definitionStableId = harkentest::ObjectId(21);
        identity.programSemanticFingerprint = world * 11;
        identity.worldGeneration = world;
        identity.actionFiring = world * 13;
        ASSERT_TRUE(table.SetPreparedRootMetadata(prepared, identity));
        ASSERT_TRUE(table.CommitPrepared(&prepared));
        ASSERT_NE(0u, table.BumpScheduleEpoch(prepared.Handle()));
        ASSERT_TRUE(table.AdvanceLifecycle(prepared.Handle(), harken::PlayableLifecycle::LogicalComplete));
        ASSERT_TRUE(table.AdvanceLifecycle(prepared.Handle(), harken::PlayableLifecycle::Retired));
        harken::monitor::DrainOnceForTests();
        PollArgs poll;
        ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
        std::uint32_t count = 0;
        for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
            const auto* bytes = poll.buffer.data() + offset;
            const auto size = ReadU64(bytes + 16);
            ASSERT_GT(size, 0u);
            if (ReadU32(bytes) == VN_MONITOR_RECORD_EVENT_DETAIL) {
                EXPECT_EQ(ReadU32(bytes + 4), 2u);
                EXPECT_EQ(ReadU64(bytes + 72), world);
                EXPECT_EQ(ReadU64(bytes + 160), identity.programSemanticFingerprint);
                EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(bytes + 184, 16)), identity.definitionStableId);
                EXPECT_EQ(ReadU64(bytes + 216), identity.actionFiring);
                EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(
                    bytes + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES + 248, 16)), identity.projectId);
                ++count;
            }
            offset += size;
        }
        EXPECT_EQ(count, 4u);
    }
    harken::monitor::StartDrainForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, DiagnosticsRetainProducerProjectAcrossWorldReplacement) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    auto* runtime = engine.Engine();
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &session));
    harken::monitor::StopDrainForTests();
    const VnObjectId projectA{1, 99};
    const VnObjectId projectB{2, 99};
    const VnObjectId objectId{3, 99};
    harken::ContainerWorldInstallViewV1 world{};
    const auto install = [&](VnObjectId projectId) {
        world.identity.projectId = projectId;
        world.identity.runtimeSemanticFingerprint = harken::ComputeCurrentWorldFingerprintV5(world);
        return harken::InstallContainerWorldV1(*runtime, world).status;
    };
    ASSERT_EQ(harken::WorldInstallStatus::Ok, install(projectA));
    const auto timestamp = harken::LogTimestampNs();
    runtime->logicLogRing.Push({VN_LOG_WARN, harken::kLogCodePackClosureRefused,
        0, 9, timestamp, objectId, runtime->CurrentProjectId()});
    ASSERT_EQ(harken::WorldInstallStatus::Ok, install(projectB));
    ASSERT_EQ(VN_OK, Vn_Update());
    harken::monitor::DrainOnceForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    std::uint32_t count = 0;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* bytes = poll.buffer.data() + offset;
        const auto size = ReadU64(bytes + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(bytes) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, bytes + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            ASSERT_EQ(detail.category, VN_MONITOR_EVENT_CATEGORY_DIAGNOSTIC);
            EXPECT_EQ(harken::ObjectIdFromBytes(detail.projectGuid), projectA);
            EXPECT_EQ(detail.timestampNs, timestamp);
            EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(bytes + 184, 16)), objectId);
            ++count;
        }
        offset += size;
    }
    EXPECT_EQ(count, 1u);
    harken::monitor::StartDrainForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, EffectEventsRetainIdentityAndExcludeUnpublishedReservations) {
    auto config = harkentest::MakeNullConfig();
    config.gainEffectPoolCapacity = 1;
    harkentest::EngineSession engine(config);
    ASSERT_EQ(VN_OK, engine.InitResult());
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &session));
    harken::monitor::StopDrainForTests();
    auto& pool = engine.Engine()->effectBank;
    const harken::EffectObjectIdentity identity{{0x19, 0x37}, {0x23, 0x41}};
    const auto canceled = pool.AcquirePrepared(VN_EFFECT_GAIN, identity);
    ASSERT_NE(canceled.type, harken::kEffectTypeNone);
    ASSERT_TRUE(pool.CancelPrepared(canceled));
    const auto rolledBack = pool.AcquirePrepared(VN_EFFECT_GAIN, identity);
    ASSERT_TRUE(pool.CommitPrepared(rolledBack));
    pool.Recycle(rolledBack);
    const auto installed = pool.AcquirePrepared(VN_EFFECT_GAIN, identity);
    ASSERT_TRUE(pool.CommitPrepared(installed));
    pool.PublishInstalled(installed);
    pool.PublishInstalled(installed);
    pool.Recycle(installed);
    const auto reused = pool.Acquire(VN_EFFECT_GAIN, {{0x29, 0x37}, {0x31, 0x41}});
    pool.Recycle(reused);
    harken::monitor::DrainOnceForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    std::vector<std::uint32_t> codes;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* bytes = poll.buffer.data() + offset;
        const auto size = ReadU64(bytes + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(bytes) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, bytes + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            EXPECT_EQ(detail.category, VN_MONITOR_EVENT_CATEGORY_LIFECYCLE);
            EXPECT_EQ(harken::ObjectIdFromBytes(detail.projectGuid), identity.projectId);
            EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(bytes + 184, 16)), identity.effectId);
            EXPECT_EQ(ReadU64(bytes + 208), installed.generation);
            codes.push_back(detail.code);
        }
        offset += size;
    }
    EXPECT_EQ(codes, (std::vector<std::uint32_t>{VN_MONITOR_LIFECYCLE_EFFECT_INSTALLED,
        VN_MONITOR_LIFECYCLE_EFFECT_RELEASED}));
    harken::monitor::StartDrainForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, ActivatedInitRetainsProjectIdentityWhenOrdinaryUnloadRefuses) {
    using namespace harkentest::packfoundation;
    const VnObjectId projectId{0x23, 0x41};
    const VnObjectId objectId{0x19, 0x37};
    std::uint64_t bodyBytes = 0;
    auto partition = PartitionPayload(kInitPackStableId, 1, 0, 0, &bodyBytes, 64, projectId);
    ImageBuilder builder(HK_PACK_KIND_INIT);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
        RequirementPayload(kInitPackStableId, 1, 1, 0, bodyBytes));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, kInitPackStableId,
        std::move(partition));
    AppendNeutralMasterSnapshot(&builder);
    auto bytes = builder.Build();
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    EXPECT_TRUE(harken::IsNull(engine.Engine()->CurrentProjectId()));
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &session));
    harken::monitor::StopDrainForTests();
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
    member.providerUserData = &bytes;
    member.provide = [](void* data, std::uint64_t, const char*, std::uint32_t,
                        std::uint64_t, VnPackByteSpan* out) -> VnResult {
        const auto& source = *static_cast<const std::vector<std::uint8_t>*>(data);
        out->structSize = sizeof(*out);
        out->bytes = source.data();
        out->byteCount = source.size();
        return VN_OK;
    };
    member.release = [](void*, std::uint64_t, VnPackByteSpan) {};
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    EXPECT_EQ(projectId, engine.Engine()->CurrentProjectId());
    const auto published = engine.Engine()->packComposition.PublishedHandle();
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE, Vn_UnloadPack(report.initHandle));
    EXPECT_EQ(published.get(), engine.Engine()->packComposition.Published());
    EXPECT_EQ(projectId, engine.Engine()->CurrentProjectId());
    const auto timestamp = harken::LogTimestampNs();
    engine.Engine()->logicLogRing.Push({VN_LOG_WARN, harken::kLogCodePackClosureRefused,
        0, 9, timestamp, objectId, engine.Engine()->CurrentProjectId()});
    ASSERT_EQ(VN_OK, Vn_Update());
    harken::monitor::DrainOnceForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    std::uint32_t captured = 0;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* record = poll.buffer.data() + offset;
        const auto size = ReadU64(record + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(record) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, record + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            if (detail.category == VN_MONITOR_EVENT_CATEGORY_DIAGNOSTIC &&
                detail.timestampNs == timestamp) {
                EXPECT_EQ(projectId, harken::ObjectIdFromBytes(detail.projectGuid));
                EXPECT_EQ(objectId, harken::ObjectIdFromBytes(
                    std::span<const std::uint8_t, 16>(record + 184, 16)));
                ++captured;
            }
        }
        offset += size;
    }
    EXPECT_EQ(1u, captured);
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = report.resultSetRevision;
    unload.unloadRevision = report.resultSetRevision + 1;
    EXPECT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    harken::monitor::StartDrainForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LegacyResidentMasterEffectRetainsIdentityAndPackOwnership) {
    using namespace harkentest::packfoundation;
    const VnObjectId projectId{0x23, 0x41};
    const VnObjectId effectId{0x19, 0x37};
    const VnObjectId masterId{0x4d4153544552, 1};
    EXPECT_EQ(0u, harken::CanonicalSnapshotPackedBusIdV1(masterId));
    ImageBuilder builder(HK_PACK_KIND_RESIDENT);
    harken::PackBusEntry master{};
    master.busId = masterId;
    master.parentBusId = VN_BUS_MASTER;
    std::vector<std::uint8_t> masterBytes(harken::kPackBytes<HkPackBus>);
    harken::SerializePackRow<HkPackBus>(master, masterBytes.data());
    builder.AddEntry(HK_PACK_ENTRY_KIND_BUS, masterId, std::move(masterBytes),
        HK_PACK_BUS_VINTAGE);
    harken::PackBusEffectEntry effect{};
    effect.busId = masterId;
    effect.effectId = effectId;
    effect.effectType = VN_EFFECT_GAIN;
    effect.descriptorVintage = 2;
    effect.faderPointGuard = 8;
    effect.paramCount = 1;
    effect.paramBytes = sizeof(float);
    std::vector<std::uint8_t> effectBytes(harken::kPackBytes<HkPackBusEffect>);
    harken::SerializePackRow<HkPackBusEffect>(effect, effectBytes.data());
    builder.AddEntry(HK_PACK_ENTRY_KIND_BUS_EFFECT, 0, std::move(effectBytes));
    auto bytes = builder.Build();
    auto config = harkentest::MakeNullConfig();
    config.gainEffectPoolCapacity = 1;
    harkentest::EngineSession engine(config);
    ASSERT_EQ(VN_OK, engine.InitResult());
    EXPECT_TRUE(harken::IsNull(engine.Engine()->CurrentProjectId()));
    harken::ContainerWorldInstallViewV1 world{};
    world.identity.projectId = projectId;
    world.identity.runtimeSemanticFingerprint = harken::ComputeCurrentWorldFingerprintV5(world);
    ASSERT_EQ(harken::WorldInstallStatus::Ok,
              harken::InstallContainerWorldV1(*engine.Engine(), world).status);
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle session = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &session));
    harken::monitor::StopDrainForTests();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "monitor-lifecycle";
    std::filesystem::create_directories(directory);
    const auto path = directory / "legacy-resident-master-effect.pack";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(output.good());
    }
    const auto utf8Path = path.string();
    VnPackDesc load{};
    load.structSize = sizeof(load);
    load.utf8Path = utf8Path.c_str();
    VnPackHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_LoadPack(&load, &handle));
    EXPECT_EQ(engine.Engine()->CurrentProjectId(), projectId);
    const auto masterIndex = engine.Engine()->buses.FindIndex(masterId);
    ASSERT_NE(masterIndex, harken::kInvalidBusIndex);
    EXPECT_NE(masterIndex, engine.Engine()->buses.FindIndex(VN_BUS_MASTER));
    EXPECT_EQ(engine.Engine()->buses.ParentOf(masterIndex), 0u);
    EXPECT_EQ(engine.Engine()->busControl.Effects().Get(masterIndex, 0).owner, handle);
    EXPECT_EQ(engine.Engine()->busControl.Effects().Get(0, 0).owner, 0u);
    harken::monitor::DrainOnceForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    std::uint32_t installed = 0;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* record = poll.buffer.data() + offset;
        const auto size = ReadU64(record + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(record) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, record + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            if (detail.category == VN_MONITOR_EVENT_CATEGORY_LIFECYCLE &&
                detail.code == VN_MONITOR_LIFECYCLE_EFFECT_INSTALLED) {
                EXPECT_TRUE(harken::IsNull(harken::ObjectIdFromBytes(detail.projectGuid)));
                EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(record + 184, 16)), effectId);
                ++installed;
            }
        }
        offset += size;
    }
    EXPECT_EQ(installed, 1u);
    const VnObjectId foreignChild{0x4d4153544552, 2};
    ASSERT_EQ(VN_OK, Vn_CreateBus(foreignChild, masterId));
    engine.Engine()->nullBackend.Pump(4);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(VN_IN_USE, Vn_UnloadPack(handle));
    EXPECT_EQ(masterIndex, engine.Engine()->buses.FindIndex(masterId));
    EXPECT_EQ(handle, engine.Engine()->busControl.Effects().Get(masterIndex, 0).owner);
    harken::monitor::DrainOnceForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* record = poll.buffer.data() + offset;
        const auto size = ReadU64(record + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(record) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, record + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            EXPECT_FALSE(detail.category == VN_MONITOR_EVENT_CATEGORY_LIFECYCLE &&
                         detail.code == VN_MONITOR_LIFECYCLE_EFFECT_RELEASED);
        }
        offset += size;
    }
    ASSERT_EQ(VN_OK, Vn_DestroyBus(foreignChild));
    engine.Engine()->nullBackend.Pump(4);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, Vn_UnloadPack(handle));
    engine.Engine()->nullBackend.Pump(4);
    ASSERT_EQ(VN_OK, Vn_Update());
    engine.Engine()->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    harken::monitor::DrainOnceForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    std::uint32_t released = 0;
    for (std::uint64_t offset = 0; offset < poll.result.bytesWritten;) {
        const auto* record = poll.buffer.data() + offset;
        const auto size = ReadU64(record + 16);
        ASSERT_GT(size, 0u);
        if (ReadU32(record) == VN_MONITOR_RECORD_EVENT_DETAIL) {
            VnMonitorEventDetailV2 detail{};
            std::memcpy(&detail, record + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES, sizeof(detail));
            if (detail.category == VN_MONITOR_EVENT_CATEGORY_LIFECYCLE &&
                detail.code == VN_MONITOR_LIFECYCLE_EFFECT_RELEASED) {
                EXPECT_TRUE(harken::IsNull(harken::ObjectIdFromBytes(detail.projectGuid)));
                EXPECT_EQ(harken::ObjectIdFromBytes(std::span<const std::uint8_t, 16>(record + 184, 16)), effectId);
                ++released;
            }
        }
        offset += size;
    }
    EXPECT_EQ(released, 1u);
    EXPECT_EQ(engine.Engine()->buses.FindIndex(masterId), harken::kInvalidBusIndex);
    EXPECT_EQ(engine.Engine()->busControl.Effects().Get(masterIndex, 0).owner, 0u);
    EXPECT_EQ(engine.Engine()->buses.FindIndex(VN_BUS_MASTER), 0u);
    EXPECT_EQ(engine.Engine()->busControl.Effects().Get(0, 0).owner, 0u);
    harken::monitor::StartDrainForTests();
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, EventSessionReportsConsumerLossWithoutLogCallback) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    ASSERT_EQ(VN_OK, Vn_Update());
    auto desc = MakeLifecycleDesc(1);
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &handle));
    harken::monitor::StopDrainForTests();
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    harken::detail::ActiveEngine()->logicLogRing.Push({VN_LOG_ERROR, 123, 1, 2});
    ASSERT_EQ(VN_OK, Vn_MonitorSealEventSession(handle));
    ASSERT_EQ(VN_OK, Vn_Update());
    harken::monitor::DrainOnceForTests();
    VnMonitorEventSessionStatus status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &status));
    EXPECT_EQ(VN_MONITOR_EVENT_SESSION_DRAINED, status.state);
    EXPECT_EQ(2u, status.deliveryDroppedRecords);
    EXPECT_EQ(0u, status.sourceDroppedRecords);
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorObserve, EventSessionReportsProducerLossAtStopBoundary) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    ASSERT_EQ(VN_OK, Vn_Update());
    auto desc = MakeLifecycleDesc();
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(&desc, &handle));
    harken::monitor::StopDrainForTests();
    ASSERT_TRUE(harken::monitor::FillLogicRingForTests());
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    ASSERT_EQ(VN_OK, Vn_MonitorSealEventSession(handle));
    harken::monitor::DrainOnceForTests();
    VnMonitorEventSessionStatus status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &status));
    EXPECT_EQ(VN_MONITOR_EVENT_SESSION_DRAINED, status.state);
    EXPECT_EQ(1u, status.sourceDroppedRecords);
    EXPECT_EQ(0u, status.deliveryDroppedRecords);
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorObserve, LifecycleActionQueueTransitionProducerPath) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    harken::ActionFiringStepResult pending{};
    pending.state = harken::ActionStepState::Pending;
    pending.authoredEventIndex = 0;

    harken::PreparedActionFiring accepted{};
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(41), 7, 1, &accepted));
    ASSERT_TRUE(actions.SetPreparedStep(accepted, 0, pending));
    ASSERT_TRUE(actions.Commit(&accepted, 99));
    harken::monitor::DrainOnceForTests();

    harken::PreparedActionFiring stopping{};
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(42), 7, 1, &stopping));
    const harken::ActionFiringHandle stopHandle = stopping.Handle();
    ASSERT_TRUE(actions.SetPreparedStep(stopping, 0, pending));
    ASSERT_TRUE(actions.Commit(&stopping, 100));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(actions.AddLivePlayableCount(stopHandle, 1));
    ASSERT_TRUE(actions.MarkStopping(
        stopHandle, harken::ActionTerminalReason::StopRequested));
    harken::monitor::DrainOnceForTests();

    harken::PreparedActionFiring rejected{};
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(43), 7, 1, &rejected));
    const harken::ActionFiringHandle rejectHandle = rejected.Handle();
    ASSERT_TRUE(actions.SetPreparedStep(rejected, 0, pending));
    ASSERT_TRUE(actions.Commit(&rejected, 101));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(actions.MarkTerminal(
        rejectHandle, harken::ActionFiringOutcome::Cancelled,
        harken::ActionTerminalReason::StopRequested));
    harken::monitor::DrainOnceForTests();

    harken::QueueInstanceTable queues(2);
    harken::QueueInstanceToken queue{};
    ASSERT_TRUE(queues.Acquire(MakeQueueCreate(), &queue));
    harken::EffectiveQueueState next{};
    next.version = 2;
    next.cursor = 1;
    next.currentChildOrdinal = 5;
    ASSERT_TRUE(queues.AdvanceAfterSignalCompletion(queue, 1, next));
    harken::monitor::DrainOnceForTests();
    EXPECT_FALSE(queues.AdvanceAfterSignalCompletion(queue, 1, next));
    harken::EffectiveQueueState effective{};
    ASSERT_TRUE(queues.ResolveEffective(queue, &effective));
    EXPECT_EQ(1u, effective.cursor);

    harken::QueueInstanceCreateRequest failCreate = MakeQueueCreate();
    failCreate.rootInstance = 12;
    harken::QueueInstanceToken failed{};
    ASSERT_TRUE(queues.Acquire(failCreate, &failed));
    harken::EffectiveQueueState failedCursor{};
    ASSERT_TRUE(queues.ResolveEffective(failed, &failedCursor));
    EXPECT_EQ(
        harken::QueueFailureDisposition::NewlyFailed,
        queues.FailContainerBeforeConditional(
            failed, harken::QueueFailureReason::WorldReplaced, 41));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(queues.ResolveEffective(failed, &failedCursor));
    EXPECT_EQ(0u, failedCursor.cursor);

    harken::TransitionInstancePool pool(1);
    harken::TransitionInstanceToken token{};
    ASSERT_TRUE(pool.Acquire({128, 1}, &token));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(pool.InvalidateReady(token));
    ASSERT_TRUE(pool.BeginRetire(token, 41));
    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_ACCEPT,
                        VN_MONITOR_ENTITY_ACTION),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_STOP,
                        VN_MONITOR_ENTITY_ACTION),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_REJECT,
                        VN_MONITOR_ENTITY_ACTION),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_QUEUE,
                        VN_MONITOR_ENTITY_QUEUE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_REJECT,
                        VN_MONITOR_ENTITY_QUEUE),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_START,
                        VN_MONITOR_ENTITY_TRANSITION),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_STOP,
                        VN_MONITOR_ENTITY_TRANSITION),
              1u);
    EXPECT_EQ(1u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_QUEUE, VN_MONITOR_ENTITY_QUEUE));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleDuplicateAndOutOfOrderDoNotAdvanceQueueTwice) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::QueueInstanceTable queues(1);
    harken::QueueInstanceToken queue{};
    ASSERT_TRUE(queues.Acquire(MakeQueueCreate(), &queue));
    harken::EffectiveQueueState next{};
    next.version = 2;
    next.cursor = 1;
    next.currentChildOrdinal = 5;
    ASSERT_TRUE(queues.AdvanceAfterSignalCompletion(queue, 1, next));
    harken::monitor::DrainOnceForTests();
    EXPECT_FALSE(queues.AdvanceAfterSignalCompletion(queue, 1, next));
    harken::EffectiveQueueState later{};
    later.version = 3;
    later.cursor = 0;
    later.currentChildOrdinal = 3;
    EXPECT_FALSE(queues.AdvanceAfterSignalCompletion(queue, 1, later));
    ASSERT_TRUE(queues.AdvanceAfterSignalCompletion(queue, 2, later));
    harken::monitor::DrainOnceForTests();
    harken::EffectiveQueueState effective{};
    ASSERT_TRUE(queues.ResolveEffective(queue, &effective));
    EXPECT_EQ(3u, effective.version);
    EXPECT_EQ(0u, effective.cursor);

    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    EXPECT_EQ(2u, CountKind(ParseRecords(poll), VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_QUEUE, VN_MONITOR_ENTITY_QUEUE));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleVariableControlPublishesZeroRows) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::VariableControlInstanceTable table(1);
    harken::VariableControlInstanceCreateRequest request{};
    request.world = 7;
    request.rootInstance = 11;
    request.containerStableId = harkentest::ObjectId(13);
    request.programSemanticFingerprint = 17;
    harken::VariableControlInstanceToken token{};
    ASSERT_EQ(harken::VariableControlInstanceStatus::Ok,
              table.Acquire(request, &token));

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    for (const PackedRecord& rec : records) {
        const bool dspGap =
            rec.recordKind == VN_MONITOR_RECORD_EVENT &&
            rec.eventClass == VN_MONITOR_EVENT_DROP &&
            rec.entityKind == VN_MONITOR_ENTITY_NONE &&
            rec.reason == VN_ACTION_TERMINAL_CAPABILITY_UNAVAILABLE;
        EXPECT_TRUE(dspGap);
    }
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleNoProducerLeavesQueueCursorUntouched) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::QueueInstanceTable queues(1);
    harken::QueueInstanceToken queue{};
    ASSERT_TRUE(queues.Acquire(MakeQueueCreate(), &queue));
    harken::EffectiveQueueState effective{};
    ASSERT_TRUE(queues.ResolveEffective(queue, &effective));
    EXPECT_EQ(0u, effective.cursor);

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    EXPECT_EQ(0u, CountKind(ParseRecords(poll), VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_QUEUE, VN_MONITOR_ENTITY_QUEUE));
    ASSERT_TRUE(queues.ResolveEffective(queue, &effective));
    EXPECT_EQ(0u, effective.cursor);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorActionActivity, ChildResultsRetainIndependentIdentityAndTerminalOrdering) {
    using namespace harken;
    using namespace harkentest::monitor;
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnEmitterHandle emitter = 0;
    ASSERT_EQ(VN_OK, Vn_CreateEmitter(&emitter));
    const auto session = OpenActivityEvents();
    const MonitorRequestContext request{{harken::monitor::ExecutionEngineInstance(), 501},
        MonitorRequestOrigin::NativeAPI, VN_MONITOR_OPERATION_POST_ACTION};
    const auto origin = engine.Engine()->monitorEmitters.CaptureOrigin(emitter);
    ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    PreparedActionFiring root, child;
    const auto project = harkentest::ObjectId(100);
    const auto owner = ActionFiringOwnerStamp::DirectWorld(7, project);
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(101), owner, 2, &root, request, origin));
    ASSERT_TRUE(actions.PrepareChild(root, harkentest::ObjectId(102), owner, 1, &child));
    ActionFiringStepResult post;
    post.monitorExecutionOnCommit = true;
    post.state = ActionStepState::Active;
    post.opcode = static_cast<std::uint32_t>(ActionOpcodeV1::PostAction);
    post.targetKind = static_cast<std::uint32_t>(ActionTargetKindV1::Action);
    post.targetStableId = harkentest::ObjectId(102);
    post.childFiring = child.Handle();
    ASSERT_TRUE(actions.SetPreparedStep(root, 0, post));
    ActionFiringStepResult immediate;
    immediate.monitorExecutionOnCommit = true;
    immediate.state = ActionStepState::Succeeded;
    immediate.opcode = static_cast<std::uint32_t>(ActionOpcodeV1::SetVariable);
    immediate.targetKind = static_cast<std::uint32_t>(ActionTargetKindV1::Variable);
    immediate.targetStableId = harkentest::ObjectId(103);
    immediate.authoredEventIndex = 1;
    immediate.executionOrdinal = 1;
    ASSERT_TRUE(actions.SetPreparedStep(root, 1, immediate));
    ActionFiringStepResult delayed = immediate;
    delayed.monitorExecutionOnCommit = false;
    delayed.state = ActionStepState::AwaitingMaterialization;
    delayed.targetStableId = harkentest::ObjectId(104);
    delayed.authoredEventIndex = 0;
    delayed.executionOrdinal = 2;
    ASSERT_TRUE(actions.SetPreparedStep(child, 0, delayed));
    ASSERT_TRUE(actions.CommitTree(&root, 99));
    auto records = ReadActivityEvents(session);
    for (const auto& record : records)
        EXPECT_NE(VN_MONITOR_FACT_ACTION_TERMINAL, record.fact.fact.factKind);
    actions.ObserveStepExecution(child.Handle(), 0);
    actions.ObserveStepExecution(child.Handle(), 0);
    delayed.state = ActionStepState::Failed;
    delayed.result = VN_INVALID_ARG;
    delayed.terminalReason = ActionTerminalReason::RuntimeError;
    ASSERT_TRUE(actions.TransitionStep(child.Handle(), 0, ActionStepState::AwaitingMaterialization, delayed));
    const auto completed = ReadActivityEvents(session);
    records.insert(records.end(), completed.begin(), completed.end());
    std::set<std::uint64_t> accepted, terminal;
    std::set<std::pair<std::uint64_t, std::uint32_t>> steps;
    for (const auto& record : records) {
        const auto& fact = record.fact.fact;
        const auto& activity = record.fact.activity;
        if (fact.factKind != VN_MONITOR_FACT_ACTION_ACCEPTED &&
            fact.factKind != VN_MONITOR_FACT_ACTION_TERMINAL &&
            fact.factKind != VN_MONITOR_FACT_STEP_EXECUTED) continue;
        EXPECT_EQ(request.key.sequence, fact.playbackRequest.sequence);
        EXPECT_EQ(emitter, fact.originEmitter);
        EXPECT_EQ(project, fact.projectId);
        EXPECT_EQ(root.Handle(), fact.root);
        const auto handle = record.header.instanceHandle;
        if (fact.factKind == VN_MONITOR_FACT_ACTION_ACCEPTED) {
            EXPECT_TRUE(accepted.insert(handle).second);
        } else if (fact.factKind == VN_MONITOR_FACT_ACTION_TERMINAL) {
            EXPECT_TRUE(accepted.contains(handle));
            EXPECT_TRUE(terminal.insert(handle).second);
            EXPECT_EQ(VN_INVALID_ARG, fact.result);
            EXPECT_EQ(VN_MONITOR_TERMINAL_FAILURE, fact.terminalKind);
            EXPECT_EQ(handle == root.Handle()
                ? static_cast<std::uint32_t>(ActionFiringOutcome::SucceededWithStepFailure)
                : static_cast<std::uint32_t>(ActionFiringOutcome::Failed), activity.actionOutcome);
        } else {
            EXPECT_TRUE(accepted.contains(handle));
            EXPECT_TRUE(steps.emplace(handle, activity.stepIndex).second);
            if (activity.stepOpcode == static_cast<std::uint32_t>(ActionOpcodeV1::SetVariable)) {
                EXPECT_EQ(handle == root.Handle() ? immediate.targetStableId : delayed.targetStableId,
                    activity.stepTargetId);
                EXPECT_EQ(handle == root.Handle() ? 1u : 2u, activity.stepExecutionOrdinal);
            }
        }
    }
    EXPECT_EQ(2u, accepted.size());
    EXPECT_EQ(2u, terminal.size());
    EXPECT_EQ(3u, steps.size());
    ASSERT_TRUE(actions.MarkStopping(root.Handle(), ActionTerminalReason::StopRequested));
    EXPECT_TRUE(ReadActivityEvents(session).empty());
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorActionActivity, TerminalWaitsForPlayableRetirementAndKeepsOriginalRequest) {
    using namespace harken;
    using namespace harkentest::monitor;
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    const auto session = OpenActivityEvents();
    for (const bool stop : {false, true}) {
        ActionFiringTable actions;
        ASSERT_TRUE(actions.Reset());
        const MonitorRequestContext request{{harken::monitor::ExecutionEngineInstance(), stop ? 602u : 601u},
            MonitorRequestOrigin::NativeAPI, VN_MONITOR_OPERATION_POST_ACTION};
        PreparedActionFiring prepared;
        ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(110), 7, 1, &prepared, request));
        ActionFiringStepResult play;
        play.monitorExecutionOnCommit = true;
        play.state = ActionStepState::Active;
        play.opcode = static_cast<std::uint32_t>(ActionOpcodeV1::Play);
        play.targetStableId = harkentest::ObjectId(111);
        play.producedPlayableInstance = UINT64_C(1) << 32;
        ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, play));
        ASSERT_TRUE(actions.Commit(&prepared, 101));
        ASSERT_TRUE(actions.AddLivePlayableCount(prepared.Handle(), 1));
        MonitorControlCause cause;
        cause.request = {{request.key.engineInstance, 603}, MonitorRequestOrigin::NativeAPI,
            VN_MONITOR_OPERATION_STOP_ALL};
        if (stop) ASSERT_TRUE(actions.MarkStopping(prepared.Handle(), ActionTerminalReason::StopRequested, cause));
        auto records = ReadActivityEvents(session);
        for (const auto& record : records)
            EXPECT_NE(VN_MONITOR_FACT_ACTION_TERMINAL, record.fact.fact.factKind);
        ASSERT_TRUE(actions.CompletePlayable(prepared.Handle(), 0, 0,
            stop ? ActionTerminalReason::StopRequested : ActionTerminalReason::Natural));
        const auto completed = ReadActivityEvents(session);
        records.insert(records.end(), completed.begin(), completed.end());
        std::uint32_t terminalCount = 0;
        std::uint32_t stepCount = 0;
        for (const auto& record : records) {
            if (record.fact.fact.factKind == VN_MONITOR_FACT_STEP_EXECUTED) ++stepCount;
            if (record.fact.fact.factKind != VN_MONITOR_FACT_ACTION_TERMINAL) continue;
            ++terminalCount;
            EXPECT_EQ(request.key.sequence, record.fact.fact.playbackRequest.sequence);
            EXPECT_EQ(stop ? VN_MONITOR_TERMINAL_REQUESTED_STOP : VN_MONITOR_TERMINAL_NATURAL_COMPLETION,
                record.fact.fact.terminalKind);
            EXPECT_EQ(stop ? cause.request.key.sequence : 0, record.fact.fact.controlRequest.sequence);
        }
        EXPECT_EQ(1u, terminalCount);
        EXPECT_EQ(1u, stepCount);
        EXPECT_FALSE(actions.CompletePlayable(prepared.Handle(), 0, 0, ActionTerminalReason::Natural));
        EXPECT_TRUE(ReadActivityEvents(session).empty());
    }
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorActionActivity, DeferredExecutionAndActionHaveSeparateCompletionBoundaries) {
    using namespace harken;
    using namespace harkentest::monitor;
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    const auto session = OpenActivityEvents();
    ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    PreparedActionFiring prepared;
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(120), 7, 1, &prepared));
    ActionFiringStepResult step;
    step.state = ActionStepState::AwaitingMaterialization;
    step.opcode = static_cast<std::uint32_t>(ActionOpcodeV1::SetVariable);
    step.targetKind = static_cast<std::uint32_t>(ActionTargetKindV1::Variable);
    step.targetStableId = harkentest::ObjectId(121);
    ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, step));
    ASSERT_TRUE(actions.AcquireDeferred(prepared.Handle()));
    ASSERT_TRUE(actions.Commit(&prepared, 102));
    ReadActivityEvents(session);
    actions.ObserveStepExecution(prepared.Handle(), 0);
    step.state = ActionStepState::Succeeded;
    ASSERT_TRUE(actions.TransitionStep(prepared.Handle(), 0, ActionStepState::AwaitingMaterialization, step));
    const auto executed = ReadActivityEvents(session);
    ASSERT_EQ(1u, executed.size());
    EXPECT_EQ(VN_MONITOR_FACT_STEP_EXECUTED, executed.front().fact.fact.factKind);
    ASSERT_TRUE(actions.ReleaseDeferred(prepared.Handle()));
    const auto completed = ReadActivityEvents(session);
    std::uint32_t terminals = 0;
    for (const auto& record : completed) {
        EXPECT_NE(VN_MONITOR_FACT_STEP_EXECUTED, record.fact.fact.factKind);
        if (record.fact.fact.factKind == VN_MONITOR_FACT_ACTION_TERMINAL) ++terminals;
    }
    EXPECT_EQ(1u, terminals);
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorActionActivity, LargeActionStepsPublishOnceAcrossUpdatesAndRowReuse) {
    using namespace harken;
    using namespace harkentest::monitor;
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    const auto session = OpenActivityEvents();
    ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    const std::set<std::uint32_t> indices{0, 63, 64, 127, 128, 9999};
    for (std::uint32_t reuse = 0; reuse < 2; ++reuse) {
        PreparedActionFiring prepared;
        ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(125), 7, 10000, &prepared));
        for (const auto index : indices) {
            ActionFiringStepResult step;
            step.authoredEventIndex = index;
            step.executionOrdinal = index;
            step.state = ActionStepState::Active;
            step.monitorExecutionOnCommit = true;
            ASSERT_TRUE(actions.SetPreparedStep(prepared, index, step));
        }
        ASSERT_TRUE(actions.Commit(&prepared, 102 + reuse));
        for (const auto index : indices) {
            ActionFiringStepResult step;
            ASSERT_TRUE(actions.CaptureStep(prepared.Handle(), index, &step));
            ASSERT_TRUE(actions.UpdateStep(prepared.Handle(), index, step));
            actions.ObserveStepExecution(prepared.Handle(), index);
        }
        std::set<std::uint32_t> observed;
        for (const auto& record : ReadActivityEvents(session)) {
            if (record.fact.fact.factKind != VN_MONITOR_FACT_STEP_EXECUTED) continue;
            EXPECT_EQ(prepared.Handle(), record.header.instanceHandle);
            EXPECT_TRUE(observed.insert(record.fact.activity.stepIndex).second);
        }
        EXPECT_EQ(indices, observed);
        ASSERT_TRUE(actions.MarkTerminal(prepared.Handle()));
        ASSERT_TRUE(actions.ReleaseRoot(prepared.Handle()));
        ReadActivityEvents(session);
    }
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorActionActivity, AbandonedPreparationAndUntriggeredCancellationDoNotExecuteSteps) {
    using namespace harken;
    using namespace harkentest::monitor;
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    const auto session = OpenActivityEvents();
    ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    PreparedActionFiring prepared;
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(130), 7, 1, &prepared));
    ActionFiringStepResult step;
    step.monitorExecutionOnCommit = true;
    step.state = ActionStepState::Succeeded;
    ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, step));
    ASSERT_TRUE(actions.Abandon(&prepared));
    EXPECT_TRUE(ReadActivityEvents(session).empty());
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(130), 7, 1, &prepared));
    ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, step));
    ASSERT_TRUE(actions.Commit(&prepared, 103));
    const auto immediate = ReadActivityEvents(session);
    std::vector<std::uint16_t> order;
    for (const auto& record : immediate) {
        const auto kind = record.fact.fact.factKind;
        if (kind == VN_MONITOR_FACT_ACTION_ACCEPTED || kind == VN_MONITOR_FACT_STEP_EXECUTED ||
            kind == VN_MONITOR_FACT_ACTION_TERMINAL) order.push_back(kind);
    }
    EXPECT_EQ((std::vector<std::uint16_t>{VN_MONITOR_FACT_ACTION_ACCEPTED,
        VN_MONITOR_FACT_STEP_EXECUTED, VN_MONITOR_FACT_ACTION_TERMINAL}), order);
    ASSERT_TRUE(actions.ReleaseRoot(prepared.Handle()));
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(130), 7, 1, &prepared));
    step.monitorExecutionOnCommit = false;
    step.state = ActionStepState::AwaitingMaterialization;
    ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, step));
    ASSERT_TRUE(actions.Commit(&prepared, 104));
    ASSERT_TRUE(actions.MarkStopping(prepared.Handle(), ActionTerminalReason::StopRequested));
    actions.ObserveStepExecution(prepared.Handle(), 0);
    const auto records = ReadActivityEvents(session);
    std::uint32_t terminals = 0;
    for (const auto& record : records) {
        EXPECT_NE(VN_MONITOR_FACT_STEP_EXECUTED, record.fact.fact.factKind);
        if (record.fact.fact.factKind == VN_MONITOR_FACT_ACTION_TERMINAL) ++terminals;
    }
    EXPECT_EQ(1u, terminals);
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleZeroStepActionEmitsAcceptThenResult) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    harken::PreparedActionFiring prepared{};
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(41), 7, 0, &prepared));
    const harken::ActionFiringHandle handle = prepared.Handle();
    ASSERT_TRUE(actions.Commit(&prepared, 99));
    harken::ActionFiringSnapshot snapshot{};
    ASSERT_TRUE(actions.Capture(handle, &snapshot));
    EXPECT_EQ(harken::ActionFiringState::TerminalRetained, snapshot.state);

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_EQ(1u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_ACCEPT, VN_MONITOR_ENTITY_ACTION));
    EXPECT_EQ(1u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_RESULT, VN_MONITOR_ENTITY_ACTION));
    EXPECT_EQ(0u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_REJECT, VN_MONITOR_ENTITY_ACTION));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleRetiredDropDoesNotRollBackIdentity) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::PlayableInstanceTable table(1);
    const harken::PlayableInstanceHandle sound =
        table.Acquire(harken::PlayableKind::Sound, 0);
    ASSERT_NE(sound, 0u);
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(table.AdvanceLifecycle(
        sound, harken::PlayableLifecycle::LogicalComplete));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(table.AdvanceLifecycle(
        sound, harken::PlayableLifecycle::AudibleRetiring));
    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs prior;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &prior.desc, &prior.result));
    EXPECT_GE(CountKind(ParseRecords(prior), VN_MONITOR_RECORD_EVENT,
                        VN_MONITOR_EVENT_STOP, VN_MONITOR_ENTITY_PLAYABLE),
              1u);
    harken::monitor::StopDrainForTests();
    ASSERT_TRUE(harken::monitor::FillLogicRingForTests());
    ASSERT_TRUE(
        table.AdvanceLifecycle(sound, harken::PlayableLifecycle::Retired));
    EXPECT_FALSE(table.Classify(sound).live);
    EXPECT_NE(table.Acquire(harken::PlayableKind::Sound, 0), 0u);

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_EQ(0u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_STOP, VN_MONITOR_ENTITY_PLAYABLE));
    EXPECT_EQ(0u, CountKind(records, VN_MONITOR_RECORD_STATE_TOMBSTONE, 0,
                            VN_MONITOR_ENTITY_PLAYABLE));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleMarkTreeStoppingEmitsActionStop) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::ActionFiringTable actions;
    ASSERT_TRUE(actions.Reset());
    harken::ActionFiringStepResult pending{};
    pending.state = harken::ActionStepState::Pending;
    pending.authoredEventIndex = 0;
    harken::PreparedActionFiring prepared{};
    ASSERT_TRUE(actions.PrepareRoot(harkentest::ObjectId(44), 7, 1, &prepared));
    const harken::ActionFiringHandle handle = prepared.Handle();
    ASSERT_TRUE(actions.SetPreparedStep(prepared, 0, pending));
    ASSERT_TRUE(actions.Commit(&prepared, 102));
    harken::monitor::DrainOnceForTests();
    ASSERT_TRUE(actions.AddLivePlayableCount(handle, 1));
    ASSERT_TRUE(actions.MarkTreeStopping(
        handle, harken::ActionTerminalReason::StopRequested));
    harken::ActionFiringSnapshot snapshot{};
    ASSERT_TRUE(actions.Capture(handle, &snapshot));
    EXPECT_EQ(harken::ActionFiringState::Stopping, snapshot.state);

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_EQ(1u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_ACCEPT, VN_MONITOR_ENTITY_ACTION));
    EXPECT_EQ(1u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_STOP, VN_MONITOR_ENTITY_ACTION));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleStartDropLeavesNoPartialUpsert) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    ASSERT_TRUE(harken::monitor::FillLogicRingLeavingFreeSlotsForTests(1));
    EXPECT_EQ(1u, harken::monitor::LogicRingFreeSlotsForTests());
    harken::PlayableInstanceTable table(1);
    const harken::PlayableInstanceHandle sound =
        table.Acquire(harken::PlayableKind::Sound, 0);
    ASSERT_NE(sound, 0u);
    EXPECT_TRUE(table.Classify(sound).live);
    EXPECT_EQ(1u, harken::monitor::LogicRingFreeSlotsForTests());

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_EQ(0u, CountKind(records, VN_MONITOR_RECORD_EVENT,
                            VN_MONITOR_EVENT_START, VN_MONITOR_ENTITY_PLAYABLE));
    EXPECT_EQ(0u, CountKind(records, VN_MONITOR_RECORD_STATE_UPSERT, 0,
                            VN_MONITOR_ENTITY_PLAYABLE));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleTransitionCancelBeforePublicationRejects) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    harken::monitor::ResetLifecycleDedupeForTests();

    VnMonitorSessionHandle session = 0;
    VnMonitorSessionDesc desc = MakeLifecycleDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &session));
    harken::monitor::StopDrainForTests();

    harken::TransitionInstancePool pool(1);
    harken::TransitionInstanceToken token{};
    ASSERT_TRUE(pool.Acquire({128, 1}, &token));
    ASSERT_TRUE(pool.CancelBeforePublication(token));

    harken::monitor::DrainOnceForTests();
    harken::monitor::StartDrainForTests();
    PollArgs poll;
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(session, &poll.desc, &poll.result));
    const std::vector<PackedRecord> records = ParseRecords(poll);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_START,
                        VN_MONITOR_ENTITY_TRANSITION),
              1u);
    EXPECT_GE(CountKind(records, VN_MONITOR_RECORD_EVENT, VN_MONITOR_EVENT_REJECT,
                        VN_MONITOR_ENTITY_TRANSITION),
              1u);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(session));
}

TEST(MonitorObserve, LifecycleLegalEventRegistryLocksKindReasonSet) {
    std::ifstream in(FixturePath("lifecycle/legal_event.bin"), std::ios::binary);
    ASSERT_TRUE(in) << FixturePath("lifecycle/legal_event.bin");
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                     std::istreambuf_iterator<char>());
    ASSERT_GE(bytes.size(), 8u);
    uint64_t count = 0;
    std::memcpy(&count, bytes.data(), 8);
    ASSERT_EQ(count, 17u);

    std::ifstream manifest(FixturePath("manifest.json"));
    ASSERT_TRUE(manifest) << FixturePath("manifest.json");
    const std::string manifestBody((std::istreambuf_iterator<char>(manifest)),
                                   std::istreambuf_iterator<char>());
    EXPECT_NE(std::string::npos,
              manifestBody.find("\"path\": \"lifecycle/legal_event.bin\""));
    EXPECT_NE(std::string::npos, manifestBody.find("\"producerPackage\": \"m2-1\""));
    EXPECT_NE(std::string::npos, manifestBody.find("\"kind\": \"legal-event\""));
    EXPECT_NE(std::string::npos, manifestBody.find("\"schemaVersion\": 1"));
    EXPECT_EQ(std::string::npos, manifestBody.find("\"fingerprint\""));

    std::vector<VnMonitorDecodedRecord> decoded(static_cast<size_t>(count));
    std::vector<uint8_t> skip(bytes.size());
    const VnMonitorDecodeResult result = vn_monitor_decode_records(
        bytes.data() + 8, bytes.size() - 8, decoded.data(),
        static_cast<uint32_t>(decoded.size()), skip.data(), skip.size());
    ASSERT_EQ(VN_OK, result.status);
    ASSERT_EQ(count, result.recordsWritten);

    std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> got;
    std::set<std::uint64_t> frames;
    for (std::uint32_t i = 0; i < result.recordsWritten; ++i) {
        const VnMonitorDecodedRecord& rec = decoded[i];
        EXPECT_EQ(VN_MONITOR_RECORD_EVENT, rec.header.recordKind);
        EXPECT_EQ(VN_MONITOR_RECORD_FLAG_REQUIRED, rec.header.flags);
        EXPECT_EQ(VN_MONITOR_STREAM_EVENT, rec.header.streamKind);
        EXPECT_EQ(368u, rec.header.recordBytes);
        EXPECT_EQ(3u, rec.header.producerId);
        EXPECT_EQ(0u, rec.header.monitorSessionEpoch);
        EXPECT_EQ(0u, rec.header.validityFlags);
        EXPECT_NE(0u, rec.header.instanceHandle);
        EXPECT_NE(0u, rec.header.instanceGeneration);
        EXPECT_EQ(sizeof(VnMonitorEventPayload), rec.payloadBytes);
        ASSERT_NE(nullptr, rec.payload);
        VnMonitorEventPayload payload{};
        std::memcpy(&payload, rec.payload, sizeof(payload));
        EXPECT_EQ(rec.header.reason, payload.reason);
        got.emplace(rec.header.entityKind, payload.eventClass, rec.header.reason);
        EXPECT_TRUE(frames.insert(rec.header.executeFrame).second);
    }

    const std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> expected = {
        {VN_MONITOR_ENTITY_PLAYABLE, VN_MONITOR_EVENT_START, 0},
        {VN_MONITOR_ENTITY_PLAYABLE, VN_MONITOR_EVENT_RESULT, 0},
        {VN_MONITOR_ENTITY_PLAYABLE, VN_MONITOR_EVENT_STOP, 0},
        {VN_MONITOR_ENTITY_PLAYABLE, VN_MONITOR_EVENT_REJECT, 0},
        {VN_MONITOR_ENTITY_CONTAINER, VN_MONITOR_EVENT_START, 0},
        {VN_MONITOR_ENTITY_CONTAINER, VN_MONITOR_EVENT_RESULT, 0},
        {VN_MONITOR_ENTITY_CONTAINER, VN_MONITOR_EVENT_STOP, 0},
        {VN_MONITOR_ENTITY_CONTAINER, VN_MONITOR_EVENT_REJECT, 0},
        {VN_MONITOR_ENTITY_ACTION, VN_MONITOR_EVENT_ACCEPT, 0},
        {VN_MONITOR_ENTITY_ACTION, VN_MONITOR_EVENT_STOP, 2},
        {VN_MONITOR_ENTITY_ACTION, VN_MONITOR_EVENT_RESULT, 1},
        {VN_MONITOR_ENTITY_ACTION, VN_MONITOR_EVENT_REJECT, 2},
        {VN_MONITOR_ENTITY_QUEUE, VN_MONITOR_EVENT_QUEUE, 0},
        {VN_MONITOR_ENTITY_QUEUE, VN_MONITOR_EVENT_REJECT, 5},
        {VN_MONITOR_ENTITY_TRANSITION, VN_MONITOR_EVENT_START, 0},
        {VN_MONITOR_ENTITY_TRANSITION, VN_MONITOR_EVENT_STOP, 0},
        {VN_MONITOR_ENTITY_TRANSITION, VN_MONITOR_EVENT_REJECT, 0},
    };
    EXPECT_EQ(expected, got);
}

TEST(MonitorObserve, EventSessionV2NegotiatesWithoutWritingPastLegacyStatus) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    desc.requestedExecutionFactVersion = 1;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
    struct GuardedStatus {
        VnMonitorEventSessionStatus value{};
        std::uint64_t guard = 0x1234567887654321ull;
    } legacy;
    legacy.value.structSize = sizeof(legacy.value);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle, &legacy.value));
    EXPECT_EQ(0x1234567887654321ull, legacy.guard);
    EXPECT_EQ(sizeof(legacy.value), legacy.value.structSize);
    VnMonitorEventSessionStatusV2 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle,
        reinterpret_cast<VnMonitorEventSessionStatus*>(&status)));
    EXPECT_EQ(1u, status.acceptedExecutionFactVersion);
    EXPECT_EQ(legacy.value.monitorSessionEpoch, status.monitorSessionEpoch);
    EXPECT_EQ(VN_MONITOR_PERM_OBSERVE_EVENTS, status.acceptedPermissionMask);
    EXPECT_EQ(VN_MONITOR_OBSERVATION_NOT_REQUESTED, status.baselineAvailability);
    EXPECT_EQ(VN_MONITOR_OBSERVATION_NOT_REQUESTED, status.symbolAvailability);
    EXPECT_EQ(0u, status.reserved0);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));

    desc.requestedExecutionFactVersion = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle,
        reinterpret_cast<VnMonitorEventSessionStatus*>(&status)));
    EXPECT_EQ(0u, status.acceptedExecutionFactVersion);
    EXPECT_EQ(0u, status.supportedFactKinds[0]);
    EXPECT_EQ(0u, status.supportedFactKinds[1]);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorObserve, EventSessionV2RejectsBadVintagesAndPreservesLegacyConstraints) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    desc.requestedExecutionFactVersion = 1;
    VnMonitorSessionHandle handle = 123;
    const auto open = [&]() { return Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle); };
    for (auto size : {0u, 31u, 33u, 39u, 41u, 48u}) {
        desc.structSize = size;
        EXPECT_EQ(VN_INVALID_ARG, open());
        EXPECT_EQ(123u, handle);
    }
    desc.structSize = sizeof(desc);
    desc.reserved0 = 1;
    EXPECT_EQ(VN_INVALID_ARG, open());
    desc.reserved0 = 0;
    desc.reserved1 = 1;
    EXPECT_EQ(VN_INVALID_ARG, open());
    desc.reserved1 = 0;
    desc.requestedExecutionFactVersion = 3;
    ASSERT_EQ(VN_OK, open());
    ASSERT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    handle = 123;
    desc.requestedExecutionFactVersion = 5;
    EXPECT_EQ(VN_MONITOR_UNSUPPORTED, open());
    EXPECT_EQ(123u, handle);
    desc.requestedExecutionFactVersion = 0;
    desc.requestSymbols = 1;
    EXPECT_EQ(VN_INVALID_ARG, open());
    desc.requestSymbols = 0;
    desc.requestedStreamKindMask |= VN_MONITOR_STREAM_STATE;
    EXPECT_EQ(VN_INVALID_ARG, open());
    desc.structSize = sizeof(VnMonitorSessionDesc);
    desc.requestedExecutionFactVersion = 1;
    EXPECT_EQ(VN_INVALID_ARG, open());
}

TEST(MonitorObserve, EventSessionV2RequiresExplicitStateAndMandatoryEventGrant) {
    harkentest::EngineSession engine(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT | VN_MONITOR_STREAM_STATE;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
    desc.requestedExecutionFactVersion = 1;
    VnMonitorSessionHandle handle = 0;
    ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
    VnMonitorEventSessionStatusV2 status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEventSessionStatus(handle,
        reinterpret_cast<VnMonitorEventSessionStatus*>(&status)));
    EXPECT_EQ(VN_MONITOR_STREAM_EVENT, status.acceptedStreamKindMask);
    EXPECT_EQ(VN_MONITOR_OBSERVATION_DENIED, status.baselineAvailability);
    EXPECT_EQ(0u, status.acceptedPermissionMask & VN_MONITOR_PERM_OBSERVE_STATE);
    VnMonitorStateCutDesc cut{};
    cut.structSize = sizeof(cut);
    std::uint64_t cutId = 123;
    EXPECT_EQ(VN_MONITOR_PERMISSION_DENIED, Vn_MonitorRequestStateCut(handle, &cut, &cutId));
    EXPECT_EQ(123u, cutId);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));

    desc.requestedPermissionMask |= VN_MONITOR_PERM_OBSERVE_STATE;
    harken::monitor::SetHostPrincipalForTests(true, VN_MONITOR_STREAM_STATE);
    EXPECT_EQ(VN_MONITOR_PERMISSION_DENIED, Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
    harken::monitor::ClearHostPrincipalForTests();
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_STATE;
    EXPECT_EQ(VN_INVALID_ARG, Vn_MonitorOpenEventSession(
        reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &handle));
}
