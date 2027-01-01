#include "Common/HostPacing.h"
#include "Common/ObjectIdTestSupport.h"
#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>

#include "MonitorCaptureHubTestHooks.h"
#include "MonitorCaptureHub.h"
#include "VoicePoolReleaseTestAccess.h"
#include "Common/TestUtil.h"
#include "harken/render/BusTree.h"
#include "harken/render/InsertEffect.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

VnConfig MeasurementRegistryConfig(std::uint32_t maxVoices = 0,
                                   std::uint32_t blockFrames = 0,
                                   std::uint32_t sampleRate = 0) {
    auto config = harkentest::MakeNullConfig(maxVoices, blockFrames, sampleRate);
    // Measurement registration does not require the default nested Action scratch.
    config.maxTriggerDepth = 2;
    return config;
}

VnMonitorSessionDesc MakeControlDesc() {
    VnMonitorSessionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.requestedStreamKindMask =
        VN_MONITOR_STREAM_EVENT | VN_MONITOR_STREAM_STATE |
        VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS |
                                   VN_MONITOR_PERM_OBSERVE_STATE |
                                   VN_MONITOR_PERM_OBSERVE_MEASUREMENTS |
                                   VN_MONITOR_PERM_CAPTURE_CONTROL |
                                   VN_MONITOR_PERM_RAW_AUDIO;
    desc.consumerQueueBytes = 65536;
    return desc;
}

VnResult Acquire(VnMonitorSessionHandle handle,
                 VnMonitorCaptureControlStatus* status) {
    status->structSize = sizeof(*status);
    return Vn_MonitorAcquireCaptureControl(handle, status);
}

VnMonitorTapDescriptor MakeMasterTap(std::uint32_t selectorMode) {
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_MASTER_OUTPUT;
    tap.ownerKind = VN_MONITOR_ENTITY_BUS;
    tap.selectorMode = selectorMode;
    tap.ownerStableId = VN_BUS_MASTER;
    tap.slotId = 0;
    return tap;
}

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

bool PollUntilAudioChunk(VnMonitorSessionHandle handle,
                         std::vector<unsigned char>* buffer,
                         VnMonitorPollResult* result) {
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(2)) {
        buffer->assign(1u << 20, 0);
        VnMonitorPollDesc desc{};
        desc.structSize = sizeof(desc);
        desc.buffer = buffer->data();
        desc.bufferBytes = buffer->size();
        result->structSize = sizeof(*result);
        if (Vn_MonitorPoll(handle, &desc, result) != VN_OK) {
            return false;
        }
        std::uint64_t offset = 0;
        while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <=
               result->bytesWritten) {
            const unsigned char* rec = buffer->data() + offset;
            const std::uint32_t kind = ReadU32(rec);
            const std::uint64_t recordBytes = ReadU64(rec + 16);
            if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
                return true;
            }
            if (recordBytes == 0) {
                break;
            }
            offset += recordBytes;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace

TEST(MonitorMeasure, BusStatesPaginateBeyondLegacySnapshotWithoutWakingColdDefinitions) {
    harkentest::EngineSession session(MeasurementRegistryConfig(2, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    for (std::uint32_t i = 1; i <= 80; ++i) {
        ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(20000 + i), VN_BUS_MASTER));
        engine.nullBackend.Pump(1);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    const auto head = engine.commands.PublishedHead();
    const auto working = engine.buses.WorkingPlaneCount();
    std::uint32_t count = 99, next = UINT32_MAX;
    ASSERT_EQ(VN_OK, Vn_CaptureBusStates(0, nullptr, 0, &count, &next));
    EXPECT_EQ(0u, count);
    EXPECT_EQ(0u, next);
    std::array<VnBusState, 7> rows{};
    std::uint32_t total = 0;
    do {
        ASSERT_EQ(VN_OK, Vn_CaptureBusStates(next, rows.data(), rows.size(), &count, &next));
        for (std::uint32_t i = 0; i < count; ++i) {
            EXPECT_EQ(total, rows[i].busIndex);
            EXPECT_NE(0u, rows[i].flags & VN_BUS_STATE_VALID);
            EXPECT_GT(rows[i].blockSequence, 0u);
            if (total != 0) {
                EXPECT_EQ(harkentest::ObjectId(20000 + total), rows[i].busId);
                EXPECT_EQ(VN_BUS_STATE_VALID, rows[i].flags);
                EXPECT_EQ(0, rows[i].peakPostEffects);
            }
            ++total;
        }
    } while (next != UINT32_MAX);
    EXPECT_EQ(81u, total);
    EXPECT_EQ(head, engine.commands.PublishedHead());
    EXPECT_EQ(working, engine.buses.WorkingPlaneCount());
    EXPECT_EQ(VN_INVALID_ARG, Vn_CaptureBusStates(0, nullptr, 1, &count, &next));
    EXPECT_EQ(VN_INVALID_ARG, Vn_CaptureBusStates(0, rows.data(), 1, nullptr, &next));
}

TEST(MonitorMeasure, BusStatesPublishFreshPeaksAndCompletedSleepWakeMembership) {
    harkentest::EngineSession session(MeasurementRegistryConfig(2, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto busId = harkentest::ObjectId(21001);
    ASSERT_EQ(VN_OK, Vn_CreateBus(busId, VN_BUS_MASTER));
    const auto index = engine.buses.FindRef(busId).index;
    VnBusState row{};
    std::uint32_t count = 0, next = 0;
    const auto capture = [&]() {
        EXPECT_EQ(VN_OK, Vn_CaptureBusStates(index, &row, 1, &count, &next));
        EXPECT_EQ(1u, count);
        EXPECT_EQ(busId, row.busId);
    };
    capture();
    EXPECT_EQ(0u, row.flags);
    engine.nullBackend.Pump(1);
    capture();
    ASSERT_EQ(VN_BUS_STATE_VALID, row.flags);
    const auto coldBlock = row.blockSequence;
    std::vector<float> samples(512, .125f);
    std::fill(samples.begin() + 256, samples.end(), .5f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    const auto sound = harkentest::ObjectId(21002);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    play.busId = busId;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    capture();
    EXPECT_EQ(VN_BUS_STATE_VALID, row.flags);
    EXPECT_EQ(coldBlock, row.blockSequence);
    engine.nullBackend.Pump(1);
    capture();
    ASSERT_EQ(VN_BUS_STATE_VALID | VN_BUS_STATE_WORKING | VN_BUS_STATE_RENDERED, row.flags);
    EXPECT_GT(row.blockSequence, coldBlock);
    EXPECT_FLOAT_EQ(.125f, row.peakPreFader);
    EXPECT_FLOAT_EQ(.125f, row.peakPostFader);
    EXPECT_FLOAT_EQ(.125f, row.peakPostEffects);
    const auto firstBlock = row.blockSequence;
    engine.nullBackend.Pump(1);
    capture();
    EXPECT_GT(row.blockSequence, firstBlock);
    EXPECT_FLOAT_EQ(.5f, row.peakPostEffects);
    engine.nullBackend.Pump(110);
    capture();
    const auto beforeSleep = row.blockSequence;
    ASSERT_NE(0u, row.flags & VN_BUS_STATE_WORKING);
    ASSERT_EQ(VN_OK, Vn_Update());
    capture();
    EXPECT_NE(0u, row.flags & VN_BUS_STATE_WORKING);
    EXPECT_EQ(beforeSleep, row.blockSequence);
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    capture();
    EXPECT_GT(row.blockSequence, beforeSleep);
    EXPECT_EQ(VN_BUS_STATE_VALID, row.flags);
    EXPECT_EQ(0, row.peakPostEffects);
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    capture();
    EXPECT_EQ(VN_BUS_STATE_VALID, row.flags);
    engine.nullBackend.Pump(1);
    capture();
    EXPECT_EQ(VN_BUS_STATE_VALID | VN_BUS_STATE_WORKING | VN_BUS_STATE_RENDERED, row.flags);
    EXPECT_FLOAT_EQ(.125f, row.peakPostEffects);
}

TEST(MonitorMeasure, BusStatesKeepCompletedReceiptUntilReplacementAndRejectReusedGeneration) {
    harkentest::EngineSession session(MeasurementRegistryConfig(2, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto id = harkentest::ObjectId(22001);
    ASSERT_EQ(VN_OK, Vn_CreateBus(id, VN_BUS_MASTER));
    VnGainDesc gain{}; gain.structSize = sizeof(gain);
    ASSERT_EQ(VN_OK, Vn_SetBusEffect(id, 0, VN_EFFECT_GAIN,
        reinterpret_cast<const VnEffectDesc*>(&gain)));
    const auto samples = harkentest::MakeDC(256, .25f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    const auto sound = harkentest::ObjectId(22002);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound); play.busId = id;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto old = engine.buses.FindRef(id);
    harken::SnapshotPayload receipt{};
    ASSERT_TRUE(engine.mixer.Snapshots().Capture(receipt));
    ASSERT_EQ(VN_OK, Vn_DestroyBus(id));
    engine.mixer.DrainQueuedCommands(1);
    engine.buses.DrainActivities();
    const auto* retained = engine.buses.ObservedActivity(receipt.busActivityPublication);
    ASSERT_NE(nullptr, retained);
    VnBusState state{};
    engine.buses.CaptureObservedBusState(old, receipt, retained, state);
    ASSERT_EQ(VN_BUS_STATE_VALID | VN_BUS_STATE_WORKING | VN_BUS_STATE_RENDERED, state.flags);
    EXPECT_EQ(receipt.blocksRendered, state.blockSequence);
    EXPECT_FLOAT_EQ(.25f, state.peakPostEffects);
    EXPECT_EQ(1u, engine.effectBank.InUseOf(VN_EFFECT_GAIN));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(nullptr, engine.buses.ObservedActivity(receipt.busActivityPublication));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_GAIN));
    const auto replacement = harkentest::ObjectId(22003);
    ASSERT_EQ(VN_OK, Vn_CreateBus(replacement, VN_BUS_MASTER));
    const auto current = engine.buses.FindRef(replacement);
    ASSERT_EQ(old.index, current.index);
    ASSERT_GT(current.generation, old.generation);
    std::uint32_t count = 0, next = 0;
    ASSERT_EQ(VN_OK, Vn_CaptureBusStates(current.index, &state, 1, &count, &next));
    EXPECT_EQ(0u, state.flags);
    EXPECT_EQ(replacement, state.busId);
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_CaptureBusStates(current.index, &state, 1, &count, &next));
    EXPECT_EQ(VN_BUS_STATE_VALID, state.flags);
    EXPECT_GT(state.blockSequence, receipt.blocksRendered);
    EXPECT_EQ(0, state.peakPostEffects);
}

TEST(MonitorMeasure, BusStatesDegradedBlockReplacesPositivePeaksWithFreshUnavailableRender) {
    harkentest::EngineSession session(MeasurementRegistryConfig(2, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto id = harkentest::ObjectId(23001);
    ASSERT_EQ(VN_OK, Vn_CreateBus(id, VN_BUS_MASTER));
    const auto index = engine.buses.FindRef(id).index;
    const auto samples = harkentest::MakeDC(2048, .25f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    const auto sound = harkentest::ObjectId(23002);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound); play.busId = id;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    engine.nullBackend.Pump(1);
    VnBusState state{};
    std::uint32_t count = 0, next = 0;
    ASSERT_EQ(VN_OK, Vn_CaptureBusStates(index, &state, 1, &count, &next));
    ASSERT_FLOAT_EQ(.25f, state.peakPostEffects);
    const auto before = state.blockSequence;
    engine.mixer.ArenaForTests().SetCapacityForTests(64);
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_CaptureBusStates(index, &state, 1, &count, &next));
    EXPECT_GT(state.blockSequence, before);
    EXPECT_EQ(VN_BUS_STATE_VALID | VN_BUS_STATE_WORKING, state.flags);
    EXPECT_EQ(0, state.peakPreFader);
    EXPECT_EQ(0, state.peakPostFader);
    EXPECT_EQ(0, state.peakPostEffects);
}

TEST(MonitorMeasure, RegistryListsFirstBatchKinds) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());

    uint32_t required = 0;
    uint64_t revision = 0;
    ASSERT_EQ(VN_MONITOR_BUFFER_TOO_SMALL,
              Vn_MonitorCaptureRegistry(VN_MONITOR_REGISTRY_TAP, nullptr, 0,
                                        &required, &revision));
    ASSERT_GT(required, 0u);
    std::vector<unsigned char> blob(required);
    ASSERT_EQ(VN_OK, Vn_MonitorCaptureRegistry(VN_MONITOR_REGISTRY_TAP, blob.data(),
                                               required, &required, &revision));
    EXPECT_GT(revision, 0u);
    ASSERT_EQ(0, required % static_cast<uint32_t>(sizeof(VnMonitorTapDescriptor)));
    const auto* taps =
        reinterpret_cast<const VnMonitorTapDescriptor*>(blob.data());
    const uint32_t count =
        required / static_cast<uint32_t>(sizeof(VnMonitorTapDescriptor));
    bool sawMaster = false;
    bool sawDeviceGap = false;
    std::uint32_t kinds = 0;
    for (uint32_t i = 0; i < count; ++i) {
        EXPECT_EQ(sizeof(VnMonitorTapDescriptor), taps[i].structSize);
        kinds |= 1u << taps[i].tapKind;
        if (taps[i].tapKind == VN_MONITOR_TAP_MASTER_OUTPUT) {
            EXPECT_EQ(static_cast<uint32_t>(VN_MONITOR_ENTITY_BUS),
                      taps[i].ownerKind);
            EXPECT_EQ(VN_BUS_MASTER, taps[i].ownerStableId);
            EXPECT_EQ(0u, taps[i].availabilityState);
            sawMaster = true;
        }
        if (taps[i].tapKind == VN_MONITOR_TAP_DEVICE_OUTPUT) {
            EXPECT_NE(0u, taps[i].availabilityState);
            sawDeviceGap = true;
        }
    }
    EXPECT_TRUE(sawMaster);
    EXPECT_TRUE(sawDeviceGap);
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_VOICE_PRE_CHAIN));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_VOICE_POST_CHAIN));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_EFFECT_SLOT_INPUT));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_EFFECT_SLOT_OUTPUT));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_BUS_POST_EFFECTS));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_BUS_PRE_FADER));
    EXPECT_NE(0u, kinds & (1u << VN_MONITOR_TAP_BUS_POST_FADER));
}

TEST(MonitorMeasure, RegistryRejectsUnknownKindWithoutInventingRows) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    uint32_t required = 0;
    uint64_t revision = 0;
    EXPECT_EQ(VN_MONITOR_UNSUPPORTED,
              Vn_MonitorCaptureRegistry(99u, nullptr, 0, &required, &revision));
}

TEST(MonitorMeasure, CapturePlanAcceptsExactInstanceMasterTap) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));

    VnMonitorTapDescriptor tap =
        MakeMasterTap(VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorValidateCapturePlan(handle, lease.leaseGeneration,
                                                   &plan, &accepted));
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    EXPECT_EQ(static_cast<uint32_t>(VN_MONITOR_PLAN_PENDING),
              accepted.activationState);
    harken::monitor::AdvanceExecuteFrameForTests(1);
    VnMonitorEffectiveCapturePlan effective{};
    effective.structSize = sizeof(effective);
    ASSERT_EQ(VN_OK, Vn_MonitorGetEffectiveCapturePlan(handle, 0, &effective));
    EXPECT_EQ(static_cast<uint32_t>(VN_MONITOR_PLAN_ACTIVE),
              effective.activationState);
    EXPECT_EQ(1u, effective.accepted.tapCount);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, CapturePlanRejectsUnknownSelectorWithoutFollowSlotFallback) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(99u);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_MONITOR_UNSUPPORTED,
              Vn_MonitorValidateCapturePlan(handle, lease.leaseGeneration, &plan,
                                            &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, CapturePlanRejectsNonUnityDownsample) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 2;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_MONITOR_UNSUPPORTED,
              Vn_MonitorValidateCapturePlan(handle, lease.leaseGeneration, &plan,
                                            &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, CaptureOffDoesNotChangePassthrough) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    VnMonitorEffectiveCapturePlan stopped{};
    stopped.structSize = sizeof(stopped);
    ASSERT_EQ(VN_OK, Vn_MonitorStopCapture(handle, lease.leaseGeneration, &stopped));
    harken::monitor::AdvanceExecuteFrameForTests(1);

    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    ASSERT_EQ(sine.size(), out.left.size());
    for (std::size_t i = 0; i < sine.size(); ++i) {
        ASSERT_EQ(sine[i], out.left[i])
            << "left sample " << i;
        ASSERT_EQ(sine[i], out.right[i])
            << "right sample " << i;
    }
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, MasterTapPublishesAudioChunk) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap =
        MakeMasterTap(VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    std::vector<unsigned char> buffer;
    VnMonitorPollResult result{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &buffer, &result));
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
            const auto* chunk = reinterpret_cast<const VnMonitorAudioChunk*>(
                rec + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES);
            EXPECT_EQ(sizeof(VnMonitorAudioChunk), chunk->structSize);
            EXPECT_EQ(0u, chunk->algorithmId);
            EXPECT_EQ(0u, chunk->algorithmVersion);
            EXPECT_EQ(256u, chunk->sourceFrameEnd - chunk->sourceFrameBegin);
            EXPECT_EQ(static_cast<std::uint64_t>(VN_MONITOR_TAP_MASTER_OUTPUT),
                      chunk->tapDescriptorId);
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_TRUE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ExactInstanceStaleDoesNotBindReplacement) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap =
        MakeMasterTap(VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE);
    tap.ownerGeneration = 99;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_MONITOR_STALE_TAP,
              Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                         &accepted));
    session.Engine()->nullBackend.Pump(1);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_FALSE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, CaptureOffStopsAudioChunks) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    session.Engine()->nullBackend.Pump(1);
    std::vector<unsigned char> armedBuffer;
    VnMonitorPollResult armed{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &armedBuffer, &armed));
    VnMonitorEffectiveCapturePlan stopped{};
    stopped.structSize = sizeof(stopped);
    ASSERT_EQ(VN_OK, Vn_MonitorStopCapture(handle, lease.leaseGeneration, &stopped));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> drain(1u << 20, 0);
    VnMonitorPollDesc drainDesc{};
    drainDesc.structSize = sizeof(drainDesc);
    drainDesc.buffer = drain.data();
    drainDesc.bufferBytes = drain.size();
    VnMonitorPollResult drainResult{};
    drainResult.structSize = sizeof(drainResult);
    (void)Vn_MonitorPoll(handle, &drainDesc, &drainResult);
    session.Engine()->nullBackend.Pump(1);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_FALSE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, RingOverflowDropsProducerNotFakeChunk) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    harken::monitor::StopDrainForTests();
    harken::monitor::FillProducerRingForTests();
    const VnMonitorDropSummary before = harken::monitor::ProducerDropForTests();
    session.Engine()->nullBackend.Pump(1);
    const VnMonitorDropSummary after = harken::monitor::ProducerDropForTests();
    EXPECT_EQ(static_cast<std::uint32_t>(VN_MONITOR_DROP_SOURCE_PRODUCER),
              after.stage);
    EXPECT_GT(after.recordCount, before.recordCount);
    harken::monitor::StartDrainForTests();
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, FollowSlotEmitsBindingChangedOnOwnerChange) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap =
        MakeMasterTap(VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    session.Engine()->nullBackend.Pump(1);
    std::vector<unsigned char> first;
    VnMonitorPollResult armed{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &first, &armed));
    float left[8] = {0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f};
    float right[8] = {0.0f};
    float* planes[2] = {left, right};
    harken::monitor::PublishPlanarAudioChunk(
        VN_MONITOR_TAP_MASTER_OUTPUT, 1, 99u, 0, planes, 8, 2, 0, 0,
        48000, 0);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawChanged = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_TAP_BINDING_CHANGED) {
            sawChanged = true;
            EXPECT_EQ(static_cast<std::uint32_t>(VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT),
                      ReadU32(rec + 248));
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_TRUE(sawChanged);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, BusPreFaderTapPublishesAudioChunk) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_BUS_PRE_FADER;
    tap.ownerKind = VN_MONITOR_ENTITY_BUS;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerStableId = VN_BUS_MASTER;
    tap.ownerInstanceHandle = 1;
    tap.ownerGeneration = session.Engine()->buses.GenerationAt(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(3), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(3));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    std::vector<unsigned char> buffer;
    VnMonitorPollResult result{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &buffer, &result));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, VoicePreChainTapPublishesAudioChunk) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    tap.ownerKind = VN_MONITOR_ENTITY_VOICE;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(4), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(4));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    std::vector<unsigned char> buffer;
    VnMonitorPollResult result{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &buffer, &result));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, AudioCopyPathHasNoMutexOrAlloc) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(0);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::uint64_t beforeHits = harken::memguard::HitCount();
    const std::uint32_t beforeMutex = harken::monitor::PublishMutexHitsForTests();
    session.Engine()->nullBackend.Pump(1);
    EXPECT_EQ(beforeHits, harken::memguard::HitCount());
    EXPECT_EQ(beforeMutex, harken::monitor::PublishMutexHitsForTests());
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, DeviceTapPlanAcceptsAsGapWithoutProducer) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_DEVICE_OUTPUT;
    tap.ownerKind = VN_MONITOR_ENTITY_NONE;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.availabilityState = 1;
    tap.reason = VN_MONITOR_UNSUPPORTED;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    session.Engine()->nullBackend.Pump(1);
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_FALSE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ExactInstanceZeroGenerationIsRejected) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_BUS_PRE_FADER;
    tap.ownerKind = VN_MONITOR_ENTITY_BUS;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerStableId = VN_BUS_MASTER;
    tap.ownerInstanceHandle = 1;
    tap.ownerGeneration = 0;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_INVALID_ARG,
              Vn_MonitorValidateCapturePlan(handle, lease.leaseGeneration, &plan,
                                            &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ExactInstanceZeroOwnerIsRejected) {
    harkentest::EngineSession engine(MeasurementRegistryConfig());
    ASSERT_EQ(VN_OK, engine.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_BUS_PRE_FADER;
    tap.ownerKind = VN_MONITOR_ENTITY_BUS;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerInstanceHandle = 0;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_INVALID_ARG,
              Vn_MonitorValidateCapturePlan(handle, lease.leaseGeneration, &plan,
                                            &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

namespace {
void CheckStereoPreChainRetry(std::uint32_t workers, bool streamed) {
    constexpr std::uint32_t frames = 64;
    constexpr std::uint32_t rate = 48000;
    using Access = harken::detail::VoicePoolReleaseTestAccess;
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    struct Gate {
        std::atomic<std::uint64_t> claimed{0};
        std::atomic<bool> release{false};
        static void Coordinator(void* context, std::uint64_t generation) noexcept {
            auto& gate = *static_cast<Gate*>(context);
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (gate.claimed.load(std::memory_order_acquire) != generation &&
                   std::chrono::steady_clock::now() < until) std::this_thread::yield();
        }
        static void Claimed(void* context, std::uint64_t generation, std::uint32_t) noexcept {
            auto& gate = *static_cast<Gate*>(context);
            gate.claimed.store(generation, std::memory_order_release);
            while (!gate.release.load(std::memory_order_acquire)) std::this_thread::yield();
        }
    } gate;
#endif
    std::array<float, frames * 16> streamLeft{}, streamRight{};
    harken::StreamRing ring;
    auto config = MeasurementRegistryConfig(1, frames, rate);
    config.renderWorkerCount = workers;
    harkentest::EngineSession session(config);
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    struct ReleaseBeforeTerm {
        Gate& gate;
        ~ReleaseBeforeTerm() { gate.release.store(true, std::memory_order_release); }
    } releaseBeforeTerm{gate};
#endif
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto& pool = engine.voices;
    ASSERT_EQ(workers, pool.RenderWorkerCount());
    std::vector<float> samples(frames * 16);
    for (std::size_t i = 0; i < samples.size(); i += 2) {
        samples[i] = 0.25f;
        samples[i + 1] = -0.375f;
    }
    const auto pcm = harkentest::InterleavedDesc(samples, 2, rate);
    const auto sound = harkentest::ObjectId(421);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    const auto play = harkentest::MakePlayDesc(sound);
    VnVoiceHandle first = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &first));
    engine.nullBackend.Pump(1);
    const auto old = harkentest::RenderHandle(&engine, first);
    ASSERT_NE(0u, old);
    const auto slot = static_cast<std::uint32_t>(old);

    VnMonitorSessionHandle handle = 0;
    auto desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    tap.ownerKind = VN_MONITOR_ENTITY_VOICE;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT;
    tap.slotId = slot;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    Access::SetMonitorChannelCommitPageLimit(pool, 1, 0);
    ASSERT_EQ(VN_MONITOR_BUDGET_EXCEEDED,
        Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan, &accepted));
    const auto* left = Access::MonitorPreChainBacking(pool, slot, 0);
    ASSERT_NE(nullptr, left);
    ASSERT_EQ(nullptr, Access::MonitorPreChainBacking(pool, slot, 1));
    ASSERT_FALSE(harken::monitor::AudioLiveArmed());

    ASSERT_EQ(VN_OK, Vn_Stop(first, 0));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    VnVoiceHandle replacement = 0;
    if (streamed) {
        streamLeft.fill(samples[0]);
        streamRight.fill(samples[1]);
        float* planes[harken::kMaxChannels] = {streamLeft.data(), streamRight.data()};
        ring.Wire(planes, static_cast<std::uint32_t>(streamLeft.size()));
        ring.ResetForUse(2);
        ring.PublishWrite(frames * 8);
        ring.state.store(harken::StreamSlotState::Active);
        ASSERT_EQ(VN_OK, pool.PlayStream(&ring, 2, rate, frames, 0.0f, 1.0, 0, false, 0, 0, 0,
            harken::ResolvePanGains(engine.config.mixChannelLayout, 0),
            0, streamLeft.size(), 0, streamLeft.size(), 1,
            harken::SelectResampleProfile(rate, rate), &replacement));
        pool.ApplyPlay(replacement, replacement, 0, engine.mixer.BlocksRendered());
    } else {
        VnVoiceHandle next = 0;
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &next));
        replacement = harkentest::RenderHandle(&engine, next);
    }
    engine.nullBackend.Pump(1);
    ASSERT_NE(old, replacement);
    ASSERT_EQ(slot, static_cast<std::uint32_t>(replacement));
    const auto* ctx = pool.Resolve(replacement);
    ASSERT_NE(nullptr, ctx);
    ASSERT_EQ(nullptr, ctx->monitorPreChain[1]);
    ASSERT_EQ(nullptr, ctx->monitorPreChain[0]);

    const auto block = engine.mixer.BlocksRendered();
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    if (workers) {
        Access::SetOriginalSourceWorkerGates(pool, &Gate::Coordinator, &Gate::Claimed, &gate);
        Access::SetWorkerDeadline(pool, harken::CpuClockTicksPerSecond() / 20);
        engine.nullBackend.Pump(1);
        ASSERT_NE(0u, gate.claimed.load(std::memory_order_acquire));
        ASSERT_EQ(block, engine.mixer.BlocksRendered());
        const auto job = Access::ObserveOriginalWorkerJob(pool, 0);
        ASSERT_EQ(gate.claimed.load(), job.abandonedGeneration);
        ASSERT_EQ(slot, job.renderSlot);
        ASSERT_FALSE(job.finishedAtAbandonment);
    }
#endif
    Access::SetMonitorChannelCommitPageLimit(pool, 1, SIZE_MAX);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan, &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    ASSERT_TRUE(harken::monitor::AudioLiveArmed());
    const auto* right = Access::MonitorPreChainBacking(pool, slot, 1);
    ASSERT_NE(nullptr, right);
    ASSERT_NE(left, right);
    // Admission can publish backing, but must not write into the claimed job.
    ASSERT_EQ(nullptr, ctx->monitorPreChain[0]);
    ASSERT_EQ(nullptr, ctx->monitorPreChain[1]);
#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
    gate.release.store(true, std::memory_order_release);
#endif
    ASSERT_TRUE(harkentest::WaitFor([&] {
        engine.nullBackend.Pump(1);
        return engine.mixer.BlocksRendered() != block;
    }));
    ASSERT_EQ(block + 1, engine.mixer.BlocksRendered());
    ASSERT_EQ(ctx, pool.Resolve(replacement));
    ASSERT_EQ(left, ctx->monitorPreChain[0]);
    ASSERT_EQ(right, ctx->monitorPreChain[1]);
    ASSERT_EQ(frames, ctx->monitorPreChainFrames);
    std::vector<unsigned char> bytes;
    VnMonitorPollResult result{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &bytes, &result));
    constexpr auto envelope = VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES;
    bool seen = false;
    for (std::uint64_t offset = 0; offset + envelope <= result.bytesWritten;) {
        const auto* record = bytes.data() + offset;
        const auto size = ReadU64(record + 16);
        ASSERT_GE(size, envelope);
        ASSERT_LE(size, result.bytesWritten - offset);
        offset += size;
        if (ReadU32(record) != VN_MONITOR_RECORD_AUDIO_CHUNK) continue;
        ASSERT_FALSE(seen);
        seen = true;
        VnMonitorAudioChunk chunk{};
        std::array<float, 2 * frames> output{};
        ASSERT_GE(size, envelope + sizeof(chunk) + sizeof(output));
        std::memcpy(&chunk, record + envelope, sizeof(chunk));
        ASSERT_EQ(VN_MONITOR_TAP_VOICE_PRE_CHAIN, chunk.tapDescriptorId);
        ASSERT_EQ(2u, chunk.channelCount);
        ASSERT_EQ(block * frames, chunk.sourceFrameBegin);
        ASSERT_EQ((block + 1) * frames, chunk.sourceFrameEnd);
        std::memcpy(output.data(), record + envelope + sizeof(chunk), sizeof(output));
        for (std::uint32_t i = 0; i < frames; ++i) {
            EXPECT_FLOAT_EQ(samples[2 * i], left[i]);
            EXPECT_FLOAT_EQ(samples[2 * i + 1], right[i]);
            EXPECT_FLOAT_EQ(left[i], output[2 * i]);
            EXPECT_FLOAT_EQ(right[i], output[2 * i + 1]);
        }
    }
    EXPECT_TRUE(seen);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}
} // namespace

TEST(MonitorMeasure, StereoPreChainRetryAfterPartialFailureAndSlotReuse) {
    for (const auto streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        ASSERT_NO_FATAL_FAILURE(CheckStereoPreChainRetry(0, streamed));
    }
}

#if defined(HARKEN_TEST_TIMELINE_CAPACITY_OVERRIDE)
TEST(MonitorMeasure, StereoPreChainRetryWhileReplacementJobIsClaimed) {
    for (const auto streamed : {false, true}) {
        SCOPED_TRACE(streamed);
        ASSERT_NO_FATAL_FAILURE(CheckStereoPreChainRetry(1, streamed));
    }
}
#endif


TEST(MonitorMeasure, VoicePreAndPostChunksDifferAfterGain) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor taps[2]{};
    taps[0].structSize = sizeof(taps[0]);
    taps[0].tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    taps[0].ownerKind = VN_MONITOR_ENTITY_VOICE;
    taps[0].selectorMode = VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT;
    taps[1] = taps[0];
    taps[1].tapKind = VN_MONITOR_TAP_VOICE_POST_CHAIN;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 2;
    plan.downsample = 1;
    plan.taps = taps;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(5), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(5), -6.0f);
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    const VnMonitorAudioChunk* pre = nullptr;
    const VnMonitorAudioChunk* post = nullptr;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            const auto* chunk = reinterpret_cast<const VnMonitorAudioChunk*>(
                rec + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES);
            if (chunk->tapDescriptorId == VN_MONITOR_TAP_VOICE_PRE_CHAIN) {
                pre = chunk;
            } else if (chunk->tapDescriptorId == VN_MONITOR_TAP_VOICE_POST_CHAIN) {
                post = chunk;
            }
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    ASSERT_NE(nullptr, pre);
    ASSERT_NE(nullptr, post);
    EXPECT_EQ(0u, pre->sourceFrameBegin);
    EXPECT_EQ(pre->sourceFrameBegin, post->sourceFrameBegin);
    EXPECT_EQ(256u, pre->sourceFrameEnd - pre->sourceFrameBegin);
    const auto* preSamples = reinterpret_cast<const float*>(
        reinterpret_cast<const unsigned char*>(pre) + sizeof(VnMonitorAudioChunk));
    const auto* postSamples = reinterpret_cast<const float*>(
        reinterpret_cast<const unsigned char*>(post) + sizeof(VnMonitorAudioChunk));
    float prePeak = 0.0f;
    float postPeak = 0.0f;
    for (std::uint32_t i = 0; i < 256; ++i) {
        prePeak = std::max(prePeak, std::abs(preSamples[i]));
        postPeak = std::max(postPeak, std::abs(postSamples[i]));
    }
    EXPECT_GT(prePeak, 0.0f);
    EXPECT_LT(postPeak, prePeak * 0.75f);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, StopCaptureDoesNotReplayOldChunksAsActive) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap = MakeMasterTap(VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(6), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(6));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    std::vector<unsigned char> first;
    VnMonitorPollResult armed{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &first, &armed));
    VnMonitorEffectiveCapturePlan stopped{};
    stopped.structSize = sizeof(stopped);
    ASSERT_EQ(VN_OK, Vn_MonitorStopCapture(handle, lease.leaseGeneration, &stopped));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    session.Engine()->nullBackend.Pump(1);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
            break;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_FALSE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ExactInstanceStaleRejectsUnknownEffect) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_EFFECT_SLOT_INPUT;
    tap.ownerKind = VN_MONITOR_ENTITY_EFFECT;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerInstanceHandle = 1;
    tap.ownerGeneration = 99;
    tap.slotId = 0;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_MONITOR_STALE_TAP,
              Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                         &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ExactInstanceStaleRejectsUnknownBus) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_BUS_PRE_FADER;
    tap.ownerKind = VN_MONITOR_ENTITY_BUS;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerStableId = harkentest::ObjectId(99);
    tap.ownerInstanceHandle = 99;
    tap.ownerGeneration = 1;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    EXPECT_EQ(VN_MONITOR_STALE_TAP,
              Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                         &accepted));
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, ApplyReplacementDoesNotReplayPriorPlanChunks) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    VnMonitorTapDescriptor master = MakeMasterTap(VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE);
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &master;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    const std::vector<float> sine =
        harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(7), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(7));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 1, out);
    std::vector<unsigned char> first;
    VnMonitorPollResult armed{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &first, &armed));
    VnMonitorTapDescriptor voiceTap{};
    voiceTap.structSize = sizeof(voiceTap);
    voiceTap.tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    voiceTap.ownerKind = VN_MONITOR_ENTITY_VOICE;
    voiceTap.selectorMode = VN_MONITOR_TAP_SELECTOR_FOLLOW_SLOT;
    plan.taps = &voiceTap;
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    session.Engine()->nullBackend.Pump(1);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawMaster = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            const auto* chunk = reinterpret_cast<const VnMonitorAudioChunk*>(
                rec + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES);
            if (chunk->tapDescriptorId == VN_MONITOR_TAP_MASTER_OUTPUT) {
                sawMaster = true;
            }
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_FALSE(sawMaster);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, VoiceExactInstancePublishesPublicHandleThenStalesOnStop) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    const std::vector<float> sine =
        harkentest::MakeSine(2048, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(8), &pcm));
    const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(8));
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    tap.ownerKind = VN_MONITOR_ENTITY_VOICE;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerInstanceHandle = voice;
    tap.ownerGeneration = voice >> 32;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    harkentest::Capture out;
    session.Engine()->nullBackend.Pump(1);
    std::vector<unsigned char> first;
    VnMonitorPollResult armed{};
    ASSERT_TRUE(PollUntilAudioChunk(handle, &first, &armed));
    ASSERT_EQ(VN_OK, Vn_Stop(voice, 0));
    harkentest::PumpAndCapture(session.Engine(), 2, out);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawStale = false;
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_TAP_BINDING_CHANGED) {
            EXPECT_EQ(static_cast<std::uint32_t>(VN_MONITOR_STALE_TAP),
                      ReadU32(rec + 248));
            sawStale = true;
        }
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_TRUE(sawStale);
    EXPECT_FALSE(sawChunk);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, VoiceExactInstanceIgnoresSiblingVoice) {
    harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
    ASSERT_EQ(VN_OK, session.InitResult());
    VnMonitorSessionHandle handle = 0;
    VnMonitorSessionDesc desc = MakeControlDesc();
    ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
    VnMonitorCaptureControlStatus lease{};
    ASSERT_EQ(VN_OK, Acquire(handle, &lease));
    const std::vector<float> sine =
        harkentest::MakeSine(2048, 750.0, 48000.0, 0.7f);
    const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(11), &pcm));
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(12), &pcm));
    const VnPlayDesc playA = harkentest::MakePlayDesc(harkentest::ObjectId(11));
    const VnPlayDesc playB = harkentest::MakePlayDesc(harkentest::ObjectId(12));
    VnVoiceHandle voiceA = 0;
    VnVoiceHandle voiceB = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&playA, &voiceA));
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&playB, &voiceB));
    ASSERT_NE(voiceA, voiceB);
    VnMonitorTapDescriptor tap{};
    tap.structSize = sizeof(tap);
    tap.tapKind = VN_MONITOR_TAP_VOICE_PRE_CHAIN;
    tap.ownerKind = VN_MONITOR_ENTITY_VOICE;
    tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
    tap.ownerInstanceHandle = voiceA;
    tap.ownerGeneration = voiceA >> 32;
    VnMonitorCapturePlan plan{};
    plan.structSize = sizeof(plan);
    plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
    plan.tapCount = 1;
    plan.downsample = 1;
    plan.taps = &tap;
    VnMonitorEffectiveCapturePlan accepted{};
    accepted.structSize = sizeof(accepted);
    ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                &accepted));
    harken::monitor::AdvanceExecuteFrameForTests(1);
    harkentest::Capture out;
    harkentest::PumpAndCapture(session.Engine(), 2, out);
    ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
    std::vector<unsigned char> buffer(1u << 20, 0);
    VnMonitorPollDesc pollDesc{};
    pollDesc.structSize = sizeof(pollDesc);
    pollDesc.buffer = buffer.data();
    pollDesc.bufferBytes = buffer.size();
    VnMonitorPollResult result{};
    result.structSize = sizeof(result);
    ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
    bool sawStale = false;
    bool sawChunk = false;
    std::uint64_t offset = 0;
    while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
        const unsigned char* rec = buffer.data() + offset;
        const std::uint32_t kind = ReadU32(rec);
        const std::uint64_t recordBytes = ReadU64(rec + 16);
        if (kind == VN_MONITOR_RECORD_TAP_BINDING_CHANGED) {
            sawStale = true;
        }
        if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
            sawChunk = true;
        }
        if (recordBytes == 0) {
            break;
        }
        offset += recordBytes;
    }
    EXPECT_TRUE(sawChunk);
    EXPECT_FALSE(sawStale);
    EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
}

TEST(MonitorMeasure, EffectExactInstanceStalesOnDirectClearAndLiveChainChanges) {
    for (const auto tapKind : {VN_MONITOR_TAP_EFFECT_SLOT_INPUT, VN_MONITOR_TAP_EFFECT_SLOT_OUTPUT})
    for (const auto change : {0, 1, 2}) {
        SCOPED_TRACE(tapKind);
        SCOPED_TRACE(change);
        harkentest::EngineSession session(MeasurementRegistryConfig(0, 256));
        ASSERT_EQ(VN_OK, session.InitResult());
        VnMonitorSessionHandle handle = 0;
        VnMonitorSessionDesc desc = MakeControlDesc();
        ASSERT_EQ(VN_OK, Vn_MonitorOpenSession(&desc, &handle));
        VnMonitorCaptureControlStatus lease{};
        ASSERT_EQ(VN_OK, Acquire(handle, &lease));
        VnGainDesc gain{};
        gain.structSize = sizeof(gain);
        gain.gainDb = -6.0f;
        VnLimiterDesc limiter{};
        limiter.structSize = sizeof(limiter);
        limiter.ceilingDb = -6.0f;
        limiter.releaseMs = 100.0f;
        const auto* effectDesc = change == 0
            ? reinterpret_cast<const VnEffectDesc*>(&gain)
            : reinterpret_cast<const VnEffectDesc*>(&limiter);
        ASSERT_EQ(VN_OK, Vn_SetBusEffect(VN_BUS_MASTER, 0,
            change == 0 ? VN_EFFECT_GAIN : VN_EFFECT_LIMITER, effectDesc));
        session.Engine()->nullBackend.Pump(2);
        const harken::BusTree::Bus* master = session.Engine()->buses.BusState(0);
        ASSERT_NE(nullptr, master);
        ASSERT_NE(harken::kEffectTypeNone, master->fxSlotEffectRef[0].type);
        const std::uint64_t packed =
            harken::PackedMonitorEffectHandle(0, 0);
        const std::uint64_t generation = master->fxSlotEffectRef[0].generation;
        VnMonitorTapDescriptor tap{};
        tap.structSize = sizeof(tap);
        tap.tapKind = tapKind;
        tap.ownerKind = VN_MONITOR_ENTITY_EFFECT;
        tap.selectorMode = VN_MONITOR_TAP_SELECTOR_EXACT_INSTANCE;
        tap.ownerInstanceHandle = packed;
        tap.ownerGeneration = generation;
        tap.slotId = 0;
        VnMonitorCapturePlan plan{};
        plan.structSize = sizeof(plan);
        plan.streamKindMask = VN_MONITOR_STREAM_OPTIONAL_AUDIO;
        plan.tapCount = 1;
        plan.downsample = 1;
        plan.taps = &tap;
        VnMonitorEffectiveCapturePlan accepted{};
        accepted.structSize = sizeof(accepted);
        ASSERT_EQ(VN_OK, Vn_MonitorApplyCapturePlan(handle, lease.leaseGeneration, &plan,
                                                    &accepted));
        harken::monitor::AdvanceExecuteFrameForTests(1);
        const std::vector<float> sine =
            harkentest::MakeSine(256, 750.0, 48000.0, 0.7f);
        const VnPCMDesc pcm = harkentest::MonoDesc(sine, 48000);
        ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(9), &pcm));
        const VnPlayDesc play = harkentest::MakePlayDesc(harkentest::ObjectId(9));
        VnVoiceHandle voice = 0;
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
        harkentest::Capture out;
        harkentest::PumpAndCapture(session.Engine(), 1, out);
        std::vector<unsigned char> first;
        VnMonitorPollResult armed{};
        ASSERT_TRUE(PollUntilAudioChunk(handle, &first, &armed));
        if (change == 0) {
            ASSERT_EQ(VN_OK, Vn_ClearBusEffect(VN_BUS_MASTER, 0));
        } else {
            auto& buses = session.Engine()->buses;
            std::array<harken::PreviewEffectChainEntry, harken::kMaxFxSlotsPerBus> targets{};
            if (change == 2)
                targets[0] = {harkentest::ObjectId(901), VN_EFFECT_LIMITER, false, -12.0f, 100.0f};
            harken::PreparedBusEffectChain prepared{};
            std::array<harken::EffectInstanceRef, harken::kMaxFxSlotsPerBus> current{};
            std::copy_n(master->fxSlotEffectRef, current.size(), current.begin());
            ASSERT_EQ(VN_OK, buses.PreparePreviewEffectChain(buses.RefAt(0), 1, targets,
                current, harkentest::ObjectId(902), prepared));
            ASSERT_TRUE(prepared.changes);
            if (change == 2) {
                // Different rows can carry the same generation; the old exact tap
                // must stale at adoption, before any new-branch samples are emitted.
                ASSERT_NE(master->fxSlotEffectRef[0].poolIndex,
                    prepared.state->update->targetRefs[0].poolIndex);
                ASSERT_EQ(generation, prepared.state->update->targetRefs[0].generation);
            }
            ASSERT_TRUE(buses.CanCommitPreviewEffectChain(prepared));
            buses.CommitPreviewEffectChain(prepared);
            buses.ApplyPreviewEffectChain({prepared.state, prepared.host.Packed(), 1,
                prepared.state->update->targetRevision, false});
        }
        session.Engine()->nullBackend.Pump(2);
        ASSERT_TRUE(harkentest::WaitFor(harken::monitor::DrainSettledForTests));
        std::vector<unsigned char> buffer(1u << 20, 0);
        VnMonitorPollDesc pollDesc{};
        pollDesc.structSize = sizeof(pollDesc);
        pollDesc.buffer = buffer.data();
        pollDesc.bufferBytes = buffer.size();
        VnMonitorPollResult result{};
        result.structSize = sizeof(result);
        ASSERT_EQ(VN_OK, Vn_MonitorPoll(handle, &pollDesc, &result));
        bool sawStale = false;
        bool sawChunk = false;
        std::uint64_t offset = 0;
        while (offset + VN_MONITOR_RECORD_ENVELOPE_PACKED_BYTES <= result.bytesWritten) {
            const unsigned char* rec = buffer.data() + offset;
            const std::uint32_t kind = ReadU32(rec);
            const std::uint64_t recordBytes = ReadU64(rec + 16);
            if (kind == VN_MONITOR_RECORD_TAP_BINDING_CHANGED) {
                EXPECT_EQ(static_cast<std::uint32_t>(VN_MONITOR_STALE_TAP),
                          ReadU32(rec + 248));
                sawStale = true;
            }
            if (kind == VN_MONITOR_RECORD_AUDIO_CHUNK) {
                sawChunk = true;
            }
            if (recordBytes == 0) {
                break;
            }
            offset += recordBytes;
        }
        EXPECT_TRUE(sawStale);
        EXPECT_FALSE(sawChunk);
        EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(handle));
    }
}
