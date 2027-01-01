#include <harken/HarkenDevelopment.h>
#include "UnitTest/CanonicalPackSetActivate.h"
#include "AllocationProbe.h"
#include "Common/HostPacing.h"
#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "Common/VorbisFixture.h"
#include "Common/PackSoundContent.h"
#include "harken/media/RuntimeMedia.h"

#include "Engine.h"
#include "ProjectGenerationTransaction.h"
#include "PackLogicStore.h"
#include "ProjectGenerationTransaction.h"
#include "harken/render/BusActivityPlan.h"
#include "TraceFormat.h"
#include "TraceRecorder.h"
#include "TimelineControl.h"
#include "schedule/TimelineWorker.h"
#include <optional>
#include "MonitorIdentityCodec.h"
#include "harken/media/PackEffectSchema.h"
#include "MonitorCaptureHubTestHooks.h"
#include <map>
#include <set>
#include "harken/dsp/GainRamp.h"
#include "harken/param/EffectParamLocator.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/VariableExecutionFingerprint.h"
#include "harken/media/PackEffectSchema.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

extern "C" VnResult Vn_InspectCanonicalPackFileV1(const char*, const VnPackInspectDescV1*, VnPackInspectReportV1*);

#ifndef HARKEN_TEMP_DIR
#error "HARKEN_TEMP_DIR must point at the repository's .temp directory"
#endif
#ifndef HARKEN_HOST_PATH
#error "HARKEN_HOST_PATH must point at the harken_host executable"
#endif

namespace {

using harkentest::ActivateInitPathV1;
using harkentest::ActivateInitPathWithBus2V1;
using harkentest::EngineSession;
using harkentest::PackAdmissionOpenForInit;
using harkentest::PackMasterHolder;

VnConfig CanonicalActivationConfig(std::uint32_t maxVoices = 0,
                                   std::uint32_t blockFrames = 0,
                                   std::uint32_t sampleRate = 0) {
    auto config = harkentest::MakeNullConfig(maxVoices, blockFrames, sampleRate);
    // Pack activation coverage does not require the default nested Action scratch.
    config.maxTriggerDepth = 2;
    return config;
}

namespace {
harken::BusSendRecord LogicalSendAt(const harken::Engine& engine,
    std::uint32_t source, std::uint32_t slot) {
    for (const auto& edge : engine.busSends.From(source))
        if (edge.slot == slot) return edge;
    return {};
}

}

TEST(CanonicalPackSetActivate, PathInitOnlyActivateRetryUnload) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-activate";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());

    const auto first = ActivateInitPathV1(directory);
    ASSERT_EQ(VN_OK, first.result);
    ASSERT_NE(0u, first.initHandle);
    EXPECT_EQ(1u, first.report.resultSetRevision);
    EXPECT_EQ(1u, first.report.memberCount);
    EXPECT_TRUE(PackAdmissionOpenForInit(session.Engine(), first.initHandle));
    ASSERT_NE(nullptr, PackMasterHolder(session.Engine()));
    EXPECT_EQ(0u, session.Engine()->masterClaim.packHeld);
    EXPECT_EQ(0u, session.Engine()->masterClaim.previewHeld);
    EXPECT_EQ(0u, session.Engine()->masterClaim.directHeld);

    const auto retry = ActivateInitPathV1(directory);
    ASSERT_EQ(VN_OK, retry.result);
    EXPECT_EQ(first.initHandle, retry.initHandle);
    EXPECT_EQ(first.report.resultSetRevision, retry.report.resultSetRevision);
    ASSERT_NE(nullptr, PackMasterHolder(session.Engine()));

    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = first.initHandle;
    unload.baseSetRevision = first.report.resultSetRevision;
    unload.unloadRevision = first.report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    EXPECT_EQ(0u, session.Engine()->masterClaim.packHeld);
    EXPECT_EQ(0u, session.Engine()->masterClaim.fingerprint);
    EXPECT_TRUE(session.Engine()->packSetTombstone.hasTombstone);
    EXPECT_FALSE(PackAdmissionOpenForInit(session.Engine(), first.initHandle));
    EXPECT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));

    const auto afterUnload = ActivateInitPathV1(directory);
    ASSERT_EQ(VN_OK, afterUnload.result);
    EXPECT_NE(0u, afterUnload.initHandle);
    EXPECT_FALSE(session.Engine()->packSetTombstone.hasTombstone);
    ASSERT_NE(nullptr, PackMasterHolder(session.Engine()));
}


std::vector<std::uint8_t> CanonicalLimiterInit(float ceilingDb, bool bypass = false,
    std::uint64_t contentRevision = 1, bool childBus = false, std::uint32_t effectCount = 8) {
    using namespace harkentest::packfoundation;
    ImageBuilder builder(HK_PACK_KIND_INIT);
    const auto buses = childBus ? Bus2RuntimeBusFixture() : DefaultRuntimeBusFixture();
    harken::VariableDefinitionV1 variable{};
    variable.variableId = kVariableId;
    variable.kind = harken::VariableKindV1::Smooth;
    variable.rangeMin = -1.0f;
    variable.rangeMax = 1.0f;
    harken::ContainerWorldInstallViewV1 world{};
    world.identity.capabilityMask = harken::kWorldCapabilityVariableDefinitions;
    world.variables = &variable;
    world.variableCount = 1;
    world.identity.runtimeSemanticFingerprint = harken::ComputeCurrentWorldFingerprintV4(world);
    std::vector<std::uint8_t> body;
    if (!harken::EncodeCurrentWorldShippingBody(world, body)) return {};
    harken::PackCanonicalPartitionHeader header{};
    header.headerBytes = harken::kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = harken::kCanonicalDefinitionPartitionBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = harken::Fnv1a64(body.data(), body.size());
    header.packStableId = kInitPackStableId;
    header.partitionRevision = 1;
    header.ownedDefinitionCount = 1;
    ApplyCanonicalBusTriple(&header, buses.triple);
    std::vector<std::uint8_t> partition(harken::kPackBytes<HkPackCanonicalPartitionHeader> + body.size(), 0);
    harken::SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = harken::Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    harken::SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + harken::kPackBytes<HkPackCanonicalPartitionHeader>, body.data(), body.size());
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
        RequirementPayload(kInitPackStableId, contentRevision, 1, 1, body.size(), buses.triple));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION,
        kInitPackStableId, std::move(partition));
    std::uint64_t execution = 0;
    if (!harken::ComputeVariableExecutionFingerprintV1(variable.variableId, 1, 1, 3,
            variable.rangeMin, variable.rangeMax, variable.defaultValue, nullptr, 0, &execution)) return {};
    std::vector<std::uint8_t> overlay(harken::kPackBytes<HkPackVariablePolicyHeader> +
        harken::kPackBytes<HkPackVariablePolicyRow> + harken::kPackBytes<HkPackVariableAnchorCount> +
        harken::kPackBytes<HkPackVariableLabelHeader>, 0);
    harken::SerializePackRow<HkPackVariablePolicyHeader>(harken::PackVariablePolicyHeader{1}, overlay.data());
    std::size_t cursor = harken::kPackBytes<HkPackVariablePolicyHeader>;
    harken::SerializePackRow<HkPackVariablePolicyRow>(harken::PackVariablePolicyRow{variable.variableId, 3, execution}, overlay.data() + cursor);
    cursor += harken::kPackBytes<HkPackVariablePolicyRow>;
    harken::SerializePackRow<HkPackVariableAnchorCount>(harken::PackVariableAnchorHeader{0}, overlay.data() + cursor);
    cursor += harken::kPackBytes<HkPackVariableAnchorCount>;
    harken::SerializePackRow<HkPackVariableLabelHeader>(harken::PackVariableLabelHeader{
        harken::ComputeVariableLabelMappingFingerprintV1(variable.variableId, {}), 0}, overlay.data() + cursor);
    builder.AddEntry(HK_PACK_ENTRY_KIND_VARIABLE_POLICY_OVERLAY, 0, std::move(overlay));
    AppendRuntimeBusFixture(&builder, buses);
    for (std::uint32_t slot = 0; slot < effectCount; ++slot) {
        harken::PackBusEffectEntry effect{};
        effect.busId = childBus ? VN_OBJECT_ID(0, 2) : VN_BUS_MASTER;
        effect.slot = slot;
        effect.effectId = harkentest::ObjectId(0xEA00 + slot);
        effect.effectType = VN_EFFECT_LIMITER;
        effect.descriptorVintage = harken::FindPackEffectSchemaByType(VN_EFFECT_LIMITER)->descriptorVintage;
        effect.faderPointGuard = 8;
        effect.bypass = bypass ? 1 : 0;
        effect.paramCount = 2;
        effect.paramBytes = 8;
        effect.params[0] = slot == 7 ? ceilingDb : 0.0f;
        effect.params[1] = 100.0f;
        std::vector<std::uint8_t> payload(harken::kPackBytes<HkPackBusEffect>);
        harken::SerializePackRow<HkPackBusEffect>(effect, payload.data());
        const auto index = builder.AddEntry(HK_PACK_ENTRY_KIND_BUS_EFFECT,
            static_cast<std::uint64_t>(slot), std::move(payload));
        builder.SetRelationOrdinal(index, slot);
    }
    return builder.Build();
}

TEST(CanonicalPackSetActivate, InitBusLimitersRenderReplaceRollbackAndUnload) {
    EngineSession session(CanonicalActivationConfig(4, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-init-limiters";
    const auto first = harkentest::ActivateInitBytesV1(directory, CanonicalLimiterInit(-24),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    EXPECT_EQ(8u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    engine.nullBackend.Pump(1);
    auto* master = engine.buses.BusState(0);
    ASSERT_NE(nullptr, master);
    for (unsigned slot = 0; slot < 8; ++slot) {
        EXPECT_EQ(VN_EFFECT_LIMITER, master->fxSlotEffectRef[slot].type);
        EXPECT_EQ(first.initHandle, engine.busControl.Effects().Get(0, slot).owner);
    }
    const auto sound = harkentest::ObjectId(0xEA20);
    const auto samples = harkentest::MakeDC(48000, 0.5f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    engine.nullBackend.Pump(4);
    EXPECT_NEAR(std::pow(10.0f, -24.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);

    const auto replacementPath = (directory / "Replacement.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(replacementPath, CanonicalLimiterInit(-18, true, 2)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.utf8Path = replacementPath.c_str();
    member.expectedHandle = first.initHandle;
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    const auto oldRef = engine.BusEffectRefs(0)[7];
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto refused = harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        first.initHandle, 1);
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, refused);
    EXPECT_EQ(8u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    EXPECT_EQ(oldRef.generation, engine.BusEffectRefs(0)[7].generation);
    engine.nullBackend.Pump(1);
    EXPECT_NEAR(std::pow(10.0f, -24.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        first.initHandle, 1));
    // Reused instances follow the normal bypass transition.
    engine.nullBackend.Pump(8);
    for (unsigned frame = 0; frame < 64; ++frame)
        EXPECT_NEAR(0.5f, engine.nullBackend.LastBlock()[frame * 2], 2e-5f);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(8u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = report.resultSetRevision;
    unload.unloadRevision = report.resultSetRevision + 1;
    const auto foreignBinding = harkentest::ObjectId(0xEA32);
    VnBindingDesc binding{};
    binding.structSize = sizeof(binding);
    binding.variableId = harkentest::packfoundation::kVariableId;
    binding.targetScopeKind = VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
    binding.targetId = harken::PackEffectParamLocator(VN_EFFECT_LIMITER, 7, 0);
    binding.curve.structSize = sizeof(binding.curve);
    binding.curve.pointCount = 2;
    binding.curve.points[0] = {-1.0f, 0.0f};
    binding.curve.points[1] = {1.0f, 0.0f};
    binding.curve.handles[0] = harkentest::EndpointHandles(binding.curve.points[0], binding.curve.points[1]);
    ASSERT_EQ(VN_OK, Vn_RegisterBinding(foreignBinding, &binding));
    VnBindingAttachDesc attachment{sizeof(attachment), VN_TARGET_SCOPE_BUS_EFFECT_PARAM, VN_BUS_MASTER};
    ASSERT_EQ(VN_OK, Vn_AttachBinding(foreignBinding, &attachment));
    EXPECT_EQ(VN_IN_USE, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(8u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    ASSERT_EQ(VN_OK, Vn_DetachBinding(foreignBinding, &attachment));
    ASSERT_EQ(VN_OK, Vn_Update());
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    for (unsigned slot = 0; slot < 8; ++slot) {
        EXPECT_EQ(harken::kEffectTypeNone, master->fxSlotEffectRef[slot].type);
        EXPECT_FLOAT_EQ(0.0f, master->fxBypassMix[slot]);
        EXPECT_FLOAT_EQ(0.0f, master->fxBypassTarget[slot]);
    }
    EXPECT_EQ(VN_OK, harkentest::ActivateInitBytesV1(directory, CanonicalLimiterInit(-24),
        harkentest::packfoundation::kInitPackStableId).result);
}


TEST(CanonicalPackSetActivate, InitBusLimitersProtectMasterOwnershipBothDirections) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    engine.mixer.SetMaxCommandsPerQuantumForTest(9);
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-limiter-master-owner";
    ASSERT_FALSE(engine.busControl.Holders().empty());
    auto& control = engine.busControl;
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], {}, control.Owners()[0],
        {true, 0xFEE0001, 1, harken::NeutralMasterFingerprintV1(engine)}));
    EXPECT_EQ(VN_IN_USE, harkentest::ActivateInitBytesV1(directory, CanonicalLimiterInit(-24),
        harkentest::packfoundation::kInitPackStableId).result);
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], control.Holders()[0], control.Owners()[0], {}));
    const auto activated = harkentest::ActivateInitBytesV1(directory, CanonicalLimiterInit(-24),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, activated.result);
    EXPECT_FALSE(harken::PreviewMasterCompatible(engine, harken::NeutralMasterFingerprintV1(engine), 0xFEE0001));
    EXPECT_TRUE(harken::PreviewMasterCompatible(engine, harken::NeutralMasterFingerprintV1(engine),
        harken::kCanonicalPackSetMasterOwnerId));
    engine.nullBackend.Pump(1);
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = activated.initHandle;
    unload.baseSetRevision = activated.report.resultSetRevision;
    unload.unloadRevision = activated.report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
}

TEST(CanonicalPackSetActivate, FileBudgetRefusalPrecedesWholeFileAllocationAndCanRetry) {
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-file-budget";
    std::filesystem::create_directories(directory);
    const auto path = directory / "Init.bytes";
    const auto pathText = path.string();
    const auto tracePath = (directory / "budget.vntrace").string();
    constexpr std::size_t oversizedBytes = 4u * 1024u * 1024u;
    const std::vector<std::uint8_t> oversized(oversizedBytes, 0);
    const auto valid = harkentest::BuildMasterOnlyInitBytes();
    for (const bool trace : {false, true}) {
        SCOPED_TRACE(trace);
        auto config = CanonicalActivationConfig();
        config.maxPackDecodeStagingBytes = 64u * 1024u;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        if (trace) ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.c_str()));
        ASSERT_TRUE(harkentest::packfoundation::WriteFile(path, oversized));
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            VnPackHandle handle = 0;
            allocation_probe::count = 0;
            allocation_probe::bytes = 0;
            allocation_probe::enabled = true;
            const auto result = harkentest::ActivateExistingInitPackV1(
                pathText.c_str(), harkentest::packfoundation::kInitPackStableId, &handle);
            allocation_probe::enabled = false;
            const auto allocated = allocation_probe::bytes;
            // The bounded file path judges capacity by resident need after
            // metadata validation, so this invalid file is refused as such.
            EXPECT_EQ(VN_BAD_PACK, result);
            EXPECT_LT(allocated, oversizedBytes);
            EXPECT_EQ(0u, handle);
            EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
            EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
            RecordProperty(trace ? "trace_refusal_allocated_bytes" : "file_refusal_allocated_bytes",
                           static_cast<int>(allocated));
        }
        ASSERT_TRUE(harkentest::packfoundation::WriteFile(path, valid));
        VnPackHandle handle = 0;
        ASSERT_EQ(VN_OK, harkentest::ActivateExistingInitPackV1(
            pathText.c_str(), harkentest::packfoundation::kInitPackStableId, &handle));
        EXPECT_NE(0u, handle);
        if (trace) EXPECT_EQ(VN_OK, Vn_TraceStop());
    }
}

namespace v2activation {

constexpr VnObjectId project{0x0102030405060708, 0x090a0b0c0d0e0f10};
constexpr VnObjectId action = harkentest::ObjectId(harkentest::packfoundation::kActionBase);

std::uint64_t PackId(std::string suffix) {
    const auto path = "01234567-89ab-cdef-0123-456789abcdef/" + suffix;
    return harken::Fnv1a64(path.data(), path.size());
}

struct Provider {
    std::vector<std::uint8_t> bytes;
    unsigned reads = 0;
    unsigned releases = 0;
    static VnResult Read(void* context, std::uint64_t, const char*, std::uint32_t,
                         std::uint64_t, VnPackByteSpan* span) {
        auto& self = *static_cast<Provider*>(context);
        ++self.reads;
        *span = {sizeof(*span), 0, self.bytes.data(), self.bytes.size()};
        return VN_OK;
    }
    static void Release(void* context, std::uint64_t, VnPackByteSpan) {
        ++static_cast<Provider*>(context)->releases;
    }
};

std::vector<std::uint8_t> Build(bool init, std::uint64_t id, std::uint64_t revision = 1,
                                std::uint32_t actions = 1,
                                std::uint64_t actionBase = harkentest::packfoundation::kActionBase,
                                VnObjectId variableId = harkentest::packfoundation::kVariableId,
                                std::uint32_t stepsPerAction = 1) {
    using namespace harkentest::packfoundation;
    const auto bus = DefaultRuntimeBusFixture();
    std::uint64_t size = 0;
    auto partition = PartitionPayload(id, revision, init ? 0 : actions,
        std::bit_cast<std::uint32_t>(0.5f), &size, std::max(64u, actions), project, bus.triple,
        actionBase, variableId, stepsPerAction);
    ImageBuilder image(init ? HK_PACK_KIND_INIT : HK_PACK_KIND_CANONICAL_CONTENT);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, revision, revision, init ? 0 : actions + 1, size, bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    if (init) image.AddEntry(HK_PACK_ENTRY_KIND_BUS_DEFINITION_SNAPSHOT, 1, bus.snapshot);
    else image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(PackId("Init"), 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    return image.Build();
}

VnCanonicalPackSetMemberV2 Member(std::uint64_t id, bool init, Provider* provider,
    VnPackHandle handle = 0,
    std::uint32_t operation = VN_PACK_MEMBER_CONTENT) {
    VnCanonicalPackSetMemberV2 row{};
    row.structSize = sizeof(row);
    row.operation = operation;
    row.source.structSize = sizeof(row.source);
    row.source.packStableId = id;
    row.source.packKind = init ? VN_CANONICAL_PACK_SET_MEMBER_INIT : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    row.source.expectedHandle = handle;
    if (provider != nullptr) {
        row.source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        row.source.providerUserData = provider;
        row.source.provide = Provider::Read;
        row.source.release = Provider::Release;
    }
    return row;
}

VnCanonicalPackSetActivationDescV2 ActivationDesc(
    const std::vector<VnCanonicalPackSetMemberV2>& members,
    std::vector<VnCanonicalPackSetMemberResultV1>& results, VnPackHandle initHandle,
    std::uint64_t base, const std::uint64_t* expectedFileHashes = nullptr) {
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.expectedCurrentInitHandle = initHandle;
    desc.baseSetRevision = base;
    desc.setRevision = base + 1;
    desc.memberCount = static_cast<std::uint32_t>(members.size());
    desc.expectedFileHashes = expectedFileHashes;
    desc.memberStructSize = sizeof(members.front());
    desc.members = members.data();
    desc.outputMemberCapacity = desc.memberCount;
    desc.outputMemberStructSize = sizeof(results.front());
    desc.outputMembers = results.data();
    return desc;
}

VnResult RefuseV2(const std::vector<VnCanonicalPackSetMemberV2>& members,
                  const VnCanonicalPackSetActivationReportV1& current) {
    std::vector<VnCanonicalPackSetMemberResultV1> rows(members.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        std::memset(&rows[i], static_cast<int>(0x41 + i), sizeof(rows[i]));
        rows[i].structSize = sizeof(rows[i]);
    }
    VnCanonicalPackSetActivationReportV1 out;
    std::memset(&out, 0xa5, sizeof(out));
    out.structSize = sizeof(out);
    const auto original = out;
    const auto sentinels = rows;
    const auto desc = ActivationDesc(members, rows, current.initHandle, current.resultSetRevision);
    std::unique_lock lock(harken::detail::TimelineControlMutex());
    auto* engine = harken::detail::EngineForCurrentOperation();
    const auto previous = engine->packComposition.PublishedHandle();
    const auto generation = engine->packComposition.CompositeGeneration();
    auto* worker = harken::detail::TimelineWorkerFor(*engine);
    EXPECT_NE(nullptr, worker);
    EXPECT_FALSE(engine->callerOwnsTimeline);
    lock.unlock();

    const auto result = Vn_ActivateCanonicalPackSetV2(&desc, &out);

    lock.lock();
    EXPECT_EQ(0, std::memcmp(&original, &out, sizeof(out)));
    for (std::size_t i = 0; i < rows.size(); ++i)
        EXPECT_EQ(0, std::memcmp(&sentinels[i], &rows[i], sizeof(rows[i]))) << i;
    if (engine != harken::detail::EngineForCurrentOperation()) {
        ADD_FAILURE() << "Activation lost the current engine";
        return result;
    }
    EXPECT_EQ(previous, engine->packComposition.PublishedHandle());
    EXPECT_EQ(generation, engine->packComposition.CompositeGeneration());
    EXPECT_EQ(worker, harken::detail::TimelineWorkerFor(*engine));
    EXPECT_FALSE(engine->callerOwnsTimeline);
    EXPECT_FALSE(engine->canonicalPackSetBusy);
    return result;
}

VnResult Activate(std::vector<VnCanonicalPackSetMemberV2>& members,
    VnCanonicalPackSetActivationReportV1& report, std::uint64_t base = 0,
    const std::uint64_t* expectedFileHashes = nullptr) {
    std::vector<VnCanonicalPackSetMemberResultV1> results(members.size());
    for (auto& row : results) row.structSize = sizeof(row);
    const auto desc = ActivationDesc(members, results, base ? report.initHandle : 0, base, expectedFileHashes);
    report.structSize = sizeof(report);
    const auto result = Vn_ActivateCanonicalPackSetV2(&desc, &report);
    if (result == VN_OK) {
        for (std::size_t i = 0; i < members.size(); ++i)
            members[i].source.expectedHandle = results[i].handle;
    }
    return result;
}

std::vector<std::uint8_t> BuildPreview(bool random, bool multipleSteps = false,
    VnAttenuationId attenuation = {}, const harken::WorldCapacitySummaryV1& capacity = {}) {
    using namespace harken;
    using namespace harkentest::packfoundation;
    const auto id = PackId("action_" + ObjectIdString(action));
    const auto bus = DefaultRuntimeBusFixture();
    const auto soundId = harkentest::ObjectId(8200);
    const auto containerId = harkentest::ObjectId(8201);
    std::vector<float> samples(attenuation == VnObjectId{} ? 480 : 48000, 0.8f);
    const float* planes[] = {samples.data()};
    std::uint64_t mediaRevision = 0;
    EXPECT_TRUE(ComputeMediaPcmContentRevisionV1(48000, 1, samples.size(), planes, 1, &mediaRevision));
    std::array<PlayablePropertyProgramViewV1, 2> properties{};
    for (std::size_t i = 0; i < properties.size(); ++i) {
        auto& row = properties[i];
        row.authoredStableOrder = static_cast<std::uint32_t>(i);
        row.stableId = i == 0 ? soundId : containerId;
        row.contentPropertyKind = i == 0 ? playableproperties::ContentPropertyKindV1::Sound :
            playableproperties::ContentPropertyKindV1::Container;
        row.contentRevision = i == 0 ? mediaRevision : 1;
        row.routeStableId = VN_BUS_MASTER;
        row.compatibilityFingerprint = 1;
        row.payload.presentMask = kResolvedSectionGroupPropertyMaskV1 | 1u;
        row.payload.values[0].bits = std::bit_cast<std::uint32_t>(i == 0 ? -6.0f : 0.0f);
        row.payload.values[3].bits = 1;
        row.payload.values[6].objectId = VN_BUS_MASTER;
        row.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
        row.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
        if (i == 0 && attenuation != VnObjectId{}) {
            row.payload.presentMask |= (1ull << 10) | (1ull << 13);
            row.payload.values[10].bits = 1;
            row.payload.values[13].objectId = attenuation;
        }
        row.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(row);
    }
    PlayableRefV1 sound{};
    sound.stableId = soundId;
    sound.expectedProgramSemanticFingerprint = properties[0].programSemanticFingerprint;
    sound.contentRevision = mediaRevision;
    sound.routeStableId = VN_BUS_MASTER;
    sound.compatibilityFingerprint = 1;
    std::array<ContainerChildProgramViewV2, 2> children{};
    std::array<PlayableOccurrencePropertyViewV1, 2> occurrences{};
    for (std::uint32_t i = 0; i < children.size(); ++i) {
        auto& child = children[i];
        child.playable = sound;
        child.stableChildOrdinal = i;
        child.authoredStableOrder = i;
        child.frequencyWeight = 1;
        auto& row = occurrences[i];
        row.parentKind = playableproperties::ContentPropertyKindV1::Container;
        row.parentStableId = containerId;
        row.parentProgramSemanticFingerprint = properties[1].programSemanticFingerprint;
        row.stableOccurrenceOrdinal = i;
        row.childPlayable = sound;
        row.payload.presentMask = 1;
        row.payload.values[0].bits = std::bit_cast<std::uint32_t>(-6.0f * (i + 1));
        row.payload.values[3].bits = 1;
        row.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
        row.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
        row.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(row);
    }
    ContainerProgramViewV3 container{};
    container.containerStableId = containerId;
    container.programSemanticFingerprint = properties[1].programSemanticFingerprint;
    container.childCount = 2;
    container.children = children.data();
    std::array<ActionStepProgramViewV1, 2> steps{};
    for (std::uint32_t i = 0; i < steps.size(); ++i) {
        auto& step = steps[i];
        step.authoredEventIndex = i;
        step.target.kind = random ? ActionTargetKindV1::Container : ActionTargetKindV1::Sound;
        step.target.stableId = random ? containerId : soundId;
        step.target.expectedProgramSemanticFingerprint = properties[random ? 1 : 0].programSemanticFingerprint;
        SetAbsoluteTime(&step.delay);
        SetAbsoluteTime(&step.fade);
        SetAbsoluteTime(&step.cooldown);
    }
    ActionProgramViewV1 program{};
    program.actionStableId = action;
    program.steps = steps.data();
    program.stepCount = multipleSteps ? 2 : 1;
    program.expandedStepOccurrenceCount = program.stepCount;
    program.expandedFiringCount = 1;
    program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = project;
    world.capacity = capacity;
    world.identity.capabilityMask = kWorldCapabilityActionDefinitions | kWorldCapabilityPlayableProperties |
        (random ? kWorldCapabilityRandomDraw : 0);
    world.actions = &program;
    world.actionCount = 1;
    world.playableProperties = properties.data();
    world.playablePropertyCount = random ? 2 : 1;
    world.containers = random ? &container : nullptr;
    world.containerCount = random ? 1 : 0;
    world.playableOccurrences = random ? occurrences.data() : nullptr;
    world.playableOccurrenceCount = random ? 2 : 0;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV4(world);
    EXPECT_TRUE(ValidateCurrentWorldSectionGroupsV1(world));
    std::vector<std::uint8_t> body;
    EXPECT_TRUE(EncodeCurrentWorldShippingBody(world, body));
    CurrentWorldBodyImage decoded;
    EXPECT_EQ(CurrentWorldBodyDecodeResult::Ok, decoded.DecodeWithResult(body.data(), body.size(),
        kCanonicalDefinitionPartitionBodyVintage, CurrentWorldDecodeMode::StrictArtifact));
    PackCanonicalPartitionHeader header{};
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = kCanonicalDefinitionPartitionBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = id;
    header.partitionRevision = 1;
    header.ownedDefinitionCount = world.playablePropertyCount + 1;
    ApplyCanonicalBusTriple(&header, bus.triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + header.headerBytes, body.data(), body.size());
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, 1, 1, header.ownedDefinitionCount, body.size(), bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(PackId("Init"), 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    image.AddMedia(soundId, std::move(samples));
    return image.Build();
}

} // namespace v2activation

TEST(CanonicalPackSetActivate, ProviderMembersShareDecodeBudgetAndPreservePriorPublication) {
    using namespace v2activation;
    using namespace harken;
    Provider init{Build(true, PackId("Init"))};
    Provider content{Build(false, PackId("content"))};
    for (auto* provider : {&init, &content}) {
        // Trailing encoded padding is legal and belongs to the acquired owner.
        // Each member fits the former default; acquiring and decoding both exceeds it.
        provider->bytes.resize(32u << 20, 0);
        PackFileHeader header;
        ASSERT_TRUE(ReadPackFileHeader(provider->bytes.data(), &header));
        header.fileBytes = provider->bytes.size();
        SerializePackRow<HkPackFileHeader>(header, provider->bytes.data());
    }
    PackCanonicalImage first;
    ASSERT_EQ(VN_OK, ParsePackCanonicalImage(init.bytes.data(), init.bytes.size(), &first));
    const auto encodedSum = init.bytes.size() + content.bytes.size();
    const auto previousMapAllowance = 4 * (sizeof(PackAttenuationBindingMapV1) +
        first.attenuations.size() * sizeof(PackAttenuationBindingMapV1::Binding));
    ASSERT_GT(first.staging.Bytes(), previousMapAllowance);
    const auto limitedBytes = encodedSum + previousMapAllowance +
        (first.staging.Bytes() - previousMapAllowance) / 2;
    ASSERT_LE(encodedSum + previousMapAllowance, limitedBytes);
    ASSERT_GT(encodedSum + first.staging.Bytes(), limitedBytes);
    RecordProperty("member_encoded_sum", std::to_string(encodedSum));
    RecordProperty("shared_decode_limit", std::to_string(limitedBytes));
    RecordProperty("previous_encoded_map_limit", std::to_string(encodedSum + previousMapAllowance));
    RecordProperty("first_retained_decode_bytes", std::to_string(first.staging.Bytes()));
    {
        auto budget = detail::MakePackDecodeBudget(limitedBytes);
        detail::PackDecodeCharge encoded(budget);
        encoded.Add(init.bytes.size());
        PackCanonicalImage retained;
        ASSERT_EQ(VN_OK, ParsePackCanonicalImageWithBudget(init.bytes.data(), init.bytes.size(),
            &retained, nullptr, budget));
        EXPECT_THROW(encoded.Add(content.bytes.size()), detail::PackDecodeCapacity);
        EXPECT_EQ(init.bytes.size() + retained.staging.Bytes(), budget->live);
    }
    // The old encoded aggregate, including its map allowance, fits. Retaining
    // the first parsed image makes the second encoded owner exceed the ledger.
    for (auto* provider : {&init, &content}) {
        auto budget = detail::MakePackDecodeBudget(limitedBytes);
        detail::PackDecodeCharge encoded(budget);
        encoded.Add(provider->bytes.size());
        PackCanonicalImage image;
        ASSERT_EQ(VN_OK, ParsePackCanonicalImageWithBudget(provider->bytes.data(),
            provider->bytes.size(), &image, nullptr, budget));
        EXPECT_LT(budget->live, limitedBytes);
    }
    for (const auto limit : {limitedBytes, std::uint64_t{128} << 20, std::uint64_t{0}}) {
        SCOPED_TRACE(limit);
        auto config = CanonicalActivationConfig();
        config.maxPackDecodeStagingBytes = limit;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        std::array<VnCanonicalPackSetMemberV1, 2> members{
            Member(PackId("Init"), true, &init).source,
            Member(PackId("content"), false, &content).source};
        std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
        for (auto& row : rows) row.structSize = sizeof(row);
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 1, rows.data(), report));
        const auto prior = session.Engine()->packComposition.PublishedHandle();
        const auto generation = session.Engine()->packComposition.CompositeGeneration();
        members[0].expectedHandle = report.initHandle;
        init.reads = init.releases = content.reads = content.releases = 0;
        const auto result = harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
            report, prior->initHandle, prior->ledger.setRevision);
        EXPECT_EQ(limit == limitedBytes ? VN_PACK_RESIDENT_CAPACITY : VN_OK, result);
        // Reaching the second provider proves the first member parsed successfully.
        EXPECT_EQ(1u, init.reads);
        EXPECT_EQ(1u, content.reads);
        EXPECT_EQ(init.reads, init.releases);
        EXPECT_EQ(content.reads, content.releases);
        if (limit == limitedBytes) {
            EXPECT_EQ(prior.get(), session.Engine()->packComposition.Published());
            EXPECT_EQ(generation, session.Engine()->packComposition.CompositeGeneration());
            EXPECT_EQ(1u, session.Engine()->packs.LoadedCount());
            ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 1, rows.data(),
                report, prior->initHandle, prior->ledger.setRevision));
        } else {
            EXPECT_EQ(generation + 1, session.Engine()->packComposition.CompositeGeneration());
            EXPECT_EQ(2u, session.Engine()->packs.LoadedCount());
        }
    }
}

TEST(CanonicalPackSetActivate, V2ActivationInspectionDiscoversProjectWithoutWeakeningActivation) {
    using namespace v2activation;
    Provider init{Build(true, PackId("Init"))};
    VnPackInspectDescV1 desc{};
    desc.structSize = sizeof(desc);
    desc.pack = {sizeof(VnPackByteSpan), 0, init.bytes.data(), init.bytes.size()};
    desc.maxInputBytes = init.bytes.size() + 4096;
    VnPackInspectReportV1 facts{};
    facts.structSize = sizeof(facts);
    ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&desc, &facts));
    EXPECT_EQ(project, facts.projectId);
    EXPECT_EQ(PackId("Init"), facts.packStableId);
    desc.maxInputBytes = init.bytes.size() - 1;
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectCanonicalPackV1(&desc, &facts));
}

TEST(CanonicalPackSetActivate, RemoteCatalogListsActionsOfActivatedPacks) {
    using namespace v2activation;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    Provider init{Build(true, PackId("Init"))};
    Provider content{Build(false, PackId("content"))};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(PackId("Init"), true, &init), Member(PackId("content"), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    VnRemoteConfig config{};
    config.structSize = sizeof(config);
    config.bindAddress = "127.0.0.1";
    config.applicationName = "Canonical pack set tests";
    ASSERT_EQ(VN_OK, Vn_RemoteStart(&config));
    VnRemoteStatus status{};
    status.structSize = sizeof(status);
    ASSERT_EQ(VN_OK, Vn_RemoteGetStatus(&status));
    VnRemoteClientDesc desc{sizeof(VnRemoteClientDesc), VN_REMOTE_CLIENT_LOCAL_ONLY, "Canonical pack set tests"};
    VnRemoteClient client = 0;
    ASSERT_EQ(VN_OK, Vn_RemoteClientCreate(&desc, &client));
    ASSERT_EQ(VN_OK, Vn_RemoteClientConnect(client, "127.0.0.1", status.tcpPort));
    std::vector<std::uint8_t> data(65536);
    VnRemoteClientEvent event{};
    const auto next = [&](std::uint32_t kind) {
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < limit) {
            Vn_Update();
            event = {};
            event.structSize = sizeof(event);
            if (Vn_RemoteClientPoll(client, &event, data.data(), data.size()) == VN_OK &&
                (event.kind == kind || event.kind == VN_REMOTE_CLIENT_EVENT_FAILED))
                return event.kind == kind;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };
    ASSERT_TRUE(next(VN_REMOTE_CLIENT_EVENT_CONNECTED));
    VnRemoteClientRequest request{};
    request.structSize = sizeof(request);
    request.kind = VN_REMOTE_CLIENT_REQUEST_CATALOG;
    std::uint32_t requestId = 0;
    ASSERT_EQ(VN_OK, Vn_RemoteClientRequest(client, &request, &requestId));
    ASSERT_TRUE(next(VN_REMOTE_CLIENT_EVENT_CATALOG));
    ASSERT_EQ(VN_OK, event.result);
    const auto* rows = reinterpret_cast<const VnRemoteClientCatalogRow*>(data.data());
    EXPECT_TRUE(std::any_of(rows, rows + event.catalogRows, [](const VnRemoteClientCatalogRow& row) {
        return row.kind == VN_REMOTE_CATALOG_ACTION && row.id == action;
    }));
    EXPECT_EQ(VN_OK, Vn_RemoteClientDestroy(client));
}

TEST(CanonicalPackSetActivate, MonitorV3MatchesActualOccurrenceAndRetainsOlderConsumers) {
    using namespace v2activation;
    using namespace harken::monitor;
    for (bool random : {false, true}) {
        SCOPED_TRACE(random);
        EngineSession session(CanonicalActivationConfig(8, 64, 48000));
        ASSERT_EQ(VN_OK, session.InitResult());
        const auto initId = PackId("Init");
        const auto contentId = PackId("action_" + harken::ObjectIdString(action));
        Provider init{Build(true, initId)}, content{BuildPreview(random)};
        std::vector<VnCanonicalPackSetMemberV2> members{
            Member(initId, true, &init), Member(contentId, false, &content)};
        VnCanonicalPackSetActivationReportV1 activation{};
        ASSERT_EQ(VN_OK, Activate(members, activation));
        VnPackInspectDescV1 inspect{};
        inspect.structSize = sizeof(inspect);
        inspect.pack = {sizeof(VnPackByteSpan), 0, content.bytes.data(), content.bytes.size()};
        inspect.init = {sizeof(VnPackByteSpan), 0, init.bytes.data(), init.bytes.size()};
        inspect.rootActionId = action;
        inspect.maxInputBytes = content.bytes.size() + init.bytes.size() + 4096;
        std::array<VnPackOccurrenceFactV1, 2> occurrences{};
        inspect.occurrences = occurrences.data(); inspect.occurrenceCapacity = occurrences.size();
        VnPackMediaFactV1 media{}; inspect.media = &media; inspect.mediaCapacity = 1;
        VnPackInspectReportV1 report{}; report.structSize = sizeof(report);
        ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&inspect, &report));
        std::array<VnMonitorSessionHandle, 3> monitors{};
        for (unsigned i = 0; i != monitors.size(); ++i) {
            VnMonitorSessionDescV2 desc{}; desc.structSize = sizeof(desc);
            desc.requestedExecutionFactVersion = i + 1;
            desc.requestedStreamKindMask = VN_MONITOR_STREAM_EVENT;
            desc.requestedPermissionMask = VN_MONITOR_PERM_OBSERVE_EVENTS;
            desc.consumerQueueBytes = 65536;
            ASSERT_EQ(VN_OK, Vn_MonitorOpenEventSession(reinterpret_cast<const VnMonitorSessionDesc*>(&desc), &monitors[i]));
        }
        StopDrainForTests();
        std::set<std::uint32_t> selected;
        std::array<unsigned, 3> starts{}, retired{};
        std::map<std::uint64_t, VnMonitorPlayableProvenance> active;
        const auto poll = [&] {
            DrainOnceForTests();
            for (unsigned version = 0; version != monitors.size(); ++version) {
                std::array<std::uint8_t, 65536> bytes{};
                VnMonitorPollDesc desc{sizeof(VnMonitorPollDesc), 0, bytes.data(), bytes.size()};
                VnMonitorPollResult result{}; result.structSize = sizeof(result);
                ASSERT_EQ(VN_OK, Vn_MonitorPoll(monitors[version], &desc, &result));
                for (std::size_t at = 0; at < result.bytesWritten;) {
                    std::uint64_t size = 0;
                    ExecutionPayloadReader sizeReader{bytes.data() + at + 16};
                    sizeReader(size);
                    ASSERT_GE(size, kPackedEnvelopeBytes); ASSERT_LE(size, result.bytesWritten - at);
                    VnMonitorRecordHeader header{};
                    ASSERT_TRUE(ReadIdentityHeader(bytes.data() + at, size, header));
                    if (header.recordKind == VN_MONITOR_RECORD_EXECUTION_FACT) {
                        EXPECT_LE(header.recordVersion, version + 1);
                        VnMonitorExecutionFactV3 value{};
                        ASSERT_TRUE(DecodeExecutionFact(header, bytes.data() + at + kPackedEnvelopeBytes, header.payloadBytes, value));
                        if (value.fact.factKind == VN_MONITOR_FACT_PLAYABLE_STARTED) {
                            ++starts[version];
                            if (version == 2) {
                                const auto& actual = value.playable;
                                ASSERT_EQ(VN_MONITOR_PLAYABLE_PROVENANCE_KNOWN, actual.knownFlags);
                                const VnPackOccurrenceFactV1* match = nullptr;
                                for (unsigned n = 0; n < report.occurrenceCount; ++n)
                                    if (occurrences[n].childOrdinal == actual.childOrdinal) match = &occurrences[n];
                                ASSERT_NE(nullptr, match);
                                EXPECT_EQ(match->rootPlayableId, actual.rootPlayableId);
                                EXPECT_EQ(match->rootProgramFingerprint, actual.rootProgramFingerprint);
                                EXPECT_EQ(match->occurrenceFingerprint, actual.occurrenceFingerprint);
                                EXPECT_EQ(match->mediaChecksum, actual.mediaChecksum);
                                EXPECT_EQ(match->soundId, header.stableId);
                                EXPECT_EQ(match->soundProgramFingerprint, header.programSemanticFingerprint);
                                selected.insert(actual.childOrdinal);
                                active[header.instanceHandle] = actual;
                            }
                        }
                        if (value.fact.factKind == VN_MONITOR_FACT_PLAYABLE_RETIRED && value.fact.contentKind == VN_MONITOR_CONTENT_SOUND) {
                            ++retired[version];
                            if (version == 2) {
                                const auto found = active.find(header.instanceHandle);
                                ASSERT_NE(active.end(), found);
                                EXPECT_EQ(found->second.childOrdinal, value.playable.childOrdinal);
                                EXPECT_EQ(found->second.mediaChecksum, value.playable.mediaChecksum);
                                EXPECT_EQ(found->second.occurrenceFingerprint, value.playable.occurrenceFingerprint);
                                active.erase(found);
                            }
                        }
                    }
                    at += size;
                }
            }
        };
        for (unsigned seed = 0; seed != 16; ++seed) {
            VnPostActionDesc post{};
            post.structSize = sizeof(post);
            post.actionId = action;
            post.callerSeed = seed;
            VnActionFiringHandle firing = 0;
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
            for (unsigned block = 0; block != 24; ++block) {
                session.Engine()->nullBackend.Pump(1);
                ASSERT_EQ(VN_OK, Vn_Update());
                poll();
            }
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        }
        for (unsigned i = 0; i != monitors.size(); ++i) {
            EXPECT_EQ(16u, starts[i]); EXPECT_EQ(16u, retired[i]);
            EXPECT_EQ(VN_OK, Vn_MonitorCloseSession(monitors[i]));
        }
        EXPECT_EQ(random ? 2u : 1u, selected.size());
        EXPECT_TRUE(active.empty());
    }
}

TEST(CanonicalPackSetActivate, V2ActivationInspectionKeepsMediaAndOccurrenceFactsDistinct) {
    using namespace v2activation;
    auto init = Build(true, PackId("Init"));
    for (const bool random : {false, true}) {
        SCOPED_TRACE(random ? "Random" : "Sound");
        auto pack = BuildPreview(random);
        VnPackInspectDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.pack = {sizeof(VnPackByteSpan), 0, pack.data(), pack.size()};
        desc.init = {sizeof(VnPackByteSpan), 0, init.data(), init.size()};
        desc.rootActionId = action;
        desc.maxInputBytes = pack.size() + init.size() + 4096;
        VnPackInspectReportV1 report{};
        report.structSize = sizeof(report);
        ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&desc, &report));
        EXPECT_EQ(1u, report.mediaCount);
        ASSERT_EQ(random ? 2u : 1u, report.occurrenceCount);
        EXPECT_EQ(random ? VN_PACK_PREVIEW_RANDOM_SOUNDS : VN_PACK_PREVIEW_SOUND, report.previewKind);
        std::array<VnPackOccurrenceFactV1, 2> rows{};
        VnPackMediaFactV1 media{};
        desc.occurrences = rows.data();
        desc.occurrenceCapacity = 2;
        desc.media = &media;
        desc.mediaCapacity = 1;
        ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&desc, &report));
        EXPECT_EQ(480u, media.frameCount);
        EXPECT_EQ(48000u, media.sampleRate);
        EXPECT_EQ(media.soundId, rows[0].soundId);
        EXPECT_EQ(media.mediaChecksum, rows[0].mediaChecksum);
        EXPECT_NE(0u, rows[0].flags & VN_PACK_OCCURRENCE_FIXED_GAIN);
        EXPECT_FLOAT_EQ(random ? -12.0f : -6.0f, rows[0].fixedGainDb);
        EXPECT_NEAR(std::pow(10.0, rows[0].fixedGainDb / 20.0), rows[0].fixedGainLinear, 1e-6);
        EXPECT_NE(0u, rows[0].flags & VN_PACK_OCCURRENCE_DURATION);
        EXPECT_DOUBLE_EQ(0.01, rows[0].durationSeconds);
        if (random) {
            EXPECT_EQ(rows[0].soundId, rows[1].soundId);
            EXPECT_NE(rows[0].occurrenceFingerprint, rows[1].occurrenceFingerprint);
            EXPECT_FLOAT_EQ(-18.0f, rows[1].fixedGainDb);
            desc.occurrenceCapacity = 1;
            rows[0].fixedGainDb = 123.0f;
            media.frameCount = 99;
            EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectCanonicalPackV1(&desc, &report));
            EXPECT_FLOAT_EQ(123.0f, rows[0].fixedGainDb);
            EXPECT_EQ(99u, media.frameCount);
        }
        pack = BuildPreview(random, true);
        desc.pack = {sizeof(VnPackByteSpan), 0, pack.data(), pack.size()};
        desc.maxInputBytes = pack.size() + init.size() + 4096;
        ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&desc, &report));
        EXPECT_EQ(VN_PACK_PREVIEW_UNSUPPORTED, report.previewKind);
        EXPECT_EQ(0u, report.occurrenceCount);
        EXPECT_EQ(1u, report.mediaCount);
        desc.maxInputBytes = 1;
        EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectCanonicalPackV1(&desc, &report));
    }
}

TEST(CanonicalPackSetActivate, CommandQueueRefusalReturnsPreparedTopologyPlan) {
    VnConfig config = CanonicalActivationConfig();
    config.commandQueueDepth = 16;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto acquired = [&]() {
        std::uint32_t count = 0;
        for (std::uint32_t index = 0; index < engine->topologyPlans.Capacity(); ++index) {
            if (engine->topologyPlans.IsAcquired(index)) ++count;
        }
        return count;
    };
    const auto before = acquired();
    ASSERT_EQ(0u, before);
    for (std::uint32_t index = 0; index < engine->commands.Capacity(); ++index) {
        ASSERT_EQ(VN_OK, Vn_SetBusVolume(VN_BUS_MASTER, -1.0f, 0));
    }
    const auto accepted = engine->commands.PublishedHead();
    const auto consumed = engine->commands.ConsumedCount();
    ASSERT_EQ(engine->commands.Capacity(), accepted - consumed);
    const auto failed = ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-command-pressure");
    ASSERT_EQ(VN_BACKPRESSURE, failed.result);
    EXPECT_EQ(before, acquired());
    EXPECT_EQ(accepted, engine->commands.PublishedHead());
    EXPECT_EQ(consumed, engine->commands.ConsumedCount());
    EXPECT_EQ(nullptr, engine->packComposition.Published());
    EXPECT_EQ(nullptr, PackMasterHolder(engine));
    engine->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto retried = ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-command-pressure");
    ASSERT_EQ(VN_OK, retried.result);
    EXPECT_EQ(before + 1u, acquired());
}

TEST(CanonicalPackSetActivate, PreviewDifferentFingerprintBlocksPack) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-activate-preview";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_FALSE(session.Engine()->busControl.Holders().empty());
    auto& control = session.Engine()->busControl;
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], {}, control.Owners()[0], {true, 0xFEED0001ull, 1, 0xFEEDF00Dull}));
    const auto first = ActivateInitPathV1(directory);
    EXPECT_EQ(VN_IN_USE, first.result);
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], control.Holders()[0], control.Owners()[0], {}));
}

TEST(CanonicalPackSetActivate, MasterBus2WritesPackCookieAndUnloads) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-activate-bus2";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = ActivateInitPathWithBus2V1(directory);
    ASSERT_EQ(VN_OK, first.result);
    ASSERT_NE(0u, first.initHandle);
    const std::uint32_t bus2 =
        session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2));
    ASSERT_NE(harken::kInvalidBusIndex, bus2);
    EXPECT_NE(0u, bus2);
    EXPECT_EQ(first.initHandle, session.Engine()->busControl.Cookies()[bus2]);
    EXPECT_EQ(0u, session.Engine()->busControl.OwnerIds()[bus2]);
    EXPECT_EQ(0u, session.Engine()->busControl.OwnerIds()[0]);

    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = first.initHandle;
    unload.baseSetRevision = first.report.resultSetRevision;
    unload.unloadRevision = first.report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2)));
    EXPECT_TRUE(session.Engine()->buses.AliveAt(0));
}

TEST(CanonicalPackSetActivate, NormalizedMemberPathCopiesShareStagingBudget) {
    auto config = CanonicalActivationConfig();
    config.maxPackDecodeStagingBytes = 64u * 1024u;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::string path(1024, 'a');
    std::array<VnCanonicalPackSetMemberV1, 64> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 64> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        members[i].packStableId = i + 1;
        members[i].packKind = i == 0 ? VN_CANONICAL_PACK_SET_MEMBER_INIT
                                     : VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
        members[i].utf8Path = path.c_str();
        rows[i].structSize = sizeof(rows[i]);
    }
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, harkentest::ActivateCanonicalMembersV1(
        members.data(), static_cast<std::uint32_t>(members.size()), rows.data(), report));
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
}

TEST(CanonicalPackSetActivate, LaterMissingMemberPreservesEmptyState) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "late-member";
    const std::string initPath = (directory / "Init.pack").string();
    const std::string missingPath = (directory / "missing-content.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(initPath, harkentest::BuildMasterOnlyInitBytes()));
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = UINT64_MAX - 1;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = missingPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_NE(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(), report));
    EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
}

TEST(CanonicalPackSetActivate, MasterClashPreservesEmptyPackState) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_FALSE(session.Engine()->busControl.Holders().empty());
    auto& control = session.Engine()->busControl;
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], {}, control.Owners()[0], {true, 0xFEED0001ull, 1, 0xFEEDF00Dull}));
    const auto result = harkentest::ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "master-clash");
    EXPECT_EQ(VN_IN_USE, result.result);
    EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    ASSERT_TRUE(control.PublishOwner(0, control.Owners()[0], control.Holders()[0], control.Owners()[0], {}));
}

TEST(CanonicalPackSetActivate, InitReplaceKeepsHandleAndSingleSlot) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = harkentest::ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "replace");
    ASSERT_EQ(VN_OK, first.result);
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report, first.initHandle, 1));
    EXPECT_EQ(first.initHandle, report.initHandle);
    EXPECT_EQ(first.initHandle, row.handle);
    EXPECT_EQ(1u, session.Engine()->packs.LoadedCount());
}

TEST(CanonicalPackSetActivate, UnloadWithForeignChildPreservesGraph) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = harkentest::ActivateInitPathWithBus2V1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "foreign-child");
    ASSERT_EQ(VN_OK, first.result);
    ASSERT_EQ(VN_OK, Vn_CreateBus(VN_OBJECT_ID(0, 3), VN_OBJECT_ID(0, 2)));
    const auto bus2 = session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2));
    const auto bus3 = session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 3));
    const auto previous = session.Engine()->packComposition.PublishedHandle();
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = first.initHandle;
    unload.baseSetRevision = 1;
    unload.unloadRevision = 2;
    EXPECT_EQ(VN_IN_USE, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(bus2, session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2)));
    EXPECT_EQ(bus2, session.Engine()->buses.ParentOf(bus3));
    EXPECT_EQ(previous, session.Engine()->packComposition.PublishedHandle());
    EXPECT_FALSE(session.Engine()->packSetTombstone.hasTombstone);
}

TEST(CanonicalPackSetActivate, UnloadRetryIncludesBaseRevision) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = harkentest::ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "unload-retry");
    ASSERT_EQ(VN_OK, first.result);
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = first.initHandle;
    unload.baseSetRevision = 1;
    unload.unloadRevision = 2;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    unload.baseSetRevision = 0;
    EXPECT_EQ(VN_REVISION_CONFLICT, Vn_UnloadCanonicalPackSetV1(&unload));
}

struct ReentrantSetProvider {
    std::vector<std::uint8_t> bytes = harkentest::BuildMasterOnlyInitBytes();
    VnAttenuationDesc profile = harkentest::MakeAttenuationDesc(1.0f, 100.0f);
    VnPCMDesc pcm{};
    VnVoiceHandle voice = 0;
    std::uint32_t acquired = 0, released = 0;
    bool invalidSpan = false;
    bool failAcquire = false;

    void Mutate() {
        // Stop before destructive probes if the mutation barrier is missing.
        ASSERT_EQ(VN_IN_USE, Vn_Update());
        EXPECT_EQ(VN_IN_USE, Vn_Init(nullptr));
        EXPECT_EQ(VN_IN_USE, Vn_Term());
        EXPECT_EQ(VN_IN_USE, Vn_LoadPack(nullptr, nullptr));
        EXPECT_EQ(VN_IN_USE, Vn_ReplacePack(0, nullptr));
        EXPECT_EQ(VN_IN_USE, Vn_UnloadCanonicalPackSetV1(nullptr));
        EXPECT_EQ(VN_IN_USE, Vn_Update());
        EXPECT_EQ(VN_IN_USE, Vn_RegisterPCM(harkentest::ObjectId(2), &pcm));
        EXPECT_EQ(VN_IN_USE, Vn_UnregisterPCM(harkentest::ObjectId(1)));
        EXPECT_EQ(VN_IN_USE, Vn_ReplacePCM(harkentest::ObjectId(1), &pcm));
        EXPECT_EQ(VN_IN_USE, Vn_RegisterAttenuation(harkentest::ObjectId(18), &profile));
        EXPECT_EQ(VN_IN_USE, Vn_ReplaceAttenuation(harkentest::ObjectId(17), &profile));
        EXPECT_EQ(VN_IN_USE, Vn_BindVoiceAttenuation(voice, harkentest::ObjectId(17)));
        EXPECT_EQ(VN_IN_USE, Vn_CreateBus(harkentest::ObjectId(444), VN_BUS_MASTER));
        EXPECT_EQ(VN_IN_USE, Vn_DestroyBus(harkentest::ObjectId(50)));
        EXPECT_EQ(VN_IN_USE, Vn_ReparentBus(harkentest::ObjectId(50), VN_BUS_MASTER));
        EXPECT_EQ(VN_IN_USE, Vn_ConnectBusSend(harkentest::ObjectId(50), VN_BUS_MASTER, 0.0f));
        EXPECT_EQ(VN_IN_USE, Vn_DisconnectBusSend(harkentest::ObjectId(50), VN_BUS_MASTER));
        EXPECT_EQ(VN_IN_USE, Vn_SetBusOutputLayout(VN_BUS_MASTER, VN_CHANNEL_LAYOUT_MONO));
        EXPECT_EQ(VN_IN_USE, Vn_SetBusVolume(harkentest::ObjectId(50), -9.0f, 0));
        EXPECT_EQ(VN_IN_USE, Vn_SetValue(harkentest::ObjectId(7), 1.0f));
        EXPECT_EQ(VN_IN_USE, Vn_Stop(voice, 0));
        EXPECT_EQ(VN_IN_USE, Vn_MonitorOpenSession(nullptr, nullptr));
        VnEmitterHandle emitter = 0;
        EXPECT_EQ(VN_IN_USE, Vn_CreateEmitter(&emitter));
        EXPECT_EQ(0u, emitter);
        auto& engine = *harken::detail::ActiveEngine();
        harken::ProjectGenerationInstallViewV1 view;
        harken::PreparedProjectGenerationV1 prepared;
        EXPECT_EQ(harken::ProjectGenerationPrepareStatusV1::Backpressure,
                  harken::PrepareProjectGenerationV1(engine, view, prepared).status);
        EXPECT_EQ(harken::ProjectGenerationCommitStatusV1::Backpressure,
                  harken::CommitPreparedProjectGenerationV1(engine, prepared).status);
        VnSnapshot snapshot{};
        snapshot.structSize = sizeof(snapshot);
        EXPECT_EQ(VN_OK, Vn_CaptureSnapshot(&snapshot));
    }

    static VnResult Acquire(void* context, std::uint64_t, const char*,
                            std::uint32_t, std::uint64_t, VnPackByteSpan* span) {
        auto& self = *static_cast<ReentrantSetProvider*>(context);
        ++self.acquired;
        self.Mutate();
        if (self.failAcquire) { return VN_DEVICE_ERROR; }
        span->structSize = sizeof(*span);
        span->bytes = self.invalidSpan ? nullptr : self.bytes.data();
        span->byteCount = self.invalidSpan ? 0 : self.bytes.size();
        return VN_OK;
    }

    static void Release(void* context, std::uint64_t, VnPackByteSpan) {
        auto& self = *static_cast<ReentrantSetProvider*>(context);
        ++self.released;
        self.Mutate();
    }
};

TEST(CanonicalPackSetActivate, ProviderAcquireAndReleaseRejectAllMutationFamilies) {
    for (int mode = 0; mode != 3; ++mode) {
        SCOPED_TRACE(mode);
        EngineSession session(CanonicalActivationConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        ReentrantSetProvider provider;
        provider.invalidSpan = mode == 1;
        provider.failAcquire = mode == 2;
        const auto samples = harkentest::MakeDC(48000, 0.5f);
        provider.pcm = harkentest::MonoDesc(samples, 48000);
        ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &provider.pcm));
        ASSERT_EQ(VN_OK, Vn_RegisterAttenuation(harkentest::ObjectId(17), &provider.profile));
        ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(50), VN_BUS_MASTER));
        auto play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &provider.voice));
        const auto cookie = engine.registry.CookieOf(harkentest::ObjectId(1));
        VnCanonicalPackSetMemberV1 member{};
        member.structSize = sizeof(member);
        member.packStableId = harkentest::packfoundation::kInitPackStableId;
        member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
        member.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
        member.providerUserData = &provider;
        member.provide = ReentrantSetProvider::Acquire;
        member.release = ReentrantSetProvider::Release;
        VnCanonicalPackSetMemberResultV1 row{};
        row.structSize = sizeof(row);
        VnCanonicalPackSetActivationReportV1 report{};
        EXPECT_EQ(mode == 0 ? VN_OK : VN_PACK_PROVIDER_FAILED,
                  harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
        EXPECT_EQ(1u, provider.acquired);
        EXPECT_EQ(mode == 2 ? 0u : 1u, provider.released);
        EXPECT_EQ(cookie, engine.registry.CookieOf(harkentest::ObjectId(1)));
        EXPECT_EQ(0u, engine.registry.CookieOf(harkentest::ObjectId(2)));
        EXPECT_TRUE(engine.spatial.HasProfile(harkentest::ObjectId(17)));
        EXPECT_FALSE(engine.spatial.HasProfile(harkentest::ObjectId(18)));
        EXPECT_NE(harken::kInvalidBusIndex, engine.buses.FindIndex(harkentest::ObjectId(50)));
        EXPECT_EQ(harken::kInvalidBusIndex, engine.buses.FindIndex(harkentest::ObjectId(444)));
        EXPECT_NE(0u, harkentest::RenderHandle(&engine, provider.voice));
        EXPECT_FALSE(engine.canonicalPackSetBusy);
        ASSERT_EQ(VN_OK, Vn_RegisterAttenuation(harkentest::ObjectId(18), &provider.profile));
        ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(444), VN_BUS_MASTER));
    }
}

TEST(CanonicalPackSetActivate, SinglePackProvidersRejectReentrantMutationAndRecover) {
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "single-pack-provider-reentry";
    std::filesystem::create_directories(directory);
    const auto tracePath = (directory / "provider.vntrace").string();
    for (const bool replace : {false, true}) {
        for (int mode = 0; mode != 5; ++mode) {
            SCOPED_TRACE(replace);
            SCOPED_TRACE(mode);
            auto config = CanonicalActivationConfig();
            config.maxPackDecodeStagingBytes = 64u * 1024u;
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            auto* engine = session.Engine();
            ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.c_str()));
            if (replace) {
                ASSERT_EQ(VN_OK, ActivateInitPathV1(directory).result);
            }
            const auto publication = engine->packComposition.PublishedHandle();
            const auto loadedCount = engine->packs.LoadedCount();
            ReentrantSetProvider provider;
            provider.invalidSpan = mode == 1;
            provider.failAcquire = mode == 2;
            if (mode == 3) provider.bytes.resize(8);
            if (mode == 4) provider.bytes.resize(128u * 1024u);
            const auto samples = harkentest::MakeDC(48000, 0.5f);
            provider.pcm = harkentest::MonoDesc(samples, 48000);
            ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(1), &provider.pcm));
            ASSERT_EQ(VN_OK, Vn_RegisterAttenuation(harkentest::ObjectId(17), &provider.profile));
            ASSERT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(50), VN_BUS_MASTER));
            auto play = harkentest::MakePlayDesc(harkentest::ObjectId(1));
            ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &provider.voice));
            VnPackLoadDesc load{};
            load.structSize = sizeof(load);
            load.flags = VN_PACK_LOAD_FLAG_PROVIDER;
            load.providerUserData = &provider;
            load.provide = ReentrantSetProvider::Acquire;
            load.release = ReentrantSetProvider::Release;
            VnPackHandle handle = 0;
            const auto* desc = reinterpret_cast<const VnPackDesc*>(&load);
            const auto result = replace ? Vn_ReplacePack(UINT64_MAX, desc)
                                        : Vn_LoadPack(desc, &handle);
            const VnResult expected[] = {VN_PACK_INIT_LIFECYCLE, VN_PACK_PROVIDER_FAILED,
                VN_PACK_PROVIDER_FAILED, VN_BAD_PACK, VN_PACK_RESIDENT_CAPACITY};
            EXPECT_EQ(expected[mode], result);
            EXPECT_EQ(1u, provider.acquired);
            EXPECT_EQ(mode == 2 ? 0u : 1u, provider.released);
            EXPECT_EQ(0u, handle);
            ASSERT_EQ(engine, harken::detail::ActiveEngine());
            EXPECT_EQ(publication, engine->packComposition.PublishedHandle());
            EXPECT_EQ(loadedCount, engine->packs.LoadedCount());
            EXPECT_FALSE(engine->canonicalPackSetBusy);
            ASSERT_NE(nullptr, engine->trace);
            EXPECT_TRUE(engine->trace->Active());
            EXPECT_EQ(VN_OK, Vn_TraceStop());
            EXPECT_EQ(VN_OK, Vn_Update());
            EXPECT_EQ(VN_OK, Vn_CreateBus(harkentest::ObjectId(444), VN_BUS_MASTER));
        }
    }
}

TEST(CanonicalPackSetActivate, SameRevisionWrongExpectedHandleIsNotExactRetry) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = ActivateInitPathV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "retry-wrong-handle");
    ASSERT_EQ(VN_OK, first.result);
    const auto prior = session.Engine()->packComposition.PublishedHandle();
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_NE(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report, first.initHandle + 1));
    member.expectedHandle = first.initHandle + 1;
    EXPECT_NE(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    EXPECT_EQ(prior, session.Engine()->packComposition.PublishedHandle());
    EXPECT_EQ(1u, session.Engine()->packs.LoadedCount());
    member.expectedHandle = 0;
    EXPECT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    EXPECT_EQ(first.initHandle, row.handle);
}

TEST(CanonicalPackSetActivate, LoadPackRefusesCurrentVintageInit) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-loadpack-init";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto written = ActivateInitPathV1(directory);
    ASSERT_EQ(VN_OK, written.result);
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = written.initHandle;
    unload.baseSetRevision = written.report.resultSetRevision;
    unload.unloadRevision = written.report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));

    VnPackLoadDesc load{};
    load.structSize = sizeof(load);
    load.utf8Path = written.initPath.c_str();
    VnPackHandle handle = 0;
    const VnResult loaded =
        Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&load), &handle);
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE, loaded);
    EXPECT_EQ(0u, handle);

    VnPackDesc vintage{};
    vintage.structSize = sizeof(vintage);
    vintage.utf8Path = written.initPath.c_str();
    VnPackHandle vintageHandle = 0;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE, Vn_LoadPack(&vintage, &vintageHandle));
    EXPECT_EQ(0u, vintageHandle);
}

TEST(CanonicalPackSetActivate, LoadPackRefusesInitWithoutKind24Snapshot) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    using namespace harkentest::packfoundation;
    ImageBuilder builder(HK_PACK_KIND_INIT);
    std::uint64_t bodyBytes = 0;
    auto partition = PartitionPayload(kInitPackStableId, 1, 0, 0, &bodyBytes);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
                     RequirementPayload(kInitPackStableId, 1, 1, 0, bodyBytes));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION,
                     kInitPackStableId, std::move(partition));
    auto bytes = builder.Build();
    VnPackLoadDesc load{};
    load.structSize = sizeof(load);
    load.flags = VN_PACK_LOAD_FLAG_PROVIDER;
    load.providerUserData = &bytes;
    load.provide = [](void* data, std::uint64_t, const char*, std::uint32_t,
                      std::uint64_t, VnPackByteSpan* out) -> VnResult {
        const auto& owned = *static_cast<const std::vector<std::uint8_t>*>(data);
        out->structSize = sizeof(*out);
        out->bytes = owned.data();
        out->byteCount = owned.size();
        return VN_OK;
    };
    VnPackHandle handle = 0;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&load), &handle));
    EXPECT_EQ(0u, handle);
}

TEST(CanonicalPackSetActivate, RetiredRequirementVintageIsRejected) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    using namespace harkentest::packfoundation;
    auto payload = RequirementPayload(kInitPackStableId, 1, 1, 0, 0);
    ImageBuilder builder(HK_PACK_KIND_INIT);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
                     std::move(payload), 1u);
    const auto activation = harkentest::ActivateInitBytesV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-retired-requirement",
        builder.Build(), kInitPackStableId);
    EXPECT_EQ(activation.result, VN_PACK_INCOMPATIBLE);
    EXPECT_EQ(activation.initHandle, 0u);
    EXPECT_EQ(session.Engine()->packs.LoadedCount(), 0u);
    EXPECT_EQ(PackMasterHolder(session.Engine()), nullptr);

    VnPackLoadDesc load{};
    load.structSize = sizeof(load);
    load.utf8Path = activation.initPath.c_str();
    VnInitPackInspectReport report{};
    report.structSize = sizeof(report);
    EXPECT_EQ(VN_PACK_INCOMPATIBLE, Vn_InspectInitPack(&load, &report));
    EXPECT_EQ(report.packStableId, 0u);
    VnPackHandle handle = 0;
    EXPECT_EQ(VN_PACK_INCOMPATIBLE,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&load), &handle));
    EXPECT_EQ(handle, 0u);
}

TEST(CanonicalPackSetActivate, InspectInitWithoutKind24SnapshotIsBadPack) {
    using namespace harkentest::packfoundation;
    ImageBuilder builder(HK_PACK_KIND_INIT);
    std::uint64_t bodyBytes = 0;
    auto partition = PartitionPayload(kInitPackStableId, 1, 0, 0, &bodyBytes);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
                     RequirementPayload(kInitPackStableId, 1, 1, 0, bodyBytes));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION,
                     kInitPackStableId, std::move(partition));
    auto bytes = builder.Build();
    VnPackLoadDesc load{};
    load.structSize = sizeof(load);
    load.flags = VN_PACK_LOAD_FLAG_PROVIDER;
    load.providerUserData = &bytes;
    load.provide = [](void* data, std::uint64_t, const char*, std::uint32_t,
                      std::uint64_t, VnPackByteSpan* out) -> VnResult {
        const auto& owned = *static_cast<const std::vector<std::uint8_t>*>(data);
        out->structSize = sizeof(*out);
        out->bytes = owned.data();
        out->byteCount = owned.size();
        return VN_OK;
    };
    VnInitPackInspectReport report{};
    report.structSize = sizeof(report);
    EXPECT_EQ(VN_BAD_PACK, Vn_InspectInitPack(&load, &report));
    EXPECT_EQ(VN_BAD_PACK, report.result);
}

TEST(CanonicalPackSetActivate, ActivateInitWithoutKind24SnapshotIsBadPack) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    using namespace harkentest::packfoundation;
    ImageBuilder builder(HK_PACK_KIND_INIT);
    std::uint64_t bodyBytes = 0;
    auto partition = PartitionPayload(kInitPackStableId, 1, 0, 0, &bodyBytes);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, kInitPackStableId,
                     RequirementPayload(kInitPackStableId, 1, 1, 0, bodyBytes));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION,
                     kInitPackStableId, std::move(partition));
    const auto result = harkentest::ActivateInitBytesV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-no-kind24",
        builder.Build(), kInitPackStableId);
    EXPECT_EQ(VN_BAD_PACK, result.result);
    EXPECT_EQ(0u, result.initHandle);
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
}

TEST(CanonicalPackSetActivate, LoadPackRefusesLiveActivatedInit) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-loadpack-live-init";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto written = ActivateInitPathV1(directory);
    ASSERT_EQ(VN_OK, written.result);
    ASSERT_NE(0u, written.initHandle);

    VnPackLoadDesc load{};
    load.structSize = sizeof(load);
    load.utf8Path = written.initPath.c_str();
    VnPackHandle handle = 0;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&load), &handle));
    EXPECT_EQ(0u, handle);
}

TEST(CanonicalPackSetActivate, PendingVoiceRecipePinsPackAttenuationGeneration) {
    constexpr std::uint32_t kBlock = 256;
    constexpr std::uint32_t kRate = 48000;
    VnConfig config = CanonicalActivationConfig(1, kBlock, kRate);
    config.voiceStealPolicy = 2;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    harken::Engine* engine = session.Engine();

    const std::vector<float> dc = harkentest::MakeDC(kRate, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, kRate);
    const VnSoundId sound = harkentest::ObjectId(1);
    const VnAttenuationId atten = harkentest::ObjectId(55);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));

    const VnAttenuationDesc firstProfile =
        harkentest::MakeAttenuationDesc(1.0f, 100.0f);
    const harken::Spatializer::PackProfileInput firstInput{atten, &firstProfile};
    harken::Spatializer::PreparedProfileSet prepared;
    ASSERT_EQ(VN_OK, engine->spatial.PreparePackProfiles(
                         &firstInput, 1, 1, &prepared));
    engine->spatial.CommitPreparedSet(&prepared);
    ASSERT_EQ(1u, engine->spatial.CurrentProfileGeneration(atten));

    constexpr VnPackHandle kRecipeHandle = 1;
    harken::PackLogicStore::PreparedClaimToken token;
    ASSERT_EQ(VN_OK, engine->logicPacks.PrepareClaim(kRecipeHandle, &token));
    harken::PackLogicRecord content;
    harken::PackLogicImage::VoiceRecipe recipe;
    recipe.header.playableId = sound;
    recipe.spatial.attenuationId = atten;
    recipe.spatial.distanceScale = 1.0f;
    content.voiceRecipes.push_back(std::move(recipe));
    engine->logicPacks.CommitPreparedClaim(&token, std::move(content));
    ASSERT_NE(nullptr, engine->logicPacks.FindVoiceRecipe(sound));

    VnVoiceHandle incumbent = 0;
    VnPlayDesc play = harkentest::MakePlayDesc(sound);
    play.priority = 128;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &incumbent));
    engine->nullBackend.Pump(1);

    VnVoiceHandle incoming = 0;
    VnPlayDesc play3d =
        harkentest::MakePlayDesc3D(sound, 0.0f, 0.0f, -50.5f, 0.0f);
    play3d.priority = 128;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play3d, &incoming));
    ASSERT_EQ(harken::VoiceLedger::HandleKind::Pending,
              engine->ledger.Classify(incoming).kind);
    const std::uint32_t slot = engine->ledger.Classify(incoming).ledgerSlot;
    const harken::PendingStartRecord& rec = engine->pendingStarts[slot];
    EXPECT_TRUE(rec.hasAttenuation);
    EXPECT_EQ(atten, rec.attenuationId);
    EXPECT_EQ(1u, rec.attenuationGeneration);
    EXPECT_TRUE(rec.hasDistanceScale);

    const VnAttenuationDesc nextProfile =
        harkentest::MakeAttenuationDesc(1.0f, 200.0f);
    const harken::Spatializer::PackProfileInput nextInput{atten, &nextProfile};
    harken::Spatializer::PreparedProfileSet replaced;
    const std::vector<harken::Spatializer::RetainedProfileKey> retained{
        {atten, rec.attenuationGeneration}};
    ASSERT_EQ(VN_OK, engine->spatial.PreparePackProfiles(
                         &nextInput, 1, 2, &replaced, retained));
    engine->spatial.CommitPreparedSet(&replaced);
    EXPECT_NE(nullptr, engine->spatial.FindProfile(atten, 1));
    EXPECT_NE(nullptr, engine->spatial.FindProfile(atten, 2));
    EXPECT_EQ(2u, engine->spatial.CurrentProfileGeneration(atten));

    engine->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    const auto before = engine->mixer.BlocksRendered();
    harkentest::Capture firstBlock;
    harkentest::PumpAndCapture(engine, 1, firstBlock);
    ASSERT_EQ(before + 1, engine->mixer.BlocksRendered());
    ASSERT_EQ(kBlock, firstBlock.left.size());
    for (std::uint32_t frame = 0; frame < kBlock; ++frame) {
        EXPECT_NEAR(0.25f, firstBlock.left[frame], 1e-5f) << frame;
        EXPECT_NEAR(0.25f, firstBlock.right[frame], 1e-5f) << frame;
    }
    harken::Spatializer::SpatialVoiceState spatial{};
    ASSERT_TRUE(engine->spatial.CaptureVoice(
        harkentest::RenderHandle(engine, incoming), &spatial));
    EXPECT_EQ(atten, spatial.attenuationId);
    EXPECT_EQ(1u, spatial.attenuationGeneration);
    EXPECT_EQ(VN_OK, engine->spatial.BindVoice(
                         harkentest::RenderHandle(engine, incoming), atten, 1));
    ASSERT_EQ(VN_OK, Vn_StopAll(0));
    for (unsigned step = 0; step < 4; ++step) {
        engine->nullBackend.Pump(2);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    EXPECT_EQ(nullptr, engine->spatial.FindProfile(atten, 1));
}

TEST(CanonicalPackSetActivate, ContentWrongInitTripleIsStaleRevision) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-stale-triple";
    const auto bus = harkentest::packfoundation::DefaultRuntimeBusFixture();
    auto wrong = bus.triple;
    ++wrong.busContentGeneration;
    std::uint64_t bodyBytes = 0;
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::BuildMasterOnlyInitBytes(
            harkentest::packfoundation::kInitPackStableId, bus)));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::packfoundation::BuildContentWithInitDependency(
            harkentest::packfoundation::kResidentPackStableId, 1,
            harkentest::packfoundation::kInitPackStableId, 1, wrong, &bodyBytes)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_PACK_STALE_REVISION,
              harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                    report));
    EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
}

TEST(CanonicalPackSetActivate, SnapshotSendInstallsProspectiveEdge) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    constexpr float kLevelDb = -6.0f;
    const auto first = harkentest::ActivateInitBytesV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-send",
        harkentest::BuildMasterSendInitBytes(kLevelDb),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    auto* engine = session.Engine();
    const auto source = engine->buses.FindIndex(VN_OBJECT_ID(0, 2));
    const auto target = engine->buses.FindIndex(VN_OBJECT_ID(0, 3));
    ASSERT_NE(harken::kInvalidBusIndex, source);
    ASSERT_NE(harken::kInvalidBusIndex, target);
    float expected = 0.0f;
    ASSERT_TRUE(harken::TryVolumeGainFromDb(kLevelDb, &expected));
    bool found = false;
    for (std::uint32_t planIndex = 0; planIndex < engine->topologyPlans.Capacity();
         ++planIndex) {
        if (!engine->topologyPlans.IsAcquired(planIndex)) {
            continue;
        }
        const auto plan = engine->topologyPlans.View(planIndex);
        if (!plan.valid || plan.sendTargets == nullptr ||
            plan.preparedSendLevels == nullptr || plan.sendLevelApply == nullptr) {
            continue;
        }
        const auto range = plan.Sends(source);
        for (std::uint32_t slot = 0; slot < range.count; ++slot) {
            const auto flat = range.first + slot;
            if (plan.sendTargets[flat] != target || plan.sendLevelApply[flat] == 0) {
                continue;
            }
            EXPECT_NEAR(expected, plan.preparedSendLevels[flat], 1.0e-5f);
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

TEST(CanonicalPackSetActivate, SnapshotSendPreservesForeignLiveSend) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto foreignSource = VN_OBJECT_ID(0, 80);
    const auto foreignTarget = VN_OBJECT_ID(0, 81);
    ASSERT_EQ(VN_OK, Vn_CreateBus(foreignSource, VN_BUS_MASTER));
    ASSERT_EQ(VN_OK, Vn_CreateBus(foreignTarget, VN_BUS_MASTER));
    ASSERT_EQ(VN_OK, Vn_ConnectBusSend(foreignSource, foreignTarget, -9.0f));
    auto* engine = session.Engine();
    const auto sourceSlot = engine->buses.FindIndex(foreignSource);
    const auto targetSlot = engine->buses.FindIndex(foreignTarget);
    ASSERT_NE(harken::kInvalidBusIndex, sourceSlot);
    ASSERT_NE(harken::kInvalidBusIndex, targetSlot);
    const auto sendSlots = engine->config.busSendSlotsPerBus;
    std::uint32_t foreignSlot = sendSlots;
    for (std::uint32_t slot = 0; slot < sendSlots; ++slot) {
        if (LogicalSendAt(*engine, sourceSlot, slot).target ==
            targetSlot) foreignSlot = slot;
    }
    ASSERT_LT(foreignSlot, sendSlots);
    const auto foreignFlat = static_cast<std::size_t>(sourceSlot) * sendSlots + foreignSlot;
    const auto first = harkentest::ActivateInitBytesV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-foreign-send",
        harkentest::BuildMasterSendInitBytes(-6.0f),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    EXPECT_EQ(targetSlot, LogicalSendAt(*engine, sourceSlot, foreignSlot).target);
    EXPECT_FLOAT_EQ(-9.0f, LogicalSendAt(*engine, sourceSlot, foreignSlot).levelDb);
    EXPECT_EQ(0u, LogicalSendAt(*engine, sourceSlot, foreignSlot).ownerCookie);
    const auto packSource = engine->buses.FindIndex(VN_OBJECT_ID(0, 2));
    ASSERT_NE(harken::kInvalidBusIndex, packSource);
    const auto packTarget = engine->buses.FindIndex(VN_OBJECT_ID(0, 3));
    ASSERT_NE(harken::kInvalidBusIndex, packTarget);
    bool foundPackSend = false;
    for (std::uint32_t slot = 0; slot < sendSlots; ++slot) {
        const auto flat = static_cast<std::size_t>(packSource) * sendSlots + slot;
        if (LogicalSendAt(*engine, packSource, slot).target != packTarget) continue;
        EXPECT_EQ(first.initHandle, LogicalSendAt(*engine, packSource, slot).ownerCookie);
        EXPECT_FLOAT_EQ(-6.0f, LogicalSendAt(*engine, packSource, slot).levelDb);
        EXPECT_EQ(VN_IN_USE, Vn_SetBusSendLevel(VN_OBJECT_ID(0, 2),
            VN_OBJECT_ID(0, 3), -12.0f, 0));
        EXPECT_EQ(VN_IN_USE, Vn_DisconnectBusSend(VN_OBJECT_ID(0, 2),
            VN_OBJECT_ID(0, 3)));
        foundPackSend = true;
    }
    EXPECT_TRUE(foundPackSend);
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = first.initHandle;
    unload.baseSetRevision = first.report.resultSetRevision;
    unload.unloadRevision = first.report.resultSetRevision + 1;
    engine->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(targetSlot, LogicalSendAt(*engine, sourceSlot, foreignSlot).target);
    EXPECT_FLOAT_EQ(-9.0f, LogicalSendAt(*engine, sourceSlot, foreignSlot).levelDb);
}

TEST(CanonicalPackSetActivate, ForeignSendCycleRefusesReplacementAndAllowsRetry) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-foreign-cycle";
    const auto initialBus = harkentest::packfoundation::MasterSendRuntimeBusFixture(0.0f, 0);
    const auto first = harkentest::ActivateInitBytesV1(directory,
        harkentest::BuildMasterOnlyInitBytes(
            harkentest::packfoundation::kInitPackStableId, initialBus),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    const auto foreignBus = VN_OBJECT_ID(0, 3);
    const auto packBus = VN_OBJECT_ID(0, 2);
    ASSERT_EQ(VN_OK, Vn_ConnectBusSend(foreignBus, packBus, -9.0f));
    auto* engine = session.Engine();
    const auto foreignSlot = engine->buses.FindIndex(foreignBus);
    const auto packSlot = engine->buses.FindIndex(packBus);
    ASSERT_NE(harken::kInvalidBusIndex, foreignSlot);
    ASSERT_NE(harken::kInvalidBusIndex, packSlot);
    const auto sendSlots = engine->config.busSendSlotsPerBus;
    std::uint32_t edgeSlot = sendSlots;
    for (std::uint32_t slot = 0; slot < sendSlots; ++slot) {
        if (LogicalSendAt(*engine, foreignSlot, slot).target ==
            packSlot) edgeSlot = slot;
    }
    ASSERT_LT(edgeSlot, sendSlots);
    const auto foreignFlat = static_cast<std::size_t>(foreignSlot) * sendSlots + edgeSlot;
    const auto beforePublication = engine->packComposition.PublishedHandle();
    const auto beforeRevision = engine->acceptedBusTopologyRevision;
    const auto candidatePath = (directory / "replacement.pack").string();
    const auto activate = [&](VnCanonicalPackSetActivationReportV1* report) -> VnResult {
        const auto fixture = harkentest::packfoundation::MasterSendRuntimeBusFixture(
            -6.0f);
        if (!harkentest::WriteBytes(candidatePath,
            harkentest::BuildMasterOnlyInitBytes(
                harkentest::packfoundation::kInitPackStableId, fixture)))
            return VN_DEVICE_ERROR;
        VnCanonicalPackSetMemberV1 member{};
        member.structSize = sizeof(member);
        member.packStableId = harkentest::packfoundation::kInitPackStableId;
        member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
        member.expectedHandle = first.initHandle;
        member.utf8Path = candidatePath.c_str();
        VnCanonicalPackSetMemberResultV1 row{};
        row.structSize = sizeof(row);
        return harkentest::ActivateCanonicalMembersV1(
            &member, 1, &row, *report, first.initHandle,
            first.report.resultSetRevision);
    };
    VnCanonicalPackSetActivationReportV1 refused{};
    EXPECT_EQ(VN_BAD_PACK, activate(&refused));
    EXPECT_EQ(beforePublication, engine->packComposition.PublishedHandle());
    EXPECT_EQ(beforeRevision, engine->acceptedBusTopologyRevision);
    EXPECT_EQ(packSlot, LogicalSendAt(*engine, foreignSlot, edgeSlot).target);
    EXPECT_FLOAT_EQ(-9.0f, LogicalSendAt(*engine, foreignSlot, edgeSlot).levelDb);
    EXPECT_EQ(0u, LogicalSendAt(*engine, foreignSlot, edgeSlot).ownerCookie);
    ASSERT_EQ(VN_OK, Vn_DisconnectBusSend(foreignBus, packBus));
    engine->nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    VnCanonicalPackSetActivationReportV1 accepted{};
    ASSERT_EQ(VN_OK, activate(&accepted));
    EXPECT_EQ(first.report.resultSetRevision + 1, accepted.resultSetRevision);
    EXPECT_EQ(harken::kInvalidBusIndex, LogicalSendAt(*engine, foreignSlot, edgeSlot).target);
    EXPECT_EQ(0u, LogicalSendAt(*engine, foreignSlot, edgeSlot).ownerCookie);
}

TEST(CanonicalPackSetActivate, ForeignSendAndPackSendGrowBeyondLegacyCapacity) {
    auto config = CanonicalActivationConfig();
    config.busSendSlotsPerBus = 1;
    harkentest::EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-foreign-capacity";
    const auto first = harkentest::ActivateInitPathWithBus2V1(directory);
    ASSERT_EQ(VN_OK, first.result);
    const auto foreignBus = VN_OBJECT_ID(0, 80);
    const auto packBus = VN_OBJECT_ID(0, 2);
    ASSERT_EQ(VN_OK, Vn_CreateBus(foreignBus, VN_BUS_MASTER));
    ASSERT_EQ(VN_OK, Vn_ConnectBusSend(packBus, foreignBus, -9.0f));
    auto* engine = session.Engine();
    const auto packSlot = engine->buses.FindIndex(packBus);
    const auto foreignSlot = engine->buses.FindIndex(foreignBus);
    ASSERT_NE(harken::kInvalidBusIndex, packSlot);
    ASSERT_NE(harken::kInvalidBusIndex, foreignSlot);
    const auto foreignFlat = static_cast<std::size_t>(packSlot);
    const auto beforePublication = engine->packComposition.PublishedHandle();
    const auto beforeRevision = engine->acceptedBusTopologyRevision;
    const auto candidatePath = (directory / "replacement.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(candidatePath,
        harkentest::BuildMasterSendInitBytes(-6.0f)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = candidatePath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(
        &member, 1, &row, report, first.initHandle,
        first.report.resultSetRevision));
    EXPECT_EQ(foreignSlot, LogicalSendAt(*engine, packSlot, 0).target);
    EXPECT_FLOAT_EQ(-9.0f, LogicalSendAt(*engine, packSlot, 0).levelDb);
    EXPECT_EQ(0u, LogicalSendAt(*engine, packSlot, 0).ownerCookie);
    const auto* authored = engine->busSends.Find(packSlot, engine->buses.FindIndex(VN_OBJECT_ID(0, 3)));
    ASSERT_NE(nullptr, authored);
    EXPECT_EQ(report.initHandle, authored->ownerCookie);
    EXPECT_FLOAT_EQ(-6.0f, authored->levelDb);
    EXPECT_EQ(2u, engine->busSends.From(packSlot).size());
}

TEST(CanonicalPackSetActivate, DuplicateSnapshotSendIsBadPack) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto first = harkentest::ActivateInitBytesV1(
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-dup-send",
        harkentest::BuildMasterSendInitBytes(-6.0f,
                                            harkentest::packfoundation::kInitPackStableId,
                                            2),
        harkentest::packfoundation::kInitPackStableId);
    EXPECT_EQ(VN_BAD_PACK, first.result);
    EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
}

TEST(CanonicalPackSetActivate, ExactRetryIncludesProviderIdentity) {
    harkentest::EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    struct Provider {
        std::vector<std::uint8_t> bytes = harkentest::BuildMasterOnlyInitBytes();
        static VnResult Acquire(void* context, std::uint64_t, const char*,
                                std::uint32_t, std::uint64_t, VnPackByteSpan* span) {
            auto& self = *static_cast<Provider*>(context);
            span->structSize = sizeof(*span);
            span->bytes = self.bytes.data();
            span->byteCount = self.bytes.size();
            return VN_OK;
        }
        static void Release(void*, std::uint64_t, VnPackByteSpan) {}
    };
    Provider firstProvider;
    Provider secondProvider;
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
    member.providerUserData = &firstProvider;
    member.provide = Provider::Acquire;
    member.release = Provider::Release;
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    const auto firstHandle = report.initHandle;
    ASSERT_NE(0u, firstHandle);
    member.providerUserData = &secondProvider;
    EXPECT_NE(VN_OK,
              harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    ASSERT_NE(nullptr, session.Engine()->packComposition.Published());
    EXPECT_EQ(firstHandle, session.Engine()->packComposition.Published()->initHandle);
    member.providerUserData = &firstProvider;
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
    EXPECT_EQ(firstHandle, report.initHandle);
}


std::uint32_t ReadTraceU32(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    std::uint32_t value = 0;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

std::uint64_t ReadTraceU64(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    std::uint64_t value = 0;
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool SkipTraceFileRef(const std::vector<std::uint8_t>& bytes, std::size_t* offset) {
    if (*offset + sizeof(std::uint32_t) > bytes.size()) {
        return false;
    }
    const std::uint32_t len = ReadTraceU32(bytes, *offset);
    *offset += sizeof(std::uint32_t);
    if (len != harken::kTraceStrNull) {
        if (*offset + len > bytes.size()) {
            return false;
        }
        *offset += len;
    }
    if (*offset + sizeof(std::uint64_t) + 1 > bytes.size()) {
        return false;
    }
    *offset += sizeof(std::uint64_t) + 1;
    return true;
}

std::uint32_t CountTraceCall(const std::vector<std::uint8_t>& bytes, std::uint16_t want) {
    if (bytes.size() < harken::kTraceFixedHeaderBytes) {
        return 0;
    }
    std::size_t offset = ReadTraceU32(bytes, 8);
    std::uint32_t count = 0;
    while (offset + harken::kTraceRecordHeaderBytes <= bytes.size()) {
        const std::uint32_t payloadBytes = ReadTraceU32(bytes, offset);
        const std::uint16_t type = static_cast<std::uint16_t>(
            bytes[offset + 4] | (static_cast<std::uint16_t>(bytes[offset + 5]) << 8));
        offset += harken::kTraceRecordHeaderBytes;
        if (offset + payloadBytes > bytes.size()) {
            break;
        }
        if (type == harken::kTraceRecordApiCall && payloadBytes >= 2) {
            const std::uint16_t callId = static_cast<std::uint16_t>(
                bytes[offset] | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8));
            if (callId == want) {
                ++count;
            }
        }
        offset += payloadBytes;
    }
    return count;
}

bool FindActivate135Tail(const std::vector<std::uint8_t>& bytes, std::uint64_t* initHandle,
                         std::uint64_t* outputHandle, std::uint32_t* result,
                         std::uint32_t* providerTag, std::uint32_t* pathPresent) {
    if (bytes.size() < harken::kTraceFixedHeaderBytes) {
        return false;
    }
    std::size_t offset = ReadTraceU32(bytes, 8);
    while (offset + harken::kTraceRecordHeaderBytes <= bytes.size()) {
        const std::uint32_t payloadBytes = ReadTraceU32(bytes, offset);
        const std::uint16_t type = static_cast<std::uint16_t>(
            bytes[offset + 4] | (static_cast<std::uint16_t>(bytes[offset + 5]) << 8));
        const std::size_t payload = offset + harken::kTraceRecordHeaderBytes;
        if (payload + payloadBytes > bytes.size()) {
            return false;
        }
        const std::size_t recordEnd = payload + payloadBytes;
        offset = recordEnd;
        if (type != harken::kTraceRecordApiCall || payloadBytes < 4) {
            continue;
        }
        const std::uint16_t callId = static_cast<std::uint16_t>(
            bytes[payload] | (static_cast<std::uint16_t>(bytes[payload + 1]) << 8));
        if (callId != harken::kTraceCallActivateCanonicalPackSet) {
            continue;
        }
        std::size_t cursor = payload + 4;
        const auto pull32 = [&](std::uint32_t* out) {
            if (cursor + sizeof(std::uint32_t) > recordEnd) {
                return false;
            }
            *out = ReadTraceU32(bytes, cursor);
            cursor += sizeof(std::uint32_t);
            return true;
        };
        const auto pull64 = [&](std::uint64_t* out) {
            if (cursor + sizeof(std::uint64_t) > recordEnd) {
                return false;
            }
            *out = ReadTraceU64(bytes, cursor);
            cursor += sizeof(std::uint64_t);
            return true;
        };
        const auto skip32 = [&](std::uint32_t count) {
            const std::size_t bytesNeeded = sizeof(std::uint32_t) * static_cast<std::size_t>(count);
            if (cursor + bytesNeeded > recordEnd) {
                return false;
            }
            cursor += bytesNeeded;
            return true;
        };
        const auto skip64 = [&](std::uint32_t count) {
            const std::size_t bytesNeeded = sizeof(std::uint64_t) * static_cast<std::size_t>(count);
            if (cursor + bytesNeeded > recordEnd) {
                return false;
            }
            cursor += bytesNeeded;
            return true;
        };
        std::uint32_t vintage = 0;
        if (!pull32(&vintage) || vintage != 1u || !skip32(2) || !skip64(3)) {
            return false;
        }
        std::uint32_t memberCount = 0;
        if (!pull32(&memberCount) || memberCount == 0 || !skip32(1)) {
            return false;
        }
        for (std::uint32_t i = 0; i < memberCount; ++i) {
            std::uint32_t tag = 0;
            std::uint32_t present = 0;
            if (!skip32(2) || !skip64(2) || !skip32(2) || !pull32(&tag) || tag > 2u ||
                !pull32(&present) || present > 1u) {
                return false;
            }
            if (i == 0) {
                *providerTag = tag;
                *pathPresent = present;
            }
            if (!SkipTraceFileRef(bytes, &cursor) || cursor > recordEnd) {
                return false;
            }
        }
        std::uint32_t replayClass = 0;
        std::uint32_t outputCount = 0;
        if (!pull32(result) || !pull32(&replayClass) || replayClass != 0u || !skip32(2) ||
            !pull64(initHandle) || !skip64(6) || !pull32(&outputCount) ||
            outputCount != memberCount || !skip32(1)) {
            return false;
        }
        for (std::uint32_t i = 0; i < outputCount; ++i) {
            std::uint64_t handle = 0;
            if (!skip32(1) || !skip64(1) || !pull64(&handle)) {
                return false;
            }
            if (i == 0) {
                *outputHandle = handle;
            }
        }
        return cursor == recordEnd;
    }
    return false;
}

TEST(CanonicalPackSetActivate, TraceActiveActivationAndUnloadRemainAvailable) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-trace-active";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::string tracePath =
        (std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set.vtrc").string();
    std::filesystem::create_directories(std::filesystem::path(HARKEN_TEMP_DIR));
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.c_str()));
    const auto activated = ActivateInitPathV1(directory);
    EXPECT_EQ(VN_OK, activated.result);
    EXPECT_NE(0u, activated.initHandle);
    EXPECT_NE(nullptr, PackMasterHolder(session.Engine()));
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = activated.initHandle;
    unload.baseSetRevision = 1;
    unload.unloadRevision = 2;
    EXPECT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    ASSERT_EQ(VN_OK, Vn_TraceStop());
}

TEST(CanonicalPackSetActivate, TraceStartActivateWritesCall135) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-activate-journal";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::filesystem::path tracePath =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-activate-journal.vtrc";
    std::filesystem::create_directories(tracePath.parent_path());
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.string().c_str()));
    const auto activated = ActivateInitPathV1(directory);
    EXPECT_EQ(VN_OK, activated.result);
    EXPECT_NE(0u, activated.initHandle);
    ASSERT_EQ(VN_OK, Vn_TraceStop());

    std::ifstream in(tracePath, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
    EXPECT_EQ(1u, CountTraceCall(bytes, harken::kTraceCallActivateCanonicalPackSet));
    std::uint64_t initHandle = 0;
    std::uint64_t outputHandle = 0;
    std::uint32_t result = 0;
    std::uint32_t providerTag = 99;
    std::uint32_t pathPresent = 99;
    ASSERT_TRUE(FindActivate135Tail(bytes, &initHandle, &outputHandle, &result,
                                    &providerTag, &pathPresent));
    EXPECT_EQ(static_cast<std::uint32_t>(VN_OK), result);
    EXPECT_EQ(0u, providerTag);
    EXPECT_EQ(1u, pathPresent);
    EXPECT_EQ(activated.initHandle, initHandle);
    EXPECT_EQ(activated.initHandle, outputHandle);
    EXPECT_NE(0u, outputHandle);
}

int ReplayV2ActivationTrace(const std::filesystem::path& tracePath, std::string& output,
                            const std::filesystem::path& capture = {}, bool reportPackResults = false) {
    std::string command = std::string("\"") + HARKEN_HOST_PATH +
        "\" trace-replay \"" + tracePath.string() + "\"";
    if (!capture.empty()) command += " --capture \"" + capture.string() + "\"";
    if (reportPackResults) command += " --pack-results";
    command += " 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\"";
    FILE* pipe = _popen(command.c_str(), "rt");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    if (pipe == nullptr) return -1;
    char chunk[512];
    while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr) output += chunk;
#ifdef _WIN32
    return _pclose(pipe);
#else
    const int status = pclose(pipe);
    return status != -1 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

TEST(CanonicalPackSetActivate, DefaultBudgetsLoadBeyondFormerResidentAndIndexLimits) {
    using namespace v2activation;
    constexpr std::uint32_t packCount = 8, actionsPerPack = 10000, stepsPerAction = 3;
    EngineSession session(harkentest::MakeNullConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto initId = PackId("Init");
    Provider init{Build(true, initId, 1, actionsPerPack, harkentest::packfoundation::kActionBase,
        harkentest::packfoundation::kVariableId, stepsPerAction)};
    std::vector<VnCanonicalPackSetMemberV2> members{Member(initId, true, &init)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    members[0] = Member(initId, true, nullptr, report.initHandle, VN_PACK_MEMBER_KEEP);
    for (std::uint32_t i = 0; i < packCount; ++i) {
        SCOPED_TRACE(i);
        const auto actionBase = harkentest::packfoundation::kActionBase + i * actionsPerPack;
        const auto root = harkentest::ObjectId(actionBase);
        const auto id = PackId("action_" + harken::ObjectIdString(root));
        Provider source{Build(false, id, 1, actionsPerPack, actionBase,
            harkentest::ObjectId(100 + i), stepsPerAction)};
        ASSERT_FALSE(source.bytes.empty());
        const auto at = std::lower_bound(members.begin() + 1, members.end(), id,
            [](const auto& row, auto key) { return row.source.packStableId < key; });
        const auto inserted = members.insert(at, Member(id, false, &source));
        ASSERT_EQ(VN_OK, Activate(members, report, report.resultSetRevision));
        *inserted = Member(id, false, nullptr, inserted->source.expectedHandle, VN_PACK_MEMBER_KEEP);
        EXPECT_NE(0u, inserted->source.expectedHandle);
    }
    const auto& published = *session.Engine()->packComposition.Published();
    std::uint64_t definitionBytes = 0;
    for (const auto& owner : published.owners) definitionBytes += owner.definitionBytes;
    const auto indexBytes = published.index.size() * sizeof(published.index.front());
    ASSERT_GT(definitionBytes, 32ull << 20);
    ASSERT_GT(indexBytes, 2ull << 20);
    RecordProperty("resident_definition_bytes", std::to_string(definitionBytes));
    RecordProperty("identity_index_bytes", std::to_string(indexBytes));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = harkentest::ObjectId(harkentest::packfoundation::kActionBase +
        packCount * actionsPerPack - 1);
    VnActionFiringHandle firing = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    ASSERT_NE(0u, firing);
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
    EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
    EXPECT_EQ(stepsPerAction, info.directStepTerminalCount);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
}

TEST(CanonicalPackSetActivate, BothVintagesLoadAndReplay257Members) {
    using namespace v2activation;
    constexpr std::uint32_t count = 257;
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-257";
    std::filesystem::create_directories(directory);
    std::vector<std::string> paths(count);
    std::vector<VnCanonicalPackSetMemberV2> members;
    const auto initId = PackId("Init");
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto actionBase = harkentest::packfoundation::kActionBase + i;
        const auto root = i == 0 ? VnObjectId{} : harkentest::ObjectId(actionBase);
        const auto id = i == 0 ? initId : PackId("action_" + harken::ObjectIdString(root));
        paths[i] = (directory / (std::to_string(i) + ".pack")).string();
        ASSERT_TRUE(harkentest::WriteBytes(paths[i], Build(i == 0, id, 1, 1, actionBase,
            harkentest::ObjectId(1000 + i))));
        auto member = Member(id, i == 0, nullptr);
        member.source.utf8Path = paths[i].c_str();
        members.push_back(member);
    }
    std::sort(members.begin() + 1, members.end(), [](const auto& a, const auto& b) {
        return a.source.packStableId < b.source.packStableId;
    });
    for (unsigned vintage : {1u, 2u}) {
        SCOPED_TRACE(vintage);
        auto config = CanonicalActivationConfig();
        config.maxPacks = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        const auto trace = directory / (std::to_string(vintage) + ".vtrc");
        ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
        VnCanonicalPackSetActivationReportV1 report{};
        if (vintage == 1) {
            std::vector<VnCanonicalPackSetMemberV1> sources;
            for (const auto& member : members) sources.push_back(member.source);
            std::vector<VnCanonicalPackSetMemberResultV1> rows(count);
            for (auto& row : rows) row.structSize = sizeof(row);
            ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(
                sources.data(), count, rows.data(), report));
            for (const auto& row : rows) EXPECT_NE(0u, row.handle);
        } else {
            ASSERT_EQ(VN_OK, Activate(members, report));
            for (const auto& row : members) EXPECT_NE(0u, row.source.expectedHandle);
        }
        EXPECT_EQ(count, session.Engine()->packs.LoadedCount());
        EXPECT_EQ(count, report.memberCount);
        ASSERT_EQ(VN_OK, Vn_TraceStop());
        const auto published = session.Engine()->packComposition.PublishedHandle();
        std::vector<VnCanonicalPackSetMemberResultV1> output(count);
        std::memset(output.data(), 0x5a, count * sizeof(output.front()));
        for (auto& row : output) row.structSize = sizeof(row);
        auto check = [&](auto desc, auto activate) {
            desc.structSize = sizeof(desc);
            desc.expectedCurrentInitHandle = report.initHandle;
            desc.baseSetRevision = 1;
            desc.setRevision = 0;
            desc.memberCount = count;
            desc.memberStructSize = sizeof(desc.members[0]);
            desc.outputMemberStructSize = sizeof(output.front());
            desc.outputMembers = output.data();
            VnCanonicalPackSetActivationReportV1 sentinel;
            std::memset(&sentinel, 0x6c, sizeof(sentinel));
            sentinel.structSize = sizeof(sentinel);
            std::array<unsigned char, sizeof(sentinel)> before;
            std::memcpy(before.data(), &sentinel, sizeof(sentinel));
            std::vector<unsigned char> rowBytes(count * sizeof(output.front()));
            std::memcpy(rowBytes.data(), output.data(), rowBytes.size());
            for (auto capacity : {count - 1, count}) {
                desc.outputMemberCapacity = capacity;
                EXPECT_EQ(capacity < count ? VN_INVALID_ARG : VN_REVISION_CONFLICT,
                    activate(&desc, &sentinel));
                EXPECT_EQ(0, std::memcmp(before.data(), &sentinel, sizeof(sentinel)));
                EXPECT_EQ(0, std::memcmp(rowBytes.data(), output.data(), rowBytes.size()));
                EXPECT_EQ(published, session.Engine()->packComposition.PublishedHandle());
            }
        };
        if (vintage == 1) {
            std::vector<VnCanonicalPackSetMemberV1> sources;
            for (const auto& member : members) sources.push_back(member.source);
            VnCanonicalPackSetActivationDescV1 desc{};
            desc.members = sources.data();
            check(desc, Vn_ActivateCanonicalPackSetV1);
        } else {
            VnCanonicalPackSetActivationDescV2 desc{};
            desc.members = members.data();
            check(desc, Vn_ActivateCanonicalPackSetV2);
        }
        std::string replay;
        EXPECT_EQ(0, ReplayV2ActivationTrace(trace, replay)) << replay;
    }
}

TEST(CanonicalPackSetActivate, V2ActivationTraceSeparatesIndependentHandleUnloads) {
    using namespace v2activation;
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "v2-independent-handles-identity";
    std::filesystem::create_directories(directory);
    const auto trace = directory / "session.vtrc";
    const auto path = (directory / "independent.pack").string();
    harkentest::packfoundation::ImageBuilder builder(HK_PACK_KIND_CONTENT);
    builder.AddMedia(harkentest::ObjectId(4598), harkentest::MakeDC(128, .125f));
    const auto bytes = builder.Build();
    ASSERT_TRUE(harkentest::WriteBytes(path, bytes));
    VnPackDesc desc{sizeof(desc)};
    desc.utf8Path = path.c_str();
    // Advance the pack generation before recording. Replay starts in a fresh Host.
    VnPackHandle previous = 0;
    {
        EngineSession warmup(CanonicalActivationConfig(8, 64, 48000));
        ASSERT_EQ(VN_OK, warmup.InitResult());
        ASSERT_EQ(VN_OK, Vn_LoadPack(&desc, &previous));
        ASSERT_EQ(VN_OK, Vn_UnloadPack(previous));
    }
    EngineSession session(CanonicalActivationConfig(8, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
    const auto initId = PackId("Init");
    const auto contentId = PackId("action_" + harken::ObjectIdString(action));
    Provider init{Build(true, initId)}, content{Build(false, contentId)};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(initId, true, &init), Member(contentId, false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    ASSERT_NE(previous, members[1].source.expectedHandle);
    ASSERT_EQ(VN_AUTHORITY_CONFLICT, Vn_ReplacePack(members[1].source.expectedHandle, &desc));
    VnPackHandle independent = 0;
    ASSERT_EQ(VN_OK, Vn_LoadPack(&desc, &independent));
    ASSERT_EQ(VN_OK, Vn_UnloadPackEx(independent, VN_PACK_UNLOAD_REFUSE_IF_USED));
    VnPackHandle reloaded = 0;
    ASSERT_EQ(VN_OK, Vn_LoadPack(&desc, &reloaded));
    ASSERT_NE(independent, reloaded);
    const auto sound = harkentest::ObjectId(4598);
    const auto cookie = session.Engine()->registry.CookieOf(sound);
    ASSERT_NE(0u, cookie);
    EXPECT_EQ(VN_STALE_HANDLE, Vn_UnloadPack(independent));
    EXPECT_EQ(cookie, session.Engine()->registry.CookieOf(sound));
    ASSERT_EQ(VN_OK, Vn_ReplacePack(reloaded, &desc));
    // The logic pack keeps its handle while the revision waits for Update.
    EXPECT_EQ(VN_IN_USE, Vn_UnloadPack(reloaded));
    EXPECT_EQ(cookie, session.Engine()->registry.CookieOf(sound));
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_NE(0u, session.Engine()->registry.CookieOf(sound));
    EXPECT_NE(cookie, session.Engine()->registry.CookieOf(sound));
    ASSERT_EQ(VN_OK, Vn_UnloadPack(reloaded));
    EXPECT_EQ(0u, session.Engine()->registry.CookieOf(sound));
    EXPECT_EQ(1u, session.Engine()->packComposition.Published()->ledger.setRevision);
    ASSERT_EQ(VN_OK, Vn_UnloadPack(members[1].source.expectedHandle));
    EXPECT_EQ(2u, session.Engine()->packComposition.Published()->ledger.setRevision);
    ASSERT_EQ(VN_OK, Vn_TraceStop());
    std::string output;
    ASSERT_EQ(0, ReplayV2ActivationTrace(trace, output, {}, true)) << output;
    const std::string expected =
        "trace-replay: pack call=137 result=0 revision=1\n"
        "trace-replay: pack call=51 result=-221 revision=1\n"
        "trace-replay: pack call=16 result=0 revision=1\n"
        "trace-replay: pack call=104 result=0 revision=1\n"
        "trace-replay: pack call=16 result=0 revision=1\n"
        "trace-replay: pack call=17 result=-201 revision=1\n"
        "trace-replay: pack call=51 result=0 revision=1\n"
        "trace-replay: pack call=17 result=-302 revision=1\n"
        "trace-replay: pack call=17 result=0 revision=1\n"
        "trace-replay: pack call=139 result=0 revision=2\n";
    EXPECT_NE(std::string::npos, output.find(expected)) << output;
    std::ifstream stream(trace, std::ios::binary);
    const std::vector<std::uint8_t> journal((std::istreambuf_iterator<char>(stream)), {});
    EXPECT_EQ(1u, CountTraceCall(journal, harken::kTraceCallUnloadPackEx));
    EXPECT_EQ(3u, CountTraceCall(journal, harken::kTraceCallUnloadPack));
    EXPECT_EQ(1u, CountTraceCall(journal, harken::kTraceCallUnloadPackV2));
    // A compact load must carry its own returned identity. A conflicting
    // identity must fail before a later unload can target a different pack.
    std::vector<std::size_t> handles;
    for (std::size_t offset = ReadTraceU32(journal, 8);
         offset + harken::kTraceRecordHeaderBytes <= journal.size();) {
        const auto size = ReadTraceU32(journal, offset);
        const auto payload = offset + harken::kTraceRecordHeaderBytes;
        ASSERT_LE(size, journal.size() - payload);
        if (journal[offset + 4] == harken::kTraceRecordApiCall && size >= 4 &&
            (ReadTraceU32(journal, payload) & 0xffffu) == harken::kTraceCallLoadPack) {
            ASSERT_GE(size, harken::kTraceCompactPackLoadTailBytes);
            const auto tail = payload + size - harken::kTraceCompactPackLoadTailBytes;
            EXPECT_EQ(harken::kTraceCompactPackLoadFeature, ReadTraceU32(journal, tail));
            EXPECT_EQ(harken::kTraceCompactPackLoadVintage, ReadTraceU32(journal, tail + 4));
            EXPECT_EQ(0u, ReadTraceU32(journal, tail + 8));
            handles.push_back(tail + 12);
        }
        offset = payload + size;
    }
    ASSERT_EQ(2u, handles.size());
    EXPECT_EQ(independent, ReadTraceU64(journal, handles[0]));
    EXPECT_EQ(reloaded, ReadTraceU64(journal, handles[1]));
    auto corrupt = journal;
    for (unsigned i = 0; i < 8; ++i)
        corrupt[handles[0] + i] = static_cast<std::uint8_t>(members[1].source.expectedHandle >> (8 * i));
    const auto conflict = directory / "conflicting-load.vtrc";
    ASSERT_TRUE(harkentest::WriteBytes(conflict, corrupt));
    output.clear();
    EXPECT_EQ(1, ReplayV2ActivationTrace(conflict, output)) << output;
    EXPECT_NE(std::string::npos, output.find("id 16")) << output;
    // A successful unload retires the full recorded identity. Reusing the slot
    // with a new generation is valid, rebinding the old identity is not.
    ASSERT_EQ(static_cast<std::uint32_t>(independent), static_cast<std::uint32_t>(reloaded));
    corrupt = journal;
    std::copy_n(journal.begin() + handles[0], 8, corrupt.begin() + handles[1]);
    const auto reuse = directory / "retired-load.vtrc";
    ASSERT_TRUE(harkentest::WriteBytes(reuse, corrupt));
    output.clear();
    EXPECT_EQ(1, ReplayV2ActivationTrace(reuse, output, {}, true)) << output;
    EXPECT_NE(std::string::npos, output.find("id 16")) << output;
    EXPECT_NE(std::string::npos, output.find("pack call=104 result=0 revision=1")) << output;
    EXPECT_EQ(std::string::npos, output.find("pack call=17 ")) << output;
    // Compact file references must still be verified even alongside embedded set inputs.
    ASSERT_TRUE(harkentest::WriteBytes(path, {0}));
    output.clear();
    EXPECT_EQ(4, ReplayV2ActivationTrace(trace, output)) << output;
    EXPECT_NE(std::string::npos, output.find("content hash mismatch")) << output;
    ASSERT_TRUE(harkentest::WriteBytes(path, bytes));
}

TEST(CanonicalPackSetActivate, V2ActivationTraceOwnsInputsAndReplaysReplacement) {
    using namespace v2activation;
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "v2-activation-trace";
    const auto tracePath = directory / "session.vtrc";
    const auto contentPath = (directory / "Play_A.bytes").string();
    std::filesystem::create_directories(directory);
    EngineSession session(CanonicalActivationConfig(8, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.string().c_str()));
    const auto initId = PackId("Init");
    const auto contentId = PackId("action_" + harken::ObjectIdString(action));
    Provider init{Build(true, initId)};
    ASSERT_TRUE(harkentest::WriteBytes(contentPath, Build(false, contentId)));
    auto content = Member(contentId, false, nullptr);
    content.source.utf8Path = contentPath.c_str();
    std::vector<VnCanonicalPackSetMemberV2> members{Member(initId, true, &init), content};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    members[0] = Member(initId, true, nullptr, report.initHandle, VN_PACK_MEMBER_KEEP);
    VnVariableWriteV1 write{harkentest::packfoundation::kVariableId, 0.75f, 0};
    VnVariableBatchDescV1 batch{sizeof(batch), 1, 0, 0, &write};
    VnVariableTicketV1 ticket{};
    ASSERT_EQ(VN_OK, Vn_SetValues(&batch, &ticket));
    ASSERT_NO_FATAL_FAILURE(harkentest::AdvanceVariableWrite(session.Engine()));
    ASSERT_TRUE(harkentest::WriteBytes(contentPath, Build(false, contentId, 2)));
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    EXPECT_EQ(VN_OK, Vn_UnloadPack(members[1].source.expectedHandle));
    EXPECT_EQ(VN_STALE_HANDLE, Vn_UnloadPack(members[1].source.expectedHandle));
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = session.Engine()->packComposition.Published()->ledger.setRevision;
    unload.unloadRevision = unload.baseSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    ASSERT_EQ(VN_OK, Vn_TraceStop());
    // Only the recorded immutable inputs remain usable.
    ASSERT_TRUE(harkentest::WriteBytes(contentPath, {0}));
    init.bytes.clear();
    std::ifstream stream(tracePath, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)), {});
    std::size_t resourceCount = 0, firstResource = 0;
    for (std::size_t offset = ReadTraceU32(bytes, 8); offset + harken::kTraceRecordHeaderBytes <= bytes.size();) {
        const auto size = ReadTraceU32(bytes, offset);
        const auto type = bytes[offset + 4] | (static_cast<unsigned>(bytes[offset + 5]) << 8);
        if (type == harken::kTraceRecordPackBytes) {
            ++resourceCount;
            if (firstResource == 0) firstResource = offset + harken::kTraceRecordHeaderBytes;
        }
        offset += harken::kTraceRecordHeaderBytes + size;
    }
    EXPECT_EQ(3u, resourceCount);
    std::string output;
    EXPECT_EQ(0, ReplayV2ActivationTrace(tracePath, output)) << output;
    ASSERT_NE(0u, firstResource);
    bytes[firstResource + 8] ^= 1;
    const auto corrupt = directory / "corrupt.vtrc";
    ASSERT_TRUE(harkentest::WriteBytes(corrupt, bytes));
    output.clear();
    EXPECT_NE(0, ReplayV2ActivationTrace(corrupt, output)) << output;
}

TEST(CanonicalPackSetActivate, V2ActivationTraceRechecksBadBytesBeforeUnreadMembers) {
    using namespace v2activation;
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "v2-activation-trace-bad-bytes";
    std::filesystem::create_directories(directory);
    const auto trace = directory / "bad-bytes.vtrc";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
    const auto initId = PackId("Init");
    const auto contentId = PackId("action_" + harken::ObjectIdString(action));
    Provider init{Build(true, initId)}, bad{Build(false, contentId)}, unread;
    bad.bytes[0] ^= 1;
    std::vector<VnCanonicalPackSetMemberV2> members{Member(initId, true, &init)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    members[0] = Member(initId, true, nullptr, report.initHandle, VN_PACK_MEMBER_KEEP);
    members.push_back(Member(contentId, false, &bad));
    members.push_back(Member(contentId + 1, false, &unread));
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report, 1));
    EXPECT_EQ(1u, bad.reads);
    EXPECT_EQ(1u, bad.releases);
    EXPECT_EQ(0u, unread.reads);
    EXPECT_EQ(1u, session.Engine()->packComposition.Published()->ledger.setRevision);
    ASSERT_EQ(VN_OK, Vn_TraceStop());
    std::string output;
    EXPECT_EQ(0, ReplayV2ActivationTrace(trace, output)) << output;

    // A different recorded result must be rejected by replaying the captured bad bytes.
    std::ifstream stream(trace, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(stream)), {});
    std::size_t resultOffset = 0;
    for (std::size_t offset = ReadTraceU32(bytes, 8); offset + harken::kTraceRecordHeaderBytes <= bytes.size();) {
        const auto size = ReadTraceU32(bytes, offset);
        const auto type = bytes[offset + 4] | (static_cast<unsigned>(bytes[offset + 5]) << 8);
        const auto payload = offset + harken::kTraceRecordHeaderBytes;
        ASSERT_LE(payload + size, bytes.size());
        if (type == harken::kTraceRecordApiCall &&
            ReadTraceU32(bytes, payload) == harken::kTraceCallActivateCanonicalPackSetV2 &&
            size >= 40 && ReadTraceU32(bytes, payload + size - 40) == static_cast<std::uint32_t>(VN_BAD_PACK))
            resultOffset = payload + size - 40;
        offset = payload + size;
    }
    ASSERT_NE(0u, resultOffset);
    const auto changedResult = static_cast<std::uint32_t>(VN_PACK_PROVIDER_FAILED);
    for (unsigned i = 0; i < 4; ++i) bytes[resultOffset + i] = static_cast<std::uint8_t>(changedResult >> (i * 8));
    const auto changed = directory / "changed-result.vtrc";
    ASSERT_TRUE(harkentest::WriteBytes(changed, bytes));
    output.clear();
    EXPECT_NE(0, ReplayV2ActivationTrace(changed, output)) << output;
}

TEST(CanonicalPackSetActivate, NamedPostRejectsSupersededSetAndMismatchedContentLease) {
    using namespace v2activation;
    EngineSession session(CanonicalActivationConfig(8, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto trace = std::filesystem::path(HARKEN_TEMP_DIR) / "named-owner-post.vtrc";
    std::filesystem::create_directories(trace.parent_path());
    ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
    const auto initId = PackId("Init");
    const auto contentId = PackId("action_" + harken::ObjectIdString(action));
    Provider init{Build(true, initId)}, content{BuildPreview(false)};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(initId, true, &init), Member(contentId, false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));

    const uint8_t keys[129] = {'P', 'l', 'a', 'y'};
    const uint16_t name[] = {'P', 'l', 'a', 'y'};
    VnResidentDirectoryMemberV1 row{};
    row.rootActionId = action;
    row.packStableId = contentId;
    row.handle = members[1].source.expectedHandle;
    VnNamedResidentPostV1 post{};
    post.structSize = sizeof(post);
    post.rowCount = 1;
    post.keyCapacity = sizeof(keys);
    post.nameUnits = 4;
    post.keys = keys;
    post.name = name;
    post.rows = &row;
    post.initHandle = report.initHandle;
    post.setRevision = report.resultSetRevision;

    // Retire content, then load the same Action ID in a new set.
    members.resize(1);
    ASSERT_EQ(VN_OK, Activate(members, report, report.resultSetRevision));
    uint64_t firing = 99;
    EXPECT_EQ(VN_STALE_HANDLE, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    members.push_back(Member(contentId, false, &content));
    ASSERT_EQ(VN_OK, Activate(members, report, report.resultSetRevision));
    firing = 99;
    EXPECT_EQ(VN_STALE_HANDLE, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    post.initHandle = report.initHandle;
    post.setRevision = report.resultSetRevision;
    ASSERT_NE(row.handle, members[1].source.expectedHandle);
    EXPECT_EQ(VN_STALE_HANDLE, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    row.handle = members[1].source.expectedHandle;
    row.packStableId = initId;
    EXPECT_EQ(VN_STALE_HANDLE, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    // Both owners are live, but the content Action is absent from Init. A
    // replayer that loses the owner would accept this recorded refusal.
    row.handle = report.initHandle;
    EXPECT_EQ(VN_UNKNOWN_ID, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    row.handle = members[1].source.expectedHandle;
    row.packStableId = contentId;
    --post.keyCapacity;
    EXPECT_EQ(VN_INVALID_ARG, Vn_PostNamedResidentActionV1(&post, &firing));
    EXPECT_EQ(0u, firing);
    ++post.keyCapacity;
    ASSERT_EQ(VN_OK, Vn_PostNamedResidentActionV1(&post, &firing));
    ASSERT_NE(0u, firing);
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
    for (unsigned i = 0; i < 4; ++i) {
        session.Engine()->nullBackend.Pump(4);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    ASSERT_EQ(VN_OK, Vn_TraceStop());
    std::string output;
    EXPECT_EQ(0, ReplayV2ActivationTrace(trace, output)) << output;
}

TEST(CanonicalPackSetActivate, V2ActivationTraceReplaysEmbeddedMediaAfterSourceLoss) {
    using namespace v2activation;
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "v2-activation-trace-media";
    std::filesystem::create_directories(directory);
    const auto trace = directory / "media.vtrc";
    EngineSession session(CanonicalActivationConfig(8, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
    const auto initId = PackId("Init");
    const auto contentId = PackId("action_" + harken::ObjectIdString(action));
    Provider init{Build(true, initId)}, content{BuildPreview(false)};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(initId, true, &init), Member(contentId, false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle firing = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    for (unsigned i = 0; i < 4; ++i) {
        session.Engine()->nullBackend.Pump(4);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
    ASSERT_EQ(VN_OK, Vn_TraceStop());
    init.bytes.clear();
    content.bytes.clear();
    std::string output;
    EXPECT_EQ(0, ReplayV2ActivationTrace(trace, output)) << output;
}

TEST(CanonicalPackSetActivate, V2ActivationTraceFailureDoesNotChangeActivationResult) {
    using namespace v2activation;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto tracePath = std::filesystem::path(HARKEN_TEMP_DIR) / "v2-activation-trace-failure.vtrc";
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.string().c_str()));
    const auto initId = PackId("Init");
    Provider init{Build(true, initId)};
    std::vector<VnCanonicalPackSetMemberV2> members{Member(initId, true, &init)};
    VnCanonicalPackSetActivationReportV1 report{};
    harken::SetTraceRecorderFaultForTests(harken::TraceRecorderFault::Append);
    const auto result = Activate(members, report);
    harken::SetTraceRecorderFaultForTests(harken::TraceRecorderFault::None);
    EXPECT_EQ(VN_OK, result);
    EXPECT_NE(0u, report.initHandle);
    EXPECT_TRUE(session.Engine()->traceFailedSticky);
    EXPECT_EQ(report.initHandle, session.Engine()->packComposition.Published()->initHandle);
}

TEST(CanonicalPackSetActivate, HostReplaysSuccessfulActivateCall135) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-activate-host-replay";
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::filesystem::path tracePath =
        std::filesystem::path(HARKEN_TEMP_DIR) /
        "canonical-pack-set-activate-host-replay.vtrc";
    std::filesystem::create_directories(tracePath.parent_path());
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.string().c_str()));
    const auto activated = ActivateInitPathV1(directory);
    EXPECT_EQ(VN_OK, activated.result);
    EXPECT_NE(0u, activated.initHandle);
    ASSERT_EQ(VN_OK, Vn_TraceStop());

    std::string command = std::string("\"") + HARKEN_HOST_PATH +
        "\" trace-replay \"" + tracePath.string() + "\" 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\"";
    FILE* pipe = _popen(command.c_str(), "rt");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    ASSERT_NE(nullptr, pipe);
    std::string output;
    char chunk[512];
    while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr)
        output += chunk;
#ifdef _WIN32
    const int exitCode = _pclose(pipe);
#else
    const int exitCode = pclose(pipe);
#endif
    EXPECT_EQ(0, exitCode) << output;
    EXPECT_EQ(std::string::npos, output.find("unknown call id 135")) << output;
}

TEST(CanonicalPackSetActivate, HostKeepsPublishedAfterBadPackActivate) {
    const std::filesystem::path directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-att03-keep";
    std::uint64_t bodyBytes = 0;
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack", harkentest::BuildMasterOnlyInitBytes()));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::packfoundation::BuildContent(1, 1, 0, &bodyBytes)));
    const std::filesystem::path missing = directory / "missing-content.pack";
    std::error_code removeError;
    std::filesystem::remove(missing, removeError);
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    const std::string missingPath = missing.string();
    std::string command = std::string("\"") + HARKEN_HOST_PATH +
        "\" att03-keep --init \"" + initPath + "\" --content \"" + contentPath +
        "\" --bad \"" + missingPath + "\" --action " +
        std::to_string(harkentest::packfoundation::kActionBase) + " 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\"";
    FILE* pipe = _popen(command.c_str(), "rt");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    ASSERT_NE(nullptr, pipe);
    std::string output;
    char chunk[512];
    while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr)
        output += chunk;
#ifdef _WIN32
    const int exitCode = _pclose(pipe);
#else
    const int exitCode = pclose(pipe);
#endif
    EXPECT_EQ(0, exitCode) << output;
    EXPECT_NE(std::string::npos, output.find("att03-keep refused VnResult="))
        << output;
    EXPECT_EQ(std::string::npos, output.find("att03-keep refused VnResult=0"))
        << output;
    EXPECT_NE(std::string::npos, output.find("published=1")) << output;
    EXPECT_NE(std::string::npos, output.find("att03-keep post VnResult=0"))
        << output;
    EXPECT_EQ(std::string::npos, output.find("firing=0 ")) << output;
    EXPECT_NE(std::string::npos, output.find("LoadedCount=")) << output;
}

TEST(CanonicalPackSetActivate, TraceActiveBadStructSizeWritesNoActivateJournal) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::filesystem::path tracePath =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-activate-badarg.vtrc";
    std::filesystem::create_directories(tracePath.parent_path());
    ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.string().c_str()));
    VnCanonicalPackSetActivationDescV1 desc{};
    desc.structSize = 1;
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    EXPECT_EQ(VN_INVALID_ARG, Vn_ActivateCanonicalPackSetV1(&desc, &report));
    ASSERT_EQ(VN_OK, Vn_TraceStop());

    std::ifstream in(tracePath, std::ios::binary);
    const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                          std::istreambuf_iterator<char>());
    EXPECT_EQ(0u, CountTraceCall(bytes, harken::kTraceCallActivateCanonicalPackSet));
}



TEST(CanonicalPackSetActivate, JournalsFailedCanonicalLoadWithoutPublish) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-load-refusal";
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceBindingBytes(
            harkentest::ObjectId(8403), harkentest::ObjectId(7),
            harkentest::ObjectId(1234))));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    const std::string journalPath =
        (std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-pack-set-load-refusal" /
         "failed-load.vtrc")
            .string();
    std::filesystem::create_directories(std::filesystem::path(journalPath).parent_path());
    ASSERT_EQ(VN_OK, Vn_TraceStart(journalPath.c_str()));

    VnPackLoadDesc initLoad{};
    initLoad.structSize = sizeof(initLoad);
    initLoad.utf8Path = initPath.c_str();
    VnPackHandle initHandle = 1;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&initLoad),
                          &initHandle));
    EXPECT_EQ(0u, initHandle);

    VnPackLoadDesc contentLoad{};
    contentLoad.structSize = sizeof(contentLoad);
    contentLoad.utf8Path = contentPath.c_str();
    VnPackHandle contentHandle = 1;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&contentLoad),
                          &contentHandle));
    EXPECT_EQ(0u, contentHandle);

    VnPackDesc vintage{};
    vintage.structSize = sizeof(vintage);
    vintage.utf8Path = initPath.c_str();
    VnPackHandle vintageHandle = 0;
    EXPECT_EQ(VN_PACK_INIT_LIFECYCLE, Vn_LoadPack(&vintage, &vintageHandle));
    EXPECT_EQ(0u, vintageHandle);
    EXPECT_EQ(VN_INVALID_ARG, Vn_LoadPack(&vintage, nullptr));
    EXPECT_EQ(VN_INVALID_ARG,
              Vn_LoadPack(reinterpret_cast<const VnPackDesc*>(&contentLoad), nullptr));
    ASSERT_EQ(VN_OK, Vn_TraceStop());

    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
    EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());

    std::ifstream in(journalPath, std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                    std::istreambuf_iterator<char>());
    ASSERT_GE(bytes.size(), harken::kTraceFixedHeaderBytes);
    std::uint32_t headerBytes = 0;
    std::memcpy(&headerBytes, bytes.data() + 8, sizeof(headerBytes));
    std::uint32_t loadCalls = 0;
    std::size_t offset = headerBytes;
    while (offset + harken::kTraceRecordHeaderBytes <= bytes.size()) {
        std::uint32_t payloadBytes = 0;
        std::uint16_t type = 0;
        std::memcpy(&payloadBytes, bytes.data() + offset, sizeof(payloadBytes));
        std::memcpy(&type, bytes.data() + offset + 4, sizeof(type));
        std::uint16_t flags = 0;
        std::memcpy(&flags, bytes.data() + offset + 6, sizeof(flags));
        offset += harken::kTraceRecordHeaderBytes;
        ASSERT_LE(payloadBytes, bytes.size() - offset);
        if (type == harken::kTraceRecordApiCall && payloadBytes >= 2) {
            std::uint16_t callId = 0;
            std::memcpy(&callId, bytes.data() + offset, sizeof(callId));
            if (callId == harken::kTraceCallLoadPack) {
                ++loadCalls;
                if (loadCalls > 3) {
                    EXPECT_NE(0u, flags & harken::kTraceFlagArgsUnreplayable);
                }
            }
        }
        offset += payloadBytes;
    }
    EXPECT_EQ(5u, loadCalls);

    std::string command = std::string("\"") + HARKEN_HOST_PATH +
        "\" trace-replay \"" + journalPath + "\" 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\"";
    FILE* pipe = _popen(command.c_str(), "rt");
#else
    FILE* pipe = popen(command.c_str(), "r");
#endif
    ASSERT_NE(nullptr, pipe);
    std::string output;
    char chunk[512];
    while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr)
        output += chunk;
#ifdef _WIN32
    const int exitCode = _pclose(pipe);
#else
    const int exitCode = pclose(pipe);
#endif
    EXPECT_EQ(0, exitCode) << output;
}

constexpr VnBindingId kBusBindingId = harkentest::ObjectId(8401);
constexpr VnBindingId kVoiceBindingId = harkentest::ObjectId(8403);
constexpr VnVariableId kBindingVariableId = harkentest::ObjectId(7);
constexpr VnObjectId kVoicePlayableId = harkentest::ObjectId(1234);

const harken::PackComposition::PublishedOwner* OwnerForHandle(
    harken::Engine* engine, VnPackHandle handle) {
    const auto* published = engine->packComposition.Published();
    if (published == nullptr) {
        return nullptr;
    }
    for (const auto& owner : published->owners) {
        if (owner.handle == handle) {
            return &owner;
        }
    }
    return nullptr;
}

VnResult UnloadSet(VnPackHandle initHandle, std::uint64_t baseRevision) {
    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = initHandle;
    unload.baseSetRevision = baseRevision;
    unload.unloadRevision = baseRevision + 1;
    return Vn_UnloadCanonicalPackSetV1(&unload);
}

TEST(CanonicalPackSetActivate, InitMasterBusBindingInstallsAndUnloads) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-master";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    EXPECT_EQ(first.initHandle,
              session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, first.initHandle));
    const auto* owner = OwnerForHandle(session.Engine(), first.initHandle);
    ASSERT_NE(nullptr, owner);
    ASSERT_NE(nullptr, owner->voiceBindings);
    EXPECT_TRUE(owner->voiceBindings->empty());
    std::uint32_t busIndex = harken::kInvalidBusIndex;
    session.Engine()->bindings.ForEachAttachment(
        [&](const harken::BindingTable::Attachment& attachment,
            const harken::BindingTable::Definition&) {
            if (attachment.bindingId == kBusBindingId) {
                busIndex = attachment.busIndex;
            }
        });
    EXPECT_EQ(session.Engine()->buses.FindIndex(VN_BUS_MASTER), busIndex);
    const std::uint32_t afterInstall =
        session.Engine()->propertyPublisher.WorstCaseCommits();
    ASSERT_EQ(VN_OK, UnloadSet(first.initHandle, first.report.resultSetRevision));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_FALSE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, first.initHandle));
    EXPECT_LT(session.Engine()->propertyPublisher.WorstCaseCommits(), afterInstall);
}

TEST(CanonicalPackSetActivate, InitBus2BindingUsesLiveIndex) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-bus2";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    const std::uint32_t bus2 =
        session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2));
    ASSERT_NE(harken::kInvalidBusIndex, bus2);
    std::uint32_t attached = harken::kInvalidBusIndex;
    session.Engine()->bindings.ForEachAttachment(
        [&](const harken::BindingTable::Attachment& attachment,
            const harken::BindingTable::Definition&) {
            if (attachment.bindingId == kBusBindingId) {
                attached = attachment.busIndex;
            }
        });
    EXPECT_EQ(bus2, attached);
    ASSERT_EQ(VN_OK, UnloadSet(first.initHandle, first.report.resultSetRevision));
    EXPECT_EQ(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2)));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
}

TEST(CanonicalPackSetActivate, AllocationAfterBindingPreparationRollsBackAndRetries) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) /
                           "canonical-binding-allocation-failure";
    const auto bytes = harkentest::BuildMasterInitWithBusBindingBytes(
        kBusBindingId, kBindingVariableId, VN_BUS_MASTER);
    const auto baselineWorstCase = engine->propertyPublisher.WorstCaseCommits();
    const auto hasPreparation = +[](void* context) noexcept {
        const auto& index = static_cast<harken::Engine*>(context)->bindings.Dependencies();
        for (std::uint32_t slot = 0; slot < index.BackedBindingCapacity(); ++slot)
            if (index.HasBindingPreparation(slot)) return true;
        return false;
    };
    allocation_probe::count = 0;
    allocation_probe::failAt = 1;
    allocation_probe::countContext = engine;
    allocation_probe::countIf = hasPreparation;
    allocation_probe::enabled = true;
    const auto failed = harkentest::ActivateInitBytesV1(
        directory, bytes, harkentest::packfoundation::kInitPackStableId);
    allocation_probe::enabled = false;
    allocation_probe::countIf = nullptr;
    allocation_probe::countContext = nullptr;
    const bool faultConsumed = allocation_probe::failAt == 0;
    allocation_probe::failAt = 0;
    EXPECT_TRUE(faultConsumed);
    EXPECT_NE(VN_OK, failed.result);
    EXPECT_EQ(0u, failed.initHandle);
    EXPECT_EQ(nullptr, engine->bindings.Find(kBusBindingId));
    EXPECT_FALSE(hasPreparation(engine));
    EXPECT_EQ(baselineWorstCase, engine->propertyPublisher.WorstCaseCommits());
    const auto retry = harkentest::ActivateInitBytesV1(
        directory, bytes, harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, retry.result);
    EXPECT_TRUE(engine->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, retry.initHandle));
}

TEST(CanonicalPackSetActivate, AfterAllPreparedBeforeCommitRollsBackBindings) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-fault";
    harken::SetPackStagingFaultForTests(
        harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto failed = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, failed.result);
    EXPECT_EQ(0u, failed.initHandle);
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));

    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    harken::SetPackStagingFaultForTests(
        harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY,
              harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                    first.initHandle, 1));
    EXPECT_EQ(first.initHandle,
              session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    harken::SetPackStagingFaultForTests(
        harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY,
              UnloadSet(first.initHandle, first.report.resultSetRevision));
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(first.initHandle,
              session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
}

TEST(CanonicalPackSetActivate, SameHandleReplaceDiffsBindings) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-replace";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    const auto unchanged = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, unchanged.result);
    EXPECT_EQ(first.initHandle, unchanged.initHandle);
    EXPECT_EQ(1u, session.Engine()->bindings.AttachmentCountOf(kBusBindingId));
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_OBJECT_ID(0, 2), first.initHandle));
    const std::uint32_t afterUnchanged =
        session.Engine()->propertyPublisher.WorstCaseCommits();
    const auto again = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, again.result);
    EXPECT_EQ(first.initHandle, again.initHandle);
    EXPECT_EQ(1u, session.Engine()->bindings.AttachmentCountOf(kBusBindingId));
    EXPECT_EQ(afterUnchanged, session.Engine()->propertyPublisher.WorstCaseCommits());

    auto curveChanged = harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId, 20);
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kBusBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_BUS;
    attachment.objectId = VN_OBJECT_ID(0, 2);
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::WithCanonicalBindingRows(
            harkentest::BuildMasterBus2InitBytes(), kBusBindingId, curveChanged,
            &attachment)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                          first.initHandle, 1));
    const auto* live = session.Engine()->bindings.Find(kBusBindingId);
    ASSERT_NE(nullptr, live);
    EXPECT_EQ(first.initHandle, live->ownerCookie);
    EXPECT_EQ(20u, live->transitionMs);
    ASSERT_EQ(VN_OK, Vn_Update());
    live = session.Engine()->bindings.Find(kBusBindingId);
    ASSERT_NE(nullptr, live);
    EXPECT_EQ(20u, live->transitionMs);

    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterBus2InitBytes()));
    member.utf8Path = first.initPath.c_str();
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                          first.initHandle, 2));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
}

TEST(CanonicalPackSetActivate, CallerTakenCookieIsSkippedOnUnload) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-cookie";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    VnBindingAttachDesc detach{};
    detach.structSize = sizeof(detach);
    detach.scopeKind = VN_TARGET_SCOPE_BUS;
    detach.objectId = VN_BUS_MASTER;
    ASSERT_EQ(VN_OK, Vn_DetachBinding(kBusBindingId, &detach));
    ASSERT_EQ(VN_OK, Vn_UnregisterBinding(kBusBindingId));
    VnBindingDesc desc =
        harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId);
    ASSERT_EQ(VN_OK, Vn_RegisterBinding(kBusBindingId, &desc));
    VnBindingAttachDesc attach{};
    attach.structSize = sizeof(attach);
    attach.scopeKind = VN_TARGET_SCOPE_BUS;
    attach.objectId = VN_BUS_MASTER;
    ASSERT_EQ(VN_OK, Vn_AttachBinding(kBusBindingId, &attach));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    ASSERT_EQ(VN_OK, UnloadSet(first.initHandle, first.report.resultSetRevision));
    EXPECT_NE(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, 0));
}

TEST(CanonicalPackSetActivate, InitAndContentVoiceBindingsStayOnOwnCookies) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::vector<float> dc = harkentest::MakeDC(48000, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kVoicePlayableId, &pcm));
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-voice";
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER)));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceBindingBytes(kVoiceBindingId, kBindingVariableId,
                                                     kVoicePlayableId)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report));
    const VnPackHandle initHandle = report.initHandle;
    const VnPackHandle contentHandle = rows[1].handle;
    EXPECT_EQ(initHandle, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kVoiceBindingId));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    const auto* initOwner = OwnerForHandle(session.Engine(), initHandle);
    const auto* contentOwner = OwnerForHandle(session.Engine(), contentHandle);
    ASSERT_NE(nullptr, initOwner);
    ASSERT_NE(nullptr, contentOwner);
    ASSERT_NE(nullptr, initOwner->voiceBindings);
    ASSERT_NE(nullptr, contentOwner->voiceBindings);
    EXPECT_TRUE(initOwner->voiceBindings->empty());
    ASSERT_EQ(1u, contentOwner->voiceBindings->size());
    EXPECT_EQ(kVoiceBindingId, contentOwner->voiceBindings->front().bindingId);
    EXPECT_FALSE(session.Engine()->bindings.HasOwnedAttachment(
        kVoiceBindingId, VN_TARGET_SCOPE_VOICE, kVoicePlayableId, contentHandle));
    ASSERT_EQ(VN_OK, Vn_UnloadPack(contentHandle));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    EXPECT_EQ(initHandle, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
}

TEST(CanonicalPackSetActivate, ContentBusBindingDoesNotEnterTable) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::vector<float> dc = harkentest::MakeDC(48000, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kVoicePlayableId, &pcm));
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-content-bus";
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                   VN_BUS_MASTER, kVoicePlayableId)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report));
    const VnPackHandle contentHandle = rows[1].handle;
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_FALSE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, contentHandle));
    ASSERT_EQ(VN_OK, Vn_UnloadPack(contentHandle));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
}

TEST(CanonicalPackSetActivate, InitVoiceBindingIsRefused) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-init-voice";
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kVoiceBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_VOICE;
    attachment.objectId = kVoicePlayableId;
    const auto failed = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::WithCanonicalBindingRows(
            harkentest::BuildMasterOnlyInitBytes(), kVoiceBindingId,
            harkentest::MakeCanonicalVoiceVolumeBindingDesc(kBindingVariableId),
            &attachment),
        harkentest::packfoundation::kInitPackStableId);
    EXPECT_EQ(VN_BAD_PACK, failed.result);
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
}


TEST(CanonicalPackSetActivate, InitNewBusLimiterBindingUsesProspectiveEffect) {
    EngineSession session(CanonicalActivationConfig(4, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-limiter-new-bus-binding";
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kBusBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
    attachment.objectId = VN_OBJECT_ID(0, 2);
    VnBindingDesc desc{};
    desc.structSize = sizeof(desc);
    desc.variableId = kBindingVariableId;
    desc.targetScopeKind = VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
    desc.targetId = harken::PackEffectParamLocator(VN_EFFECT_LIMITER, 7, 0);
    desc.curve.structSize = sizeof(desc.curve);
    desc.curve.pointCount = 2;
    desc.curve.points[0] = {-1.0f, -6.0f};
    desc.curve.points[1] = {1.0f, -6.0f};
    desc.curve.handles[0] = harkentest::EndpointHandles(desc.curve.points[0], desc.curve.points[1]);
    const auto bytes = harkentest::WithCanonicalBindingRows(
        CanonicalLimiterInit(-18, false, 1, true), kBusBindingId, desc, &attachment);
    const auto activated = harkentest::ActivateInitBytesV1(directory, bytes,
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, activated.result);
    EXPECT_TRUE(engine.bindings.HasOwnedAttachment(kBusBindingId, VN_TARGET_SCOPE_BUS_EFFECT_PARAM,
        attachment.objectId, activated.initHandle));
    engine.nullBackend.Pump(1);
    VnVariableWriteV1 write{kBindingVariableId, 0.5f, 0};
    VnVariableBatchDescV1 batch{sizeof(batch), 1, 0, 0, &write};
    VnVariableTicketV1 ticket{};
    ASSERT_EQ(VN_OK, Vn_SetValues(&batch, &ticket));
    ASSERT_NO_FATAL_FAILURE(harkentest::AdvanceVariableWrite(&engine));
    engine.nullBackend.Pump(1);
    const auto bus = engine.buses.FindIndex(attachment.objectId);
    ASSERT_NE(harken::kInvalidBusIndex, bus);
    EXPECT_TRUE(engine.effectParamTargets.CanBind(harken::EffectParamTargetStore::Scope::Bus,
        bus, harken::UnpackEffectParamLocator(desc.targetId)));
    const auto sound = harkentest::ObjectId(0xEA21);
    const auto samples = harkentest::MakeDC(48000, 0.5f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    play.busId = attachment.objectId;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    // Include the existing 10 ms effect-parameter transition before measuring the target.
    engine.nullBackend.Pump(16);
    EXPECT_NEAR(std::pow(10.0f, -24.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);
    const auto invalidPath = (directory / "MissingEffect.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(invalidPath, harkentest::WithCanonicalBindingRows(
        CanonicalLimiterInit(-18, false, 2, true, 0), kBusBindingId, desc, &attachment)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.utf8Path = invalidPath.c_str();
    member.expectedHandle = activated.initHandle;
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_INVALID_ARG, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        activated.initHandle, 1));
    EXPECT_EQ(8u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    engine.nullBackend.Pump(1);
    EXPECT_NEAR(std::pow(10.0f, -24.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);
    const auto replacementPath = (directory / "BoundReplacement.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(replacementPath, harkentest::WithCanonicalBindingRows(
        CanonicalLimiterInit(-12, false, 2, true), kBusBindingId, desc, &attachment)));
    member.utf8Path = replacementPath.c_str();
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        activated.initHandle, 1));
    ASSERT_EQ(VN_OK, Vn_Update());
    engine.nullBackend.Pump(16);
    EXPECT_NEAR(std::pow(10.0f, -18.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);
    const auto secondHandle = report.initHandle;
    const auto secondRevision = report.resultSetRevision;
    ASSERT_TRUE(harkentest::WriteBytes(replacementPath, CanonicalLimiterInit(-9, false, 3, true)));
    member.expectedHandle = secondHandle;
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        secondHandle, secondRevision));
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_FLOAT_EQ(-9.0f, engine.effectParamTargets.AuthoredBase(
        harken::EffectParamTargetStore::Scope::Bus, bus, 7, 0));
    EXPECT_FLOAT_EQ(-9.0f, engine.effectParamTargets.LastCommitted(
        harken::EffectParamTargetStore::Scope::Bus, bus, 7, 0));
    // Retained detector gain needs the authored 100 ms release to reach the higher ceiling.
    engine.nullBackend.Pump(80);
    EXPECT_NEAR(std::pow(10.0f, -9.0f / 20.0f), engine.nullBackend.LastBlock()[0], 2e-5f);
    EXPECT_EQ(VN_OK, UnloadSet(report.initHandle, report.resultSetRevision));
}

TEST(CanonicalPackSetActivate, InitBusEffectParamIsNotKindRefused) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-bus-effect";
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kBusBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
    attachment.objectId = VN_BUS_MASTER;
    VnBindingDesc desc{};
    desc.structSize = sizeof(desc);
    desc.variableId = kBindingVariableId;
    desc.targetScopeKind = VN_TARGET_SCOPE_BUS_EFFECT_PARAM;
    desc.targetId = harken::PackEffectParamLocator(VN_EFFECT_GAIN, 0, 0);
    desc.curve.structSize = sizeof(desc.curve);
    desc.curve.pointCount = 2;
    desc.curve.points[0] = {0.0f, 0.0f};
    desc.curve.points[1] = {1.0f, 1.0f};
    desc.curve.handles[0] =
        harkentest::EndpointHandles(desc.curve.points[0], desc.curve.points[1]);
    const auto failed = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::WithCanonicalBindingRows(harkentest::BuildMasterOnlyInitBytes(),
                                            kBusBindingId, desc, &attachment),
        harkentest::packfoundation::kInitPackStableId);
    EXPECT_NE(VN_OK, failed.result);
    EXPECT_NE(VN_PACK_INIT_LIFECYCLE, failed.result);
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
}

TEST(CanonicalPackSetActivate, VoiceEffectParamDoesNotEnterTable) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::vector<float> dc = harkentest::MakeDC(48000, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kVoicePlayableId, &pcm));
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-vep";
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceEffectParamBytes(
            kBusBindingId, kBindingVariableId,
            harken::PackEffectParamLocator(VN_EFFECT_GAIN, 0, harken::kGainParamGainDb),
            kVoicePlayableId)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report));
    const VnPackHandle contentHandle = rows[1].handle;
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_FALSE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_VOICE_EFFECT_PARAM, VN_BUS_MASTER, contentHandle));
    constexpr VnVoiceHandle kRender = 77;
    EXPECT_EQ(VN_UNKNOWN_ID, session.Engine()->bindings.ApplyVoiceEffectInstance(
                                 kBusBindingId, kRender, kRender,
                                 &session.Engine()->logicLogRing));
    EXPECT_FALSE(session.Engine()->bindings.ClearVoiceEffectInstance(kRender, kBusBindingId));
    ASSERT_EQ(VN_OK, Vn_UnloadPack(contentHandle));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
}

TEST(CanonicalPackSetActivate, BindingReservationsGrowWithoutBypassingPublicationCapacity) {
    {
        VnConfig config = CanonicalActivationConfig();
        config.maxBindings = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnBindingDesc extra =
            harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId);
        ASSERT_EQ(VN_OK, Vn_RegisterBinding(harkentest::ObjectId(9001), &extra));
        const auto grown = harkentest::ActivateInitBytesV1(
            std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-def-cap",
            harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                          VN_BUS_MASTER),
            harkentest::packfoundation::kInitPackStableId);
        EXPECT_EQ(VN_OK, grown.result);
        EXPECT_NE(nullptr, session.Engine()->packComposition.Published());
        EXPECT_NE(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    }
    {
        VnConfig config = CanonicalActivationConfig();
        config.maxBindingAttachments = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnBindingDesc extra =
            harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId);
        ASSERT_EQ(VN_OK, Vn_RegisterBinding(harkentest::ObjectId(9001), &extra));
        VnBindingAttachDesc attach{};
        attach.structSize = sizeof(attach);
        attach.scopeKind = VN_TARGET_SCOPE_BUS;
        attach.objectId = VN_BUS_MASTER;
        ASSERT_EQ(VN_OK, Vn_AttachBinding(harkentest::ObjectId(9001), &attach));
        const auto grown = harkentest::ActivateInitBytesV1(
            std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-att-cap",
            harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                          VN_BUS_MASTER),
            harkentest::packfoundation::kInitPackStableId);
        EXPECT_EQ(VN_OK, grown.result);
        EXPECT_NE(nullptr, session.Engine()->packComposition.Published());
    }
    {
        VnConfig config = CanonicalActivationConfig();
        config.commandQueueDepth = 2;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        const std::uint32_t capacity =
            session.Engine()->propertyPublisher.BatchCapacity();
        ASSERT_GT(capacity, 0u);
        ASSERT_TRUE(session.Engine()->propertyPublisher.TryGrowWorstCase(
            capacity, &session.Engine()->logicLogRing));
        const auto failed = harkentest::ActivateInitBytesV1(
            std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-pub-cap",
            harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                          VN_BUS_MASTER),
            harkentest::packfoundation::kInitPackStableId);
        EXPECT_EQ(VN_INVALID_CONFIG, failed.result);
        EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
        EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    }
}

TEST(CanonicalPackSetActivate, ReplaceCanonicalPackSwapsContentBindings) {
    for (const bool trace : {false, true}) {
    SCOPED_TRACE(trace);
    auto config = CanonicalActivationConfig();
    config.maxPackDecodeStagingBytes = 64u * 1024u;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-replace-content";
    std::filesystem::create_directories(directory);
    const auto tracePath = (directory / "replacement-budget.vntrace").string();
    if (trace) ASSERT_EQ(VN_OK, Vn_TraceStart(tracePath.c_str()));
    const std::vector<float> dc = harkentest::MakeDC(48000, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kVoicePlayableId, &pcm));
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceBindingBytes(kVoiceBindingId, kBindingVariableId,
                                                     kVoicePlayableId)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report));
    const VnPackHandle contentHandle = rows[1].handle;
    const auto* publication = session.Engine()->packComposition.Published();
    v2activation::Provider oversized;
    oversized.bytes.resize(4u * 1024u * 1024u);
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Content.pack", oversized.bytes));
    VnPackLoadDesc replace{};
    replace.structSize = sizeof(replace);
    replace.utf8Path = contentPath.c_str();
    for (const unsigned source : {0u, 1u}) {
        SCOPED_TRACE(source);
        if (source == 1) {
            replace.flags = VN_PACK_LOAD_FLAG_PROVIDER;
            replace.providerUserData = &oversized;
            replace.provide = v2activation::Provider::Read;
            replace.release = v2activation::Provider::Release;
        }
        allocation_probe::bytes = 0;
        allocation_probe::enabled = true;
        const auto result = Vn_ReplacePack(contentHandle, reinterpret_cast<const VnPackDesc*>(&replace));
        allocation_probe::enabled = false;
        const auto allocated = allocation_probe::bytes;
        EXPECT_EQ(source == 0 && !trace ? VN_BAD_PACK : VN_PACK_RESIDENT_CAPACITY, result);
        EXPECT_LT(allocated, oversized.bytes.size());
        EXPECT_EQ(publication, session.Engine()->packComposition.Published());
        EXPECT_EQ(2u, session.Engine()->packs.LoadedCount());
    }
    EXPECT_EQ(1u, oversized.reads);
    EXPECT_EQ(1u, oversized.releases);
    replace.flags = 0;
    replace.providerUserData = nullptr;
    replace.provide = nullptr;
    replace.release = nullptr;
    const auto nextId = harkentest::ObjectId(8404);
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceBindingBytes(nextId, kBindingVariableId,
                                                     kVoicePlayableId)));
    ASSERT_EQ(VN_OK, Vn_ReplacePack(contentHandle, reinterpret_cast<const VnPackDesc*>(&replace)));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(nextId));
    const auto* contentOwner = OwnerForHandle(session.Engine(), contentHandle);
    ASSERT_NE(nullptr, contentOwner);
    ASSERT_NE(nullptr, contentOwner->voiceBindings);
    ASSERT_EQ(1u, contentOwner->voiceBindings->size());
    EXPECT_EQ(nextId, contentOwner->voiceBindings->front().bindingId);
    if (trace) EXPECT_EQ(VN_OK, Vn_TraceStop());
    }
}

TEST(CanonicalPackSetActivate, UnloadPackOnInitLeavesCanonicalBindings) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-unloadpack";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    EXPECT_NE(VN_OK, Vn_UnloadPack(first.initHandle));
    EXPECT_EQ(first.initHandle,
              session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
}

TEST(CanonicalPackSetActivate, DroppingOnlySoloRestoresIndependentBus) {
    EngineSession session(CanonicalActivationConfig(4, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-solo-drop";
    const auto sibling = VN_OBJECT_ID(0, 9291);
    ASSERT_EQ(VN_OK, Vn_CreateBus(sibling, VN_BUS_MASTER));
    const auto first = ActivateInitPathWithBus2V1(directory);
    ASSERT_EQ(VN_OK, first.result);
    const auto old = engine.buses.FindRef(VN_OBJECT_ID(0, 2));
    ASSERT_TRUE(old.Valid());
    const auto samples = harkentest::MakeDC(64, .25f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    const auto sound = VN_OBJECT_ID(0, 9292);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    play.busId = sibling;
    play.loopCount = 0;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    ASSERT_EQ(VN_OK, Vn_SetBusSolo(VN_OBJECT_ID(0, 2), 1, 0));
    harkentest::Capture muted;
    harkentest::PumpAndCapture(&engine, 2, muted);
    ASSERT_EQ(0.f, muted.left.back());
    ASSERT_EQ(0.f, muted.right.back());
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(1u, engine.busSoloActiveCount);

    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    const auto activate = [&] {
        return harkentest::ActivateCanonicalMembersV1(
            &member, 1, &row, report, first.initHandle, 1);
    };
    const auto live = engine.buses.FindRef(sibling);
    ASSERT_TRUE(live.Valid());
    constexpr auto volume = harken::kBusTargetBusVolume;
    const harken::VariableSliceRef owner{41u, 6u};
    ASSERT_TRUE(engine.busTargets.TryClaim(live.index, volume, owner,
        engine.busTargets.TargetRevision(live.index, volume)));
    const auto head = engine.commands.PublishedHead();
    const auto revision = engine.acceptedBusTopologyRevision;
    ASSERT_EQ(VN_BACKPRESSURE, activate());
    EXPECT_EQ(head, engine.commands.PublishedHead());
    EXPECT_EQ(revision, engine.acceptedBusTopologyRevision);
    EXPECT_TRUE(engine.buses.LogicRefMatches(old));
    EXPECT_EQ(first.initHandle, engine.busControl.Cookies()[old.index]);
    EXPECT_EQ(1u, engine.busSoloActiveCount);
    EXPECT_TRUE(engine.busTargets.ForeignClaim(live.index, volume));
    engine.busTargets.ReleaseClaim(live.index, volume, owner);
    ASSERT_EQ(VN_OK, activate());
    EXPECT_FALSE(engine.buses.LogicRefMatches(old));
    EXPECT_EQ(0u, engine.busSoloActiveCount);
    harkentest::Capture restored;
    // A running bus takes the 5 ms declick ramp even with a zero fade.
    harkentest::PumpAndCapture(&engine, 4, restored);
    ASSERT_EQ(256u, restored.left.size());
    ASSERT_EQ(256u, restored.right.size());
    for (std::size_t i = 0; i < restored.left.size(); ++i) {
        const float expected = .25f * std::min(1.f, float(i + 1) / 240.f);
        EXPECT_NEAR(expected, restored.left[i], 1e-6f);
        EXPECT_NEAR(expected, restored.right[i], 1e-6f);
    }
    EXPECT_NEAR(.25f, restored.left.back(), 1e-6f);
    EXPECT_NEAR(.25f, restored.right.back(), 1e-6f);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.busControl.Cookies()[old.index]);
}

TEST(CanonicalPackSetActivate, ReplaceDroppingBus2DetachesBeforeRetire) {
    EngineSession session(CanonicalActivationConfig(4, 64, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-drop-bus2";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    auto& engine = *session.Engine();
    const auto old = engine.buses.FindRef(VN_OBJECT_ID(0, 2));
    ASSERT_TRUE(old.Valid());
    ASSERT_EQ(first.initHandle, engine.busControl.Cookies()[old.index]);
    const auto samples = harkentest::MakeDC(4096, .125f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    constexpr auto sound = VN_OBJECT_ID(0, 9403);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    VnVoiceHandle sent = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &sent));
    ASSERT_EQ(VN_OK, Vn_SetVoiceSend(sent, 0, VN_OBJECT_ID(0, 2), 0.f));
    play.busId = VN_OBJECT_ID(0, 2);
    VnVoiceHandle dry = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &dry));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(1u, engine.voiceMirror.ActiveSends());
    ASSERT_TRUE(harken::HasTopologyBusConsumersV1(engine, old));
    ASSERT_TRUE(harkentest::WriteBytes(directory / "Init.pack",
                                      harkentest::BuildMasterOnlyInitBytes()));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                          first.initHandle, 1));
    EXPECT_EQ(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2)));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBusBindingId));
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(engine.acceptedBusTopologyRevision, engine.buses.RetirementRevisionAt(old.index));
    EXPECT_EQ(first.initHandle, engine.busControl.Cookies()[old.index]);
    EXPECT_EQ(0u, engine.voiceMirror.ActiveSends());
    EXPECT_FALSE(harken::HasTopologyBusConsumersV1(engine, old));
    harkentest::Capture output;
    harkentest::PumpAndCapture(&engine, 1, output);
    ASSERT_EQ(64u, output.left.size());
    ASSERT_EQ(64u, output.right.size());
    EXPECT_NEAR(.25f, output.left.back(), 1e-6f);
    EXPECT_NEAR(.25f, output.right.back(), 1e-6f);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.buses.RetirementRevisionAt(old.index));
    EXPECT_EQ(0u, engine.busControl.Cookies()[old.index]);
}

TEST(CanonicalPackSetActivate, ReplaceKeepsBindingWhenBus2Retires) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-keep-bus2-row";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(
            kBusBindingId, kBindingVariableId, VN_OBJECT_ID(0, 2),
            harkentest::packfoundation::Bus2RuntimeBusFixture()),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kBusBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_BUS;
    attachment.objectId = VN_OBJECT_ID(0, 2);
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::WithCanonicalBindingRows(
            harkentest::BuildMasterOnlyInitBytes(), kBusBindingId,
            harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId),
            &attachment)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_UNKNOWN_ID,
              harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                    first.initHandle, 1));
    EXPECT_EQ(first.initHandle,
              session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_OBJECT_ID(0, 2), first.initHandle));
    EXPECT_NE(harken::kInvalidBusIndex,
              session.Engine()->buses.FindIndex(VN_OBJECT_ID(0, 2)));
}

TEST(CanonicalPackSetActivate, IdentityChangeRebindsSameTriple) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-identity";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    const auto* before = session.Engine()->bindings.Find(kBusBindingId);
    ASSERT_NE(nullptr, before);
    const std::uint32_t oldRevision = before->revision;
    const VnVariableId nextVariable = harkentest::ObjectId(8);
    harken::PackBindingAttachmentEntry attachment{};
    attachment.bindingId = kBusBindingId;
    attachment.scopeKind = VN_TARGET_SCOPE_BUS;
    attachment.objectId = VN_BUS_MASTER;
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::WithCanonicalBindingRows(
            harkentest::BuildMasterOnlyInitBytes(), kBusBindingId,
            harkentest::MakeCanonicalBusVolumeBindingDesc(nextVariable),
            &attachment)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                          first.initHandle, 1));
    const auto* after = session.Engine()->bindings.Find(kBusBindingId);
    ASSERT_NE(nullptr, after);
    EXPECT_EQ(nextVariable, after->variableId);
    EXPECT_EQ(first.initHandle, after->ownerCookie);
    EXPECT_EQ(VN_TARGET_SCOPE_BUS, after->scopeKind);
    EXPECT_EQ(harken::kBusTargetBusVolume, after->targetId);
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, first.initHandle));
    (void)oldRevision;
}

TEST(CanonicalPackSetActivate, CallerTakenCookieIsSkippedOnReplace) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-cookie-replace";
    const auto first = harkentest::ActivateInitBytesV1(
        directory,
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, first.result);
    VnBindingAttachDesc detach{};
    detach.structSize = sizeof(detach);
    detach.scopeKind = VN_TARGET_SCOPE_BUS;
    detach.objectId = VN_BUS_MASTER;
    ASSERT_EQ(VN_OK, Vn_DetachBinding(kBusBindingId, &detach));
    ASSERT_EQ(VN_OK, Vn_UnregisterBinding(kBusBindingId));
    VnBindingDesc desc =
        harkentest::MakeCanonicalBusVolumeBindingDesc(kBindingVariableId);
    ASSERT_EQ(VN_OK, Vn_RegisterBinding(kBusBindingId, &desc));
    VnBindingAttachDesc attach{};
    attach.structSize = sizeof(attach);
    attach.scopeKind = VN_TARGET_SCOPE_BUS;
    attach.objectId = VN_BUS_MASTER;
    ASSERT_EQ(VN_OK, Vn_AttachBinding(kBusBindingId, &attach));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER)));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = first.initHandle;
    member.utf8Path = first.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
                                                          first.initHandle, 1));
    EXPECT_EQ(0u, session.Engine()->bindings.DefinitionOwnerOf(kBusBindingId));
    EXPECT_TRUE(session.Engine()->bindings.HasOwnedAttachment(
        kBusBindingId, VN_TARGET_SCOPE_BUS, VN_BUS_MASTER, 0));
}

TEST(CanonicalPackSetActivate, KeepContentManifestUnloadsAfterInitReplace) {
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const std::vector<float> dc = harkentest::MakeDC(48000, 0.5f);
    const VnPCMDesc pcm = harkentest::MonoDesc(dc, 48000);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(kVoicePlayableId, &pcm));
    const auto directory =
        std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-binding-keep";
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Init.pack",
        harkentest::BuildMasterInitWithBusBindingBytes(kBusBindingId, kBindingVariableId,
                                                      VN_BUS_MASTER)));
    ASSERT_TRUE(harkentest::WriteBytes(
        directory / "Content.pack",
        harkentest::BuildContentWithVoiceBindingBytes(kVoiceBindingId, kBindingVariableId,
                                                     kVoicePlayableId)));
    const std::string initPath = (directory / "Init.pack").string();
    const std::string contentPath = (directory / "Content.pack").string();
    std::array<VnCanonicalPackSetMemberV1, 2> members{};
    std::array<VnCanonicalPackSetMemberResultV1, 2> rows{};
    for (std::size_t i = 0; i < members.size(); ++i) {
        members[i].structSize = sizeof(members[i]);
        rows[i].structSize = sizeof(rows[i]);
    }
    members[0].packStableId = harkentest::packfoundation::kInitPackStableId;
    members[0].packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    members[0].utf8Path = initPath.c_str();
    members[1].packStableId = harkentest::packfoundation::kResidentPackStableId;
    members[1].packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    members[1].utf8Path = contentPath.c_str();
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report));
    const VnPackHandle contentHandle = rows[1].handle;
    members[0].expectedHandle = report.initHandle;
    members[1].expectedHandle = contentHandle;
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), 2, rows.data(),
                                                          report, report.initHandle, 1));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    const auto* contentOwner = OwnerForHandle(session.Engine(), contentHandle);
    ASSERT_NE(nullptr, contentOwner);
    ASSERT_NE(nullptr, contentOwner->voiceBindings);
    ASSERT_EQ(1u, contentOwner->voiceBindings->size());
    EXPECT_EQ(kVoiceBindingId, contentOwner->voiceBindings->front().bindingId);
    ASSERT_EQ(VN_OK, Vn_UnloadPack(contentHandle));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kVoiceBindingId));
    EXPECT_NE(nullptr, session.Engine()->bindings.Find(kBusBindingId));
}

namespace packstream {

using namespace v2activation;

constexpr VnObjectId kSound = harkentest::ObjectId(8300);
constexpr std::uint64_t kFrames = 2 * harken::kPackMediaRangeChunkFrames + 123;

// Stereo planar signal with both signed zeros; the length is not chunk aligned.
std::vector<float> PlanarSignal(float scale) {
    std::vector<float> samples(2 * kFrames);
    for (std::uint64_t frame = 0; frame < kFrames; ++frame) {
        const auto value = scale * static_cast<float>(static_cast<int>(frame % 199) - 99) / 128.0f;
        samples[frame] = value;
        samples[kFrames + frame] = -0.5f * value;
    }
    samples[99] = -0.0f;
    samples[kFrames + 298] = 0.0f;
    return samples;
}

using harkentest::packsound::RuntimeMediaReferenceFixture;

std::vector<std::uint8_t> BuildSoundContent(std::uint64_t id, std::uint64_t revision,
                                            bool streamed, const std::vector<float>& samples,
                                            std::uint64_t providerId = 0, bool leadingMedia = false,
                                            std::uint64_t encodedRevision = 0,
                                            const std::vector<std::uint8_t>* encoded = nullptr,
                                            std::size_t leadingFrames = 4096, float leadingSample = 0.125f,
                                            const RuntimeMediaReferenceFixture* runtimeMedia = nullptr) {
    return harkentest::packsound::BuildSoundContent(project, action, kSound, PackId("Init"), id, revision,
        streamed, samples, providerId, leadingMedia, encodedRevision, encoded, leadingFrames, leadingSample, runtimeMedia);
}

// Content pack carrying only the stereo media; its Sound is defined by a
// member that declares a required content edge to this pack.
std::vector<std::uint8_t> BuildMediaProvider(std::uint64_t id, const std::vector<float>& samples,
                                             VnSoundId sound = kSound) {
    using namespace harkentest::packfoundation;
    const auto bus = DefaultRuntimeBusFixture();
    std::uint64_t size = 0;
    auto partition = PartitionPayload(id, 1, 0, 0, &size, 64, project, bus.triple);
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, 1, 1, 0, size, bus.triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(PackId("Init"), 1, bus.triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    image.AddMedia(sound, samples, {}, 2);
    return image.Build();
}

struct PathSet {
    std::filesystem::path directory;
    std::string init;
    std::string content;
    std::vector<VnCanonicalPackSetMemberV2> members;

    explicit PathSet(const char* name)
        : directory(std::filesystem::path(HARKEN_TEMP_DIR) / name) {
        std::filesystem::create_directories(directory);
        init = (directory / "Init.pack").string();
        content = (directory / "Content.pack").string();
        EXPECT_TRUE(harkentest::WriteBytes(init, Build(true, PackId("Init"))));
        members = {Member(PackId("Init"), true, nullptr),
                   Member(ContentId(), false, nullptr)};
        members[0].source.utf8Path = init.c_str();
        members[1].source.utf8Path = content.c_str();
    }
    static std::uint64_t ContentId() { return PackId("action_" + harken::ObjectIdString(action)); }
};

std::uint64_t Audible(const harkentest::Capture& capture) {
    for (std::size_t i = 0; i < capture.left.size(); ++i)
        if (capture.left[i] != 0.0f || capture.right[i] != 0.0f) return i;
    return capture.left.size();
}

void PumpFiring(harken::Engine* engine, std::uint32_t blocks, harkentest::Capture& capture) {
    for (std::uint32_t block = 0; block < blocks; ++block) {
        engine->streams.SyncServe();
        harkentest::PumpAndCapture(engine, 1, capture);
        ASSERT_EQ(VN_OK, Vn_Update());
    }
}

harkentest::Capture PostAndCapture(harken::Engine* engine, std::uint32_t blocks, VnObjectId actionId = action) {
    harkentest::Capture capture;
    VnPostActionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.actionId = actionId;
    VnActionFiringHandle firing = 0;
    EXPECT_EQ(VN_OK, Vn_PostAction(&desc, &firing));
    PumpFiring(engine, blocks, capture);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    return capture;
}

VnConfig StreamConfig() {
    auto config = CanonicalActivationConfig(8, 256, 48000);
    config.prebufferMs = 1;
    return config;
}

constexpr std::uint32_t kBlocks = static_cast<std::uint32_t>(kFrames / 256 + 8);

// The audible sample sequence, aligned at its first non-silent frame.
void ExpectSameAudible(const harkentest::Capture& expected, const harkentest::Capture& actual,
                       std::uint64_t frames) {
    const auto first = Audible(expected), second = Audible(actual);
    ASSERT_LE(first + frames, expected.left.size());
    ASSERT_LE(second + frames, actual.left.size());
    for (std::uint64_t i = 0; i < frames; ++i) {
        ASSERT_EQ(expected.left[first + i], actual.left[second + i]) << i;
        ASSERT_EQ(expected.right[first + i], actual.right[second + i]) << i;
    }
}

harkentest::Capture ResidentReference(const char* name, const std::vector<float>& samples) {
    EngineSession session(StreamConfig());
    EXPECT_EQ(VN_OK, session.InitResult());
    PathSet set(name);
    EXPECT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, false, samples)));
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_OK, Activate(set.members, report));
    EXPECT_TRUE(session.Engine()->registry.Lookup(kSound).Valid());
    return PostAndCapture(session.Engine(), static_cast<std::uint32_t>((samples.size() / 2 + 255) / 256 + 8));
}

} // namespace packstream

namespace layerpack {
using namespace harken;
using namespace v2activation;
using harkentest::packfoundation::ImageBuilder;

constexpr auto kVariable = harkentest::ObjectId(10000);
constexpr auto kLayer = harkentest::ObjectId(9100);
constexpr auto kNested = harkentest::ObjectId(9101);
constexpr auto kSoundBase = 8200u;
constexpr auto kBinding = harkentest::ObjectId(9200);

void AddWorld(ImageBuilder& image, ContainerWorldInstallViewV1 world,
              std::uint64_t id, std::uint64_t revision,
              CanonicalBusTriple triple = harkentest::packfoundation::DefaultRuntimeBusFixture().triple) {
    using namespace harkentest::packfoundation;
    world.identity.projectId = project;
    world.capacity.maxVariableDefinitions = kHardVariableDefinitionCapacity;
    const bool shared = world.sourceBodyVintage == kCurrentWorldBodyVintageV21;
    world.identity.runtimeSemanticFingerprint = shared ? ComputeCurrentWorldFingerprintV7(world)
                                                       : ComputeCurrentWorldFingerprintV5(world);
    std::vector<std::uint8_t> body;
    ASSERT_TRUE(shared ? EncodeCurrentWorldBodyV21(world, body) : EncodeCurrentWorldShippingBody(world, body));
    PackCanonicalPartitionHeader header{};
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = world.sourceBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = id;
    header.partitionRevision = revision;
    header.ownedDefinitionCount = world.variableCount + world.playablePropertyCount + world.actionCount;
    ApplyCanonicalBusTriple(&header, triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + header.headerBytes, body.data(), body.size());
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, id,
        RequirementPayload(id, revision, revision, header.ownedDefinitionCount, body.size(), triple));
    image.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, id, std::move(partition));
}

void AddBinding(ImageBuilder& image, VnBindingId id, VnObjectId host, VnVariableId variable,
                float gain, std::uint32_t ordinal = 0) {
    auto desc = host == VN_BUS_MASTER ? harkentest::MakeCanonicalBusVolumeBindingDesc(variable)
                                      : harkentest::MakeCanonicalVoiceVolumeBindingDesc(variable);
    desc.curve.points[0].y = gain;
    desc.curve.handles[0] = harkentest::EndpointHandles(desc.curve.points[0], desc.curve.points[1]);
    std::vector<std::uint8_t> definition(kPackBytes<HkPackBindingDefinition>);
    WritePackBindingDefinition(id, desc, definition.data());
    image.AddEntry(HK_PACK_ENTRY_KIND_BINDING_DEFINITION, id, std::move(definition));
    PackBindingAttachmentEntry row{};
    row.bindingId = id;
    row.objectId = host;
    row.scopeKind = desc.targetScopeKind;
    std::vector<std::uint8_t> bytes(kPackBytes<HkPackBindingAttachment>);
    SerializePackRow<HkPackBindingAttachment>(row, bytes.data());
    const auto index = image.AddEntry(HK_PACK_ENTRY_KIND_BINDING_ATTACHMENT, VnObjectId{}, std::move(bytes));
    image.SetRelationOrdinal(index, ordinal);
}

PlayablePropertyProgramViewV1 Layer(unsigned index) {
    PlayablePropertyProgramViewV1 row{};
    if (index != 0) {
        static const LayerAncestorRefV1 parent{kLayer, Layer(0).programSemanticFingerprint};
        row.organizationLayerAncestors = &parent;
        row.organizationLayerAncestorCount = 1;
    }
    row.stableId = index == 0 ? kLayer : kNested;
    row.authoredStableOrder = index;
    row.contentPropertyKind = playableproperties::ContentPropertyKindV1::Layer;
    row.payload.presentMask = kResolvedSectionGroupPropertyMaskV1;
    row.payload.values[3].bits = 1;
    row.payload.values[6].objectId = VN_BUS_MASTER;
    row.payload.values[11].bits = std::bit_cast<std::uint32_t>(1.0f);
    row.payload.values[16].bits = std::bit_cast<std::uint32_t>(1.0f);
    row.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(row);
    return row;
}

void AddPolicy(ImageBuilder& builder, const std::vector<VariableDefinitionV1>& variables,
               std::uint8_t writers) {
    std::vector<std::uint8_t> overlay(kPackBytes<HkPackVariablePolicyHeader> + variables.size() *
        (kPackBytes<HkPackVariablePolicyRow> + kPackBytes<HkPackVariableAnchorCount> + kPackBytes<HkPackVariableLabelHeader>), 0);
    SerializePackRow<HkPackVariablePolicyHeader>(PackVariablePolicyHeader{static_cast<std::uint32_t>(variables.size())}, overlay.data());
    std::size_t cursor = kPackBytes<HkPackVariablePolicyHeader>;
    for (const auto& variable : variables) {
        std::uint64_t execution = 0;
        ASSERT_TRUE(ComputeVariableExecutionFingerprintV1(variable.variableId, 1, 1, writers,
            variable.rangeMin, variable.rangeMax, variable.defaultValue, nullptr, 0, &execution));
        SerializePackRow<HkPackVariablePolicyRow>(PackVariablePolicyRow{variable.variableId, writers, execution}, overlay.data() + cursor);
        cursor += kPackBytes<HkPackVariablePolicyRow>;
    }
    for (std::size_t i = 0; i < variables.size(); ++i) {
        SerializePackRow<HkPackVariableAnchorCount>(PackVariableAnchorHeader{0}, overlay.data() + cursor);
        cursor += kPackBytes<HkPackVariableAnchorCount>;
    }
    for (const auto& variable : variables) {
        SerializePackRow<HkPackVariableLabelHeader>(PackVariableLabelHeader{ComputeVariableLabelMappingFingerprintV1(variable.variableId, {}), 0}, overlay.data() + cursor);
        cursor += kPackBytes<HkPackVariableLabelHeader>;
    }
    builder.AddEntry(HK_PACK_ENTRY_KIND_VARIABLE_POLICY_OVERLAY, 0, std::move(overlay));
}

struct InitOptions {
    std::uint64_t revision = 1;
    float gain = -6;
    bool nested = false;
    VnObjectId host = kLayer;
    VnVariableId variable = kVariable;
    unsigned count = 1;
    float defaultValue = 0;
    std::uint8_t writers = 3;
    std::uint32_t vintage = kCurrentWorldBodyVintageV21;
    bool withBus = false;
    bool omitPolicy = false;
    bool withLayers = true;
    harkentest::packfoundation::RuntimeBusFixture buses = harkentest::packfoundation::DefaultRuntimeBusFixture();
};

Provider Init(InitOptions options = {}) {
    ImageBuilder image(HK_PACK_KIND_INIT);
    if (options.host != VnObjectId{})
        AddBinding(image, kBinding, options.host, options.variable, options.gain);
    if (options.nested)
        AddBinding(image, harkentest::ObjectId(9201), kNested, kVariable, -9, 1);
    std::vector<VariableDefinitionV1> variables;
    for (unsigned i = 0; i < options.count; ++i)
        variables.push_back(harkentest::MakeVariableDefinition(harkentest::OffsetObjectId(kVariable, i),
            VariableKindV1::Smooth, 0, 1, options.defaultValue));
    const std::array layers{Layer(0), Layer(1)};
    ContainerWorldInstallViewV1 world{};
    world.sourceBodyVintage = options.vintage;
    world.variables = variables.data();
    world.variableCount = static_cast<std::uint32_t>(variables.size());
    if (options.withLayers) {
        world.playableProperties = layers.data();
        world.playablePropertyCount = layers.size();
        world.identity.capabilityMask = kWorldCapabilityPlayableProperties;
    }
    if (!variables.empty()) {
        world.identity.capabilityMask |= kWorldCapabilityVariableDefinitions;
        if (!options.omitPolicy) AddPolicy(image, variables, options.writers);
    }
    SignalReceiverV1 receiver;
    if (options.withBus) {
        AddBinding(image, harkentest::ObjectId(9202), VN_BUS_MASTER, kVariable, -3, 1);
        receiver.target.stableId = VN_BUS_MASTER;
        world.signalReceivers = &receiver;
        world.signalReceiverCount = 1;
        world.identity.capabilityMask |= kWorldCapabilitySignalRelations;
    }
    AddWorld(image, world, PackId("Init"), options.revision, options.buses.triple);
    harkentest::packfoundation::AppendRuntimeBusFixture(&image, options.buses);
    return {image.Build()};
}

enum class Path : unsigned { Structural, Organization, Outside, Nested, Direct, Delayed, Signal };
VnObjectId Root(Path path) { return harkentest::OffsetObjectId(action, static_cast<unsigned>(path)); }
std::uint64_t Id(Path path) { return PackId("action_" + ObjectIdString(Root(path))); }

Provider Content(Path path = Path::Structural, bool copyLayer = false,
                 std::uint32_t vintage = kCurrentWorldBodyVintageV21, std::uint64_t expectedInit = 0,
                 CanonicalBusTriple triple = harkentest::packfoundation::DefaultRuntimeBusFixture().triple,
                 std::uint64_t initId = PackId("Init"), VnBusId bus = VN_BUS_MASTER, float layerDb = 0) {
    using namespace harkentest::packfoundation;
    ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
    std::vector<float> samples(1024, 0.5f);
    const float* planes[] = {samples.data()};
    std::uint64_t revision = 0;
    EXPECT_TRUE(ComputeMediaPcmContentRevisionV1(48000, 1, samples.size(), planes, 1, &revision));
    auto sound = Layer(0);
    sound.contentPropertyKind = playableproperties::ContentPropertyKindV1::Sound;
    sound.authoredStableOrder = 2 + static_cast<unsigned>(path);
    sound.stableId = harkentest::ObjectId(kSoundBase + static_cast<unsigned>(path));
    sound.contentRevision = revision;
    sound.routeStableId = VN_BUS_MASTER;
    sound.payload.values[6].objectId = bus;
    sound.compatibilityFingerprint = 1;
    std::array<LayerAncestorRefV1, 2> organization{};
    std::array<StructuralAncestorRefV1, 2> structural{};
    for (unsigned i = 0; i < 2; ++i) {
        auto layer = Layer(i);
        if (layerDb != 0) {
            layer.payload.presentMask |= 1;
            layer.payload.values[0].bits = std::bit_cast<std::uint32_t>(layerDb);
            layer.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(layer);
        }
        organization[i] = {layer.stableId, layer.programSemanticFingerprint};
        structural[i] = {layer.contentPropertyKind, 0, layer.stableId, layer.programSemanticFingerprint,
                         MakeStructuralAncestorPayloadV1(layer.payload)};
    }
    if (path != Path::Outside) {
        sound.organizationLayerAncestors = organization.data();
        sound.organizationLayerAncestorCount = path == Path::Nested ? 2 : 1;
        if (path != Path::Organization) {
            sound.structuralAncestors = structural.data();
            sound.structuralAncestorCount = sound.organizationLayerAncestorCount;
        }
    }
    sound.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(sound);
    ActionStepProgramViewV1 step{};
    step.target.kind = ActionTargetKindV1::Sound;
    step.target.stableId = sound.stableId;
    step.target.expectedProgramSemanticFingerprint = sound.programSemanticFingerprint;
    SetAbsoluteTime(&step.delay);
    SetAbsoluteTime(&step.fade);
    SetAbsoluteTime(&step.cooldown);
    ActionProgramViewV1 program{};
    if (path == Path::Delayed) {
        step.delay.numerator = 500000000; // Beyond the 16384-frame admission horizon.
        program.directFeatureMask = program.transitiveFeatureMask = 1;
    }
    program.actionStableId = Root(path);
    program.steps = &step;
    program.stepCount = program.expandedStepOccurrenceCount = program.expandedFiringCount = 1;
    program.programSemanticFingerprint = ComputeActionProgramFingerprintV1(program);
    ContainerWorldInstallViewV1 world{};
    world.sourceBodyVintage = vintage;
    world.identity.capabilityMask = kWorldCapabilityActionDefinitions | kWorldCapabilityPlayableProperties;
    world.actions = &program;
    world.actionCount = 1;
    world.playableProperties = &sound;
    world.playablePropertyCount = 1;
    SignalRelationV1 relation;
    if (path == Path::Signal) {
        relation.stableId = harkentest::ObjectId(9400);
        relation.source = {SignalEndpointKindV1::Sound, 0, sound.stableId, sound.programSemanticFingerprint, 0};
        relation.target.stableId = VN_BUS_MASTER;
        world.signalRelations = &relation;
        world.signalRelationCount = 1;
        world.identity.capabilityMask |= kWorldCapabilitySignalRelations;
    }
    AddWorld(image, world, Id(path), 1, triple);
    image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
        DependencyPayload(initId, expectedInit, triple),
        HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
    image.AddMedia(sound.stableId, std::move(samples));
    if (copyLayer || path == Path::Direct)
        AddBinding(image, harkentest::ObjectId(9300), copyLayer ? kLayer : sound.stableId, kVariable, -3);
    return {image.Build()};
}

float Peak(Engine* engine, Path path = Path::Structural) {
    const auto capture = packstream::PostAndCapture(engine, path == Path::Delayed ? 120 : 12, Root(path));
    return *std::max_element(capture.left.begin(), capture.left.end());
}

} // namespace layerpack

TEST(CanonicalPackSetActivate, QuietPostedActionStartsVirtualAndReleasesItsOriginalLease) {
    using namespace layerpack;
    auto config = CanonicalActivationConfig(1, 64, 48000);
    config.maxParkedVoices = 1;
    config.audibilityParkEnabled = 1;
    config.parkThresholdDb = -40.0f;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    auto init = Init({.gain = -80.0f});
    auto content = Content();
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Structural), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    VnPostActionDesc desc{sizeof(desc)};
    desc.actionId = Root(Path::Structural);
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&desc, &firing));
    harkentest::Capture silent;
    packstream::PumpFiring(engine, 4, silent);
    ASSERT_EQ(0u, engine->ledger.ParkedCount());
    EXPECT_EQ(0u, engine->voiceParkedCount);
    EXPECT_EQ(1u, engine->voices.ReservedVirtualCount());
    packstream::PumpFiring(engine, 2, silent);
    EXPECT_EQ(1u, engine->voiceParkedCount);
    ASSERT_EQ(0u, engine->voices.ActiveCount());
    ASSERT_EQ(1u, engine->ledger.ParkedCount());
    EXPECT_EQ(silent.left.size(), packstream::Audible(silent));
    VnActionFiringInfo active{sizeof(active)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &active));
    EXPECT_EQ(1u, active.livePlayableCount);
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 1));
    harkentest::AdvanceVariableWrite(engine);
    harkentest::Capture recovered;
    packstream::PumpFiring(engine, 24, recovered);
    EXPECT_LT(packstream::Audible(recovered), recovered.left.size());
    EXPECT_EQ(1u, engine->voiceReturnedCount);
    EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    EXPECT_FALSE(engine->packComposition.HasLiveLease(Id(Path::Structural), 1, 1));
}

TEST(CanonicalPackSetActivate, V21LayerCurvesFollowInitAndPreserveDirectBindings) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    auto init = Init({.count = 257});
    std::array providers{Content(), Content(Path::Organization), Content(Path::Outside),
                         Content(Path::Nested), Content(Path::Direct)};
    std::vector members{Member(PackId("Init"), true, &init)};
    for (unsigned i = 0; i < providers.size(); ++i)
        members.push_back(Member(Id(static_cast<Path>(i)), false, &providers[i]));
    std::sort(members.begin() + 1, members.end(), [](const auto& a, const auto& b) {
        return a.source.packStableId < b.source.packStableId;
    });
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    EXPECT_EQ(257u, engine->variables.DefinitionCount());
    EXPECT_EQ(nullptr, engine->bindings.Find(kBinding));
    const float plain = Peak(engine, Path::Outside);
    ASSERT_GT(plain, 0.01f);
    const auto check = [&](Path path, float db) {
        SCOPED_TRACE(static_cast<unsigned>(path));
        EXPECT_NEAR(Peak(engine, path) / plain, std::pow(10.0f, db / 20.0f), 0.002f);
    };
    check(Path::Structural, -6);
    check(Path::Organization, -6);
    check(Path::Nested, -6);
    check(Path::Direct, -3);
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 1));
    harkentest::AdvanceVariableWrite(engine);
    check(Path::Structural, 0);
    for (auto& member : members)
        if (member.source.packKind == VN_CANONICAL_PACK_SET_MEMBER_CONTENT)
            member = Member(member.source.packStableId, false, nullptr, member.source.expectedHandle, VN_PACK_MEMBER_KEEP);
    init = Init({.revision = 2, .gain = -12, .nested = true, .count = 257});
    SetPackStagingFaultForTests(PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto failed = Activate(members, report, 1);
    SetPackStagingFaultForTests(PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, failed);
    check(Path::Structural, 0);
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    check(Path::Structural, 0);
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 0));
    harkentest::AdvanceVariableWrite(engine);
    check(Path::Structural, -12);
    check(Path::Organization, -12);
    check(Path::Nested, -9);
    check(Path::Direct, -3);
    check(Path::Outside, 0);
    init = Init({.revision = 3, .host = {}, .count = 257});
    ASSERT_EQ(VN_OK, Activate(members, report, 2));
    check(Path::Structural, 0);
    check(Path::Nested, 0);
    check(Path::Direct, -3);
    for (const auto& provider : providers) EXPECT_EQ(1u, provider.reads);
}

TEST(CanonicalPackSetActivate, V21DelayedPlaysKeepTheirLayerSnapshotUntilCompletionOrCancellation) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig(8, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    auto init = Init();
    auto delayed = Content(Path::Delayed);
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Delayed), false, &delayed)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const auto before = Peak(engine, Path::Delayed);
    ASSERT_GT(before, 0.01f);
    VnPostActionDesc post{sizeof(post)};
    post.actionId = Root(Path::Delayed);
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    ASSERT_EQ(1u, engine->actionDeferredRecords.LiveCount());
    init = Init({.revision = 2, .gain = -12, .nested = true});
    members[1] = Member(Id(Path::Delayed), false, nullptr, members[1].source.expectedHandle, VN_PACK_MEMBER_KEEP);
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    harkentest::Capture held;
    packstream::PumpFiring(engine, 120, held);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    EXPECT_FLOAT_EQ(before, *std::max_element(held.left.begin(), held.left.end()));
    EXPECT_NEAR(Peak(engine, Path::Delayed) / before, 0.501187f, 0.002f);
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    init = Init({.revision = 3, .host = {}});
    ASSERT_EQ(VN_OK, Activate(members, report, 2));
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    harkentest::Capture cancelled;
    packstream::PumpFiring(engine, 120, cancelled);
    EXPECT_EQ(cancelled.left.size(), packstream::Audible(cancelled));
    EXPECT_EQ(0u, engine->actionDeferredRecords.LiveCount());
    EXPECT_FALSE(engine->packComposition.HasLiveLease(Id(Path::Delayed), 1, 1));
}

TEST(CanonicalPackSetActivate, V21VoiceBindingsCoexistWithBusAndSignalTables) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init({.withBus = true});
    auto content = Content(Path::Signal);
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Signal), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    EXPECT_EQ(report.initHandle, session.Engine()->bindings.DefinitionOwnerOf(harkentest::ObjectId(9202)));
    EXPECT_EQ(nullptr, session.Engine()->bindings.Find(kBinding));
    EXPECT_GT(Peak(session.Engine(), Path::Signal), 0.01f);
}

TEST(CanonicalPackSetActivate, V21RequiresInitVariablePolicyWhileLegacyAllowsItsAbsence) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init({.host = {}, .omitPolicy = true});
    std::vector members{Member(PackId("Init"), true, &init)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_VARIABLE_POLICY_INCOMPLETE, Activate(members, report));

    init = Init({.host = {}, .vintage = kCurrentWorldBodyVintageV18, .omitPolicy = true});
    EXPECT_EQ(VN_OK, Activate(members, report));
}

TEST(CanonicalPackSetActivate, V21MissingPolicyKeepsPreviousInitAndVariableWrites) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init();
    auto content = Content();
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Structural), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const auto handle = report.initHandle;
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 0.75f));
    harkentest::AdvanceVariableWrite(session.Engine());

    init = Init({.revision = 2, .omitPolicy = true});
    members[1] = Member(Id(Path::Structural), false, nullptr, members[1].source.expectedHandle, VN_PACK_MEMBER_KEEP);
    ASSERT_EQ(VN_VARIABLE_POLICY_INCOMPLETE, Activate(members, report, 1));
    EXPECT_EQ(1u, report.resultSetRevision);
    EXPECT_EQ(handle, report.initHandle);
    VnVariableQueryDescV1 query{sizeof(query)};
    query.variableId = kVariable;
    VnVariableQueryResultV1 value{sizeof(value)};
    ASSERT_EQ(VN_OK, Vn_QueryVariable(&query, &value));
    EXPECT_FLOAT_EQ(0.75f, value.currentValue);
    EXPECT_EQ(3u, value.writers);
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 0.5f));
    harkentest::AdvanceVariableWrite(session.Engine());
    ASSERT_EQ(VN_OK, Vn_QueryVariable(&query, &value));
    EXPECT_FLOAT_EQ(0.5f, value.currentValue);

    init = Init({.revision = 2, .gain = -12});
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    EXPECT_EQ(2u, report.resultSetRevision);
}

TEST(CanonicalPackSetActivate, V21InitReplacementTerminatesPendingWritesOnlyAtCommit) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    auto init = Init();
    auto actionPack = Content();
    std::vector members{Member(PackId("Init"), true, &init)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const auto handle = report.initHandle;
    const auto generation = engine.variables.CurrentWorldGeneration();
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 0.75f));
    const auto ticket = engine.logicCommits.IssuedCount();
    const auto epoch = engine.variables.CurrentTransportEpoch();
    members = {Member(PackId("Init"), true, nullptr, handle, VN_PACK_MEMBER_KEEP),
               Member(Id(Path::Structural), false, &actionPack)};
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    EXPECT_EQ(generation, engine.variables.CurrentWorldGeneration());
    EXPECT_EQ(1u, engine.variables.PendingCount());
    init = Init({.revision = 2, .gain = -12});
    members = {Member(PackId("Init"), true, &init, handle),
               Member(Id(Path::Structural), false, nullptr, members[1].source.expectedHandle, VN_PACK_MEMBER_KEEP)};
    const auto reserveActionWrite = [&](PreparedVariableWriteToken& token) {
        const auto observation = ObserveVariableCallAt(engine.variables.CurrentWorldGeneration(),
            engine.variables.CurrentTransportEpoch(), engine.config.blockFrames, 0, 0);
        return engine.variables.PrepareGlobalWrite(kVariable, 0.5f, observation, 0, &token,
                                                  VariableWriterIdentityV1::Action).result;
    };
    PreparedVariableWriteToken reserved;
    ASSERT_EQ(VN_OK, reserveActionWrite(reserved));
    EXPECT_EQ(VN_BACKPRESSURE, Activate(members, report, 2));
    engine.variables.CancelPreparedWrite(&reserved);
    EXPECT_EQ(1u, engine.variables.PendingCount());
    EXPECT_EQ(0u, engine.variables.TerminationCount());
    detail::ArmLogicAllocFaultForTests(1, detail::LogicAllocSite::PackVariablePublication);
    const auto failure = Activate(members, report, 2);
    detail::DisarmLogicAllocFaultForTests();
    EXPECT_EQ(VN_OUT_OF_MEMORY, failure);
    EXPECT_EQ(generation, engine.variables.CurrentWorldGeneration());
    EXPECT_EQ(1u, engine.variables.PendingCount());
    ASSERT_EQ(VN_OK, Activate(members, report, 2));
    EXPECT_EQ(generation + 1, engine.variables.CurrentWorldGeneration());
    EXPECT_EQ(0u, engine.variables.PendingCount());
    EXPECT_EQ(1u, engine.variables.TerminationCount());
    VnVariableTicketQueryDescV1 query{sizeof(query)};
    query.ticket = {ticket, generation, epoch};
    VnVariableTicketQueryResultV1 result{sizeof(result)};
    ASSERT_EQ(VN_OK, Vn_QueryVariableTicket(&query, &result));
    EXPECT_EQ(VN_VARIABLE_TICKET_FOUND, result.status);
    EXPECT_EQ(VN_VARIABLE_OUTCOME_TERMINATED_WORLD, result.outcome);
    init = Init({.revision = 3, .gain = -12, .defaultValue = 0.25f});
    ASSERT_EQ(VN_OK, Activate(members, report, 3));
    float value = 0;
    ASSERT_TRUE(engine.params.ScopedVariableValue(nullptr, 0, kVariable, &value));
    EXPECT_FLOAT_EQ(0.25f, value);
    ASSERT_EQ(VN_OK, Vn_SetValue(kVariable, 1));
    harkentest::AdvanceVariableWrite(&engine);
    init = Init({.revision = 4, .gain = -12, .defaultValue = 0.25f, .writers = 2});
    ASSERT_EQ(VN_OK, Activate(members, report, 4));
    EXPECT_EQ(VN_VARIABLE_WRITER_FORBIDDEN, Vn_SetValue(kVariable, 1));
    ASSERT_EQ(VN_OK, reserveActionWrite(reserved));
    engine.variables.CancelPreparedWrite(&reserved);
    ASSERT_TRUE(engine.params.ScopedVariableValue(nullptr, 0, kVariable, &value));
    EXPECT_FLOAT_EQ(0.25f, value);
    init = Init({.revision = 5, .gain = -12, .defaultValue = 0.25f, .writers = 1});
    members.resize(1);
    ASSERT_EQ(VN_OK, Activate(members, report, 5));
    EXPECT_EQ(VN_VARIABLE_WRITER_FORBIDDEN, reserveActionWrite(reserved));
    EXPECT_EQ(VN_OK, Vn_SetValue(kVariable, 1));
    EXPECT_EQ(1u, engine.variables.TerminationCount());
}

TEST(CanonicalPackSetActivate, V21RequiresLocalHostsAndRejectsLeftoverLayerCopies) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init();
    auto content = Content(Path::Structural, true);
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Structural), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report));
    init = Init({.host = {}});
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report));
    content = Content();
    auto curve = harkentest::MakeCanonicalVoiceVolumeBindingDesc(kVariable);
    curve.curve.points[0].y = -18;
    curve.curve.handles[0] = harkentest::EndpointHandles(curve.curve.points[0], curve.curve.points[1]);
    PackBindingAttachmentEntry attachment{};
    attachment.scopeKind = VN_TARGET_SCOPE_VOICE;
    attachment.objectId = kLayer;
    for (auto& bytes : {harkentest::WithCanonicalBindingRows(init.bytes, {}, curve, &attachment),
                        harkentest::WithCanonicalBindingRows(Init().bytes, kBinding, curve, nullptr)}) {
        PackCanonicalImage image;
        EXPECT_EQ(VN_BAD_PACK, ParsePackCanonicalImage(bytes.data(), bytes.size(), &image));
    }
    init = Init({.host = kVariable});
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report));
    init = Init({.host = harkentest::ObjectId(kSoundBase)});
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report));
    init = Init({.variable = harkentest::ObjectId(99999)});
    EXPECT_EQ(VN_BAD_PACK, Activate(members, report));
    init = Init({.host = {}, .count = 0});
    ASSERT_EQ(VN_OK, Activate(members, report));
    EXPECT_GT(Peak(session.Engine()), 0.01f);
}

TEST(CanonicalPackSetActivate, V21ContentRequiresOneCompleteInitDependencyAndCannotOwnVariables) {
    using namespace layerpack;
    using namespace harkentest::packfoundation;
    const auto parse = [](CanonicalBusTriple triple, unsigned edges, bool withVariable = false) {
        ImageBuilder image(HK_PACK_KIND_CANONICAL_CONTENT);
        ContainerWorldInstallViewV1 world{};
        world.sourceBodyVintage = kCurrentWorldBodyVintageV21;
        const auto variable = harkentest::MakeVariableDefinition(kVariable, VariableKindV1::Smooth, 0, 1, 0);
        if (withVariable) {
            world.variables = &variable;
            world.variableCount = 1;
            world.identity.capabilityMask = kWorldCapabilityVariableDefinitions;
        }
        AddWorld(image, world, Id(Path::Outside), 1, triple);
        for (unsigned i = 0; i < edges; ++i) {
            const auto index = image.AddEntry(HK_PACK_ENTRY_KIND_PACK_DEPENDENCY_EDGE, VnObjectId{},
                DependencyPayload(PackId("Init"), 0, triple), HK_PACK_PACK_DEPENDENCY_EDGE_VINTAGE);
            image.SetRelationOrdinal(index, i);
        }
        const auto bytes = image.Build();
        PackCanonicalImage decoded;
        return ParsePackCanonicalImage(bytes.data(), bytes.size(), &decoded);
    };
    auto triple = DefaultRuntimeBusFixture().triple;
    ASSERT_EQ(VN_OK, parse(triple, 1));
    EXPECT_EQ(VN_OK, parse({0, 0, triple.compileTargetProfileFingerprint}, 1));
    EXPECT_EQ(VN_BAD_PACK, parse(triple, 0));
    EXPECT_EQ(VN_BAD_PACK, parse(triple, 2));
    EXPECT_EQ(VN_BAD_PACK, parse(triple, 1, true));
    triple.compileTargetProfileFingerprint = 0;
    EXPECT_EQ(VN_BAD_PACK, parse(triple, 1));
}

TEST(CanonicalPackSetActivate, V21RejectsMixedLayerOwnershipAfterCheckingRevisionsIncludingKeep) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto legacy = Init({.host = {}, .vintage = 18});
    auto modern = Init({.revision = 2});
    auto oldAction = Content(Path::Structural, true, 18, 1);
    auto newAction = Content();
    const auto id = Id(Path::Structural);
    std::vector members{Member(PackId("Init"), true, &legacy), Member(id, false, &newAction)};
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_PACK_INCOMPATIBLE, Activate(members, report));
    members = {Member(PackId("Init"), true, &modern), Member(id, false, &oldAction)};
    EXPECT_EQ(VN_PACK_STALE_REVISION, Activate(members, report));
    auto matching = Content(Path::Structural, true, 18, 2);
    members[1] = Member(id, false, &matching);
    EXPECT_EQ(VN_PACK_INCOMPATIBLE, Activate(members, report));
    members = {Member(PackId("Init"), true, &legacy), Member(id, false, &oldAction)};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const float before = Peak(session.Engine());
    ASSERT_GT(before, 0.01f);
    const auto handle = members[1].source.expectedHandle;
    members = {Member(PackId("Init"), true, nullptr, report.initHandle, VN_PACK_MEMBER_KEEP),
               Member(id, false, &newAction, handle)};
    EXPECT_EQ(VN_PACK_INCOMPATIBLE, Activate(members, report, 1));
    members = {Member(PackId("Init"), true, &modern, report.initHandle),
               Member(id, false, nullptr, handle, VN_PACK_MEMBER_KEEP)};
    EXPECT_EQ(VN_PACK_STALE_REVISION, Activate(members, report, 1));
    EXPECT_FLOAT_EQ(before, Peak(session.Engine()));
    members[1] = Member(id, false, &newAction, handle);
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    EXPECT_LT(Peak(session.Engine()), before);
}

TEST(CanonicalPackSetActivate, V21SingleMemberReplaceChecksLayoutAndPlatformAgainstActiveInit) {
    using namespace layerpack;
    for (const bool legacy : {true, false}) {
        EngineSession session(CanonicalActivationConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto init = legacy ? Init({.host = {}, .vintage = 18}) : Init();
        auto previous = legacy ? Content(Path::Structural, true, 18, 1) : Content();
        VnCanonicalPackSetMemberV1 members[]{Member(PackId("Init"), true, &init).source,
                                             Member(Id(Path::Structural), false, &previous).source};
        VnCanonicalPackSetMemberResultV1 results[2]{};
        for (auto& row : results) row.structSize = sizeof(row);
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members, 2, results, report));
        const float before = Peak(session.Engine());
        ASSERT_GT(before, 0.01f);
        auto triple = harkentest::packfoundation::DefaultRuntimeBusFixture().triple;
        if (!legacy) ++triple.compileTargetProfileFingerprint;
        const auto current = Content(Path::Structural, false, 21, 0, triple);
        const auto path = (std::filesystem::path(HARKEN_TEMP_DIR) / "layer-replacement.pack").string();
        ASSERT_TRUE(harkentest::WriteBytes(path, current.bytes));
        VnPackLoadDesc load{sizeof(load)};
        load.utf8Path = path.c_str();
        EXPECT_EQ(legacy ? VN_PACK_INCOMPATIBLE : VN_PACK_STALE_REVISION,
                  Vn_ReplacePack(results[1].handle, reinterpret_cast<const VnPackDesc*>(&load)));
        EXPECT_FLOAT_EQ(before, Peak(session.Engine()));
    }
}

TEST(CanonicalPackSetActivate, LoadedContentFollowsTheBusesOfANewInit) {
    using namespace layerpack;
    using namespace harkentest::packfoundation;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto master = [](float volumeDb) {
        auto image = NeutralMasterSnapshotImage();
        image.busDefinitionBusesV2.front().faderDb = volumeDb;
        auto& header = image.busDefinitionSnapshotHeader;
        header.contentGeneration = header.publishedBusFingerprint = CanonicalVolumeBusFingerprint(image);
        return RuntimeBusFixture{SnapshotBusTriple(header), EncodeBusDefinitionSnapshotPayload(image)};
    };
    auto init = Init();
    auto content = Content(Path::Outside, false, kCurrentWorldBodyVintageV21, 0,
                           {0, 0, DefaultRuntimeBusFixture().triple.compileTargetProfileFingerprint});
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Outside), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const float before = Peak(engine, Path::Outside);
    ASSERT_GT(before, 0.01f);
    members[1] = Member(Id(Path::Outside), false, nullptr, members[1].source.expectedHandle, VN_PACK_MEMBER_KEEP);
    const auto settled = [&] {
        harkentest::Capture ramp;
        packstream::PumpFiring(engine, 20, ramp);
        return Peak(engine, Path::Outside);
    };
    init = Init({.revision = 2, .buses = master(-6)});
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    EXPECT_NEAR(settled() / before, 0.501187f, 0.002f);
    init = Init({.revision = 3, .buses = Bus2RuntimeBusFixture()});
    ASSERT_EQ(VN_OK, Activate(members, report, 2));
    EXPECT_NEAR(settled() / before, 1, 0.002f);
    EXPECT_EQ(1u, content.reads);
}

TEST(CanonicalPackSetActivate, ContentBringsTheSettingsOfItsLayers) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto id = Id(Path::Structural);
    auto init = Init({.withLayers = false});
    auto plain = Content(Path::Outside);
    auto content = Content();
    std::vector members{Member(PackId("Init"), true, &init), Member(id, false, &content),
                        Member(Id(Path::Outside), false, &plain)};
    std::sort(members.begin() + 1, members.end(), [](const auto& a, const auto& b) {
        return a.source.packStableId < b.source.packStableId;
    });
    const auto keep = [](auto& member) {
        member = Member(member.source.packStableId, member.source.packKind == VN_CANONICAL_PACK_SET_MEMBER_INIT,
                        nullptr, member.source.expectedHandle, VN_PACK_MEMBER_KEEP);
    };
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    const float reference = Peak(engine, Path::Outside);
    ASSERT_GT(reference, 0.01f);
    const auto expect = [&](float db) { EXPECT_NEAR(Peak(engine) / reference, std::pow(10.0f, db / 20.0f), 0.002f); };
    expect(-6);

    // Changing a Layer changes the content below it, and only the curves of the Layer come from Init.
    auto quieter = Content(Path::Structural, false, kCurrentWorldBodyVintageV21, 0,
                           harkentest::packfoundation::DefaultRuntimeBusFixture().triple, PackId("Init"),
                           VN_BUS_MASTER, -9);
    for (auto& member : members) {
        const auto handle = member.source.expectedHandle;
        if (member.source.packStableId == id) member = Member(id, false, &quieter, handle);
        else keep(member);
    }
    ASSERT_EQ(VN_OK, Activate(members, report, 1));
    expect(-15);
    for (auto& member : members) keep(member);
    init = Init({.revision = 2, .gain = -12, .withLayers = false});
    members.front() = Member(PackId("Init"), true, &init, members.front().source.expectedHandle);
    ASSERT_EQ(VN_OK, Activate(members, report, 2));
    expect(-21);
    EXPECT_EQ(1u, plain.reads);
    EXPECT_EQ(1u, quieter.reads);
}

TEST(CanonicalPackSetActivate, ContentWithoutTheSettingsOfItsLayersNeedsThemInInit) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init({.withLayers = false});
    auto content = Content(Path::Organization);
    std::vector members{Member(PackId("Init"), true, &init), Member(Id(Path::Organization), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_NE(VN_OK, Activate(members, report));
    init = Init();
    EXPECT_EQ(VN_OK, Activate(members, report));
}

TEST(CanonicalPackSetActivate, ContentIsRefusedWithoutTheBusItUses) {
    using namespace layerpack;
    using namespace harkentest::packfoundation;
    const CanonicalBusTriple format{0, 0, DefaultRuntimeBusFixture().triple.compileTargetProfileFingerprint};
    const auto id = Id(Path::Outside);
    auto routed = Content(Path::Outside, false, kCurrentWorldBodyVintageV21, 0, format, PackId("Init"), VN_OBJECT_ID(0, 2));
    {
        EngineSession session(CanonicalActivationConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto init = Init({.buses = Bus2RuntimeBusFixture()});
        std::vector members{Member(PackId("Init"), true, &init), Member(id, false, &routed)};
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(members, report));
        const float before = Peak(session.Engine(), Path::Outside);
        ASSERT_GT(before, 0.01f);
        members[1] = Member(id, false, nullptr, members[1].source.expectedHandle, VN_PACK_MEMBER_KEEP);
        init = Init({.revision = 2});
        EXPECT_EQ(VN_BAD_PACK, Activate(members, report, 1));
        EXPECT_FLOAT_EQ(before, Peak(session.Engine(), Path::Outside));
    }
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init();
    auto content = Content(Path::Outside, false, kCurrentWorldBodyVintageV21, 0, format);
    VnCanonicalPackSetMemberV1 members[]{Member(PackId("Init"), true, &init).source, Member(id, false, &content).source};
    VnCanonicalPackSetMemberResultV1 results[2]{};
    for (auto& row : results) row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members, 2, results, report));
    const auto path = (std::filesystem::path(HARKEN_TEMP_DIR) / "bus-replacement.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(path, routed.bytes));
    VnPackLoadDesc load{sizeof(load)};
    load.utf8Path = path.c_str();
    EXPECT_EQ(VN_BAD_PACK, Vn_ReplacePack(results[1].handle, reinterpret_cast<const VnPackDesc*>(&load)));
    EXPECT_GT(Peak(session.Engine(), Path::Outside), 0.01f);
}

TEST(CanonicalPackSetActivate, V21InitDependencyCannotNameAnotherLoadedAction) {
    using namespace layerpack;
    EngineSession session(CanonicalActivationConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto init = Init();
    auto first = Content();
    auto second = Content(Path::Outside, false, 21, 0, harkentest::packfoundation::DefaultRuntimeBusFixture().triple,
                          Id(Path::Structural));
    VnCanonicalPackSetMemberV1 members[]{Member(PackId("Init"), true, &init).source,
                                         Member(Id(Path::Structural), false, &first).source,
                                         Member(Id(Path::Outside), false, &second).source};
    if (members[1].packStableId > members[2].packStableId) std::swap(members[1], members[2]);
    VnCanonicalPackSetMemberResultV1 results[3]{};
    for (auto& row : results) row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_BAD_PACK, harkentest::ActivateCanonicalMembersV1(members, 3, results, report));
}

TEST(CanonicalPackSetActivate, V21InspectReportsInitVariablesAndActionRootFromMemoryAndFiles) {
    using namespace layerpack;
    const auto init = Init();
    const auto content = Content();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "inspect-layer-binding";
    for (bool isInit : {true, false}) {
        const auto& bytes = isInit ? init.bytes : content.bytes;
        const auto path = (directory / (isInit ? "Init.pack" : "Action.pack")).string();
        ASSERT_TRUE(harkentest::WriteBytes(path, bytes));
        VnPackInspectDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.maxInputBytes = init.bytes.size() + content.bytes.size();
        if (!isInit) {
            desc.init = {sizeof(desc.init), 0, init.bytes.data(), init.bytes.size()};
            desc.rootActionId = action;
        }
        for (bool file : {false, true}) {
            VnPackInspectReportV1 report{sizeof(report)};
            if (file) desc.pack = {};
            else desc.pack = {sizeof(desc.pack), 0, bytes.data(), bytes.size()};
            ASSERT_EQ(VN_OK, file ? Vn_InspectCanonicalPackFileV1(path.c_str(), &desc, &report)
                                  : Vn_InspectCanonicalPackV1(&desc, &report));
            EXPECT_EQ(isInit ? 1u : 0u, report.variableCount);
            EXPECT_EQ(isInit ? VnObjectId{} : action, report.rootActionId);
        }
    }
}

TEST(CanonicalPackSetActivate, ShortVorbisLoopStartsWhenCompressedBufferIsFull) {
    using namespace packstream;
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto fixture = harken::test::MakeVorbisFixture(1, false, 100, 104, 4096, true, 173);
    PathSet paths("vorbis-short-loop");
    ASSERT_TRUE(harkentest::WriteBytes(paths.content, fixture.media));
    auto range = std::make_shared<harken::PackMediaRange>();
    range->source = harken::OpenStreamByteSource(paths.content.c_str());
    range->sampleRate = 48000;
    range->channelCount = 1;
    range->frameCount = fixture.reference.size();
    range->loop.startFrame = 100;
    range->loop.endFrame = 104;
    harken::PCMRegistry::PreparedPackSamples samples;
    ASSERT_EQ(VN_OK, engine.registry.PrepareStreamVorbis(kSound, range, fixture.media.size(),
        harken::Fnv1a64(fixture.media.data(), fixture.media.size()), SIZE_MAX, &samples));
    harken::StreamManager::StreamFacts facts{};
    ASSERT_EQ(VN_OK, engine.streams.ResolvePackSource(range, &facts));
    harken::StreamManager::ReplacementRequest request{};
    request.fileIndex = facts.fileIndex;
    request.sourceGeneration = facts.sourceGeneration;
    request.contentRevision = facts.contentRevision;
    request.targetFrame = request.loopStartFrame = 100;
    request.loopEndFrame = 104;
    request.loopCount = 0;
    request.prebufferTargetFrames = 4096;
    harken::StreamManager::PreparedToken token;
    ASSERT_EQ(VN_OK, engine.streams.BeginReplacement(request, &token));
    engine.streams.SyncServe();
    ASSERT_EQ(harken::StreamManager::PreparationState::Ready, engine.streams.QueryReplacement(token));
    harken::StreamManager::PreparedStream prepared;
    ASSERT_EQ(VN_OK, engine.streams.TakeReplacement(token, &prepared));
    for (unsigned frame = 0; frame < 32; frame += 4) {
        harken::PCMView view;
        ASSERT_EQ(harken::StreamDecodeResult::Ready, prepared.ring->packetDecoder->ReadStream(*prepared.ring, 4, 0, view));
        ASSERT_EQ(4u, view.frames);
        for (unsigned n = 0; n < 4; ++n) EXPECT_NEAR(fixture.reference[100 + n], view.ReadSample(0, n), 0.0002f);
        prepared.ring->AdvanceRead(4);
        engine.streams.SyncServe();
    }
    EXPECT_TRUE(engine.streams.RetirePreparedSlot(prepared.ring, prepared.ringToken));
}

TEST(CanonicalPackSetActivate, ResidentVorbisActionLoadsMixedPackAndRendersAgainstReference) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseResidentVorbis(fixture.media.data(), fixture.media.size(), media));
    std::vector<float> planar(fixture.reference.size());
    for (std::size_t frame = 0; frame < media.frames; ++frame) {
        planar[frame] = fixture.reference[2 * frame];
        planar[media.frames + frame] = fixture.reference[2 * frame + 1];
    }
    const auto blocks = static_cast<std::uint32_t>((media.frames + 255) / 256 + 8);
    harkentest::Capture reference;
    for (unsigned mode = 0; mode < 3; ++mode) {
        const bool encoded = mode != 0;
        const bool streamed = mode == 2;
        SCOPED_TRACE(mode);
        EngineSession session(StreamConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        PathSet set("pack-vorbis-resident");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1,
            streamed, planar, 0, true, encoded ? media.revision : 0, encoded ? &fixture.media : nullptr)));
        if (encoded) {
            VnCanonicalPackSetActivationReportV1 report{};
            ASSERT_EQ(VN_OK, Activate(set.members, report));
            if (streamed) {
                const auto ref = engine.registry.ReferenceOf(kSound, engine.registry.CookieOf(kSound));
                ASSERT_TRUE(ref.Range() && ref.Range()->runtimeMedia);
                EXPECT_EQ(HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT, ref.Range()->runtimeMedia->info.sampleFormat);
                EXPECT_FALSE(ref.View().Valid());
            }
            const auto decoded = PostAndCapture(&engine, blocks);
            const auto start = Audible(reference);
            const auto actual = Audible(decoded);
            if (!streamed) ASSERT_EQ(start, actual);
            ASSERT_LE(actual + media.frames, decoded.left.size());
            ASSERT_LE(start + media.frames, decoded.left.size());
            ASSERT_EQ(reference.left.size(), decoded.left.size());
            for (std::size_t frame = start; frame < start + media.frames; ++frame) {
                ASSERT_NEAR(reference.left[frame], decoded.left[actual + frame - start], 2e-5f) << frame;
                ASSERT_NEAR(reference.right[frame], decoded.right[actual + frame - start], 2e-5f) << frame;
            }
        } else {
            VnCanonicalPackSetActivationReportV1 report{};
            ASSERT_EQ(VN_OK, Activate(set.members, report));
            reference = PostAndCapture(&engine, blocks);
        }
    }
}

TEST(CanonicalPackSetActivate, StoppingAnActionWithoutAFadeRampsBothCodecs) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseResidentVorbis(fixture.media.data(), fixture.media.size(), media));
    std::vector<float> planar(fixture.reference.size());
    for (std::size_t i = 0; i < planar.size(); ++i) planar[i % 2 * media.frames + i / 2] = fixture.reference[i];
    for (const bool encoded : {false, true}) {
        SCOPED_TRACE(encoded);
        std::array<harkentest::Capture, 2> heard;
        for (const bool stopped : {false, true}) {
            EngineSession session(StreamConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            PathSet set("pack-stop-ramp");
            ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1,
                false, planar, 0, true, encoded ? media.revision : 0, encoded ? &fixture.media : nullptr)));
            VnCanonicalPackSetActivationReportV1 report{};
            ASSERT_EQ(VN_OK, Activate(set.members, report));
            VnPostActionDesc post{sizeof(post)};
            post.actionId = action;
            VnActionFiringHandle firing{};
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
            PumpFiring(session.Engine(), 8, heard[stopped]);
            if (stopped) ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
            PumpFiring(session.Engine(), 4, heard[stopped]);
        }
        const auto stop = 8 * 256u, ramp = 240u;
        ASSERT_LT(12 * 256u, Audible(heard[0]) + media.frames);
        for (auto i = 0u; i < 4 * 256; ++i) {
            const auto gain = i < ramp ? 1.f - static_cast<float>(i + 1) / ramp : 0.f;
            ASSERT_NEAR(gain * heard[0].left[stop + i], heard[1].left[stop + i], 1e-6f) << i;
            ASSERT_NEAR(gain * heard[0].right[stop + i], heard[1].right[stop + i], 1e-6f) << i;
        }
    }
}

TEST(CanonicalPackSetActivate, ResidentVorbisDirectVoiceCanFadeOutForAnAction) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    harken::VorbisMedia media;
    ASSERT_TRUE(harken::ParseResidentVorbis(fixture.media.data(), fixture.media.size(), media));
    auto config = StreamConfig();
    config.maxVoices = 1;
    config.maxParkedVoices = 1;
    config.voiceStealPolicy = 1;
    config.audibilityParkEnabled = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    PathSet set("direct-resident-vorbis-pressure");
    ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1,
        false, fixture.reference, 0, true, media.revision, &fixture.media)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    auto play = harkentest::MakePlayDesc(packstream::kSound);
    play.priority = 128;
    VnVoiceHandle raw{};
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &raw));
    harkentest::Capture capture;
    PumpFiring(&engine, 4, capture);
    ASSERT_TRUE(engine.voices.CanYieldRender(harkentest::RenderHandle(&engine, raw)));
    VnPostActionDesc post{sizeof(post)};
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    PumpFiring(&engine, static_cast<std::uint32_t>((media.frames + 255) / 256 + 16), capture);
    VnActionFiringInfo info{sizeof(info)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
    EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
    EXPECT_EQ(1u, engine.voiceStolenCount);
    EXPECT_EQ(0u, engine.voiceParkedCount);
    EXPECT_EQ(0u, engine.voices.ActiveCount());
    EXPECT_EQ(0u, engine.sourceTerminals.OccupiedCount());
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
}

TEST(CanonicalPackSetActivate, ExternalResidentChecksSpatialChannelsAtActivation) {
    using namespace packstream;
    const auto stereo = PlanarSignal(0.25f);
    const auto frames = stereo.size() / 2;
    for (bool spatial : {false, true}) {
        for (unsigned channels : {2u, 4u}) {
            SCOPED_TRACE(::testing::Message() << "spatial=" << spatial << " channels=" << channels);
            EngineSession session(StreamConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            PathSet set("external-resident-channels");
            const std::vector<float> pcm(frames * channels, 0.25f);
            const harken::RuntimeMediaInfo info{48000, channels, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
            std::vector<std::uint8_t> runtimeMedia;
            ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(pcm.data()),
                pcm.size() * sizeof(float)}, runtimeMedia));
            RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), true, false, runtimeMedia};
            ref.spatialized = spatial;
            ASSERT_EQ(VN_OK, Vn_SetMediaRoot(set.directory.string().c_str()));
            ASSERT_TRUE(harkentest::WriteBytes(set.directory / (harken::ObjectIdString(ref.mediaId) + ".smf"), runtimeMedia));
            ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1,
                false, stereo, 0, false, 0, nullptr, 0, 0.0f, &ref)));
            VnCanonicalPackSetActivationReportV1 report{};
            EXPECT_EQ(spatial && channels > 2 ? VN_INVALID_ARG : VN_OK, Activate(set.members, report));
        }
    }
}

TEST(CanonicalPackSetActivate, RuntimeMediaActionRendersBothCodecsFromEmbeddedOrExternalResidentOrStreamedMedia) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true, 173);
    harken::VorbisMedia vorbis;
    ASSERT_TRUE(harken::ParseResidentVorbis(fixture.media.data(), fixture.media.size(), vorbis));
    const auto frames = vorbis.frames;
    ASSERT_EQ(2 * frames, fixture.reference.size());
    std::vector<float> pcm(2 * frames);
    for (std::size_t i = 0; i < frames; ++i) {
        pcm[i] = fixture.reference[2 * i];
        pcm[frames + i] = fixture.reference[2 * i + 1];
    }
    const auto blocks = static_cast<std::uint32_t>((frames + 255) / 256 + 8);
    harkentest::Capture reference;
    {
        EngineSession session(StreamConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        PathSet set("runtime-media-action-reference");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1, false, pcm)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        reference = PostAndCapture(session.Engine(), blocks);
    }
    const auto start = Audible(reference);
    ASSERT_LE(start + frames, reference.left.size());
    const std::vector<float> oldSoundSamples(2 * frames, 0.03125f);
    for (bool compressed : {false, true}) {
        harken::RuntimeMediaInfo info{};
        info.sampleRate = 48000;
        info.channelCount = 2;
        info.frameCount = frames;
        info.sampleFormat = compressed ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT : HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
        std::vector<std::uint8_t> runtimeMedia;
        const std::span<const std::uint8_t> pcmBytes{reinterpret_cast<const std::uint8_t*>(pcm.data()),
                                                     pcm.size() * sizeof(float)};
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, compressed ? std::span<const std::uint8_t>(fixture.media)
                                                                 : pcmBytes, runtimeMedia));
        for (bool external : {false, true}) {
            for (bool streamed : {false, true}) {
                SCOPED_TRACE(::testing::Message() << "Vorbis=" << compressed << " external=" << external
                                                 << " streamed=" << streamed);
                EngineSession session(StreamConfig());
                ASSERT_EQ(VN_OK, session.InitResult());
                const auto directory = std::string("runtime-media-action-") +
                    (external ? "external-" : "embedded-") + (compressed ? "vorbis" : "pcm");
                PathSet set(directory.c_str());
                const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), external, streamed, runtimeMedia};
                if (external) {
                    const auto root = streamed ? set.directory / "Media" : set.directory;
                    if (streamed) std::filesystem::create_directories(root);
                    else ASSERT_EQ(VN_OK, Vn_SetMediaRoot(root.string().c_str()));
                    const auto filename = harken::ObjectIdString(ref.mediaId) + (compressed ? "" : ".audio");
                    ASSERT_TRUE(harkentest::WriteBytes(root / filename, runtimeMedia));
                }
                // The Sound's old revision and load preference both disagree with the runtime media reference.
                const auto content = BuildSoundContent(PathSet::ContentId(), 1, !streamed, oldSoundSamples,
                    0, false, 0, nullptr, 0, 0.0f, &ref);
                ASSERT_TRUE(harkentest::WriteBytes(set.content, content));
                const auto init = Build(true, PackId("Init"));
                VnPackInspectDescV1 inspection{sizeof(inspection)};
                inspection.pack = {sizeof(inspection.pack), 0, content.data(), content.size()};
                inspection.init = {sizeof(inspection.init), 0, init.data(), init.size()};
                inspection.rootActionId = action;
                inspection.maxInputBytes = init.size() + content.size();
                VnPackInspectReportV1 facts{sizeof(facts)};
                ASSERT_EQ(VN_OK, Vn_InspectCanonicalPackV1(&inspection, &facts));
                EXPECT_EQ(harken::Fnv1a64(content.data(), sizeof(HkPackFileHeader)), facts.contentHash);
                EXPECT_EQ(harken::Fnv1a64(init.data(), init.size()), facts.initContentHash);
                VnPackExternalMediaInspectDescV1 fileInspection{sizeof(fileInspection)};
                fileInspection.utf8Path = set.content.c_str();
                fileInspection.maxMetadataBytes = 1 << 20;
                VnPackExternalMediaInspectReportV1 externalRows{sizeof(externalRows)};
                ASSERT_EQ(VN_OK, Vn_InspectPackExternalMediaV1(&fileInspection, &externalRows));
                EXPECT_EQ(external ? 1u : 0u, externalRows.rowCount);
                VnCanonicalPackSetActivationReportV1 report{};
                ASSERT_EQ(VN_OK, Activate(set.members, report));
                auto* engine = session.Engine();
                auto media = engine->registry.ReferenceOf(kSound, engine->registry.CookieOf(kSound));
                ASSERT_EQ(streamed, media.Range() != nullptr);
                ASSERT_EQ(!streamed, media.View().Valid());
                const auto actual = PostAndCapture(engine, blocks);
                const auto audible = Audible(actual);
                ASSERT_LE(audible + frames, actual.left.size());
                for (std::size_t frame = 0; frame < frames; ++frame) {
                    ASSERT_NEAR(reference.left[start + frame], actual.left[audible + frame], 2e-5f) << frame;
                    ASSERT_NEAR(reference.right[start + frame], actual.right[audible + frame], 2e-5f) << frame;
                }
            }
        }
    }
}

TEST(CanonicalPackSetActivate, FileInspectionMatchesSpanFactsAndLegacyChecksums) {
    using namespace packstream;
    PathSet set("runtime-media-file-inspection");
    auto init = Build(true, PackId("Init"));
    const auto pcm = PlanarSignal(0.25f);
    harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
    std::vector<std::uint8_t> runtimeMedia;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info,
        {reinterpret_cast<const std::uint8_t*>(pcm.data()), pcm.size() * sizeof(float)}, runtimeMedia));
    RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), false, true, runtimeMedia,
        harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
    for (bool native : {false, true}) {
        auto bytes = BuildSoundContent(PathSet::ContentId(), 1, native, pcm, 0, false, 0, nullptr, 0, 0.0f,
                                       native ? &ref : nullptr);
        ASSERT_TRUE(harkentest::WriteBytes(set.content, bytes));
        VnPackInspectDescV1 d{sizeof(d)};
        d.init = {sizeof(d.init), 0, init.data(), init.size()};
        d.pack = {sizeof(d.pack), 0, bytes.data(), bytes.size()};
        d.rootActionId = action;
        d.maxInputBytes = bytes.size() + init.size();
        const auto root = set.directory.string();
        VnPackInspectReportV1 memory{sizeof(memory)}, file{sizeof(file)};
        for (bool fromFile : {false, true}) {
            std::array<VnPackMediaFactV1, 2> media{};
            VnPackOccurrenceFactV1 occurrence{};
            d.mediaCapacity = static_cast<std::uint32_t>(media.size());
            d.media = media.data();
            d.occurrenceCapacity = 1;
            d.occurrences = &occurrence;
            d.structSize = offsetof(VnPackInspectDescV1, utf8ContainmentRoot);
            if (fromFile) {
                d.structSize = sizeof(d);
                d.pack = {};
                d.utf8ContainmentRoot = root.c_str();
                d.expectedFileBytes = bytes.size();
            }
            auto& report = fromFile ? file : memory;
            const auto result = fromFile ? Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &report)
                                         : Vn_InspectCanonicalPackV1(&d, &report);
            ASSERT_EQ(VN_OK, result);
            ASSERT_EQ(native ? 2u : 1u, report.mediaCount);
            for (std::uint32_t i = 0; i < report.mediaCount; ++i) {
                EXPECT_EQ(kFrames, media[i].frameCount);
                EXPECT_EQ(48000u, media[i].sampleRate);
                EXPECT_EQ(2u, media[i].channelCount);
            }
            ASSERT_EQ(1u, report.occurrenceCount);
            EXPECT_NE(0u, occurrence.flags & VN_PACK_OCCURRENCE_DURATION);
            EXPECT_DOUBLE_EQ(static_cast<double>(kFrames) / 48000, occurrence.durationSeconds);
        }
        d.mediaCapacity = d.occurrenceCapacity = 0;
        d.media = nullptr;
        d.occurrences = nullptr;
        ++d.expectedFileBytes;
        EXPECT_EQ(VN_PACK_STALE_REVISION, Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
        --d.expectedFileBytes;
#ifdef _WIN32
        const auto mixedCaseRoot = set.directory.parent_path() / "Runtime-media-file-inspection";
        const auto mixedCaseText = mixedCaseRoot.string();
        d.utf8ContainmentRoot = mixedCaseText.c_str();
        std::error_code error;
        const auto sameDirectory = std::filesystem::equivalent(set.directory, mixedCaseRoot, error);
        EXPECT_EQ(sameDirectory ? VN_OK : VN_PACK_PATH_ESCAPE,
                  Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
#endif
        d.utf8ContainmentRoot = root.c_str();
        const auto dottedMember = (set.directory / "." / std::filesystem::path(set.content).filename()).string();
        EXPECT_EQ(VN_OK, Vn_InspectCanonicalPackFileV1(dottedMember.c_str(), &d, &file));
        const auto dotted = set.directory.parent_path() / "." / set.directory.filename();
        const auto dottedRoot = dotted.string();
        const auto dottedFile = (dotted / std::filesystem::path(set.content).filename()).string();
        d.utf8ContainmentRoot = dottedRoot.c_str();
        EXPECT_EQ(VN_OK, Vn_InspectCanonicalPackFileV1(dottedFile.c_str(), &d, &file));
        const auto otherRoot = (set.directory / "Other").string();
        d.utf8ContainmentRoot = otherRoot.c_str();
        EXPECT_EQ(VN_PACK_PATH_ESCAPE, Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
        d.utf8ContainmentRoot = nullptr;
        d.expectedFileBytes = 0;
        EXPECT_EQ(memory.contentHash, file.contentHash);
        EXPECT_EQ(memory.initContentHash, file.initContentHash);
        EXPECT_EQ(memory.executionFingerprint, file.executionFingerprint);
        EXPECT_EQ(memory.mediaCount, file.mediaCount);
        EXPECT_EQ(memory.occurrenceCount, file.occurrenceCount);
        EXPECT_EQ(memory.previewKind, file.previewKind);
        --d.maxInputBytes;
        EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
        ++d.maxInputBytes;
        bytes.back() ^= 1;
        ASSERT_TRUE(harkentest::WriteBytes(set.content, bytes));
        EXPECT_EQ(native ? VN_OK : VN_BAD_PACK, Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
        if (native) {
            EXPECT_EQ(memory.contentHash, file.contentHash);
            auto header = std::search(bytes.begin(), bytes.end(), runtimeMedia.begin(), runtimeMedia.begin() + sizeof(HkRuntimeMediaHeader));
            ASSERT_NE(bytes.end(), header);
            header[offsetof(HkRuntimeMediaHeader, sampleRate)] ^= 1;
            ASSERT_TRUE(harkentest::WriteBytes(set.content, bytes));
            EXPECT_EQ(VN_BAD_PACK, Vn_InspectCanonicalPackFileV1(set.content.c_str(), &d, &file));
            d.pack = {sizeof(d.pack), 0, bytes.data(), bytes.size()};
            EXPECT_EQ(VN_BAD_PACK, Vn_InspectCanonicalPackV1(&d, &memory));
        }
    }
}

TEST(CanonicalPackSetActivate, TerminalStealReportsCapacityOnlyToTheDisplacedAction) {
    using namespace packstream;
    auto config = CanonicalActivationConfig(1, 256, 48000);
    config.maxParkedVoices = 1;
    config.audibilityParkEnabled = 0;
    config.voiceStealPolicy = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("terminal-action-pressure");
    ASSERT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, false, PlanarSignal(.125f))));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    VnPostActionDesc post{sizeof(post)};
    post.actionId = action;
    VnActionFiringHandle first{}, second{};
    harkentest::Capture capture;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &first));
    PumpFiring(engine, 4, capture);
    ASSERT_EQ(1u, engine->voices.ActiveCount());
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &second));
    PumpFiring(engine, 8, capture);
    VnActionFiringInfo outcome{sizeof(outcome)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(first, &outcome));
    EXPECT_EQ(VN_ACTION_OUTCOME_FAILED, outcome.outcome);
    EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, outcome.terminalReason);
    EXPECT_EQ(0u, outcome.livePlayableCount);
    EXPECT_EQ(1u, engine->voiceStolenCount);
    EXPECT_EQ(0u, engine->ledger.ParkedCount());
    EXPECT_EQ(1u, engine->voices.ActiveCount());
    PumpFiring(engine, kBlocks, capture);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(second, &outcome));
    EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, outcome.outcome);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(first));
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(second));
    EXPECT_EQ(0u, engine->voices.ActiveCount());
    EXPECT_FALSE(engine->runtimeRecreateRequired);
}

TEST(CanonicalPackSetActivate, CrossOwnerTerminalStealFadesAndNotifiesOnlyTheVictim) {
    using namespace packstream;
    for (auto policy : {1u, 2u}) for (unsigned scenario : {0u, 1u, 2u, 3u}) {
        const bool rawFirst = scenario != 0;
        const bool effect = scenario >= 2;
        SCOPED_TRACE(scenario);
        SCOPED_TRACE(policy);
        SCOPED_TRACE(rawFirst);
        auto config = CanonicalActivationConfig(1, 256, 48000);
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = scenario == 3;
        config.voiceStealPolicy = policy;
        std::vector<VnVoiceHandle> stolen;
        config.notificationUserData = &stolen;
        config.onNotification = [](const VnNotification* note, void* data) {
            if (note->type == VN_NOTIFY_VOICE_STOLEN)
                static_cast<std::vector<VnVoiceHandle>*>(data)->push_back(note->voiceHandle);
        };
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("cross-owner-terminal");
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, false, std::vector<float>(2 * kFrames, .25f))));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        auto play = harkentest::MakePlayDesc(packstream::kSound);
        play.priority = 128;
        VnVoiceHandle raw{};
        VnActionFiringHandle firing{};
        const auto start = [&](bool direct) {
            return direct ? harkentest::PlayRaw(&play, &raw) : Vn_PostAction(&post, &firing);
        };
        ASSERT_EQ(VN_OK, start(rawFirst));
        if (effect) {
            const VnGainDesc gain{sizeof(VnGainDesc)};
            ASSERT_EQ(VN_OK, Vn_SetVoiceEffect(raw, 0, VN_EFFECT_GAIN,
                reinterpret_cast<const VnEffectDesc*>(&gain)));
        }
        harkentest::Capture captured;
        PumpFiring(engine, 4, captured);
        if (effect) ASSERT_EQ(1u, engine->effectBank.InUseOf(VN_EFFECT_GAIN));
        ASSERT_EQ(VN_OK, start(!rawFirst));
        PumpFiring(engine, 8, captured);
        EXPECT_EQ(1u, engine->voiceStolenCount);
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
        EXPECT_EQ(1u, engine->voices.ActiveCount());
        if (rawFirst) EXPECT_EQ(std::vector<VnVoiceHandle>{raw}, stolen);
        else EXPECT_TRUE(stolen.empty());
        bool fade = false;
        for (std::uint32_t i = 1024; i + 256 < captured.left.size(); i += 256)
            fade |= captured.left[i] > .2f && captured.left[i + 127] > .10f &&
                captured.left[i + 127] < .15f && captured.left[i + 255] < .002f &&
                captured.left[i + 256] > .2f;
        EXPECT_TRUE(fade);
        PumpFiring(engine, kBlocks, captured);
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        if (rawFirst) EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
        else EXPECT_EQ(VN_ACTION_TERMINAL_CAPACITY, info.terminalReason);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(0u, engine->voices.ActiveCount());
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
        EXPECT_EQ(0u, engine->effectBank.InUseOf(VN_EFFECT_GAIN));
        EXPECT_FALSE(engine->runtimeRecreateRequired);
    }
}

struct PublicParkNotifications {
    std::vector<VnNotification> history;

    void Bind(VnConfig& config) {
        config.notificationUserData = this;
        config.onNotification = [](const VnNotification* note, void* data) {
            if (note->type == VN_NOTIFY_VOICE_PARKED || note->type == VN_NOTIFY_VOICE_RETURNED)
                static_cast<PublicParkNotifications*>(data)->history.push_back(*note);
        };
    }

    void Check(VnVoiceHandle expected, bool resumed) const {
        ASSERT_EQ(expected ? (resumed ? 2u : 1u) : 0u, history.size());
        if (!expected) return;
        EXPECT_EQ(VN_NOTIFY_VOICE_PARKED, history[0].type);
        EXPECT_EQ(expected, history[0].voiceHandle);
        if (resumed) {
            EXPECT_EQ(VN_NOTIFY_VOICE_RETURNED, history[1].type);
            EXPECT_EQ(expected, history[1].voiceHandle);
        }
    }
};

TEST(CanonicalPackSetActivate, StreamUnderActionPressureRetainsItsFeedAndCanBeStoppedDuringTheWait) {
    using namespace packstream;
    for (bool rawFirst : {false, true}) for (bool stopWaiting : {false, true}) {
        SCOPED_TRACE(rawFirst);
        SCOPED_TRACE(stopWaiting);
        auto config = StreamConfig();
        config.maxVoices = 1;
        config.maxStreams = 2;
        config.streamRingFrames = 1024;
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = 1;
        config.voiceStealPolicy = 1;
        PublicParkNotifications notes;
        notes.Bind(config);
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("pressure-stream");
        const auto signal = PlanarSignal(.25f);
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, true, signal)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        auto play = harkentest::MakePlayDesc(packstream::kSound);
        play.priority = 128;
        VnVoiceHandle raw{};
        VnActionFiringHandle firing{};
        const auto start = [&](bool direct) {
            return direct ? harkentest::PlayRaw(&play, &raw) : Vn_PostAction(&post, &firing);
        };
        const auto stop = [&](bool direct) {
            return direct ? Vn_Stop(raw, 0) : Vn_StopActionFiring(firing, 0);
        };
        ASSERT_EQ(VN_OK, start(rawFirst));
        harkentest::Capture captured;
        PumpFiring(engine, 10, captured);
        VnVoiceHandle original{};
        engine->ledger.ForEachResource([&](auto source, auto...) { original = source; });
        ASSERT_TRUE(engine->voices.CanYieldRender(original));
        auto* voice = engine->voices.Resolve(original);
        ASSERT_NE(nullptr, voice->streamRing);
        const auto originalRing = voice->streamRingToken;
        ASSERT_NE(0u, originalRing);
        ASSERT_EQ(1u, engine->streams.FreeSlotCount());
        ASSERT_EQ(VN_OK, start(!rawFirst));
        PumpFiring(engine, 8, captured);
        ASSERT_TRUE(engine->voices.IsVirtual(original));
        notes.Check(rawFirst ? raw : 0, false);
        ASSERT_EQ(1u, engine->voices.StreamWaitCount());
        EXPECT_EQ(nullptr, voice->streamRing);
        EXPECT_EQ(1u, engine->streams.FreeSlotCount());
        EXPECT_FALSE(engine->voices.PrepareStreamReturn(original, engine->streams, 1));
        const auto frozen = voice->resampler.SourceFrame();
        // Activation can fail after taking the last free ring and a file
        // reference. Retrying must preserve the parked source and its feed.
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            std::uint32_t slot = 0;
            ASSERT_TRUE(engine->streams.PeekFreeSlot(&slot));
            auto& ring = *engine->streams.RingOf(slot);
            const auto generation = ring.generation.load(std::memory_order_acquire);
            harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::Enqueue);
            const bool ready = engine->voices.PrepareStreamReturn(original, engine->streams, 0);
            harken::SetStreamRequestFaultForTests(harken::StreamRequestFault::None);
            ASSERT_FALSE(ready);
            ASSERT_NE(generation, ring.generation.load(std::memory_order_acquire));
            ASSERT_NE(harken::StreamSlotState::Active, ring.state.load(std::memory_order_acquire));
            // A read dispatched before retirement must settle before reuse.
            for (unsigned pass = 0; pass < 64 && engine->streams.FreeSlotCount() == 0; ++pass)
                ASSERT_EQ(VN_OK, engine->streams.SyncServe());
            ASSERT_EQ(1u, engine->streams.FreeSlotCount());
            EXPECT_EQ(1u, engine->voices.StreamWaitCount());
            EXPECT_EQ(nullptr, voice->streamRing);
            EXPECT_EQ(frozen, voice->resampler.SourceFrame());
        }
        PumpFiring(engine, 8, captured);
        EXPECT_EQ(frozen, voice->resampler.SourceFrame());
        EXPECT_EQ(1u, engine->voices.ActiveCount());
        EXPECT_EQ(0u, engine->voiceStolenCount);
        ASSERT_EQ(VN_OK, stop(stopWaiting ? rawFirst : !rawFirst));
        if (stopWaiting) {
            PumpFiring(engine, 8, captured);
            EXPECT_FALSE(engine->voices.IsAlive(original));
            EXPECT_EQ(0u, engine->voiceReturnedCount);
        } else {
            harkentest::Capture resumed;
            for (unsigned i = 0; i < 20 && !engine->voices.CanYieldRender(original); ++i) {
                resumed = {};
                PumpFiring(engine, 1, resumed);
            }
            ASSERT_TRUE(engine->voices.CanYieldRender(original));
            ASSERT_NE(nullptr, voice->streamRing);
            EXPECT_NE(originalRing, voice->streamRingToken);
            EXPECT_EQ(frozen + 256u, voice->resampler.SourceFrame());
            ASSERT_GE(frozen, harken::kResampleHistoryPad);
            const auto readFrame = frozen - harken::kResampleHistoryPad;
            for (unsigned i = 0; i < resumed.left.size(); ++i) {
                ASSERT_FLOAT_EQ(signal[readFrame + i], resumed.left[i]) << i;
                ASSERT_FLOAT_EQ(signal[kFrames + readFrame + i], resumed.right[i]) << i;
            }
            EXPECT_EQ(1u, engine->voiceReturnedCount);
        }
        EXPECT_EQ(0u, engine->voices.StreamWaitCount());
        PumpFiring(engine, kBlocks, captured);
        const bool actionWasStopped = rawFirst != stopWaiting;
        if (!actionWasStopped) {
            VnActionFiringInfo outcome{sizeof(outcome)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &outcome));
            EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, outcome.outcome) << outcome.terminalReason;
            EXPECT_EQ(0u, outcome.livePlayableCount);
        }
        notes.Check(rawFirst ? raw : 0, !stopWaiting);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(0u, engine->voices.ActiveCount());
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
        engine->streams.SyncServe();
        EXPECT_EQ(2u, engine->streams.FreeSlotCount());
        EXPECT_FALSE(engine->runtimeRecreateRequired);
    }
}

TEST(CanonicalPackSetActivate, OwnerStopCancelsReservedVirtualOrRestoringSourceExactlyOnce) {
    using namespace packstream;
    enum class Phase { Reserved, Virtual, Returning };
    for (auto phase : {Phase::Reserved, Phase::Virtual, Phase::Returning}) for (bool all : {false, true}) {
        SCOPED_TRACE(static_cast<int>(phase));
        SCOPED_TRACE(all);
        auto config = CanonicalActivationConfig(1, 256, 48000);
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = 1;
        config.voiceStealPolicy = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("voice-owner-stop");
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, false, PlanarSignal(.25f))));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&post.emitter));
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        harkentest::Capture captured;
        VnVoiceHandle raw{};
        if (phase != Phase::Reserved) {
            PumpFiring(engine, 8, captured);
            auto play = harkentest::MakePlayDesc(packstream::kSound);
            play.priority = 128;
            ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &raw));
            PumpFiring(engine, 4, captured);
            ASSERT_EQ(1u, engine->ledger.ParkedCount());
            if (phase == Phase::Returning) {
                ASSERT_EQ(VN_OK, Vn_Stop(raw, 0));
                PumpFiring(engine, 1, captured);
                EXPECT_EQ(0u, engine->voiceReturnedCount);
            }
        }
        ASSERT_EQ(VN_OK, all ? Vn_StopAll(0) : Vn_StopEmitter(post.emitter, 0));
        PumpFiring(engine, 16, captured);
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        EXPECT_EQ(0u, info.livePlayableCount);
        EXPECT_EQ(0u, engine->voiceStolenCount);
        EXPECT_EQ(0u, engine->ledger.ParkedCount());
        EXPECT_EQ(0u, engine->voices.ReservedVirtualCount());
        if (!all && phase == Phase::Virtual) {
            EXPECT_EQ(1u, engine->voices.ActiveCount());
            ASSERT_EQ(VN_OK, Vn_Stop(raw, 0));
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(VN_STALE_HANDLE, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(VN_OK, Vn_DestroyEmitter(post.emitter));
        PumpFiring(engine, 8, captured);
        EXPECT_EQ(0u, engine->voices.ActiveCount());
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
        EXPECT_EQ(0u, engine->timelineArms.LiveCount());
        EXPECT_FALSE(engine->runtimeRecreateRequired);
    }
}

TEST(CanonicalPackSetActivate, VirtualRawFadeRetainsItsFullStopDuration) {
    using namespace packstream;
    auto config = CanonicalActivationConfig(1, 256, 48000);
    config.maxParkedVoices = 1;
    config.audibilityParkEnabled = 1;
    config.voiceStealPolicy = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("virtual-raw-fade");
    ASSERT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, false, PlanarSignal(.25f))));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    auto play = harkentest::MakePlayDesc(packstream::kSound);
    VnVoiceHandle raw{};
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &raw));
    harkentest::Capture captured;
    PumpFiring(engine, 4, captured);
    VnVoiceHandle original{};
    engine->ledger.ForEachResource([&](auto source, auto...) { original = source; });
    VnPostActionDesc post{sizeof(post)};
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    PumpFiring(engine, 4, captured);
    ASSERT_TRUE(engine->voices.IsVirtual(original));
    ASSERT_EQ(VN_OK, Vn_Stop(raw, 20));
    PumpFiring(engine, 3, captured);
    ASSERT_TRUE(engine->voices.IsAlive(original));
    EXPECT_EQ(768u, engine->voices.Resolve(original)->fadeDoneFrames);
    PumpFiring(engine, 1, captured);
    EXPECT_FALSE(engine->voices.IsAlive(original));
    EXPECT_EQ(0u, engine->voiceReturnedCount);
    EXPECT_EQ(0u, engine->voiceStolenCount);
    PumpFiring(engine, kBlocks, captured);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    EXPECT_EQ(0u, engine->voices.ActiveCount());
}

TEST(CanonicalPackSetActivate, RawAndPostedSourcesTradeOneRenderSeatWithoutRestarting) {
    using namespace packstream;
    for (bool rawFirst : {false, true}) {
        SCOPED_TRACE(rawFirst);
        auto config = CanonicalActivationConfig(1, 256, 48000);
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = 1;
        config.voiceStealPolicy = 1;
        PublicParkNotifications notes;
        notes.Bind(config);
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("raw-action-pressure");
        const auto samples = PlanarSignal(0.25f);
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, false, samples)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        auto play = harkentest::MakePlayDesc(packstream::kSound);
        play.priority = 128;
        VnVoiceHandle raw{};
        VnActionFiringHandle firing{};
        const auto start = [&](bool direct) {
            return direct ? harkentest::PlayRaw(&play, &raw) : Vn_PostAction(&post, &firing);
        };
        ASSERT_EQ(VN_OK, start(rawFirst));
        harkentest::Capture captured;
        PumpFiring(engine, 4, captured);
        VnVoiceHandle original{};
        engine->ledger.ForEachResource([&](auto source, auto...) { original = source; });
        ASSERT_NE(0u, original);
        auto* voice = engine->voices.Resolve(original);
        ASSERT_NE(nullptr, voice);
        const auto position = voice->resampler.SourceFrame();
        // Delay observation after the actual audio handoff. The timestamp
        // must identify the transition, not the update draining the queue.
        const auto pumpTransition = [&](bool parking, unsigned blocks) {
            std::uint64_t changed = UINT64_MAX;
            for (unsigned n = 0; n < blocks; ++n) {
                const auto block = engine->mixer.BlocksRendered();
                harkentest::PumpAndCapture(engine, 1, captured);
                if (changed == UINT64_MAX && (parking ? engine->voices.IsVirtual(original)
                                                      : engine->voices.CanYieldRender(original))) {
                    changed = block;
                    if (n + 1 < blocks) continue;
                }
                ASSERT_EQ(VN_OK, Vn_Update());
            }
            ASSERT_NE(UINT64_MAX, changed);
            if (rawFirst) {
                ASSERT_FALSE(notes.history.empty());
                EXPECT_EQ(changed, notes.history.back().blockTimestamp);
            }
        };
        ASSERT_EQ(VN_OK, start(!rawFirst));
        ASSERT_NO_FATAL_FAILURE(pumpTransition(true, 4));
        ASSERT_TRUE(engine->voices.IsVirtual(original));
        notes.Check(rawFirst ? raw : 0, false);
        ASSERT_EQ(1u, engine->voices.ActiveCount());
        EXPECT_EQ(1u, engine->ledger.ParkedCount());
        EXPECT_EQ(0u, engine->voiceStolenCount);
        if (rawFirst) ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
        else ASSERT_EQ(VN_OK, Vn_Stop(raw, 0));
        ASSERT_NO_FATAL_FAILURE(pumpTransition(false, 8));
        ASSERT_TRUE(engine->voices.CanYieldRender(original));
        EXPECT_EQ(position + 12 * 256, voice->resampler.SourceFrame());
        EXPECT_EQ(1u, engine->voiceReturnedCount);
        PumpFiring(engine, kBlocks, captured);
        notes.Check(rawFirst ? raw : 0, true);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(0u, engine->voices.ActiveCount());
        EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
    }
}

TEST(CanonicalPackSetActivate, StoppingPendingDirectHandoffPreservesCurrentAction) {
    using namespace packstream;
    for (bool parking : {false, true}) for (auto fadeMs : {1u, 20u}) {
        SCOPED_TRACE(parking);
        SCOPED_TRACE(fadeMs);
        auto config = CanonicalActivationConfig(1, 256, 48000);
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = parking;
        config.voiceStealPolicy = 1;
        PublicParkNotifications notes;
        notes.Bind(config);
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        PathSet set("cancel-before-handoff");
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, false, std::vector<float>(2 * kFrames, .25f))));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        harkentest::Capture capture;
        PumpFiring(&engine, 4, capture);
        VnVoiceHandle original{};
        engine.ledger.ForEachResource([&](auto source, auto...) { original = source; });
        ASSERT_TRUE(engine.voices.CanYieldRender(original));
        auto play = harkentest::MakePlayDesc(packstream::kSound);
        play.priority = 128;
        VnVoiceHandle raw{};
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &raw));
        ASSERT_EQ(VN_OK, Vn_Stop(raw, fadeMs));
        capture = {};
        PumpFiring(&engine, 8, capture);
        EXPECT_TRUE(engine.voices.CanYieldRender(original));
        EXPECT_EQ(1u, engine.voices.ActiveCount());
        EXPECT_EQ(0u, engine.voiceParkedCount);
        EXPECT_EQ(0u, engine.voiceReturnedCount);
        EXPECT_EQ(0u, engine.voiceStolenCount);
        EXPECT_TRUE(notes.history.empty());
        ASSERT_EQ(8u * 256, capture.left.size());
        EXPECT_GT(*std::min_element(capture.left.begin(), capture.left.end()), .2f);
        PumpFiring(&engine, kBlocks, capture);
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        EXPECT_EQ(0u, engine.voices.ActiveCount());
    }
}

TEST(CanonicalPackSetActivate, DirectHandoffSurvivesNaturalEndBeforeTheNextUpdate) {
    using namespace packstream;
    for (bool resume : {false, true}) {
        SCOPED_TRACE(resume);
        auto config = CanonicalActivationConfig(1, 256, 48000);
        config.maxParkedVoices = 1;
        config.audibilityParkEnabled = 1;
        config.voiceStealPolicy = 1;
        PublicParkNotifications notes;
        notes.Bind(config);
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        PathSet set("late-handoff-observation");
        const auto samples = PlanarSignal(.25f);
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, false, samples)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        auto play = harkentest::MakePlayDesc(packstream::kSound);
        play.priority = 128;
        VnVoiceHandle raw{};
        ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &raw));
        harkentest::Capture captured;
        PumpFiring(&engine, 4, captured);
        const auto original = harkentest::RenderHandle(&engine, raw);
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        const auto parkBlock = engine.mixer.BlocksRendered();
        engine.nullBackend.Pump(1);
        ASSERT_TRUE(engine.voices.IsVirtual(original));
        if (resume) {
            ASSERT_EQ(VN_OK, Vn_Update());
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
            for (unsigned i = 0; i < 8 && !engine.voices.HasRender(original); ++i)
                PumpFiring(&engine, 1, captured);
            ASSERT_TRUE(engine.voices.HasRender(original));
        }
        const auto returnBlock = engine.mixer.BlocksRendered();
        // The voice and its render slot are gone when logic next runs.
        engine.nullBackend.Pump(kBlocks);
        ASSERT_FALSE(engine.voices.IsAlive(original));
        ASSERT_EQ(VN_OK, Vn_Update());
        EXPECT_EQ(1u, engine.voiceParkedCount);
        EXPECT_EQ(resume ? 1u : 0u, engine.voiceReturnedCount);
        ASSERT_NO_FATAL_FAILURE(notes.Check(raw, resume));
        EXPECT_EQ(parkBlock, notes.history.front().blockTimestamp);
        if (resume) EXPECT_EQ(returnBlock, notes.history.back().blockTimestamp);
        PumpFiring(&engine, 8, captured);
        notes.Check(raw, resume);
        EXPECT_EQ(0u, engine.ledger.ParkedCount());
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    }
}

TEST(CanonicalPackSetActivate, PostedActionsRebalanceWithoutNewStartsOrPublicVoiceHandles) {
    using namespace packstream;
    auto config = CanonicalActivationConfig(2, 256, 48000);
    config.maxParkedVoices = 1;
    config.audibilityParkEnabled = 1;
    config.voiceStealPolicy = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("resident-voice-competition");
    const auto samples = PlanarSignal(0.25f);
    ASSERT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, false, samples)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    auto* engine = session.Engine();
    std::array<VnActionFiringHandle, 3> firings{};
    std::array<VnVoiceHandle, 3> sources{};
    VnPostActionDesc desc{};
    desc.structSize = sizeof(desc);
    desc.actionId = action;
    harkentest::Capture audio;
    for (std::size_t index = 0; index < firings.size(); ++index) {
        ASSERT_EQ(VN_OK, Vn_PostAction(&desc, &firings[index]));
        PumpFiring(engine, 2, audio);
        std::uint64_t newest = 0;
        engine->ledger.ForEachResource([&](VnVoiceHandle source, VnVoiceHandle,
                std::uint32_t priority, std::uint64_t order, bool, auto visibility) {
            EXPECT_EQ(harken::VoiceLedger::PublicVisibility::PlayableOwnedInternal, visibility);
            EXPECT_EQ(128u, priority);
            EXPECT_EQ(0u, engine->ledger.ToPublic(source));
            if (order >= newest) {
                newest = order;
                sources[index] = source;
            }
        });
        ASSERT_NE(0u, sources[index]);
        if (index) ASSERT_NE(sources[index - 1], sources[index]);
        if (index == 0) {
            engine->params.SetApiDirect(sources[0], harken::kTargetVoiceVolume, -57.0f);
            PumpFiring(engine, 2, audio);
        }
    }
    const auto [a, b, c] = sources;
    ASSERT_TRUE(engine->voices.IsVirtual(a));
    EXPECT_EQ(2u, engine->voices.ActiveCount());
    EXPECT_EQ(1u, engine->ledger.ParkedCount());
    const auto volume = [&](VnVoiceHandle source, float db) {
        engine->params.SetApiDirect(source, harken::kTargetVoiceVolume, db);
        PumpFiring(engine, 2, audio);
        EXPECT_EQ(2u, engine->voices.ActiveCount());
        EXPECT_EQ(1u, engine->ledger.ParkedCount());
    };
    // A pressure-only victim never crossed the quiet threshold. It wins
    // immediately at -57 dB, even with all virtual capacity occupied.
    volume(b, -58.0f);
    ASSERT_TRUE(engine->voices.CanYieldRender(a));
    ASSERT_TRUE(engine->voices.IsVirtual(b));
    const auto returns = engine->voiceReturnedCount;
    volume(b, -57.0f);
    PumpFiring(engine, 2, audio);
    EXPECT_EQ(returns, engine->voiceReturnedCount);
    EXPECT_TRUE(engine->voices.IsVirtual(b));
    volume(b, -61.0f);
    volume(b, -57.0f);
    volume(a, -58.0f);
    EXPECT_TRUE(engine->voices.IsVirtual(b));
    volume(b, -54.0f);
    EXPECT_TRUE(engine->voices.IsVirtual(a));
    EXPECT_TRUE(engine->voices.CanYieldRender(b));
    EXPECT_TRUE(engine->voices.CanYieldRender(c));
    EXPECT_EQ(returns + 1, engine->voiceReturnedCount);
    EXPECT_EQ(0u, engine->voiceStolenCount);

    // With the virtual quota full, crossing the threshold cannot park B.
    // Its later pressure-only handoff must not inherit a rejected quiet park.
    volume(a, -70.0f);
    volume(b, -61.0f);
    ASSERT_TRUE(engine->voices.CanYieldRender(b));
    volume(b, -57.0f);
    ASSERT_TRUE(engine->voices.CanYieldRender(b));
    volume(a, -54.0f);
    ASSERT_TRUE(engine->voices.IsVirtual(b));
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(firings[0], 0));
    PumpFiring(engine, 4, audio);
    EXPECT_TRUE(engine->voices.CanYieldRender(b));
    EXPECT_EQ(0u, engine->ledger.ParkedCount());
    EXPECT_EQ(returns + 3, engine->voiceReturnedCount);
    PumpFiring(engine, kBlocks, audio);
    for (auto firing : firings) EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    EXPECT_EQ(0u, engine->ledger.ParkedCount());
    EXPECT_EQ(0u, engine->voices.ActiveCount());
    EXPECT_EQ(0u, engine->sourceTerminals.OccupiedCount());
    EXPECT_EQ(0u, engine->timelineArms.LiveCount());
    EXPECT_FALSE(engine->runtimeRecreateRequired);
}

TEST(CanonicalPackSetActivate, TwoActionsShareOneEmbeddedRuntimeMediaAndKeepIndependentSoundRegistrations) {
    using namespace packstream;
    const auto samples = PlanarSignal(0.75f);
    const auto reference = ResidentReference("runtime-media-shared-actions-reference", samples);
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("runtime-media-shared-actions");
    harken::RuntimeMediaInfo info{};
    info.sampleRate = 48000;
    info.channelCount = 2;
    info.frameCount = kFrames;
    info.sampleFormat = HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    std::vector<std::uint8_t> runtimeMedia;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
                                                 samples.size() * sizeof(float)}, runtimeMedia));
    const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), false, false, runtimeMedia,
                                  harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
    ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1, true,
        samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    auto* engine = session.Engine();
    const auto a = engine->registry.ReferenceOf(kSound, engine->registry.CookieOf(kSound));
    const auto b = engine->registry.ReferenceOf(ref.secondSound, engine->registry.CookieOf(ref.secondSound));
    ASSERT_NE(nullptr, a.Cost().resource);
    EXPECT_EQ(a.Cost().resource, b.Cost().resource);
    EXPECT_NE(a.Cookie(), b.Cookie());
    ExpectSameAudible(reference, PostAndCapture(engine, kBlocks, action), kFrames);
    ExpectSameAudible(reference, PostAndCapture(engine, kBlocks, ref.secondAction), kFrames);
}

TEST(CanonicalPackSetActivate, PlayingResidentRuntimeMediaReusesIdenticalAudioWithinOneCopyBudget) {
    using namespace packstream;
    auto samples = PlanarSignal(0.75f);
    auto config = StreamConfig();
    config.maxPackResourceBytes = samples.size() * sizeof(float);
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("runtime-media-playing-resident-budget");
    const auto writeRevision = [&](unsigned revision) {
        std::vector<std::uint8_t> runtimeMedia;
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
        EXPECT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
            samples.size() * sizeof(float)}, runtimeMedia));
        const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), false, false, runtimeMedia};
        return harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), revision,
            false, samples, 0, false, 0, nullptr, 0, 0.0f, &ref));
    };
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_TRUE(writeRevision(1));
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle firing = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    harkentest::Capture audio;
    for (unsigned i = 0; i < kBlocks && Audible(audio) == audio.left.size(); ++i)
        PumpFiring(session.Engine(), 1, audio);
    ASSERT_LT(Audible(audio), audio.left.size());

    const auto& registry = session.Engine()->registry;
    const auto original = registry.ReferenceOf(kSound, registry.CookieOf(kSound));
    ASSERT_TRUE(writeRevision(2));
    ASSERT_EQ(VN_OK, Activate(set.members, report, 1));
    EXPECT_EQ(original.Cost().resource, registry.ReferenceOf(kSound, registry.CookieOf(kSound)).Cost().resource);

    // The final frame of channel two distinguishes interleaved samples with equal prefixes.
    samples.back() = -samples.back();
    ASSERT_TRUE(writeRevision(3));
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Activate(set.members, report, 2));
    PumpFiring(session.Engine(), kBlocks, audio);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
}

TEST(CanonicalPackSetActivate, ReloadingUnchangedPackPicksUpReplacedExternalResidentRuntimeMedia) {
    using namespace packstream;
    const auto first = PlanarSignal(0.25f);
    const auto second = PlanarSignal(-0.75f);
    const auto expectedFirst = ResidentReference("runtime-media-reload-old-reference", first);
    const auto expectedSecond = ResidentReference("runtime-media-reload-new-reference", second);
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("runtime-media-reload-external");
    harken::RuntimeMediaInfo info{};
    info.sampleRate = 48000;
    info.channelCount = 2;
    info.frameCount = kFrames;
    info.sampleFormat = HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    std::vector<std::uint8_t> runtimeMedia;
    const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), true, false, runtimeMedia};
    const auto file = set.directory / (harken::ObjectIdString(ref.mediaId) + ".smf");
    const auto writeMedia = [&](const std::vector<float>& samples) {
        return harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
                                            samples.size() * sizeof(float)}, runtimeMedia) == VN_OK &&
               harkentest::WriteBytes(file, runtimeMedia);
    };
    ASSERT_TRUE(writeMedia(first));
    ASSERT_EQ(VN_OK, Vn_SetMediaRoot(set.directory.string().c_str()));
    ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1, true,
        second, 0, false, 0, nullptr, 0, 0.0f, &ref)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    ExpectSameAudible(expectedFirst, PostAndCapture(session.Engine(), kBlocks), kFrames);
    ASSERT_TRUE(writeMedia(second));
    ASSERT_EQ(VN_OK, Activate(set.members, report, 1));
    ExpectSameAudible(expectedSecond, PostAndCapture(session.Engine(), kBlocks), kFrames);
}

TEST(CanonicalPackSetActivate, ImplicitMediaDirectoryBelongsToTheFileInit) {
    using namespace packstream;
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("runtime-media-implicit-root-lifetime");
    const auto directory = set.directory / "Media";
    std::filesystem::create_directories(directory);
    const auto pcm = PlanarSignal(0.5f);
    const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
    std::vector<std::uint8_t> runtimeMedia;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info,
        {reinterpret_cast<const std::uint8_t*>(pcm.data()), pcm.size() * sizeof(float)}, runtimeMedia));
    const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), true, false, runtimeMedia};
    ASSERT_TRUE(harkentest::WriteBytes(directory / (harken::ObjectIdString(ref.mediaId) + ".smf"), runtimeMedia));
    Provider init{Build(true, PackId("Init"))};
    Provider content{BuildSoundContent(PathSet::ContentId(), 1, false, pcm, 0, false, 0, nullptr, 0, 0, &ref)};
    std::vector memory{Member(PackId("Init"), true, &init), Member(PathSet::ContentId(), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_CONTENT_NOT_LOADED, Activate(memory, report));
    set.members.resize(1);
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    std::vector keep{Member(PackId("Init"), true, nullptr, report.initHandle, VN_PACK_MEMBER_KEEP), memory[1]};
    ASSERT_EQ(VN_OK, Activate(keep, report, 1));
    auto replace = memory;
    replace[0].source.expectedHandle = report.initHandle;
    replace[1].source.expectedHandle = keep[1].source.expectedHandle;
    auto failed = report;
    ASSERT_EQ(VN_CONTENT_NOT_LOADED, Activate(replace, failed, 2));
    const VnCanonicalPackSetUnloadDescV1 unload{sizeof(unload), 0, report.initHandle, 2, 3, 0};
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    ASSERT_EQ(VN_CONTENT_NOT_LOADED, Activate(memory, report));
    ASSERT_EQ(VN_OK, Vn_SetMediaRoot(directory.string().c_str()));
    ASSERT_EQ(VN_OK, Activate(memory, report));
}

TEST(CanonicalPackSetActivate, ExplicitResidentMediaBudgetRejectsProviderSetAtomically) {
    using namespace packstream;
    auto config = StreamConfig();
    config.maxPackResourceBytes = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());

    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    const auto fingerprint = harken::Fnv1a64(fixture.media.data(), fixture.media.size());
    Provider init{Build(true, PackId("Init"))};
    Provider content{BuildSoundContent(PathSet::ContentId(), 1, false, fixture.reference,
        0, true, fingerprint, &fixture.media)};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(PackId("Init"), true, &init), Member(PathSet::ContentId(), false, &content)};
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, Activate(members, report));
    EXPECT_EQ(0u, session.Engine()->registry.CookieOf(kSound));
    EXPECT_EQ(nullptr, PackMasterHolder(session.Engine()));
    EXPECT_EQ(content.reads, content.releases);

    members.pop_back();
    ASSERT_EQ(VN_OK, Activate(members, report));
    EXPECT_EQ(1u, report.resultSetRevision);
    EXPECT_TRUE(PackAdmissionOpenForInit(session.Engine(), report.initHandle));
}

TEST(CanonicalPackSetActivate, ProviderMixedPcmCopyUsesSharedStagingWhileEncodedPackIsLive) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    const auto fingerprint = harken::Fnv1a64(fixture.media.data(), fixture.media.size());
    constexpr std::size_t frames = 512 * 1024;
    constexpr auto floatBytes = frames * sizeof(float);
    for (const bool compact : {false, true}) {
        Provider init{Build(true, PackId("Init"))};
        Provider content{BuildSoundContent(PathSet::ContentId(), 1, false, fixture.reference,
            0, true, fingerprint, &fixture.media, frames, compact ? 0.125f : 0.1f)};
        // This allowance accommodates the compact copy plus parser/codec scratch,
        // but cannot hold the original Pack and a full Float32 copy together.
        for (const bool ample : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "compact=" << compact << ", ample=" << ample);
            auto config = StreamConfig();
            config.maxPackDecodeStagingBytes = content.bytes.size() +
                (ample ? 2 * floatBytes : 3 * floatBytes / 4);
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            VnCanonicalPackSetActivationReportV1 report{};
            std::vector<VnCanonicalPackSetMemberV2> members{
                Member(PackId("Init"), true, &init), Member(PathSet::ContentId(), false, &content)};
            init.reads = init.releases = content.reads = content.releases = 0;
            const auto result = Activate(members, report);
            EXPECT_EQ(1u, init.reads);
            EXPECT_EQ(1u, content.reads);
            EXPECT_EQ(init.reads, init.releases);
            EXPECT_EQ(content.reads, content.releases);
            if (!compact && !ample) {
                EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, result);
                EXPECT_EQ(0u, session.Engine()->packs.LoadedCount());
                EXPECT_EQ(0u, session.Engine()->registry.CookieOf(kSound));
            } else {
                ASSERT_EQ(VN_OK, result);
                EXPECT_EQ(2u, session.Engine()->packs.LoadedCount());
                EXPECT_NE(0u, session.Engine()->registry.CookieOf(kSound));
            }
        }
    }
}

TEST(CanonicalPackSetActivate, ProviderMixedPcmCopyRemainsChargedWhenReadingNextMember) {
    using namespace packstream;
    constexpr std::size_t frames = 512 * 1024;
    constexpr auto floatBytes = frames * sizeof(float);
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    Provider init{Build(true, PackId("Init"))};
    Provider mixed{BuildSoundContent(PathSet::ContentId(), 1, false, fixture.reference,
        0, true, harken::Fnv1a64(fixture.media.data(), fixture.media.size()), &fixture.media, frames, 0.1f)};
    const auto nextId = PackId("next-media");
    Provider next{BuildMediaProvider(nextId, std::vector<float>(frames + frames / 2, 0.25f),
        harkentest::ObjectId(8401))};
    // The mixed member fits during preparation, and the next source fits on its
    // own. Keeping the prepared PCM alive across the two reads exceeds the limit.
    for (const bool ample : {false, true}) {
        SCOPED_TRACE(ample);
        auto config = StreamConfig();
        config.maxPackDecodeStagingBytes = next.bytes.size() + (ample ? 2 * floatBytes : 3 * floatBytes / 4);
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        std::vector<VnCanonicalPackSetMemberV2> members{Member(PackId("Init"), true, &init),
            Member(PathSet::ContentId(), false, &mixed), Member(nextId, false, &next)};
        VnCanonicalPackSetActivationReportV1 report{};
        next.reads = next.releases = 0;
        const auto result = Activate(members, report);
        EXPECT_EQ(1u, next.reads);
        EXPECT_EQ(next.reads, next.releases);
        EXPECT_EQ(ample ? VN_OK : VN_PACK_RESIDENT_CAPACITY, result);
        EXPECT_EQ(ample ? 3u : 0u, session.Engine()->packs.LoadedCount());
    }
}

TEST(CanonicalPackSetActivate, ProviderVorbisRejectsWrongTrimWithoutReplacingLiveMedia) {
    using namespace packstream;
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, 4096, true, 173);
    auto contentBytes = [&](unsigned revision) {
        const auto fingerprint = harken::Fnv1a64(fixture.media.data(), fixture.media.size());
        return BuildSoundContent(PathSet::ContentId(), revision, false, fixture.reference,
            0, true, fingerprint, &fixture.media);
    };
    Provider init{Build(true, PackId("Init"))}, content{contentBytes(1)};
    std::vector<VnCanonicalPackSetMemberV2> members{
        Member(PackId("Init"), true, &init), Member(PathSet::ContentId(), false, &content)};
    VnCanonicalPackSetActivationReportV1 activation{};
    const auto beforeWide = engine->vorbis.settings.WideRequests();
    ASSERT_EQ(VN_OK, Activate(members, activation));
    EXPECT_GT(engine->vorbis.settings.WideRequests(), beforeWide);
    EXPECT_EQ(init.reads, 1u);
    EXPECT_EQ(init.releases, 1u);
    EXPECT_EQ(content.reads, 1u);
    EXPECT_EQ(content.releases, 1u);
    const auto previous = engine->registry.CookieOf(kSound);
    ASSERT_NE(0u, previous);
    const auto blocks = static_cast<unsigned>((fixture.reference.size() / 2 + 255) / 256 + 8);
    const auto reference = PostAndCapture(engine, blocks);
    ASSERT_LT(Audible(reference), reference.left.size());

    ++fixture.media[offsetof(HkPackVorbisHeader, tailFrames)];
    content.bytes = contentBytes(2);
    harken::PackCanonicalImage image;
    EXPECT_EQ(VN_BAD_PACK, harken::ParsePackCanonicalImage(content.bytes.data(), content.bytes.size(), &image));
    EXPECT_EQ(VN_BAD_PACK, Activate(members, activation, 1));
    EXPECT_EQ(previous, engine->registry.CookieOf(kSound));
    const auto after = PostAndCapture(engine, blocks);
    EXPECT_EQ(reference.left, after.left);
    EXPECT_EQ(reference.right, after.right);
}

TEST(CanonicalPackSetActivate, CheckedFileRevisionRefusesChangedContentAndRetries) {
    using namespace packstream;
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    PathSet set("pack-stream-checked-file");
    const auto init = Build(true, PackId("Init"));
    const auto first = BuildSoundContent(PathSet::ContentId(), 1, true, PlanarSignal(1.0f));
    const auto next = BuildSoundContent(PathSet::ContentId(), 2, true, PlanarSignal(0.5f));
    std::uint64_t hashes[]{harken::Fnv1a64(init.data(), init.size()), 0};
    harken::PackCanonicalImage image;
    ASSERT_EQ(VN_OK, harken::ParsePackCanonicalImage(first.data(), first.size(), &image, &hashes[1]));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_TRUE(harkentest::WriteBytes(set.content, first));
    ASSERT_EQ(VN_OK, Activate(set.members, report, 0, hashes));
    const auto previous = session.Engine()->packComposition.PublishedHandle();
    const auto changedPath = (set.directory / "Next.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(changedPath, next));
    set.members[1].source.utf8Path = changedPath.c_str();
    EXPECT_EQ(VN_PACK_STALE_REVISION, Activate(set.members, report, 1, hashes));
    EXPECT_EQ(previous, session.Engine()->packComposition.PublishedHandle());
    ASSERT_EQ(VN_OK, harken::ParsePackCanonicalImage(next.data(), next.size(), &image, &hashes[1]));
    EXPECT_EQ(VN_OK, Activate(set.members, report, 1, hashes));
    EXPECT_EQ(2u, report.resultSetRevision);
}

TEST(CanonicalPackSetActivate, StreamedPackMediaPlaysResidentSamplesWithoutResidentCopy) {
    using namespace packstream;
    const auto samples = PlanarSignal(1.0f);
    const auto resident = ResidentReference("pack-stream-resident", samples);
    const auto content = BuildSoundContent(PathSet::ContentId(), 1, true, samples);
    auto config = StreamConfig();
    // Streamed media is not resident, so it is not charged to decode staging.
    config.maxPackDecodeStagingBytes = content.size() - 1024;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("pack-stream-streamed");
    ASSERT_TRUE(harkentest::WriteBytes(set.content, content));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    // The shared playable-ID space still sees the range-only registration.
    std::weak_ptr<const harken::StreamByteSource> source;
    {
        const auto reference = engine->registry.ReferenceOf(kSound, engine->registry.CookieOf(kSound));
        ASSERT_TRUE(reference.Valid());
        EXPECT_FALSE(reference.View().Valid());
        const auto range = reference.Range();
        ASSERT_NE(nullptr, range);
        EXPECT_EQ(2u, range->channelCount);
        EXPECT_EQ(kFrames, range->frameCount);
        source = range->source;
    }
    const auto streamed = PostAndCapture(engine, kBlocks);
    ExpectSameAudible(resident, streamed, kFrames);

    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = report.resultSetRevision;
    unload.unloadRevision = report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    for (int pass = 0; pass < 200 && !source.expired(); ++pass) {
        engine->streams.SyncServe();
        ASSERT_EQ(VN_OK, Vn_Update());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(source.expired());
    EXPECT_EQ(0u, engine->registry.CookieOf(kSound));
}

TEST(CanonicalPackSetActivate, ImmediateStreamedSoundWaitsForFirstReadBeforeStarting) {
    using namespace packstream;
    const auto samples = PlanarSignal(1.0f);
    const auto reference = ResidentReference("pack-stream-late-ref", samples);
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("pack-stream-late-read");
    ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1, true, samples)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    engine->streams.SetThrottled(true);
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    harkentest::Capture muted;
    PumpFiring(engine, 16, muted);
    EXPECT_EQ(muted.left.size(), Audible(muted));
    VnActionFiringInfo info{};
    info.structSize = sizeof(info);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
    EXPECT_EQ(VN_ACTION_FIRING_ACTIVE, info.state);
    engine->streams.SetThrottled(false);
    harkentest::Capture resumed;
    PumpFiring(engine, kBlocks + 16, resumed);
    ExpectSameAudible(reference, resumed, kFrames);
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
    EXPECT_EQ(VN_ACTION_TERMINAL_NATURAL, info.terminalReason);
    EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
}

namespace packstream {

struct MemoryByteSource {
    std::vector<std::uint8_t> bytes;
    std::atomic<std::uint32_t> releases{0};
    std::atomic<std::uint64_t> largestRead{0};
    std::atomic<unsigned> attempts{0};
    std::uint64_t payloadStart = UINT64_MAX;
    std::uint32_t maxRead = UINT32_MAX;
    std::atomic<std::uint64_t> payloadBytesRead{0};
    std::atomic<bool> corruptPayload{false};
    std::atomic<bool> releasedOnOwnerThread{false};
    std::thread::id owner = std::this_thread::get_id();
    bool fail = false;

    // Release runs on an engine I/O thread, so a test waits for it.
    bool ReleasedOffTheCallingThread() const {
        for (int pass = 0; pass < 2000 && releases.load() == 0; ++pass)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return releases.load() == 1 && !releasedOnOwnerThread.load();
    }

    static std::int32_t ReadAt(void* userData, std::uint64_t offset, void* destination,
        std::uint32_t count, std::uint32_t* outRead, const VnReadCancellationViewV1*) {
        auto* self = static_cast<MemoryByteSource*>(userData);
        ++self->attempts;
        if (self->fail || offset > self->bytes.size() || count > self->bytes.size() - offset)
            return VN_BYTE_READ_IO_ERROR;
        count = std::min(count, self->maxRead);
        std::memcpy(destination, self->bytes.data() + offset, count);
        *outRead = count;
        if (offset + count > self->payloadStart) {
            const auto begin = std::max(offset, self->payloadStart);
            self->payloadBytesRead.fetch_add(offset + count - begin);
            if (self->corruptPayload.load())
                static_cast<std::uint8_t*>(destination)[begin - offset] ^= 1;
        }
        std::uint64_t seen = self->largestRead.load();
        while (seen < count && !self->largestRead.compare_exchange_weak(seen, count)) {}
        return VN_BYTE_READ_OK;
    }
    static void Release(void* userData) {
        auto* self = static_cast<MemoryByteSource*>(userData);
        if (std::this_thread::get_id() == self->owner) self->releasedOnOwnerThread.store(true);
        self->releases.fetch_add(1);
    }
    VnByteSourceDescV1 Desc() {
        VnByteSourceDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.byteLength = bytes.size();
        desc.userData = this;
        desc.readAt = &ReadAt;
        desc.release = &Release;
        return desc;
    }
};

VnCanonicalPackSetMemberV2 ByteSourceMember(std::uint64_t id, bool init,
                                            const VnByteSourceDescV1* source) {
    auto row = Member(id, init, nullptr);
    row.source.flags = VN_CANONICAL_PACK_SET_MEMBER_BYTE_SOURCE;
    row.source.providerUserData = const_cast<VnByteSourceDescV1*>(source);
    return row;
}

struct LogicalMedia : MemoryByteSource {
    VnObjectId id = harkentest::ObjectId(8391);
    std::string language;
    bool missing = false;
    std::atomic<bool> failNextRead{false};
    std::uint32_t failedReadBytes = 0;
    VnResult openResult = VN_OK, probeResult = VN_OK;
    unsigned probes = 0, opens = 0;
    std::atomic<unsigned> rootReleases{0};
    std::atomic<bool> blockReads{false}, enteredRead{false}, sawCancellation{false};
    std::atomic<bool> blockOpen{false}, enteredOpen{false}, openTimedOut{false};
    std::atomic<bool> readOnCaller{false};
    std::atomic<bool> holdPayload{false}, payloadEntered{false};
    std::atomic<unsigned> blockedFirstReads{0};
    bool busyOnce = false;
    // Set before posting to keep a resolve open until the engine shuts down.
    harken::StreamManager* resolveUntilStop = nullptr;

    static std::int32_t Read(void* context, std::uint64_t offset, void* destination, std::uint32_t count,
                             std::uint32_t* read, const VnReadCancellationViewV1* cancel) {
        auto& media = *static_cast<LogicalMedia*>(context);
        if (std::this_thread::get_id() == media.owner) media.readOnCaller.store(true);
        if (offset >= media.payloadStart && media.holdPayload.load()) {
            if (offset == media.payloadStart) ++media.blockedFirstReads;
            media.payloadEntered.store(true);
            const harkentest::ParkedRead parked([&] {
                return media.holdPayload.load() && !cancel->isCancelled(cancel->context);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (media.holdPayload.load() && !cancel->isCancelled(cancel->context) &&
                   std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (media.failNextRead.exchange(false)) {
            media.failedReadBytes = count;
            *read = 0;
            return VN_BYTE_READ_IO_ERROR;
        }
        if (media.blockReads.load()) {
            media.enteredRead.store(true);
            const harkentest::ParkedRead parked([&] { return !cancel->isCancelled(cancel->context); });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!cancel->isCancelled(cancel->context) && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            media.sawCancellation.store(cancel->isCancelled(cancel->context) != 0);
            *read = 0;
            return media.sawCancellation.load() ? VN_BYTE_READ_CANCELLED : VN_BYTE_READ_IO_ERROR;
        }
        return MemoryByteSource::ReadAt(&media, offset, destination, std::min(count, 4093u), read, cancel);
    }

    static VnResult Resolve(void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
        auto& media = *static_cast<LogicalMedia*>(context);
        if (id != media.id || !language || language != media.language || media.missing) return VN_CONTENT_NOT_LOADED;
        if (!out) { ++media.probes; return media.probeResult; }
        ++media.opens;
        if (media.busyOnce && media.opens == 1) return VN_BACKPRESSURE;
        if (auto* streams = media.resolveUntilStop) {
            media.enteredOpen.store(true);
            EXPECT_TRUE(harkentest::WaitFor([&] { return harken::detail::HostPacingTestAccess::Stopping(*streams); }));
        }
        if (media.blockOpen.load()) {
            media.enteredOpen.store(true);
            const harkentest::ParkedRead parked([&] { return media.blockOpen.load(); });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (media.blockOpen.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            media.openTimedOut.store(media.blockOpen.load());
        }
        if (media.openResult != VN_OK) return media.openResult;
        *out = media.Desc();
        out->userData = &media;
        out->readAt = &Read;
        return VN_OK;
    }

    VnMediaSourceResolverV1 Resolver() {
        return {sizeof(VnMediaSourceResolverV1), 0, this, &Resolve,
            +[](void* context) { ++static_cast<LogicalMedia*>(context)->rootReleases; }};
    }
};

void CheckLogicalSeekAndCancel(harken::Engine& engine, LogicalMedia& media, std::size_t frames,
                               const harkentest::Capture& reference) {
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle first{}, second{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &first));
    const auto opens = media.opens;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &second));
    EXPECT_EQ(opens, media.opens);
    harkentest::Capture audio;
    for (int block = 0; block < 32 && Audible(audio) == audio.left.size(); ++block)
        PumpFiring(&engine, 1, audio);
    ASSERT_LT(Audible(audio), audio.left.size());
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(second, 0));
    PumpFiring(&engine, 8, audio);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(second));
    constexpr std::uint32_t target = 48000;
    ASSERT_GT(frames, target + 1024u);
    VnActionSeekDescV1 seek{sizeof(seek), 0, first, 1000.0, VN_ACTION_SEEK_ABSOLUTE};
    VnActionSeekTicket ticket{};
    ASSERT_EQ(VN_OK, Vn_SeekActionFiring(&seek, &ticket));
    VnActionSeekInfoV1 status{sizeof(status)};
    for (int i = 0; i < 32; ++i) {
        PumpFiring(&engine, 1, audio);
        ASSERT_EQ(VN_OK, Vn_QueryActionSeek(ticket, &status));
        if (status.state != VN_ACTION_SEEK_ACCEPTED) break;
    }
    EXPECT_EQ(VN_ACTION_SEEK_APPLIED, status.state);
    EXPECT_EQ(target, status.minimumAppliedSourceFrame);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionSeek(ticket));
    harkentest::Capture resumed;
    PumpFiring(&engine, 3, resumed);
    const auto referenceStart = Audible(reference) + target + 256;
    ASSERT_GE(reference.left.size(), referenceStart + resumed.left.size());
    for (std::size_t i = 0; i < resumed.left.size(); ++i) {
        ASSERT_NEAR(reference.left[referenceStart+i], resumed.left[i], 2e-5f) << i;
        ASSERT_NEAR(reference.right[referenceStart+i], resumed.right[i], 2e-5f) << i;
    }
    ASSERT_EQ(VN_OK, Vn_StopActionFiring(first, 0));
    PumpFiring(&engine, 8, audio);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(first));

    auto bound = engine.registry.ReferenceOf(kSound, engine.registry.CookieOf(kSound));
    harken::StreamManager::StreamFacts facts{};
    std::shared_ptr<const harken::PackMediaRange> lease;
    ASSERT_EQ(VN_OK, engine.streams.ResolvePackSource(bound.Range(), &facts, &lease));
    harken::StreamManager::ReplacementRequest request{};
    request.fileIndex = facts.fileIndex;
    request.sourceGeneration = facts.sourceGeneration;
    request.contentRevision = facts.contentRevision;
    request.targetFrame = target;
    request.loopEndFrame = frames;
    request.prebufferTargetFrames = 4096;
    media.blockReads.store(true);
    harken::StreamManager::PreparedToken token{};
    ASSERT_EQ(VN_OK, engine.streams.BeginReplacement(request, &token));
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!media.enteredRead.load() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_TRUE(media.enteredRead.load());
    ASSERT_TRUE(engine.streams.CancelReplacement(token));
    const auto cancelledBy = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!media.sawCancellation.load() && std::chrono::steady_clock::now() < cancelledBy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_TRUE(media.sawCancellation.load());
}

} // namespace packstream

TEST(CanonicalPackSetActivate, CallbackPacksAndLogicalMediaPlayBothCodecsInEveryStorageMode) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true, 173);
    const auto frames = fixture.reference.size() / 2;
    std::vector<float> pcm(2 * frames);
    for (std::size_t i = 0; i < frames; ++i) {
        pcm[i] = fixture.reference[2*i];
        pcm[frames+i] = fixture.reference[2*i+1];
    }
    const auto reference = ResidentReference("runtime-media-logical-reference", pcm);
    const auto start = Audible(reference);
    ASSERT_LE(start + frames, reference.left.size());
    for (bool compressed : {false, true}) for (bool external : {false, true}) for (bool streamed : {false, true}) {
        SCOPED_TRACE(::testing::Message() << compressed << "/" << external << "/" << streamed);
        LogicalMedia media;
        media.language = streamed ? "en-US" : "";
        const harken::RuntimeMediaInfo info{48000, 2, compressed ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT :
            HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const auto samples = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(pcm.data()),
                                                            pcm.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, compressed ? std::span<const std::uint8_t>(fixture.media) :
                                               samples, media.bytes));
        MemoryByteSource init, content;
        init.bytes = Build(true, PackId("Init"));
        RuntimeMediaReferenceFixture ref{media.id, external, streamed, media.bytes};
        if (external) ref.language = media.language;
        content.bytes = BuildSoundContent(PathSet::ContentId(), 1, streamed, pcm, 0, false, 0, nullptr, 0, 0.0f, &ref);
        auto initDesc = init.Desc(), contentDesc = content.Desc();
        std::vector<VnCanonicalPackSetMemberV2> members{ByteSourceMember(PackId("Init"), true, &initDesc),
            ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
        {
            EngineSession session(StreamConfig());
            ASSERT_EQ(VN_OK, session.InitResult());
            auto resolver = media.Resolver();
            ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
            VnCanonicalPackSetActivationReportV1 report{};
            if (external) {
                media.missing = true;
                EXPECT_EQ(VN_CONTENT_NOT_LOADED, Activate(members, report));
                EXPECT_EQ(0u, init.releases.load());
                media.missing = false;
            }
            ASSERT_EQ(VN_OK, Activate(members, report));
            EXPECT_EQ(external && !streamed ? 1u : 0u, media.opens);
            if (external && streamed) {
                EXPECT_GT(media.probes, 0u);
                EXPECT_EQ(0u, media.largestRead.load());
            }
            const auto rendered = PostAndCapture(session.Engine(), static_cast<std::uint32_t>((frames + 255) / 256 + 8));
            const auto begin = Audible(rendered);
            ASSERT_LE(begin + frames, rendered.left.size());
            for (std::size_t i = 0; i < frames; ++i) {
                ASSERT_NEAR(reference.left[start+i], rendered.left[begin+i], 2e-5f) << i;
                ASSERT_NEAR(reference.right[start+i], rendered.right[begin+i], 2e-5f) << i;
            }
            EXPECT_EQ(external ? 1u : 0u, media.opens);
            if (external && streamed)
                ASSERT_NO_FATAL_FAILURE(CheckLogicalSeekAndCancel(*session.Engine(), media, frames, reference));
        }
        EXPECT_EQ(media.opens, media.releases.load());
        EXPECT_FALSE(media.releasedOnOwnerThread.load());
        EXPECT_EQ(1u, media.rootReleases.load());
        EXPECT_EQ(1u, init.releases.load());
        EXPECT_EQ(1u, content.releases.load());
    }
}

TEST(CanonicalPackSetActivate, HostColdStreamStartsOrCancelsWithoutReadingOnCaller) {
    using namespace packstream;
    for (bool trace : {false, true}) for (auto delay : {0u, 50000000u}) for (bool stop : {false, true}) {
        SCOPED_TRACE(::testing::Message() << trace << "/" << delay << "/" << stop);
        LogicalMedia media;
        const std::vector<float> samples(2 * kFrames, 0.25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
        const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, media.bytes));
        RuntimeMediaReferenceFixture ref{media.id, true, true, media.bytes};
        ref.delayNs = delay;
        PathSet set("host-cold-open");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto resolver = media.Resolver();
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        const auto journal = set.directory / "host-stream.vtrc";
        if (trace) ASSERT_EQ(VN_OK, Vn_TraceStart(journal.string().c_str()));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        media.blockReads.store(stop);
        // Hold the first PCM chunk past the initial publish window. An
        // immediate request still owns its complete first sample on release.
        const unsigned holdBlocks = !delay && !stop ? 220u : 0u;
        media.payloadStart = harken::LoadLE64(media.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        media.holdPayload.store(holdBlocks != 0);
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        std::array<float, 512> output{};
        unsigned audible = 0;
        for (unsigned block = 0; block < kBlocks + 40 + holdBlocks; ++block) {
            if (holdBlocks && block == holdBlocks) {
                EXPECT_TRUE(media.payloadEntered.load());
                EXPECT_EQ(0u, audible);
                media.holdPayload.store(false);
            }
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            if (stop && block == 1) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!media.enteredRead.load() && std::chrono::steady_clock::now() < until)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                ASSERT_TRUE(media.enteredRead.load());
                if (trace) ASSERT_EQ(VN_OK, Vn_TraceStop());
                ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
            }
            for (unsigned i = 0; i < 256; ++i) {
                if (output[i * 2] != 0.0f) ++audible;
            }
            harkentest::ElapseHostFrames(256);
        }
        VnActionFiringInfo state{};
        state.structSize = sizeof(state);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &state));
        EXPECT_EQ(stop ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED, state.outcome);
        EXPECT_EQ(stop ? 0u : kFrames, audible);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        if (trace && !stop) ASSERT_EQ(VN_OK, Vn_TraceStop());
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_FALSE(media.readOnCaller.load());
        EXPECT_EQ(stop, media.sawCancellation.load());
        EXPECT_EQ(1u, media.opens);
        EXPECT_EQ(1u, media.releases.load());
        EXPECT_EQ(1u, media.rootReleases.load());
        if (trace) {
            std::string output;
            const auto capture = set.directory / "unavailable.raw";
            EXPECT_EQ(3, ReplayV2ActivationTrace(journal, output, capture)) << output;
            EXPECT_FALSE(std::filesystem::exists(capture));
            EXPECT_NE(std::string::npos, output.find("asynchronous I/O clock")) << output;
            if (!stop) {
                std::ifstream stream(journal, std::ios::binary);
                std::vector<std::uint8_t> recorded((std::istreambuf_iterator<char>(stream)), {});
                ASSERT_GE(recorded.size(), harken::kTraceFixedHeaderBytes);
                std::size_t mediaSample = 0;
                std::size_t asyncHeader = 0;
                for (std::size_t offset = ReadTraceU32(recorded, 8);
                     offset + harken::kTraceRecordHeaderBytes <= recorded.size();) {
                    const auto size = ReadTraceU32(recorded, offset);
                    const auto type = harken::LoadLE16(recorded.data() + offset + 4);
                    const auto flags = harken::LoadLE16(recorded.data() + offset + 6);
                    if (!asyncHeader && (flags & harken::kTraceFlagAsyncMedia)) asyncHeader = offset;
                    offset += harken::kTraceRecordHeaderBytes;
                    ASSERT_LE(size, recorded.size() - offset);
                    if (type == harken::kTraceRecordRuntimeMediaOpen) {
                        ASSERT_EQ(size, 20 + media.bytes.size());
                        mediaSample = offset + 20 + media.payloadStart;
                        EXPECT_EQ(harken::LoadLE32(media.bytes.data() + media.payloadStart),
                                  harken::LoadLE32(recorded.data() + mediaSample));
                    }
                    offset += size;
                }
                ASSERT_NE(0u, mediaSample);
                if (!delay) {
                    const auto end = recorded.size() - harken::kTraceRecordHeaderBytes;
                    ASSERT_EQ(harken::kTraceRecordEnd, harken::LoadLE16(recorded.data() + end + 4));
                    ASSERT_GT(asyncHeader, 0u);
                    ASSERT_LT(asyncHeader, mediaSample);
                    const auto damaged = set.directory / "incomplete-stream.vtrc";
                    auto refuse = [&](const std::vector<std::uint8_t>& bytes) {
                        ASSERT_TRUE(harkentest::WriteBytes(damaged, bytes));
                        output.clear();
                        EXPECT_EQ(1, ReplayV2ActivationTrace(damaged, output, capture)) << output;
                        EXPECT_FALSE(std::filesystem::exists(capture));
                    };
                    for (const auto cut : {asyncHeader + 8, mediaSample, end, recorded.size() - 1}) {
                        SCOPED_TRACE(cut);
                        refuse({recorded.begin(), recorded.begin() + cut});
                    }
                    auto extra = recorded;
                    extra.push_back(1);
                    refuse(extra);
                    extra[end] = 1; // TraceEnd now claims the trailing byte as its payload.
                    refuse(extra);
                }
                recorded[mediaSample] ^= 1;
                const auto corrupt = set.directory / "changed-stream.vtrc";
                ASSERT_TRUE(harkentest::WriteBytes(corrupt, recorded));
                output.clear();
                EXPECT_EQ(1, ReplayV2ActivationTrace(corrupt, output)) << output;
                EXPECT_NE(std::string::npos, output.find("invalid Pack or runtime media record")) << output;
            }
        }
    }
}

TEST(CanonicalPackSetActivate, HostFarStopCapturesOnlyTheOriginalImmediatePlay) {
    using namespace packstream;
    enum class Start { Resident, Cold, HeaderHeld, PayloadHeld, Replay, Cancel, PairHeader,
                       PairPayload, PairShared, PendingReplay, NearAfterFarResident, NearAfterFarCold, NearAfterFarHeld,
                       TimedResident, TimedCold };
    std::array<float, 2048> residentStop{};
    std::array<float, 2048> residentNearStop{};
    std::array<VnActionStepResult, 2> residentFar{};
    for (const auto kind : {Start::Resident, Start::Cold, Start::HeaderHeld, Start::PayloadHeld,
                            Start::Replay, Start::Cancel, Start::PairHeader, Start::PairPayload,
                            Start::PairShared, Start::PendingReplay, Start::NearAfterFarResident,
                            Start::NearAfterFarCold, Start::NearAfterFarHeld, Start::TimedResident, Start::TimedCold}) {
        SCOPED_TRACE(static_cast<int>(kind));
        constexpr unsigned frames = 24576;
        constexpr unsigned stopFrame = 4 * 256 + 12000;
        constexpr unsigned nearFrame = 4 * 256 + 2400;
        const bool twoStops = kind == Start::NearAfterFarResident || kind == Start::NearAfterFarCold ||
            kind == Start::NearAfterFarHeld;
        const bool timed = kind == Start::TimedResident || kind == Start::TimedCold;
        const bool streamed = kind != Start::Resident && kind != Start::NearAfterFarResident && kind != Start::TimedResident;
        const bool pair = kind == Start::PairHeader || kind == Start::PairPayload || kind == Start::PairShared;
        const bool replayed = kind == Start::Replay || kind == Start::PendingReplay;
        const auto stopIndex = pair || twoStops ? 2u : 1u;
        const bool held = pair || kind == Start::HeaderHeld || kind == Start::PayloadHeld ||
            kind == Start::Cancel || kind == Start::PendingReplay || kind == Start::NearAfterFarHeld;
        LogicalMedia sources[2];
        auto& media = sources[0];
        auto& sibling = sources[1];
        const std::vector<float> samples(2 * frames, 0.25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, media.bytes));
        RuntimeMediaReferenceFixture ref{media.id, streamed, streamed, media.bytes};
        ref.secondAction = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1);
        ref.stopDelayNs = 250'000'000;
        if (timed) ref.delayNs = 50'000'000;
        if (twoStops) ref.secondStopDelayNs = 50'000'000;
        if (pair) {
            sibling.id = harkentest::ObjectId(8392);
            sibling.bytes = media.bytes;
            ref.secondSound = harkentest::ObjectId(8301);
            ref.secondExternalMediaId = kind == Start::PairShared ? media.id : sibling.id;
            ref.pair = RuntimeMediaReferenceFixture::Pair::Streams;
        }
        PathSet set("host-far-stop");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, streamed, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        config.scheduleHorizonFrames = 8192;
        config.maxStreams = 2;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, sources,
            +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
                auto* files = static_cast<LogicalMedia*>(context);
                return LogicalMedia::Resolve(&files[id == files[0].id ? 0 : 1], id, language, out);
            }, +[](void*) {}};
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        sibling.payloadStart = harken::LoadLE64(media.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        sibling.holdPayload.store(pair);
        media.payloadStart = kind == Start::PayloadHeld || kind == Start::PairPayload ? sibling.payloadStart : 0;
        media.blockReads.store(kind == Start::PairHeader);
        media.holdPayload.store(held && kind != Start::PairHeader);
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action;
        VnActionFiringHandle firing{}, replay{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        VnActionStepResult stop{};
        stop.structSize = sizeof(stop);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, stopIndex, &stop));
        EXPECT_EQ(1u, stop.capturedPlayableCount);
        EXPECT_EQ(1u, stop.remainingPlayableCount);
        const auto checkFar = [&](unsigned phase) {
            if (!twoStops) return;
            VnActionStepResult far{sizeof(far)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 1, &far));
            if (!streamed) residentFar[phase] = far;
            EXPECT_EQ(residentFar[phase].state, far.state) << phase;
            EXPECT_EQ(residentFar[phase].capturedPlayableCount, far.capturedPlayableCount) << phase;
            EXPECT_EQ(residentFar[phase].remainingPlayableCount, far.remainingPlayableCount) << phase;
        };
        checkFar(0);
        std::array<float, 512> output{};
        unsigned audible{}, misaligned{}, first = UINT32_MAX;
        unsigned firstMismatch = UINT32_MAX, lastMismatch = 0, lastAudible = 0;
        for (unsigned block = 0; block < 225; ++block) {
            if (block == 24 && replayed) {
                post.actionId = ref.secondAction;
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &replay));
            }
            if (block == 20 && kind == Start::Cancel) {
                EXPECT_TRUE(media.payloadEntered.load());
                ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
            }
            if (block == 65 && held) {
                if (kind == Start::PairHeader) {
                    EXPECT_TRUE(media.enteredRead.load());
                    EXPECT_TRUE(media.sawCancellation.load());
                } else EXPECT_TRUE(media.payloadEntered.load());
                if (kind != Start::Cancel) {
                    ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, stopIndex, &stop));
                    EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, stop.state);
                    EXPECT_EQ(0u, stop.remainingPlayableCount);
                }
                if (kind == Start::PairShared) EXPECT_EQ(0u, media.releases.load());
                else if (pair) EXPECT_TRUE(sibling.payloadEntered.load());
                if (!pair || kind == Start::PairShared) media.holdPayload.store(false);
                sibling.holdPayload.store(false);
            }
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < 256; ++i) {
                const unsigned frame = block * 256 + i;
                const auto value = output[i * 2];
                if (value != 0.0f) {
                    if (first == UINT32_MAX) first = frame;
                    lastAudible = frame;
                    ++audible;
                }
                if (frame >= stopFrame - 1024 && frame < stopFrame + 1024) {
                    const auto index = frame - (stopFrame - 1024);
                    if (kind == Start::Resident) residentStop[index] = value;
                    const auto wanted = (kind == Start::Replay ? 0.25f : 0.0f) +
                        (held || twoStops ? 0.0f : residentStop[index]);
                    if (std::abs(value - wanted) > 0.000001f) ++misaligned;
                }
                if (twoStops && frame >= nearFrame - 1024 && frame < nearFrame + 1024) {
                    const auto index = frame - (nearFrame - 1024);
                    if (!streamed) residentNearStop[index] = value;
                    if (std::abs(value - (held ? 0.0f : residentNearStop[index])) > 0.000001f) {
                        firstMismatch = std::min(firstMismatch, frame);
                        lastMismatch = frame;
                        ++misaligned;
                    }
                }
            }
            // Let the cold stream fill at real-time pace before the whole
            // near Stop comparison window. Later blocks may run in bursts.
            if (((kind == Start::NearAfterFarCold || kind == Start::TimedCold) && block < 8) || block % 3 == 0)
                harkentest::ElapseHostFrames(256);
        }
        EXPECT_FLOAT_EQ(0.25f, residentStop.front());
        if (timed) EXPECT_EQ(4 * 256 + 2400, first);
        EXPECT_FLOAT_EQ(0.0f, residentStop.back());
        if (twoStops) {
            if (!held) EXPECT_LE(first, nearFrame - 1024);
            EXPECT_FLOAT_EQ(0.25f, residentNearStop.front());
            EXPECT_FLOAT_EQ(0.0f, residentNearStop.back());
        }
        EXPECT_EQ(0u, misaligned) << "first=" << first << " audible=" << audible << " last=" << lastAudible
                                  << " mismatches=" << firstMismatch << ".." << lastMismatch;
        if (held) EXPECT_EQ(pair || replayed ? frames : 0u, audible);
        VnActionFiringInfo state{};
        state.structSize = sizeof(state);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &state));
        EXPECT_EQ(kind == Start::Cancel ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED, state.outcome);
        EXPECT_EQ(0u, state.livePlayableCount);
        checkFar(1);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, stopIndex, &stop));
        if (kind != Start::Cancel) {
            EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, stop.state);
            EXPECT_EQ(1u, stop.capturedPlayableCount);
            EXPECT_EQ(0u, stop.remainingPlayableCount);
        }
        if (pair) {
            VnActionStepResult play{sizeof(play)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &play));
            EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, play.state);
            EXPECT_EQ(0u, play.producedPlayableInstance);
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 1, &play));
            EXPECT_EQ(VN_OK, play.result);
            EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, play.state);
            EXPECT_NE(0u, play.producedPlayableInstance);
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        if (replayed) {
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(replay, &state));
            EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, state.outcome);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(replay));
        }
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_FALSE(media.readOnCaller.load());
        EXPECT_EQ(media.opens, media.releases.load());
        if (kind == Start::PairShared) EXPECT_EQ(1u, media.opens);
        EXPECT_FALSE(sibling.readOnCaller.load());
        EXPECT_EQ(sibling.opens, sibling.releases.load());
    }
}

TEST(CanonicalPackSetActivate, PlayProbabilitySkipsOnlyTheSelectedPackStep) {
    using namespace packstream;
    constexpr unsigned frames = 4096;
    const std::vector<float> samples(2 * frames, 0.25f);
    const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
    const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
    std::vector<std::uint8_t> media;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, media));
    RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8391), false, true, media,
        harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
    ref.pair = RuntimeMediaReferenceFixture::Pair::ResidentLast;
    ref.firstPairSkipPercent = 100;
    for (const bool delayed : {false, true}) {
        SCOPED_TRACE(delayed);
        ref.delayNs = delayed ? 200'000'000 : 0;
        PathSet set("pack-play-probability");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.scheduleHorizonFrames = 8192;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc desc{};
        desc.structSize = sizeof(desc);
        desc.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&desc, &firing));
        VnActionStepResult step{sizeof(step)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &step));
        EXPECT_EQ(delayed ? VN_ACTION_STEP_AWAITING_MATERIALIZATION : VN_ACTION_STEP_SUPPRESSED, step.state);
        harkentest::Capture capture;
        PumpFiring(session.Engine(), 80, capture);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &step));
        EXPECT_EQ(VN_ACTION_STEP_SUPPRESSED, step.state);
        EXPECT_EQ(0u, step.producedPlayableInstance);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 1, &step));
        EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, step.state);
        EXPECT_NE(0u, step.producedPlayableInstance);
        EXPECT_EQ(frames, std::count(capture.left.begin(), capture.left.end(), 0.25f));
        EXPECT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    }
}

TEST(CanonicalPackSetActivate, HostFixedGroupStopsOnlyTheColdTargetBeforeOnset) {
    using namespace packstream;
    using Pair = RuntimeMediaReferenceFixture::Pair;
    constexpr unsigned target = 4 * 256 + 4800;
    constexpr unsigned frames = 4096;
    for (const auto delay : {50u, 90u, 100u, 110u}) {
        SCOPED_TRACE(delay);
        const bool missed = delay > 100u;
        LogicalMedia source;
        const std::vector<float> samples(2 * frames, 0.25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, source.bytes));
        RuntimeMediaReferenceFixture ref{source.id, true, true, source.bytes,
            harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
        ref.pair = Pair::ResidentLast;
        ref.delayNs = 100'000'000;
        ref.stopDelayNs = delay * 1'000'000u;
        PathSet set("fixed-group-before-stop");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        config.scheduleHorizonFrames = 8192;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto resolver = source.Resolver();
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        source.holdPayload = true;
        source.payloadStart = harken::LoadLE64(source.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        unsigned mismatches = 0;
        for (unsigned block = 0; block < 64; ++block) {
            if (block == 28) source.holdPayload = false;
            std::array<float, 512> output{};
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < 256; ++i) {
                const auto frame = block * 256 + i;
                const auto expected = !missed && frame >= target && frame < target + frames ? 0.25f : 0.0f;
                if (output[2 * i] != expected || output[2 * i + 1] != expected) ++mismatches;
            }
            if (block < 28) harkentest::ElapseHostFrames(256);
        }
        EXPECT_TRUE(source.payloadEntered.load());
        EXPECT_EQ(0u, mismatches);
        VnActionFiringInfo result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &result));
        // A later Stop has no surviving target. Its NoOp is successful
        // while both Play members still report the shared deadline failure.
        EXPECT_EQ(missed ? VN_ACTION_OUTCOME_SUCCEEDED_WITH_STEP_FAILURE : VN_ACTION_OUTCOME_SUCCEEDED,
                  result.outcome);
        if (missed) EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, result.terminalReason);
        for (unsigned i = 0; i < 3; ++i) {
            VnActionStepResult step{sizeof(step)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, i, &step));
            const auto failed = i == 2 ? VN_ACTION_STEP_NO_OP : VN_ACTION_STEP_FAILED;
            EXPECT_EQ(missed ? failed : VN_ACTION_STEP_SUCCEEDED, step.state) << i << " result=" << step.result;
            if (missed && i != 2) EXPECT_EQ(VN_BACKPRESSURE, step.result);
            if (i == 0) EXPECT_EQ(0u, step.producedPlayableInstance);
            if (i == 1) EXPECT_EQ(!missed, step.producedPlayableInstance != 0u);
            if (i == 2) EXPECT_EQ(missed ? 0u : 1u, step.capturedPlayableCount);
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_EQ(source.opens, source.releases.load());
    }
}

TEST(CanonicalPackSetActivate, HostSeparateStopKeepsItsAcceptedTargetDuringColdOpen) {
    using namespace packstream;
    enum class Case { Resident, Timed, Held, CancelStop, Replay, Deadline, Immediate, Before, Equal, Outside, TwoStops,
                      Payload, NearPairResident, NearPairCold, OpenBefore, OpenEqual, PayloadBefore, CancelBefore,
                      CancelReadyResident, CancelReadyCold, OpenResident, EqualResident,
                      LateResident, LateHeader, LatePayload, LateUncancelled, LateEqualWithdrawn, LateReadError,
                      AfterResident, AfterHeader, AfterPayload };
    constexpr unsigned frames = 16384;
    constexpr unsigned start = 4 * 256 + 2400;
    std::array<float, 1024> reference{};
    VnActionStepResult afterReference{sizeof(afterReference)};
    for (const auto test : { Case::Resident, Case::Timed, Case::Held, Case::CancelStop, Case::Replay,
                            Case::Deadline, Case::Immediate, Case::Before, Case::Equal, Case::Outside, Case::TwoStops,
                            Case::Payload, Case::NearPairResident, Case::NearPairCold,
                            Case::CancelReadyResident, Case::CancelReadyCold, Case::OpenResident,
                            Case::EqualResident, Case::OpenBefore,
                            Case::OpenEqual, Case::PayloadBefore, Case::CancelBefore,
                            Case::LateResident, Case::LateHeader, Case::LatePayload, Case::LateUncancelled,
                            Case::LateEqualWithdrawn, Case::LateReadError,
                            Case::AfterResident, Case::AfterHeader, Case::AfterPayload }) {
        SCOPED_TRACE(static_cast<int>(test));
        const bool pair = test == Case::NearPairResident || test == Case::NearPairCold;
        const bool cancelReady = test == Case::CancelReadyResident || test == Case::CancelReadyCold;
        const bool lateCancel = test == Case::LateResident || test == Case::LateHeader || test == Case::LatePayload;
        const bool late = lateCancel || test == Case::LateUncancelled || test == Case::LateEqualWithdrawn ||
            test == Case::LateReadError;
        const bool missed = test == Case::Deadline || test == Case::LateEqualWithdrawn;
        const bool failed = missed || test == Case::LateReadError;
        const bool after = test == Case::AfterResident || test == Case::AfterHeader || test == Case::AfterPayload;
        const bool streamed = test != Case::Resident && test != Case::NearPairResident &&
            test != Case::CancelReadyResident && test != Case::OpenResident && test != Case::EqualResident &&
            test != Case::LateResident && test != Case::AfterResident;
        const bool fixed = test == Case::Resident || test == Case::Timed || test == Case::Deadline || pair;
        const unsigned stop = 4 * 256 + (pair ? 4800 : 12000);
        const bool before = late || after || test == Case::Before || test == Case::OpenBefore ||
            test == Case::PayloadBefore || test == Case::CancelBefore || cancelReady || test == Case::OpenResident;
        const bool equal = test == Case::Equal || test == Case::OpenEqual || test == Case::EqualResident ||
            test == Case::LateEqualWithdrawn;
        const bool playsFully = lateCancel || test == Case::CancelStop || test == Case::Replay ||
            test == Case::Outside || test == Case::CancelBefore || cancelReady;
        LogicalMedia media;
        const std::vector<float> samples(2 * frames, 0.25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, media.bytes));
        RuntimeMediaReferenceFixture ref{media.id, streamed, streamed, media.bytes};
        ref.secondAction = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1);
        ref.separateStop = true;
        ref.stopDelayNs = pair ? 100'000'000 : fixed ? 250'000'000 : test == Case::Immediate ? 0 : 50'000'000;
        if (pair) ref.secondStopDelayNs = 75'000'000;
        ref.delayNs = fixed || equal ? 50'000'000 : before ? 100'000'000 :
            test == Case::Outside ? 250'000'000 : 0;
        PathSet set("host-separate-stop");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, streamed, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        config.scheduleHorizonFrames = 8192;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto resolver = media.Resolver();
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        media.holdPayload = streamed;
        media.payloadStart = test == Case::Payload || test == Case::PayloadBefore || test == Case::LatePayload ||
            test == Case::AfterPayload ?
            harken::LoadLE64(media.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset)) : 0;
        VnPostActionDesc post{sizeof(post)};
        post.actionId = ref.secondAction;
        VnActionFiringHandle play{}, observer{}, later{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &play));
        post.actionId = action;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &observer));
        VnActionStepResult observed{sizeof(observed)};
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(observer, 0, &observed));
        EXPECT_EQ(test == Case::Outside ? 0u : 1u, observed.capturedPlayableCount);
        if (pair) {
            VnActionStepResult duplicate{sizeof(duplicate)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(observer, 1, &duplicate));
            EXPECT_EQ(0u, duplicate.capturedPlayableCount);
        }
        std::array<float, 512> output{};
        unsigned first = UINT32_MAX, audible = 0, mismatches = 0;
        for (unsigned block = 0; block < 136; ++block) {
            if (block == 2) {
                if (test == Case::TwoStops) ASSERT_EQ(VN_OK, Vn_PostAction(&post, &later));
                if (test == Case::CancelStop || test == Case::TwoStops || test == Case::CancelBefore)
                    ASSERT_EQ(VN_OK, Vn_StopActionFiring(observer, 0));
                if (test == Case::Replay) ASSERT_EQ(VN_OK, Vn_StopActionFiring(play, 0));
                if ((fixed && test != Case::Deadline) || test == Case::OpenBefore ||
                    test == Case::OpenEqual || test == Case::CancelBefore || cancelReady) media.holdPayload = false;
            }
            if (block == 8 && (cancelReady || test == Case::OpenBefore || test == Case::OpenEqual)) {
                VnActionStepResult scheduled{sizeof(scheduled)};
                ASSERT_EQ(VN_OK, Vn_QueryActionStep(play, 0, &scheduled));
                EXPECT_EQ(VN_ACTION_STEP_ACTIVE, scheduled.state);
                EXPECT_NE(0u, scheduled.producedPlayableInstance);
                if (cancelReady) EXPECT_EQ(VN_OK, Vn_StopActionFiring(observer, 0));
            }
            if (block == 11 && late) {
                // Frame 2816 is inside the publication lead but still 608
                // frames before Stop. Its owner can still withdraw it.
                if (streamed) EXPECT_TRUE(media.payloadEntered.load());
                if (lateCancel || test == Case::LateEqualWithdrawn) EXPECT_EQ(VN_OK, Vn_StopActionFiring(observer, 0));
                if (test == Case::LateReadError) media.failNextRead = true;
                media.holdPayload = false;
                if (test == Case::LateReadError) {
                    // Exercise an error delivered before Stop. Don't advance
                    // the mix clock past Stop while the read is still blocked.
                    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (media.failNextRead.load() && std::chrono::steady_clock::now() < until)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    ASSERT_FALSE(media.failNextRead.load());
                }
            }
            if (block == 6 && test == Case::Replay) {
                ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(play));
                post.actionId = ref.secondAction;
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &play));
            }
            if (block == 32) {
                if (test == Case::Payload || test == Case::PayloadBefore) EXPECT_TRUE(media.payloadEntered.load());
                media.holdPayload = false;
            }
            if (block == 13 && after) {
                // Render the block containing Stop, then withdraw the observer
                // before the timeline worker gets its next service pass.
                if (streamed) EXPECT_TRUE(media.payloadEntered.load());
                std::lock_guard lock(harken::detail::TimelineControlMutex());
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                ASSERT_EQ(VN_OK, Vn_StopActionFiring(observer, 0));
                media.holdPayload = false;
            } else {
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            }
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < 256; ++i) {
                const auto frame = block * 256 + i;
                const auto value = output[2 * i];
                if (value != 0.0f) {
                    if (first == UINT32_MAX) first = frame;
                    ++audible;
                }
                if (frame < stop - 512 || frame >= stop + 512) continue;
                const auto index = frame - (stop - 512);
                if (!streamed) reference[index] = value;
                if (streamed && value != reference[index]) ++mismatches;
            }
            // Leave distinct service opportunities for the cold 50 ms
            // starts, including the cases whose first read is held to block 2.
            if ((block < 8 && (cancelReady || test == Case::OpenBefore || test == Case::OpenEqual ||
                               test == Case::Timed || test == Case::NearPairCold)) ||
                ((late || after) && block < 22) || block % 3 == 0)
                harkentest::ElapseHostFrames(256);
        }
        if (fixed && test != Case::Deadline) {
            EXPECT_EQ(start, first);
            EXPECT_EQ(0u, mismatches);
            EXPECT_FLOAT_EQ(0.25f, reference.front());
            EXPECT_FLOAT_EQ(0.0f, reference.back());
        } else EXPECT_EQ(playsFully ? frames : 0u, audible);
        if (lateCancel) EXPECT_EQ(4 * 256 + 4800, first);
        VnActionFiringInfo outcome{sizeof(outcome)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(play, &outcome));
        EXPECT_EQ(failed ? VN_ACTION_OUTCOME_FAILED : VN_ACTION_OUTCOME_SUCCEEDED, outcome.outcome);
        if (missed) EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, outcome.terminalReason);
        if (test == Case::LateReadError) EXPECT_EQ(VN_ACTION_TERMINAL_RUNTIME_ERROR, outcome.terminalReason);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(later ? later : observer, 0, &observed));
        if (after) {
            if (!streamed) afterReference = observed;
            EXPECT_EQ(afterReference.state, observed.state);
            EXPECT_EQ(afterReference.capturedPlayableCount, observed.capturedPlayableCount);
            EXPECT_EQ(afterReference.remainingPlayableCount, observed.remainingPlayableCount);
        } else if (!playsFully && !failed) {
            EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, observed.state);
            EXPECT_EQ(1u, observed.capturedPlayableCount);
        }
        if (test == Case::Replay || test == Case::Deadline || test == Case::LateReadError) {
            EXPECT_EQ(VN_ACTION_STEP_NO_OP, observed.state);
            EXPECT_EQ(0u, observed.capturedPlayableCount);
        }
        if (lateCancel || test == Case::LateEqualWithdrawn) EXPECT_EQ(VN_ACTION_STEP_CANCELLED, observed.state);
        if (!after && test != Case::CancelStop && test != Case::CancelBefore && !cancelReady && !lateCancel &&
            test != Case::LateEqualWithdrawn)
            EXPECT_EQ(0u, observed.remainingPlayableCount);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(play));
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(observer));
        if (later) ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(later));
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_FALSE(media.readOnCaller.load());
        EXPECT_EQ(media.opens, media.releases.load());
    }
}

TEST(CanonicalPackSetActivate, ADelayedChildStopCapturesColdPlaysAtExpansion) {
    using namespace packstream;
    enum class Case { ImmediateParent, ImmediateReady, Held, Ready, Withdrawn, Later };
    std::array<float, 1024> reference{};
    constexpr unsigned frames = 16384;
    for (auto mode : {Case::ImmediateParent, Case::ImmediateReady, Case::Held, Case::Ready, Case::Withdrawn, Case::Later}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const bool immediate = mode == Case::ImmediateParent || mode == Case::ImmediateReady;
        const bool ready = mode == Case::Ready || mode == Case::ImmediateReady;
        LogicalMedia media;
        const std::vector<float> samples(2 * frames, .25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, media.bytes));
        RuntimeMediaReferenceFixture ref{media.id, true, true, media.bytes};
        ref.secondAction = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1);
        ref.stopParent = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 2);
        ref.separateStop = true;
        ref.postDelayNs = immediate ? 0 : 250'000'000;
        ref.stopDelayNs = (immediate ? 250'000'000 : 0) + (ready ? 50'000'000 : 0);
        PathSet set("host-child-stop");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        config.scheduleHorizonFrames = 8192;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto resolver = media.Resolver();
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        media.payloadStart = 0;
        media.holdPayload = true;
        VnPostActionDesc post{sizeof(post)};
        VnActionFiringHandle play{}, parent{}, child{};
        post.actionId = ref.secondAction;
        if (immediate) ASSERT_EQ(VN_OK, Vn_PostAction(&post, &play));
        post.actionId = ref.stopParent;
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &parent));
        VnActionStepResult result{sizeof(result)};
        if (!immediate) {
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(parent, 0, &result));
            EXPECT_EQ(VN_ACTION_STEP_AWAITING_MATERIALIZATION, result.state);
            EXPECT_EQ(0u, result.childFiring);
        }
        std::array<float, 512> output{};
        unsigned audible = 0, mismatches = 0;
        for (unsigned block = 0; block < 148; ++block) {
            if (block == 32) {
                ASSERT_EQ(VN_OK, Vn_QueryActionStep(parent, 0, &result));
                EXPECT_EQ(VN_ACTION_STEP_SUCCEEDED, result.state);
                child = result.childFiring;
                ASSERT_NE(0u, child);
                ASSERT_EQ(VN_OK, Vn_QueryActionStep(child, 0, &result));
                EXPECT_EQ(mode == Case::Later ? 0u : 1u, result.capturedPlayableCount);
                if (mode == Case::Withdrawn) ASSERT_EQ(VN_OK, Vn_StopActionFiring(parent, 0));
            }
            // A Play posted after expansion must not be caught by the older Stop.
            if (!play && block == (mode == Case::Later ? 34u : 4u)) {
                post.actionId = ref.secondAction;
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &play));
            }
            if (block == (ready ? 32u : 64u)) {
                EXPECT_TRUE(media.payloadEntered.load());
                media.holdPayload = false;
            }
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < 256; ++i) {
                const auto value = output[2 * i];
                if (value != 0) ++audible;
                constexpr auto stop = 4 * 256 + 14400;
                const auto index = block * 256 + i - (stop - 512);
                if (!ready || index >= reference.size()) continue;
                if (immediate) reference[index] = value;
                else if (value != reference[index]) ++mismatches;
            }
            if (block % 3 == 0) harkentest::ElapseHostFrames(256);
        }
        if (ready) {
            EXPECT_FLOAT_EQ(.25f, reference.front());
            EXPECT_FLOAT_EQ(0, reference.back());
            EXPECT_EQ(0u, mismatches);
        } else EXPECT_EQ(mode == Case::Later || mode == Case::Withdrawn ? frames : 0u, audible);
        VnActionFiringInfo outcome{sizeof(outcome)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(play, &outcome));
        EXPECT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, outcome.outcome);
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(parent, &outcome));
        EXPECT_EQ(mode == Case::Withdrawn ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED, outcome.outcome);
        ASSERT_EQ(VN_OK, Vn_QueryActionStep(child, 0, &result));
        if (mode == Case::Withdrawn) {
            EXPECT_EQ(VN_ACTION_STEP_CANCELLED, result.state);
        } else {
            EXPECT_EQ(mode == Case::Later ? VN_ACTION_STEP_NO_OP : VN_ACTION_STEP_SUCCEEDED, result.state);
            EXPECT_EQ(0u, result.remainingPlayableCount);
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(play));
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(parent));
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_FALSE(media.readOnCaller.load());
        EXPECT_EQ(media.opens, media.releases.load());
    }
}

TEST(CanonicalPackSetActivate, WorkerRecoversAfterV2ProviderReentryAndDetachedAllocationFailure) {
    using namespace packstream;
    using harken::detail::LogicAllocSite;
    struct InitProvider : Provider {
        bool failNextPath = true;
        unsigned checks = 0;
        void CheckAdmission() {
            ++checks;
            ASSERT_EQ(VN_IN_USE, Vn_Update());
            EXPECT_EQ(VN_IN_USE, Vn_Term());
            EXPECT_EQ(VN_IN_USE, Vn_ActivateCanonicalPackSetV2(nullptr, nullptr));
        }
        static VnResult Read(void* context, std::uint64_t id, const char* path, std::uint32_t variant,
                             std::uint64_t hash, VnPackByteSpan* span) {
            auto& self = *static_cast<InitProvider*>(context);
            self.CheckAdmission();
            return Provider::Read(static_cast<Provider*>(&self), id, path, variant, hash, span);
        }
        static void Release(void* context, std::uint64_t id, VnPackByteSpan span) {
            auto& self = *static_cast<InitProvider*>(context);
            Provider::Release(static_cast<Provider*>(&self), id, span);
            self.CheckAdmission();
            if (self.failNextPath) {
                // Probe from a different thread since the control mutex is recursive.
                bool detached = false;
                std::thread observer([&] {
                    detached = harkentest::WaitFor([] {
                        std::unique_lock lock(harken::detail::TimelineControlMutex(), std::try_to_lock);
                        return lock.owns_lock();
                    });
                });
                observer.join();
                EXPECT_TRUE(detached);
                // Fail the next member's long path copy in the detached loop.
                // Never throw from a C callback.
                allocation_probe::failAt = allocation_probe::count + 1;
                allocation_probe::enabled = true;
            }
        }
    } provider;
    PathSet paths("canonical-v2-detached-exception");
    MemoryByteSource init, content;
    init.bytes = provider.bytes = Build(true, PackId("Init"));
    const std::vector<float> samples(1024 * 2, .25f);
    std::vector<std::uint8_t> blob;
    const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, 1024};
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
        samples.size() * sizeof(float)}, blob));
    RuntimeMediaReferenceFixture media{harkentest::ObjectId(8393), false, false, blob};
    media.delayNs = 200000000;
    content.bytes = BuildSoundContent(PathSet::ContentId(), 1, false, samples, 0, false, 0, nullptr, 0, 0.f, &media);
    ASSERT_TRUE(harkentest::WriteBytes(paths.content, content.bytes));
    auto config = StreamConfig();
    config.deviceMode = VN_DEVICE_HOST;
    config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    config.scheduleHorizonFrames = 16384;
    config.scheduleLeadBlocks = 4;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    VnCanonicalPackSetActivationReportV1 report{};
    std::vector<VnCanonicalPackSetMemberV2> initial{paths.members.front()};
    ASSERT_EQ(VN_OK, Activate(initial, report));

    auto a = init.Desc(), b = content.Desc();
    std::vector<VnCanonicalPackSetMemberV2> sources{
        ByteSourceMember(PackId("Init"), true, &a), ByteSourceMember(PathSet::ContentId(), false, &b)};
    sources[0].source.expectedHandle = report.initHandle;
    for (unsigned fault = 1; fault <= 5; ++fault) {
        SCOPED_TRACE(fault);
        const bool manager = fault == 5;
        harken::detail::ArmLogicAllocFaultForTests(manager ? 1 : fault,
            manager ? LogicAllocSite::StreamStorage : LogicAllocSite::PackStorage);
        const auto refused = RefuseV2(sources, report);
        harken::detail::DisarmLogicAllocFaultForTests();
        ASSERT_EQ(manager ? VN_BACKPRESSURE : VN_OUT_OF_MEMORY, refused);
        EXPECT_EQ(0u, init.releases.load());
        EXPECT_EQ(0u, content.releases.load());
    }

    auto& first = paths.members.front();
    first = Member(PackId("Init"), true, &provider, report.initHandle);
    first.source.providerUserData = &provider;
    first.source.provide = InitProvider::Read;
    first.source.release = InitProvider::Release;
    const auto refusal = RefuseV2(paths.members, report);
    allocation_probe::enabled = false;
    const bool injected = allocation_probe::failAt == 0;
    allocation_probe::failAt = 0;
    ASSERT_TRUE(injected);
    ASSERT_EQ(VN_OUT_OF_MEMORY, refusal);
    EXPECT_EQ(1u, provider.reads);
    EXPECT_EQ(1u, provider.releases);
    provider.failNextPath = false;
    ASSERT_EQ(VN_OK, Activate(paths.members, report, 1));
    EXPECT_EQ(2u, report.resultSetRevision);
    EXPECT_EQ(2u, provider.reads);
    EXPECT_EQ(2u, provider.releases);
    EXPECT_EQ(4u, provider.checks);
    VnPostActionDesc post{sizeof(post)};
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    std::vector<float> pcm(48 * 256 * 2);
    for (unsigned block = 0; block < 48; ++block) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(pcm.data() + block * 512, 256, 2));
        harkentest::ElapseHostFrames(256);
    }
    for (unsigned i = 0; i < pcm.size(); ++i)
        ASSERT_NEAR(i / 2 >= 10624 && i / 2 < 11648 ? .25f : 0.f, pcm[i], .0001f) << i / 2;
    {
        std::lock_guard lock(harken::detail::TimelineControlMutex());
        auto* engine = harken::detail::EngineForCurrentOperation();
        ASSERT_NE(nullptr, engine);
        EXPECT_FALSE(engine->callerOwnsTimeline);
        EXPECT_GT(engine->scheduleSourceObservedAudioSequence, 0u);
    }
    ASSERT_EQ(VN_OK, Vn_Update());
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    ASSERT_EQ(VN_OK, Vn_Term());
    session.Release();
    EXPECT_EQ(0u, init.releases.load());
    EXPECT_EQ(0u, content.releases.load());
}

TEST(CanonicalPackSetActivate, SharedResolverBackpressurePreservesActivationAndScheduledDeadline) {
    using namespace packstream;
    enum class Held { PlaybackOpen, PlaybackProbe, PlaybackRead, ActivationOpen, PastDeadline };
    for (auto hold : {Held::PlaybackOpen, Held::PlaybackProbe, Held::PlaybackRead, Held::ActivationOpen, Held::PastDeadline}) {
        SCOPED_TRACE(static_cast<int>(hold));
        const bool probe = hold == Held::PlaybackProbe;
        const bool opening = hold == Held::PlaybackOpen || probe;
        const bool playback = opening || hold == Held::PlaybackRead;
        const bool late = hold == Held::PastDeadline;
        LogicalMedia media[2];
        media[1].id = harkentest::ObjectId(8392);
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, media,
            +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
                auto* sources = static_cast<LogicalMedia*>(context);
                return LogicalMedia::Resolve(&sources[id == sources[0].id ? 0 : 1], id, language, out);
            }, +[](void* context) { ++static_cast<LogicalMedia*>(context)->rootReleases; }};
        const std::vector<float> samples(kFrames * 2, .25f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
            samples.size() * sizeof(float)}, media[0].bytes));
        media[1].bytes = media[0].bytes;
        RuntimeMediaReferenceFixture first{media[0].id, true, true, media[0].bytes};
        first.delayNs = 500000000;
        RuntimeMediaReferenceFixture second{media[1].id, true, probe, media[1].bytes};
        const auto secondAction = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1);
        const auto secondPack = PackId("action_" + harken::ObjectIdString(secondAction));
        MemoryByteSource init, content, addition;
        init.bytes = Build(true, PackId("Init"));
        content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &first);
        addition.bytes = harkentest::packsound::BuildSoundContent(project, secondAction, harkentest::ObjectId(8301),
            PackId("Init"), secondPack, 1, probe, samples, 0, false, 0, nullptr, 0, 0.0f, &second, 1);
        auto initSource = init.Desc(), a = content.Desc(), b = addition.Desc();
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleHorizonFrames = 16384;
        config.scheduleLeadBlocks = 4;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        std::vector<VnCanonicalPackSetMemberV2> members{
            ByteSourceMember(PackId("Init"), true, &initSource), ByteSourceMember(PathSet::ContentId(), false, &a)};
        ASSERT_EQ(VN_OK, Activate(members, report));
        for (auto& row : members)
            row = Member(row.source.packStableId, &row == members.data(), nullptr, row.source.expectedHandle, VN_PACK_MEMBER_KEEP);
        members.push_back(ByteSourceMember(secondPack, false, &b));
        if (members[1].source.packStableId > secondPack) std::swap(members[1], members[2]);
        auto& stream = media[0];
        stream.blockOpen = opening;
        stream.holdPayload = hold == Held::PlaybackRead;
        stream.payloadStart = harken::LoadLE64(stream.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        media[1].blockOpen = !playback;
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        constexpr unsigned blocks = 136 + kBlocks;
        std::vector<float> pcm(blocks * 512);
        unsigned block = 0;
        const auto pull = [&] {
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(pcm.data() + 512 * block++, 256, 2));
        };
        if (playback) {
            for (; block < 55 && !stream.enteredOpen && !stream.payloadEntered;) {
                pull();
                harkentest::ElapseHostFrames(256);
            }
            ASSERT_TRUE(stream.enteredOpen || stream.payloadEntered);
            if (hold == Held::PlaybackRead) {
                // Reject the batch after B's resolver supplied a lease while A was in readAt.
                harken::detail::ArmLogicAllocFaultForTests(1, harken::detail::LogicAllocSite::StreamStorage);
                const auto refused = RefuseV2(members, report);
                harken::detail::DisarmLogicAllocFaultForTests();
                ASSERT_EQ(VN_BACKPRESSURE, refused);
                EXPECT_EQ(1u, media[1].opens);
                EXPECT_EQ(0u, addition.releases.load());
            }
            const auto status = opening ? RefuseV2(members, report) : Activate(members, report, 1);
            stream.blockOpen = false;
            stream.holdPayload = false;
            if (opening) {
                ASSERT_EQ(VN_BACKPRESSURE, status);
                EXPECT_EQ(0u, addition.releases.load());
                EXPECT_EQ(0u, media[1].opens);
                EXPECT_EQ(0u, media[1].probes);
                ASSERT_TRUE(harkentest::WaitFor([&] { return stream.attempts.load() != 0; }));
                ASSERT_EQ(VN_OK, Activate(members, report, 1));
            } else {
                // readAt no longer occupies the resolver registration.
                ASSERT_EQ(VN_OK, status);
            }
        } else {
            bool refused = false;
            std::thread host([&] {
                if (harkentest::WaitFor([&] { return media[1].enteredOpen.load(); }, std::chrono::seconds(2))) {
                    while (block < (late ? 112u : 55u)) {
                        pull();
                        std::this_thread::sleep_for(std::chrono::microseconds(5334));
                        refused |= harken::detail::HostPacingTestAccess::OpenBackpressured();
                    }
                }
                media[1].blockOpen = false;
            });
            const auto status = Activate(members, report, 1);
            host.join();
            ASSERT_EQ(VN_OK, status);
            EXPECT_TRUE(refused);
        }
        EXPECT_EQ(2u, report.resultSetRevision);
        for (; block < blocks;) {
            pull();
            harkentest::ElapseHostFrames(256);
        }
        ASSERT_EQ(VN_OK, Vn_Update());
        VnActionFiringInfo state{sizeof(state)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &state));
        EXPECT_EQ(late ? VN_ACTION_TERMINAL_DEADLINE : VN_ACTION_TERMINAL_NATURAL, state.terminalReason);
        if (late) {
            VnActionStepResult result{sizeof(result)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, 0, &result));
            EXPECT_EQ(VN_BACKPRESSURE, result.result);
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_EQ(late ? 0u : 1u, stream.opens);
        EXPECT_EQ(probe ? 1u : 0u, media[1].probes);
        EXPECT_EQ(probe ? 0u : hold == Held::PlaybackRead ? 2u : 1u, media[1].opens);
        EXPECT_EQ(1u, stream.probes);
        EXPECT_EQ(1u, stream.rootReleases.load());
        for (auto& item : media) {
            EXPECT_FALSE(item.openTimedOut.load());
            EXPECT_EQ(item.opens, item.releases.load());
            EXPECT_FALSE(item.releasedOnOwnerThread.load());
        }
        EXPECT_EQ(1u, addition.releases.load());
        constexpr auto onset = 24000u + 4u * 256u;
        for (unsigned i = 0; i < pcm.size(); ++i)
            ASSERT_NEAR(!late && i / 2 >= onset && i / 2 < onset + kFrames ? .25f : 0.f, pcm[i], .0001f) << i / 2;
    }
}

TEST(CanonicalPackSetActivate, HostDelayedStreamCancelsOpeningAndSurvivesFailedTrace) {
    using namespace packstream;
    enum class Finish { Term, Stop, SuspendResume, StopDuringResolve, TermDuringResolve,
                        CallerDuringResolve, TraceFailure, Compressed, EmbeddedResume, EmbeddedStop, EmbeddedTerm,
                        EmbeddedImmediate, EmbeddedNear };
    for (const auto finish : {Finish::Term, Finish::Stop, Finish::SuspendResume, Finish::StopDuringResolve,
                              Finish::TermDuringResolve, Finish::CallerDuringResolve, Finish::TraceFailure,
                              Finish::Compressed,
                              Finish::EmbeddedResume, Finish::EmbeddedStop, Finish::EmbeddedTerm,
                              Finish::EmbeddedImmediate, Finish::EmbeddedNear}) {
        SCOPED_TRACE(static_cast<int>(finish));
        const bool nearStart = finish == Finish::EmbeddedImmediate || finish == Finish::EmbeddedNear;
        const bool embedded = nearStart || finish == Finish::EmbeddedResume || finish == Finish::EmbeddedStop ||
                              finish == Finish::EmbeddedTerm;
        const bool compressed = finish == Finish::Compressed || embedded;
        const bool resume = finish == Finish::SuspendResume || finish == Finish::EmbeddedResume;
        const bool stop = finish == Finish::Stop || finish == Finish::EmbeddedStop;
        const bool stopDuringResolve = finish == Finish::StopDuringResolve;
        const bool transfer = finish == Finish::CallerDuringResolve;
        const bool block = stop || finish == Finish::Term || finish == Finish::EmbeddedTerm || resume;
        LogicalMedia media;
        media.busyOnce = finish == Finish::Compressed;
        auto samples = PlanarSignal(0.25f);
        std::vector<std::uint8_t> encoded;
        if (compressed) {
            auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true, 173);
            samples.resize(fixture.reference.size());
            for (std::size_t i = 0; i < samples.size() / 2; ++i) {
                samples[i] = fixture.reference[i * 2];
                samples[i + samples.size() / 2] = fixture.reference[i * 2 + 1];
            }
            encoded.assign(fixture.media.begin(), fixture.media.end());
        }
        const harken::RuntimeMediaInfo info{48000, 2, compressed ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT :
            HK_PACK_SAMPLE_FORMAT_F32_PLANAR, samples.size() / 2};
        const std::span pcm(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, compressed ? std::span<const std::uint8_t>(encoded) :
                                                  pcm, media.bytes));
        MemoryByteSource init;
        LogicalMedia content;
        auto& source = embedded ? content : media;
        init.bytes = Build(true, PackId("Init"));
        RuntimeMediaReferenceFixture ref{media.id, !embedded, true, media.bytes};
        ref.delayNs = finish == Finish::EmbeddedImmediate ? 0 : nearStart ? 50000000 : 1000000000;
        content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref);
        auto initDesc = init.Desc(), contentDesc = content.Desc();
        if (embedded) {
            contentDesc.userData = &content;
            contentDesc.readAt = &LogicalMedia::Read;
        }
        std::vector<VnCanonicalPackSetMemberV2> members{ByteSourceMember(PackId("Init"), true, &initDesc),
            ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleHorizonFrames = 32768;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        if (finish == Finish::TraceFailure) {
            const auto path = std::filesystem::path(HARKEN_TEMP_DIR) / "delayed-stream-write-failure.vtrc";
            ASSERT_EQ(VN_OK, Vn_TraceStart(path.string().c_str()));
            harken::detail::TimelineControlScope control;
            harken::detail::EngineForCurrentOperation()->trace->InjectWriteFailure();
            const auto large = harkentest::MakeDC(96000, 0.25f);
            auto desc = harkentest::MonoDesc(large, 48000);
            ASSERT_EQ(VN_OK, Vn_RegisterPCM(harkentest::ObjectId(399999), &desc));
            ASSERT_TRUE(harken::detail::EngineForCurrentOperation()->traceFailedSticky);
        }
        auto resolver = media.Resolver();
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(members, report));
        std::array<float, 512> output{};
        for (int i = 0; i < 12; ++i) {
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = action;
        VnActionFiringHandle firing{};
        // session.Engine() would hand the timeline to this thread.
        if (finish == Finish::TermDuringResolve)
            media.resolveUntilStop = &harken::detail::EngineForCurrentOperation()->streams;
        source.blockReads.store(block);
        source.readOnCaller.store(false);
        media.blockOpen.store(stopDuringResolve || transfer);
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        if (block || stopDuringResolve || transfer || media.resolveUntilStop) {
            for (int i = 0; i < 62; ++i) {
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                ASSERT_EQ(VN_OK, Vn_Update());
            }
            ASSERT_FALSE(source.enteredRead.load());
            {
                // Cross the lookahead boundary while the control gate is busy, then stop pulling.
                harken::detail::TimelineControlScope control;
                for (int i = 0; i < 4; ++i) ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                // The worker has taken this wake and found the gate busy.
                auto& wake = harken::detail::EngineForCurrentOperation()->streams.TimelineWake();
                EXPECT_TRUE(harkentest::WaitFor([&] { return harken::detail::HostPacingTestAccess::WakeConsumed(wake); }));
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            auto& entered = stopDuringResolve || transfer || media.resolveUntilStop ? media.enteredOpen : source.enteredRead;
            while (!entered.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ASSERT_TRUE(entered.load());
            if (transfer) {
                ASSERT_NE(nullptr, session.Engine());
                media.blockOpen.store(false);
            } else if (stopDuringResolve) {
                ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
                media.blockOpen.store(false);
                // A late callback may release its lease but cannot resurrect the stopped sound.
                for (int i = 0; i < 180; ++i) {
                    ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                    ASSERT_EQ(VN_OK, Vn_Update());
                    ASSERT_TRUE(std::all_of(output.begin(), output.end(), [](float v) { return v == 0.0f; }));
                }
            } else if (stop || resume) {
                ASSERT_EQ(VN_OK, resume ? Vn_Suspend() : Vn_StopActionFiring(firing, 0));
                while (!source.sawCancellation.load() && std::chrono::steady_clock::now() < deadline)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                ASSERT_TRUE(source.sawCancellation.load());
                if (resume) {
                    source.blockReads.store(false);
                    ASSERT_EQ(VN_OK, Vn_Resume());
                }
            }
        }
        if (nearStart || resume || transfer || finish == Finish::TraceFailure || finish == Finish::Compressed) {
            bool audible = false;
            const int first = resume || transfer ? 66 : 0;
            for (int i = first; i < 240; ++i) {
                if (transfer) ASSERT_EQ(VN_OK, Vn_Update());
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                if (std::any_of(output.begin(), output.end(), [](float v) { return std::abs(v) > 1e-5f; })) {
                    EXPECT_GE(i * 256 + 255, static_cast<int>(ref.delayNs / 1000000 * 48));
                    audible = true;
                    break;
                }
                // Keep at least one 256-frame interval between offline pulls.
                // Catch-up bursts after an oversleep skip service opportunities.
                // This checks the mix clock, not wall-clock latency.
                harkentest::ElapseHostFrames(256);
            }
            EXPECT_TRUE(audible);
        }
        ASSERT_EQ(VN_OK, Vn_Term());
        session.Release();
        EXPECT_FALSE(media.openTimedOut.load());
        if (nearStart) EXPECT_FALSE(source.readOnCaller.load());
        EXPECT_EQ(block, source.sawCancellation.load());
        if (media.resolveUntilStop || stopDuringResolve) EXPECT_EQ(0u, media.largestRead.load());
        EXPECT_EQ(embedded ? 0u : (resume || media.busyOnce ? 2u : 1u), media.opens);
        EXPECT_EQ(embedded ? 0u : (resume ? 2u : 1u), media.releases.load());
        EXPECT_EQ(1u, content.releases.load());
        EXPECT_EQ(1u, media.rootReleases.load());
    }
}

TEST(CanonicalPackSetActivate, OneFiringKeepsIndependentSoundBoundaries) {
    using namespace packstream;
    enum class Slow { Neither, First, Last, RelativeFirst };
    for (const auto slow : {Slow::Neither, Slow::First, Slow::Last, Slow::RelativeFirst}) {
        SCOPED_TRACE(static_cast<unsigned>(slow));
        LogicalMedia sources[2];
        sources[1].id = harkentest::ObjectId(8392);
        const std::vector<float> samples(2 * kFrames, 0.125f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
        for (auto& source : sources) {
            ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
                samples.size() * sizeof(float)}, source.bytes));
            source.payloadStart = harken::LoadLE64(source.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        }
        const bool relative = slow == Slow::RelativeFirst;
        sources[0].holdPayload = slow == Slow::First || relative;
        sources[1].holdPayload = slow == Slow::Last;
        RuntimeMediaReferenceFixture ref{sources[0].id, true, true, sources[0].bytes,
            harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
        ref.secondExternalMediaId = sources[1].id;
        ref.pair = RuntimeMediaReferenceFixture::Pair::Streams;
        ref.delayNs = relative ? 0 : 120000000;
        ref.nextPairDelayNs = 220000000;
        PathSet set("two-starts");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, sources,
            +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
                auto* media = static_cast<LogicalMedia*>(context);
                return LogicalMedia::Resolve(&media[id == media[0].id ? 0 : 1], id, language, out);
            }, +[](void*) {}};
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firing{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        std::array<float, 512> output{};
        std::vector<float> left;
        for (unsigned i = 0; i < 144; ++i) {
            if (i == 86) {
                sources[0].holdPayload = false;
                sources[1].holdPayload = false;
            }
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned j = 0; j < 256; ++j) left.push_back(output[2 * j]);
            harkentest::ElapseHostFrames(256);
        }
        VnActionFiringInfo state{sizeof(state)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &state));
        EXPECT_EQ(4u, state.directStepTerminalCount);
        EXPECT_EQ(0u, state.livePlayableCount);
        for (unsigned i = 0; i < 4; ++i) {
            VnActionStepResult step{sizeof(step)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, i, &step));
            const bool failed = i < 2 ? slow == Slow::First : slow == Slow::Last;
            EXPECT_EQ(failed ? VN_ACTION_STEP_FAILED : VN_ACTION_STEP_SUCCEEDED, step.state)
                << "step " << i << ", rc " << step.result << ", terminal " << state.terminalReason;
        }
        const auto first = 1024 + 120 * 48;
        const auto second = 1024 + 220 * 48;
        const auto audible = [](std::size_t f, std::size_t at) { return f >= at && f - at < kFrames; };
        for (std::size_t f = 0; f < (relative ? 86u * 256u : left.size()); ++f) {
            const bool a = !relative && slow != Slow::First && audible(f, first);
            const bool b = slow != Slow::Last && audible(f, second);
            if (left[f] != 0.25f * (a + b)) {
                ADD_FAILURE() << "frame " << f << ", expected " << 0.25f * (a + b) << ", got " << left[f];
                break;
            }
        }
        if (relative) EXPECT_EQ(kFrames, std::count(left.begin() + 86 * 256, left.end(), 0.25f));
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    }
}

TEST(CanonicalPackSetActivate, SharedPreparationLeavesAnIndependentLaneAndSeparateCancellation) {
    using namespace packstream;
    enum class Stop { Neither, Reader, Follower };
    for (const auto stop : {Stop::Neither, Stop::Reader, Stop::Follower}) {
        SCOPED_TRACE(static_cast<unsigned>(stop));
        LogicalMedia sources[2];
        sources[1].id = harkentest::ObjectId(8392);
        const std::vector<float> samples(2 * kFrames, 0.125f);
        const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
        for (auto& source : sources) {
            ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
                samples.size() * sizeof(float)}, source.bytes));
            source.payloadStart = harken::LoadLE64(source.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        }
        sources[0].holdPayload = true;
        // Equal bytes under different locators must not share opening or payload reads.
        RuntimeMediaReferenceFixture ref{sources[0].id, true, true, sources[0].bytes,
            harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
        ref.secondExternalMediaId = sources[1].id;
        PathSet set("separate-preparation");
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
            PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
        auto config = StreamConfig();
        config.deviceMode = VN_DEVICE_HOST;
        config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
        config.scheduleLeadBlocks = 4;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, sources,
            +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
                auto* media = static_cast<LogicalMedia*>(context);
                return LogicalMedia::Resolve(&media[id == media[0].id ? 0 : 1], id, language, out);
            }, +[](void*) {}};
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        VnPostActionDesc post{sizeof(post)};
        post.actionId = action;
        VnActionFiringHandle firings[3]{};
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firings[0]));
        std::array<float, 512> output{};
        std::vector<float> left;
        for (unsigned block = 0; block < 144; ++block) {
            if (block == 12) {
                ASSERT_TRUE(sources[0].payloadEntered.load());
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firings[1]));
            }
            if (block == 24) {
                // Force A1, A2, B ordering before granting B any opportunity to read.
                VnPlaybackReadinessMemberV1 members[2]{};
                for (unsigned i = 0; i < 2; ++i) {
                    VnActionPlaybackReadinessV1 readiness{sizeof(readiness)};
                    ASSERT_EQ(VN_OK, Vn_QueryActionPlaybackReadiness(firings[i], &readiness, &members[i], 1));
                    ASSERT_EQ(1u, readiness.memberCount);
                    ASSERT_NE(0u, members[i].sourceGeneration);
                    ASSERT_EQ(0u, members[i].bufferedFrames);
                }
                ASSERT_EQ(members[0].sourceGeneration, members[1].sourceGeneration);
                ASSERT_NE(members[0].ringToken, members[1].ringToken);
                post.actionId = ref.secondAction;
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firings[2]));
            }
            if (block == 72) {
                EXPECT_EQ(1u, sources[0].blockedFirstReads.load());
                EXPECT_GT(sources[1].payloadBytesRead.load(), 0u);
                const auto first = std::find(left.begin(), left.end(), 0.125f);
                ASSERT_GE(left.end() - first, static_cast<std::ptrdiff_t>(kFrames));
                EXPECT_TRUE(std::all_of(first, first + kFrames, [](float sample) { return sample == 0.125f; }));
                if (stop != Stop::Neither)
                    ASSERT_EQ(VN_OK, Vn_StopActionFiring(firings[stop == Stop::Reader ? 0 : 1], 0));
            }
            if (block == 86) {
                EXPECT_EQ(stop == Stop::Reader ? 2u : 1u, sources[0].blockedFirstReads.load());
                sources[0].holdPayload = false;
            }
            ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
            ASSERT_EQ(VN_OK, Vn_Update());
            for (unsigned i = 0; i < 256; ++i) left.push_back(output[2 * i]);
            harkentest::ElapseHostFrames(256);
        }
        const auto split = left.begin() + 86 * 256;
        EXPECT_EQ(kFrames, std::count(left.begin(), split, 0.125f));
        EXPECT_EQ(86 * 256 - kFrames, std::count(left.begin(), split, 0.0f));
        const auto single = std::count(split, left.end(), 0.125f);
        const auto both = std::count(split, left.end(), 0.25f);
        EXPECT_EQ((stop == Stop::Neither ? 2 : 1) * kFrames, single + 2 * both);
        if (stop != Stop::Neither) EXPECT_EQ(0, both);
        EXPECT_EQ(left.end() - split, single + both + std::count(split, left.end(), 0.0f));
        for (unsigned i = 0; i < 3; ++i) {
            VnActionFiringInfo state{sizeof(state)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firings[i], &state));
            const bool stopped = (i == 0 && stop == Stop::Reader) || (i == 1 && stop == Stop::Follower);
            EXPECT_EQ(stopped ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_SUCCEEDED, state.outcome) << i;
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firings[i]));
        }
    }
}

TEST(CanonicalPackSetActivate, ImpossibleColdGroupDoesNotRetainTheOnlyVoice) {
    using namespace packstream;
    LogicalMedia source;
    const std::vector<float> samples(2 * kFrames, 0.25f);
    const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
        samples.size() * sizeof(float)}, source.bytes));
    RuntimeMediaReferenceFixture ref{source.id, true, true, source.bytes,
        harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
    ref.pair = RuntimeMediaReferenceFixture::Pair::Streams;
    PathSet set("cold-group-capacity");
    ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
        PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
    auto config = StreamConfig();
    config.maxVoices = 1;
    config.deviceMode = VN_DEVICE_HOST;
    config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto resolver = source.Resolver();
    ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    VnPostActionDesc post{sizeof(post)};
    post.actionId = action;
    VnActionFiringHandle firing{};
    ASSERT_EQ(VN_NO_VOICE, Vn_PostAction(&post, &firing));
    EXPECT_EQ(0u, firing);
    EXPECT_EQ(0u, source.opens);
    post.actionId = ref.secondAction;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    std::array<float, 512> output{};
    unsigned heard = 0;
    for (unsigned block = 0; block < kBlocks + 32; ++block) {
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
        ASSERT_EQ(VN_OK, Vn_Update());
        for (unsigned i = 0; i < 256; ++i) heard += output[2 * i] == 0.25f;
        harkentest::ElapseHostFrames(256);
    }
    EXPECT_EQ(kFrames, heard);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    ASSERT_EQ(VN_OK, Vn_Term());
    session.Release();
    EXPECT_EQ(1u, source.opens);
    EXPECT_EQ(1u, source.releases.load());
    EXPECT_EQ(1u, source.rootReleases.load());
}

TEST(CanonicalPackSetActivate, ColdSoundAndItsSiblingsKeepOneStartAndDeadline) {
    using namespace packstream;
    using Pair = RuntimeMediaReferenceFixture::Pair;
    enum class Finish {
        Relative, Fixed, TooLate, Stop, ReadError, RelativePrebuffer, FixedPrebuffer,
        StopRelativePrebuffer, StopFixedPrebuffer,
    };
    for (const auto pair : {Pair::ResidentFirst, Pair::ResidentLast, Pair::Streams}) {
        for (const auto finish : {Finish::Relative, Finish::Fixed, Finish::TooLate, Finish::Stop,
                                  Finish::ReadError, Finish::RelativePrebuffer, Finish::FixedPrebuffer,
                                  Finish::StopRelativePrebuffer, Finish::StopFixedPrebuffer}) {
            SCOPED_TRACE(::testing::Message() << static_cast<int>(pair) << "/" << static_cast<int>(finish));
            const bool stopDuringPrebuffer = finish == Finish::StopRelativePrebuffer || finish == Finish::StopFixedPrebuffer;
            const bool stopped = finish == Finish::Stop || stopDuringPrebuffer;
            const bool prebuffer = stopDuringPrebuffer || finish == Finish::RelativePrebuffer || finish == Finish::FixedPrebuffer;
            const bool fixed = finish == Finish::Fixed || finish == Finish::TooLate || finish == Finish::FixedPrebuffer ||
                finish == Finish::StopFixedPrebuffer;
            const bool complete = finish == Finish::Relative || finish == Finish::Fixed || finish == Finish::RelativePrebuffer;
            struct Source : LogicalMedia { std::atomic<bool> openedOnCaller{false}; } source;
            const std::vector<float> samples(2 * kFrames, 0.25f);
            const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
            const std::span bytes(reinterpret_cast<const std::uint8_t*>(samples.data()), samples.size() * sizeof(float));
            ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, bytes, source.bytes));
            RuntimeMediaReferenceFixture ref{source.id, true, true, source.bytes,
                harkentest::ObjectId(8301), harkentest::ObjectId(harkentest::packfoundation::kActionBase + 1)};
            ref.pair = pair;
            ref.delayNs = finish == Finish::StopFixedPrebuffer ? 180000000 : fixed ? 50000000 : 0;
            PathSet set("sibling-cold-open");
            ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(
                PathSet::ContentId(), 1, true, samples, 0, false, 0, nullptr, 0, 0.0f, &ref)));
            auto config = StreamConfig();
            config.deviceMode = VN_DEVICE_HOST;
            config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
            config.scheduleLeadBlocks = 4;
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, &source,
                +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
                    auto& media = *static_cast<Source*>(context);
                    if (out && std::this_thread::get_id() == media.owner) {
                        media.openedOnCaller = true;
                        media.blockOpen = false;
                    }
                    return LogicalMedia::Resolve(&media, id, language, out);
                }, +[](void* context) { ++static_cast<Source*>(context)->rootReleases; }};
            ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
            VnCanonicalPackSetActivationReportV1 report{};
            ASSERT_EQ(VN_OK, Activate(set.members, report));
            std::array<float, 512> output{};
            for (int i = 0; i < 12; ++i) {
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                ASSERT_EQ(VN_OK, Vn_Update());
            }
            source.blockOpen = !prebuffer && finish != Finish::Fixed && finish != Finish::ReadError;
            source.payloadStart = harken::LoadLE64(source.bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
            source.holdPayload = prebuffer || finish == Finish::Fixed;
            source.failNextRead = finish == Finish::ReadError;
            VnPostActionDesc post{};
            post.structSize = sizeof(post);
            post.actionId = action;
            VnActionFiringHandle firing{};
            ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
            EXPECT_FALSE(source.openedOnCaller.load());
            std::vector<float> outputLeft;
            const auto unblock = 16u + config.scheduleLeadBlocks;
            for (unsigned block = 0; block < kBlocks + unblock + 16; ++block) {
                if (stopped && block == (stopDuringPrebuffer ? 12 : 4)) {
                    if (stopDuringPrebuffer) EXPECT_TRUE(source.payloadEntered.load());
                    ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0));
                }
                if (block == unblock) {
                    source.blockOpen = false;
                    source.holdPayload = false;
                }
                ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
                ASSERT_EQ(VN_OK, Vn_Update());
                for (unsigned frame = 0; frame < 256; ++frame) outputLeft.push_back(output[frame * 2]);
                // The fixture controls both clocks. Give each I/O stage a
                // chance to run without jumping past the authored deadline
                // when the test process is descheduled between two pulls.
                if (block < 6 && source.holdPayload.load() && !source.payloadEntered.load()) {
                    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(60);
                    while (!source.payloadEntered.load() && std::chrono::steady_clock::now() < until) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        ASSERT_EQ(VN_OK, Vn_Update());
                    }
                }
                if (finish == Finish::Fixed && source.payloadEntered.load()) source.holdPayload = false;
                harkentest::ElapseHostFrames(256);
            }
            VnActionFiringInfo state{};
            state.structSize = sizeof(state);
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &state));
            EXPECT_EQ(complete ? VN_ACTION_OUTCOME_SUCCEEDED :
                stopped ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_FAILED, state.outcome);
            if (fixed && !complete && !stopped) EXPECT_EQ(VN_ACTION_TERMINAL_DEADLINE, state.terminalReason);
            if (prebuffer) EXPECT_TRUE(source.payloadEntered.load());
            EXPECT_EQ(2u, state.directStepTerminalCount);
            EXPECT_EQ(0u, state.livePlayableCount);
            for (unsigned i = 0; i < 2; ++i) {
                VnActionStepResult step{};
                step.structSize = sizeof(step);
                ASSERT_EQ(VN_OK, Vn_QueryActionStep(firing, i, &step));
                EXPECT_EQ(complete ? VN_ACTION_STEP_SUCCEEDED :
                    stopped ? VN_ACTION_STEP_CANCELLED : VN_ACTION_STEP_FAILED, step.state);
                EXPECT_EQ(i, step.authoredEventIndex);
                EXPECT_EQ((pair == Pair::ResidentFirst) == (i == 0) ? ref.secondSound : kSound, step.targetStableId);
            }
            const auto first = std::find_if(outputLeft.begin(), outputLeft.end(), [](float x) { return x != 0; });
            if (complete) {
                ASSERT_GE(outputLeft.end() - first, static_cast<std::ptrdiff_t>(kFrames));
                if (fixed) EXPECT_EQ(first - outputLeft.begin(), config.scheduleLeadBlocks * 256 + 2400);
                else EXPECT_GE(first - outputLeft.begin(), unblock * 256);
                EXPECT_TRUE(std::all_of(first, first + kFrames, [](float x) { return x == 0.5f; }));
                EXPECT_TRUE(std::all_of(first + kFrames, outputLeft.end(), [](float x) { return x == 0; }));
            } else {
                EXPECT_EQ(outputLeft.end(), first);
            }
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
            ASSERT_EQ(VN_OK, Vn_Term());
            session.Release();
            EXPECT_FALSE(source.openTimedOut.load());
            EXPECT_FALSE(source.openedOnCaller.load());
            EXPECT_EQ(1u, source.opens);
            EXPECT_EQ(1u, source.releases.load());
            EXPECT_EQ(1u, source.rootReleases.load());
        }
    }
}

TEST(CanonicalPackSetActivate, ResolverSwapPreservesOldPackAndReleasesFailedResidentOpen) {
    using namespace packstream;
    const auto pcm = PlanarSignal(0.25f);
    const auto reference = ResidentReference("runtime-media-resolver-swap-reference", pcm);
    LogicalMedia oldRoot, newRoot;
    harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(pcm.data()),
        pcm.size() * sizeof(float)}, oldRoot.bytes));
    newRoot.bytes = oldRoot.bytes;
    {
        EngineSession session(StreamConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto oldDesc = oldRoot.Resolver(), newDesc = newRoot.Resolver();
        newDesc.flags = 1;
        EXPECT_EQ(VN_INVALID_ARG, Vn_SetMediaSourceResolverV1(&newDesc));
        EXPECT_EQ(0u, newRoot.rootReleases.load());
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&oldDesc));
        PathSet set("runtime-media-resolver-swap");
        RuntimeMediaReferenceFixture ref{oldRoot.id, true, true, oldRoot.bytes};
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 1, true, pcm,
            0, false, 0, nullptr, 0, 0.0f, &ref)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        newDesc.flags = 0;
        ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&newDesc));
        EXPECT_EQ(0u, oldRoot.rootReleases.load());
        ExpectSameAudible(reference, PostAndCapture(session.Engine(), kBlocks), kFrames);
        EXPECT_EQ(1u, oldRoot.opens);
        EXPECT_EQ(0u, newRoot.opens);

        ref.streamed = false;
        ASSERT_TRUE(harkentest::WriteBytes(set.content, BuildSoundContent(PathSet::ContentId(), 2, false, pcm,
            0, false, 0, nullptr, 0, 0.0f, &ref)));
        newRoot.bytes.back() ^= 1;
        auto failed = report;
        EXPECT_EQ(VN_BAD_STREAM_FILE, Activate(set.members, failed, 1));
        EXPECT_TRUE(newRoot.ReleasedOffTheCallingThread());
        ExpectSameAudible(reference, PostAndCapture(session.Engine(), kBlocks), kFrames);
        newRoot.bytes.back() ^= 1;
        ASSERT_EQ(VN_OK, Activate(set.members, report, 1));
        ExpectSameAudible(reference, PostAndCapture(session.Engine(), kBlocks), kFrames);
    }
    EXPECT_EQ(1u, oldRoot.rootReleases.load());
    EXPECT_EQ(1u, newRoot.rootReleases.load());
    EXPECT_EQ(oldRoot.opens, oldRoot.releases.load());
    EXPECT_EQ(2u, newRoot.opens);
    EXPECT_EQ(newRoot.opens, newRoot.releases.load());
}

enum class SlowRead {
    Open, Prebuffer, TwoOpens, RelativeOpen, RelativePrebuffer, StopOpen, StopPrebuffer,
    FirstInGroup, LastInGroup, PrebufferInGroup, BusyThenBlockedInGroup, TwoBoundaries,
    LateHeader, BlockedEarlier, TwoPrebuffers, StopThirdOpen,
};

void CheckIndependentSoundDuringOpen(bool streamed, bool readyFirst, int offsetMs, SlowRead stage = SlowRead::Open) {
    using namespace packstream;
    SCOPED_TRACE(::testing::Message() << streamed << "/" << readyFirst << "/" << offsetMs << "/" << int(stage));
    const bool stopThird = stage == SlowRead::StopThirdOpen;
    const unsigned count = stage == SlowRead::TwoOpens || stage == SlowRead::TwoPrebuffers || stopThird ? 3 : 2;
    const bool lateHeader = stage == SlowRead::LateHeader;
    const bool paced = lateHeader || stage == SlowRead::BlockedEarlier;
    const int delayMs = paced ? 50 : 1000;
    const bool relative = stage == SlowRead::RelativeOpen || stage == SlowRead::RelativePrebuffer;
    const bool twoBoundaries = stage == SlowRead::TwoBoundaries;
    const bool grouped = twoBoundaries || stage == SlowRead::FirstInGroup || stage == SlowRead::LastInGroup ||
        stage == SlowRead::PrebufferInGroup || stage == SlowRead::BusyThenBlockedInGroup;
    const bool prebuffer = stage == SlowRead::Prebuffer || stage == SlowRead::TwoPrebuffers ||
        stage == SlowRead::RelativePrebuffer ||
        stage == SlowRead::PrebufferInGroup || stage == SlowRead::StopPrebuffer;
    const auto slow = stage == SlowRead::LastInGroup ? 2u : 0u;
    const bool stop = relative || stage == SlowRead::StopOpen || stage == SlowRead::StopPrebuffer;
    LogicalMedia media[3];
    VnMediaSourceResolverV1 resolver{sizeof(resolver), 0, media,
        +[](void* context, VnObjectId id, const char* language, VnByteSourceDescV1* out) {
            auto* sources = static_cast<LogicalMedia*>(context);
            return LogicalMedia::Resolve(&sources[id == sources[0].id ? 0 : id == sources[1].id ? 1 : 2],
                                         id, language, out);
        }, +[](void*) {}};
    MemoryByteSource init, content[3];
    init.bytes = Build(true, PackId("Init"));
    auto initDesc = init.Desc();
    VnByteSourceDescV1 descriptions[3]{};
    VnObjectId actions[3]{};
    std::vector<VnCanonicalPackSetMemberV2> members{ByteSourceMember(PackId("Init"), true, &initDesc)};
    const harken::RuntimeMediaInfo info{48000, 2, HK_PACK_SAMPLE_FORMAT_F32_PLANAR, kFrames};
    for (unsigned i = 0; i < count; ++i) {
        const bool ready = i == 1;
        actions[i] = harkentest::ObjectId(harkentest::packfoundation::kActionBase + i);
        const auto pack = PackId("action_" + harken::ObjectIdString(actions[i]));
        media[i].id = harkentest::ObjectId(8391 + i);
        media[i].blockReads.store(stopThird || (!lateHeader && !ready && !prebuffer && (!grouped || i == slow)));
        media[i].blockOpen.store(lateHeader && !ready);
        const std::vector<float> samples(kFrames * 2, ready ? -0.125f : 0.25f);
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(samples.data()),
            samples.size() * sizeof(float)}, media[i].bytes));
        const bool stream = !ready || streamed;
        if (!ready && prebuffer) {
            media[i].payloadStart = harken::LoadLE64(media[i].bytes.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
            media[i].holdPayload.store(true);
        }
        RuntimeMediaReferenceFixture ref{media[i].id, stream, stream, media[i].bytes};
        if (grouped && !ready) {
            media[2].id = harkentest::ObjectId(8393);
            media[2].bytes = media[0].bytes;
            media[2].blockReads.store(slow == 2 || twoBoundaries);
            if (twoBoundaries) ref.nextPairDelayNs = 1025000000ull;
            media[0].busyOnce = stage == SlowRead::BusyThenBlockedInGroup;
            ref.pair = RuntimeMediaReferenceFixture::Pair::Streams;
            ref.secondExternalMediaId = media[2].id;
            ref.secondSound = harkentest::ObjectId(8302);
            ref.secondAction = harkentest::ObjectId(harkentest::packfoundation::kActionBase + 2);
        }
        if (ready || !relative) ref.delayNs = (delayMs + (ready ? offsetMs : 0)) * 1000000ull;
        content[i].bytes = harkentest::packsound::BuildSoundContent(project, actions[i],
            harkentest::ObjectId(8300 + i), PackId("Init"), pack,
            1, stream, samples, 0, false, 0, nullptr, 0, 0.0f, &ref, grouped && ready ? 2u : i);
        descriptions[i] = content[i].Desc();
        members.push_back(ByteSourceMember(pack, false, &descriptions[i]));
    }
    std::sort(members.begin() + 1, members.end(), [](const auto& a, const auto& b) {
        return a.source.packStableId < b.source.packStableId;
    });
    auto config = StreamConfig();
    config.deviceMode = VN_DEVICE_HOST;
    config.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    config.scheduleHorizonFrames = 32768;
    config.scheduleLeadBlocks = 4;
    if (stopThird) config.maxStreams = count;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    ASSERT_EQ(VN_OK, Vn_SetMediaSourceResolverV1(&resolver));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    // Reproduce a short burst without relying on OS scheduling of the control thread.
    std::optional<harken::detail::TimelineControlScope> gate;
    if (paced) gate.emplace();
    VnActionFiringHandle firings[3]{};
    VnPostActionDesc post{sizeof(post)};
    for (const unsigned i : {unsigned(readyFirst), 2u, unsigned(!readyFirst)}) {
        if (i >= count) continue;
        post.actionId = actions[i];
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firings[i]));
    }
    std::array<float, 512> output{};
    if (paced) ASSERT_EQ(VN_OK, Vn_Update());
    int first = -1;
    for (int block = 0; block < 250; ++block) {
        if (stopThird && block == 120) {
            for (const auto& source : media) ASSERT_TRUE(source.enteredRead.load());
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(firings[1], 0));
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!media[1].sawCancellation.load() && std::chrono::steady_clock::now() < limit) {
                ASSERT_EQ(VN_OK, Vn_Update());
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            EXPECT_TRUE(media[1].sawCancellation.load());
            EXPECT_FALSE(media[0].sawCancellation.load());
            EXPECT_FALSE(media[2].sawCancellation.load());
            ASSERT_EQ(VN_OK, Vn_Term());
            session.Release();
            for (const auto& source : media) EXPECT_TRUE(source.sawCancellation.load());
            return;
        }
        if (stop && block == (relative ? 215 : 105)) {
            EXPECT_TRUE(prebuffer ? media[0].payloadEntered.load() : media[0].enteredRead.load());
            ASSERT_EQ(VN_OK, Vn_StopActionFiring(firings[0], 0));
        }
        ASSERT_EQ(VN_OK, Vn_RenderHostOutput(output.data(), 256, 2));
        if (grouped) ASSERT_LE(*std::max_element(output.begin(), output.end()), 0.0f);
        if (first < 0) {
            const auto sample = std::find_if(output.begin(), output.end(), [](float v) { return v != 0.0f; });
            if (sample != output.end()) {
                first = block * 256 + static_cast<int>(sample - output.begin()) / 2;
                EXPECT_LT(*sample, 0.0f);
            }
        }
        if (paced && block < 18) {
            const auto rendered = block + 1;
            // A starts on page 13. Its header can become available with only
            // one block left, or A can expire ahead of B on page 16.
            if (lateHeader && rendered == 12) {
                media[0].blockOpen.store(false);
                auto& engine = *harken::detail::EngineForCurrentOperation();
                auto* worker = harken::detail::TimelineWorkerFor(engine);
                ASSERT_NE(nullptr, worker);
                harken::ActionDeferredRecordToken token{};
                harken::ActionDeferredRecord record{};
                harken::ActionDeferredRecordState state{};
                ASSERT_TRUE(engine.actionDeferredRecords.CaptureAt(0, &token, &record, &state));
                ASSERT_EQ(firings[0], record.firing);
                const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!worker->OpenCompleted(token) && std::chrono::steady_clock::now() < limit)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                ASSERT_TRUE(worker->OpenCompleted(token));
            }
            if (rendered == 3 || rendered == 6 || rendered == 9 || rendered == 12 ||
                (lateHeader && (rendered == 7 || rendered == 8))) {
                harkentest::ElapseHostTime(std::chrono::milliseconds(8), harkentest::TimelineGate::HeldByCaller);
                ASSERT_EQ(VN_OK, Vn_Update());
            }
        } else if (block % 3 == 0) {
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        if (!paced && block >= 60 && block < 225) harkentest::ElapseHostFrames(256);
    }
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(first, static_cast<int>(config.scheduleLeadBlocks * 256) + (delayMs + offsetMs) * 48);
    for (unsigned i = 0; i < count; ++i) {
        VnActionFiringInfo result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firings[i], &result));
        EXPECT_EQ(i == 1 ? VN_ACTION_OUTCOME_SUCCEEDED :
            stop ? VN_ACTION_OUTCOME_CANCELLED : VN_ACTION_OUTCOME_FAILED, result.outcome);
        EXPECT_EQ(i == 1 ? VN_ACTION_TERMINAL_NATURAL :
            stop ? VN_ACTION_TERMINAL_STOP_REQUESTED : VN_ACTION_TERMINAL_DEADLINE, result.terminalReason);
        if (i != 1) {
            auto& blocked = media[grouped ? slow : i];
            if (lateHeader) EXPECT_TRUE(blocked.enteredOpen.load());
            else EXPECT_TRUE(prebuffer ? blocked.payloadEntered.load() : blocked.enteredRead.load());
            if (grouped) {
                EXPECT_EQ(twoBoundaries ? 4u : 2u, result.directStepTerminalCount);
                EXPECT_EQ(0u, result.livePlayableCount);
            }
        }
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firings[i]));
    }
}

TEST(CanonicalPackSetActivate, OneBlockLateHeaderCannotHoldItsReadyPeer) {
    CheckIndependentSoundDuringOpen(false, false, 0, SlowRead::LateHeader);
}

TEST(CanonicalPackSetActivate, ReleasedPageRetainsTheNextIndependentStart) {
    CheckIndependentSoundDuringOpen(false, false, 16, SlowRead::BlockedEarlier);
}

TEST(CanonicalPackSetActivate, SlowMemberOfAGroupDoesNotDelayAnIndependentSound) {
    for (const auto stage : {SlowRead::FirstInGroup, SlowRead::LastInGroup, SlowRead::PrebufferInGroup,
                             SlowRead::BusyThenBlockedInGroup, SlowRead::TwoBoundaries}) {
        for (const bool readyFirst : {false, true}) CheckIndependentSoundDuringOpen(false, readyFirst, 0, stage);
    }
}

TEST(CanonicalPackSetActivate, SlowOpenDoesNotMoveAnotherPacksResidentSound) {
    for (const bool readyFirst : {false, true}) CheckIndependentSoundDuringOpen(false, readyFirst, 0);
    for (const int offsetMs : {-3, -1, 1, 3}) CheckIndependentSoundDuringOpen(false, false, offsetMs);
}

TEST(CanonicalPackSetActivate, SlowOpenDoesNotMoveAnotherPacksStreamedSound) {
    for (const bool readyFirst : {false, true}) CheckIndependentSoundDuringOpen(true, readyFirst, 0);
}

TEST(CanonicalPackSetActivate, SlowPrebufferDoesNotMoveAnotherPacksSound) {
    for (const bool streamed : {false, true}) CheckIndependentSoundDuringOpen(streamed, false, 0, SlowRead::Prebuffer);
}

TEST(CanonicalPackSetActivate, SlowSourceStopDoesNotMoveAnotherPacksSound) {
    for (auto stage : {SlowRead::StopOpen, SlowRead::StopPrebuffer})
        CheckIndependentSoundDuringOpen(false, false, 0, stage);
}

TEST(CanonicalPackSetActivate, SlowOpensOnOnePageDoNotMoveAnotherPacksSound) {
    CheckIndependentSoundDuringOpen(false, false, 0, SlowRead::TwoOpens);
}

TEST(CanonicalPackSetActivate, TwoBlockedReadersLeaveTheThirdStreamItsOriginalStart) {
    for (const auto stage : {SlowRead::TwoOpens, SlowRead::TwoPrebuffers})
        for (const bool readyFirst : {false, true})
            CheckIndependentSoundDuringOpen(true, readyFirst, 0, stage);
}

TEST(CanonicalPackSetActivate, ThreeBlockedOpenReadersCancelIndependentlyAndDrainAtTerm) {
    CheckIndependentSoundDuringOpen(true, false, 0, SlowRead::StopThirdOpen);
}

TEST(CanonicalPackSetActivate, SlowRelativeSourceDoesNotMoveAnotherPacksTimedSound) {
    CheckIndependentSoundDuringOpen(false, false, 0, SlowRead::RelativeOpen);
    CheckIndependentSoundDuringOpen(false, true, 0, SlowRead::RelativePrebuffer);
}

void CheckCapturedRuntimeMediaPlayback(bool external) {
    using namespace packstream;
    const auto pcm = PlanarSignal(0.5f);
    const auto reference = ResidentReference("runtime-media-stream-trace-reference", pcm);
    harken::RuntimeMediaInfo info{};
    info.sampleRate = 48000;
    info.channelCount = 2;
    info.frameCount = kFrames;
    info.sampleFormat = HK_PACK_SAMPLE_FORMAT_F32_PLANAR;
    std::vector<std::uint8_t> runtimeMedia;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(pcm.data()),
                                                 pcm.size() * sizeof(float)}, runtimeMedia));
    const auto changed = PlanarSignal(-0.25f);
    const auto changedReference = ResidentReference("runtime-media-stream-trace-changed", changed);
    std::vector<std::uint8_t> different;
    ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, {reinterpret_cast<const std::uint8_t*>(changed.data()),
                                                 changed.size() * sizeof(float)}, different));
    for (bool callback : {false, true}) {
        SCOPED_TRACE(callback);
        const bool reopen = external && callback;
        const RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8311), external, !external || callback, runtimeMedia};
        PathSet set(external ? (callback ? "runtime-media-trace-external-stream" : "runtime-media-trace-external-resident") :
                               (callback ? "runtime-media-trace-read-at" : "runtime-media-trace-path"));
        const auto externalFile = set.directory / (harken::ObjectIdString(ref.mediaId) + ".smf");
        const auto trace = set.directory / "stream.vtrc";
        MemoryByteSource source;
        {
            source.bytes = BuildSoundContent(PathSet::ContentId(), 1, false, pcm, 0, false, 0, nullptr, 0, 0, &ref);
            auto config = StreamConfig();
            if (!external) {
                config.maxPackDecodeStagingBytes = 65536;
                ASSERT_GT(source.bytes.size(), config.maxPackDecodeStagingBytes);
                source.payloadStart = source.bytes.size() - runtimeMedia.size() +
                    harken::LoadLE64(runtimeMedia.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
                source.maxRead = 256;
            }
            const auto desc = source.Desc();
            if (callback) set.members[1] = ByteSourceMember(PathSet::ContentId(), false, &desc);
            else ASSERT_TRUE(harkentest::WriteBytes(set.content, source.bytes));
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            if (external) {
                ASSERT_TRUE(harkentest::WriteBytes(externalFile, reopen ? different : runtimeMedia));
                ASSERT_EQ(VN_OK, Vn_SetMediaRoot(set.directory.string().c_str()));
            }
            ASSERT_EQ(VN_OK, Vn_TraceStart(trace.string().c_str()));
            VnCanonicalPackSetActivationReportV1 report{};
            if (callback && !external) {
                source.fail = true;
                ASSERT_EQ(VN_BAD_PACK, Activate(set.members, report));
                ASSERT_EQ(0u, source.releases.load());
                source.fail = false;
            }
            if (external && !callback) {
                ASSERT_TRUE(std::filesystem::remove(externalFile));
                ASSERT_EQ(VN_CONTENT_NOT_LOADED, Activate(set.members, report));
                ASSERT_TRUE(harkentest::WriteBytes(externalFile, {}));
                ASSERT_EQ(VN_BAD_STREAM_FILE, Activate(set.members, report));
                ASSERT_TRUE(harkentest::WriteBytes(externalFile, runtimeMedia));
            }
            ASSERT_EQ(VN_OK, Activate(set.members, report));
            if (callback && !external) EXPECT_EQ(0u, source.payloadBytesRead.load());
            if (reopen) ASSERT_TRUE(harkentest::WriteBytes(externalFile, runtimeMedia));
            ExpectSameAudible(reference, PostAndCapture(session.Engine(), kBlocks), kFrames);
            if (reopen) {
                ASSERT_TRUE(harkentest::WriteBytes(externalFile, different));
                ExpectSameAudible(changedReference, PostAndCapture(session.Engine(), kBlocks), kFrames);
                // Leave one external stream open when the session ends the recording.
                VnPostActionDesc post{};
                post.structSize = sizeof(post);
                post.actionId = action;
                VnActionFiringHandle firing{};
                ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
                ASSERT_EQ(VN_OK, Vn_Update());
                ASSERT_EQ(VN_OK, session.Engine()->streams.SyncServe());
            } else {
                ASSERT_EQ(VN_OK, Vn_TraceStop());
            }
        }
        ASSERT_TRUE(std::filesystem::remove(set.init));
        if (callback) EXPECT_TRUE(source.ReleasedOffTheCallingThread());
        else ASSERT_TRUE(std::filesystem::remove(set.content));
        if (external) ASSERT_TRUE(std::filesystem::remove(externalFile));
        std::string output;
        const auto raw = set.directory / "replay.f32";
        ASSERT_EQ(0, ReplayV2ActivationTrace(trace, output, raw)) << output;
        std::ifstream capture(raw, std::ios::binary);
        ASSERT_TRUE(capture);
        harkentest::Capture replay;
        std::array<float, 2> frame{};
        while (capture.read(reinterpret_cast<char*>(frame.data()), sizeof(frame))) {
            replay.left.push_back(frame[0]);
            replay.right.push_back(frame[1]);
        }
        ASSERT_TRUE(capture.eof());
        ExpectSameAudible(reference, replay, kFrames);
        if (reopen) {
            const auto firstPlayback = kBlocks * 256u;
            ASSERT_GE(replay.left.size(), firstPlayback + kFrames);
            replay.left.erase(replay.left.begin(), replay.left.begin() + firstPlayback);
            replay.right.erase(replay.right.begin(), replay.right.begin() + firstPlayback);
            ExpectSameAudible(changedReference, replay, kFrames);
        }
    }
}

TEST(CanonicalPackSetActivate, TraceReplaysEmbeddedRuntimeMediaStreamAfterFileOrCallbackIsGone) {
    CheckCapturedRuntimeMediaPlayback(false);
}

TEST(CanonicalPackSetActivate, TraceReplaysExternalResidentAndStreamedRuntimeMediaAfterReplacement) {
    CheckCapturedRuntimeMediaPlayback(true);
}

TEST(CanonicalPackSetActivate, EmbeddedStreamReadsNoRuntimeMediaPayloadUntilActionPlayback) {
    using namespace packstream;
    const auto fixture = harken::test::MakeVorbisFixture(2, false, 0, 0, HK_PACK_VORBIS_SEEK_GRAIN, true);
    const auto frames = fixture.reference.size() / 2;
    std::vector<float> pcm(2 * frames);
    for (std::size_t i = 0; i < frames; ++i) {
        pcm[i] = fixture.reference[2*i];
        pcm[i + frames] = fixture.reference[2*i + 1];
    }
    const auto pcmBytes = std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(pcm.data()),
        pcm.size() * sizeof(float));
    for (bool vorbis : {false, true}) {
        SCOPED_TRACE(vorbis);
        MemoryByteSource init, content;
        init.bytes = Build(true, PackId("Init"));
        harken::RuntimeMediaInfo info{48000, 2, vorbis ? HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT :
            HK_PACK_SAMPLE_FORMAT_F32_PLANAR, frames};
        std::vector<std::uint8_t> runtimeMedia;
        ASSERT_EQ(VN_OK, harken::BuildRuntimeMedia(info, vorbis ? std::span<const std::uint8_t>(fixture.media) : pcmBytes, runtimeMedia));
        RuntimeMediaReferenceFixture ref{harkentest::ObjectId(8391), false, true, runtimeMedia};
        content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, pcm, 0, false, 0, nullptr, 0, 0.0f, &ref);
        ASSERT_GE(content.bytes.size(), runtimeMedia.size());
        ASSERT_TRUE(std::equal(runtimeMedia.rbegin(), runtimeMedia.rend(), content.bytes.rbegin()));
        content.payloadStart = content.bytes.size() - runtimeMedia.size() +
            harken::LoadLE64(runtimeMedia.data() + offsetof(HkRuntimeMediaHeader, payloadOffset));
        const auto initDesc = init.Desc();
        const auto contentDesc = content.Desc();
        std::vector<VnCanonicalPackSetMemberV2> members = {
            ByteSourceMember(PackId("Init"), true, &initDesc),
            ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
        EngineSession session(StreamConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(members, report));
        ASSERT_EQ(0u, content.payloadBytesRead.load());
        auto capture = PostAndCapture(session.Engine(), static_cast<std::uint32_t>((frames + 255) / 256 + 8));
        EXPECT_GT(content.payloadBytesRead.load(), 0u);
        if (vorbis) {
            // Opening the codec reads the first block for its header and setup.
            // Sequential playback should read each payload block just once more.
            EXPECT_LE(content.payloadBytesRead.load(), content.bytes.size() - content.payloadStart +
                2 * HK_RUNTIME_MEDIA_CHECK_BLOCK_BYTES);
        }
        EXPECT_LT(Audible(capture), capture.left.size());
        auto& engine = *session.Engine();
        const auto media = engine.registry.ReferenceOf(kSound, engine.registry.CookieOf(kSound));
        harken::StreamManager::StreamFacts facts;
        ASSERT_EQ(VN_OK, engine.streams.ResolvePackSource(media.Range(), &facts));
        const auto beforeSeek = content.payloadBytesRead.load();
        content.corruptPayload.store(true);
        std::uint32_t slot = UINT32_MAX;
        harken::StreamRing* ring = nullptr;
        std::uint64_t token = 0;
        EXPECT_NE(VN_OK, engine.streams.PrepareSeekSlot(facts.fileIndex, facts.contentRevision, 117, 1, &slot, &ring, &token));
        EXPECT_GT(content.payloadBytesRead.load(), beforeSeek);
        EXPECT_EQ(nullptr, ring);
    }
}

TEST(CanonicalPackSetActivate, ByteSourceMemberStreamsByOffsetAndReleasesOnce) {
    using namespace packstream;
    const auto samples = PlanarSignal(1.0f);
    const auto resident = ResidentReference("pack-byte-source-resident", samples);
    MemoryByteSource init, content;
    init.bytes = Build(true, PackId("Init"));
    content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, samples);
    auto config = StreamConfig();
    config.maxPackDecodeStagingBytes = content.bytes.size() - 1024;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    const auto initDesc = init.Desc();
    const auto contentDesc = content.Desc();
    std::vector<VnCanonicalPackSetMemberV2> members = {
        ByteSourceMember(PackId("Init"), true, &initDesc),
        ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(members, report));
    EXPECT_TRUE(init.ReleasedOffTheCallingThread());
    EXPECT_EQ(0u, content.releases.load());
    EXPECT_LT(content.largestRead.load(), content.bytes.size());
    {
        const auto reference = engine->registry.ReferenceOf(kSound, engine->registry.CookieOf(kSound));
        ASSERT_TRUE(reference.Valid());
        EXPECT_FALSE(reference.View().Valid());
        ASSERT_NE(nullptr, reference.Range());
        EXPECT_EQ(kFrames, reference.Range()->frameCount);
    }
    const auto streamed = PostAndCapture(engine, kBlocks);
    ExpectSameAudible(resident, streamed, kFrames);

    VnCanonicalPackSetUnloadDescV1 unload{};
    unload.structSize = sizeof(unload);
    unload.expectedInitHandle = report.initHandle;
    unload.baseSetRevision = report.resultSetRevision;
    unload.unloadRevision = report.resultSetRevision + 1;
    ASSERT_EQ(VN_OK, Vn_UnloadCanonicalPackSetV1(&unload));
    for (int pass = 0; pass < 200 && content.releases.load() == 0; ++pass) {
        engine->streams.SyncServe();
        ASSERT_EQ(VN_OK, Vn_Update());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(1u, content.releases.load());
    EXPECT_FALSE(content.releasedOnOwnerThread.load());
    EXPECT_EQ(1u, init.releases.load());
}

TEST(CanonicalPackSetActivate, ByteSourceLoadedAtTermIsReleasedOnceOffTheCallingThread) {
    using namespace packstream;
    MemoryByteSource init, content;
    init.bytes = Build(true, PackId("Init"));
    content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, PlanarSignal(1.0f));
    auto config = StreamConfig();
    config.maxPackDecodeStagingBytes = content.bytes.size() - 1024;
    {
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        const auto initDesc = init.Desc();
        const auto contentDesc = content.Desc();
        std::vector<VnCanonicalPackSetMemberV2> members = {
            ByteSourceMember(PackId("Init"), true, &initDesc),
            ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(members, report));
        EXPECT_EQ(0u, content.releases.load());
        // The session ends here with the pack still loaded.
    }
    EXPECT_EQ(1u, content.releases.load());
    EXPECT_EQ(1u, init.releases.load());
    EXPECT_FALSE(content.releasedOnOwnerThread.load());
    EXPECT_FALSE(init.releasedOnOwnerThread.load());
}

TEST(CanonicalPackSetActivate, ByteSourceAdoptionPrecedesPublicationAndV1ExactRetryOutputs) {
    using namespace packstream;
    using harken::detail::LogicAllocSite;
    MemoryByteSource init, content, retryInit, retryContent;
    init.bytes = Build(true, PackId("Init"));
    content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, PlanarSignal(1.0f));
    auto initDesc = init.Desc(), contentDesc = content.Desc();
    VnCanonicalPackSetMemberV1 members[] = {
        ByteSourceMember(PackId("Init"), true, &initDesc).source,
        ByteSourceMember(PathSet::ContentId(), false, &contentDesc).source};
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& composition = session.Engine()->packComposition;
    VnCanonicalPackSetActivationReportV1 accepted{};
    for (const bool retry : {false, true}) {
        SCOPED_TRACE(retry);
        auto& a = retry ? retryInit : init;
        auto& b = retry ? retryContent : content;
        if (retry) {
            // Stable descriptor addresses are part of the V1 key. Supply fresh leases.
            retryInit.bytes.resize(1);
            retryContent.bytes.resize(1);
            retryInit.fail = retryContent.fail = true;
            initDesc = retryInit.Desc();
            contentDesc = retryContent.Desc();
        }
        const auto previous = composition.PublishedHandle();
        const auto generation = composition.CompositeGeneration();
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        report.initHandle = 991;
        VnCanonicalPackSetMemberResultV1 rows[2]{};
        for (auto& row : rows) {
            row.structSize = sizeof(row);
            row.handle = 992;
        }
        const auto activate = [&] { return harkentest::ActivateCanonicalMembersV1(members, 2, rows, report); };
        // Fail wrapper construction and list growth for both the first and last source.
        for (unsigned fault = 1; fault <= 5; ++fault) {
            SCOPED_TRACE(fault);
            const bool manager = fault == 5;
            harken::detail::ArmLogicAllocFaultForTests(manager ? 1 : fault,
                manager ? LogicAllocSite::StreamStorage : LogicAllocSite::PackStorage);
            const auto result = activate();
            harken::detail::DisarmLogicAllocFaultForTests();
            ASSERT_EQ(manager ? VN_BACKPRESSURE : VN_OUT_OF_MEMORY, result);
            EXPECT_EQ(991u, report.initHandle);
            EXPECT_EQ(992u, rows[0].handle);
            EXPECT_EQ(992u, rows[1].handle);
            EXPECT_EQ(previous.get(), composition.Published());
            EXPECT_EQ(generation, composition.CompositeGeneration());
            EXPECT_EQ(0u, a.releases.load());
            EXPECT_EQ(0u, b.releases.load());
        }
        ASSERT_EQ(VN_OK, activate());
        if (retry) {
            EXPECT_EQ(accepted.initHandle, report.initHandle);
            EXPECT_EQ(accepted.resultSetRevision, report.resultSetRevision);
            EXPECT_EQ(previous.get(), composition.Published());
            EXPECT_EQ(generation, composition.CompositeGeneration());
            EXPECT_TRUE(retryContent.ReleasedOffTheCallingThread());
        } else {
            accepted = report;
        }
        EXPECT_TRUE(a.ReleasedOffTheCallingThread());
    }
    ASSERT_EQ(VN_OK, Vn_Term());
    session.Release();
    EXPECT_TRUE(content.ReleasedOffTheCallingThread());
    EXPECT_EQ(1u, init.releases.load());
    EXPECT_EQ(1u, retryInit.releases.load());
    EXPECT_EQ(1u, retryContent.releases.load());
    EXPECT_EQ(0u, retryInit.attempts.load());
    EXPECT_EQ(0u, retryContent.attempts.load());
}

TEST(CanonicalPackSetActivate, ByteSourceMemberRefusalsLeaveOwnershipWithTheCaller) {
    using namespace packstream;
    MemoryByteSource init, content;
    init.bytes = Build(true, PackId("Init"));
    content.bytes = BuildSoundContent(PathSet::ContentId(), 1, true, PlanarSignal(1.0f));
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    const auto initDesc = init.Desc();
    auto contentDesc = content.Desc();
    const auto members = [&] {
        return std::vector<VnCanonicalPackSetMemberV2>{
            ByteSourceMember(PackId("Init"), true, &initDesc),
            ByteSourceMember(PathSet::ContentId(), false, &contentDesc)};
    };
    VnCanonicalPackSetActivationReportV1 report{};

    auto mixed = members();
    mixed[1].source.flags |= VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
    EXPECT_EQ(VN_INVALID_ARG, Activate(mixed, report));
    auto withPath = members();
    withPath[1].source.utf8Path = "Content.pack";
    EXPECT_EQ(VN_INVALID_ARG, Activate(withPath, report));
    auto noSource = members();
    noSource[1].source.providerUserData = nullptr;
    EXPECT_EQ(VN_INVALID_ARG, Activate(noSource, report));
    contentDesc.byteLength = 0;
    auto empty = members();
    EXPECT_EQ(VN_INVALID_ARG, Activate(empty, report));
    contentDesc = content.Desc();
    contentDesc.release = nullptr;
    auto noRelease = members();
    EXPECT_EQ(VN_INVALID_ARG, Activate(noRelease, report));

    contentDesc = content.Desc();
    content.fail = true;
    auto failing = members();
    EXPECT_NE(VN_OK, Activate(failing, report));
    EXPECT_EQ(0u, init.releases.load());
    EXPECT_EQ(0u, content.releases.load());

    content.fail = false;
    auto good = members();
    ASSERT_EQ(VN_OK, Activate(good, report));
    EXPECT_TRUE(init.ReleasedOffTheCallingThread());
    EXPECT_EQ(0u, content.releases.load());

    MemoryByteSource retryInit, retryContent;
    retryInit.bytes = init.bytes;
    retryContent.bytes = content.bytes;
    const auto retryInitDesc = retryInit.Desc();
    const auto retryContentDesc = retryContent.Desc();
    std::vector<VnCanonicalPackSetMemberV2> retry = {
        ByteSourceMember(PackId("Init"), true, &retryInitDesc),
        ByteSourceMember(PathSet::ContentId(), false, &retryContentDesc)};
    VnCanonicalPackSetActivationReportV1 retryReport{};
    ASSERT_EQ(VN_OK, Activate(retry, retryReport));
    EXPECT_EQ(report.resultSetRevision, retryReport.resultSetRevision);
    EXPECT_TRUE(retryInit.ReleasedOffTheCallingThread());
    EXPECT_TRUE(retryContent.ReleasedOffTheCallingThread());
    EXPECT_EQ(1u, init.releases.load());
    EXPECT_EQ(0u, content.releases.load());
}

TEST(CanonicalPackSetActivate, StreamedPackVoiceKeepsOriginalSourceAcrossNewRevision) {
    using namespace packstream;
    const auto first = PlanarSignal(1.0f), second = PlanarSignal(0.5f);
    const auto firstReference = ResidentReference("pack-stream-replace-ref1", first);
    const auto secondReference = ResidentReference("pack-stream-replace-ref2", second);
    EngineSession session(StreamConfig());
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("pack-stream-replace");
    ASSERT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, true, first)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));

    harkentest::Capture old;
    VnPostActionDesc post{};
    post.structSize = sizeof(post);
    post.actionId = action;
    VnActionFiringHandle firing = 0;
    ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
    PumpFiring(engine, 4, old);
    // The next revision lives at another path and the original file is
    // deleted; the running voice keeps reading its opened source.
    const auto next = (set.directory / "ContentNext.pack").string();
    ASSERT_TRUE(harkentest::WriteBytes(next,
        BuildSoundContent(PathSet::ContentId(), 2, true, second)));
    set.members[1].source.utf8Path = next.c_str();
    ASSERT_EQ(VN_OK, Activate(set.members, report, 1));
    ASSERT_TRUE(std::filesystem::remove(set.content));
    PumpFiring(engine, kBlocks, old);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
    ExpectSameAudible(firstReference, old, kFrames);
    ExpectSameAudible(secondReference, PostAndCapture(engine, kBlocks), kFrames);
}

TEST(CanonicalPackSetActivate, StreamedPackChangedBytesNeverReachOutput) {
    using namespace packstream;
    const auto samples = PlanarSignal(1.0f);
    const auto reference = ResidentReference("pack-stream-corrupt-ref", samples);
    auto config = StreamConfig();
    // A ring shorter than one chunk keeps the changed final chunk outside the
    // start preparation, so verified material is published first.
    config.streamRingFrames = 1024;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto* engine = session.Engine();
    PathSet set("pack-stream-corrupt");
    ASSERT_TRUE(harkentest::WriteBytes(set.content,
        BuildSoundContent(PathSet::ContentId(), 1, true, samples)));
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, Activate(set.members, report));
    {
        // The media blob is the file tail; change the last right-channel frame.
        std::fstream file(set.content, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(-static_cast<std::streamoff>(sizeof(float)), std::ios::end);
        const float changed = 0.75f;
        file.write(reinterpret_cast<const char*>(&changed), sizeof(changed));
        ASSERT_TRUE(file.good());
    }
    const auto streamed = PostAndCapture(engine, kBlocks);
    const auto second = Audible(streamed);
    const std::uint64_t verified = 2 * harken::kPackMediaRangeChunkFrames;
    ExpectSameAudible(reference, streamed, verified - 256);
    for (std::uint64_t i = second + verified; i < streamed.left.size(); ++i) {
        ASSERT_EQ(0.0f, streamed.left[i]) << i;
        ASSERT_EQ(0.0f, streamed.right[i]) << i;
    }
}


TEST(CanonicalPackSetActivate, StreamedPackRebuiltInPlaceActivatesNextRevision) {
    using namespace packstream;
    const auto first = PlanarSignal(1.0f), second = PlanarSignal(0.5f);
    const auto secondReference = ResidentReference("pack-stream-inplace-ref", second);
    const auto firstReference = ResidentReference("pack-stream-inplace-ref1", first);
    struct Case { bool nextStreamed; bool sameSamplesMoved; };
    for (const auto rebuilt : {Case{true, false}, Case{false, false}, Case{true, true}}) {
        SCOPED_TRACE(rebuilt.nextStreamed);
        SCOPED_TRACE(rebuilt.sameSamplesMoved);
        EngineSession session(StreamConfig());
        ASSERT_EQ(VN_OK, session.InitResult());
        auto* engine = session.Engine();
        PathSet set("pack-stream-inplace");
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 1, true, first)));
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, Activate(set.members, report));
        // The published range still reads this path through its open source.
        // With the same samples at a new offset, comparing against it must
        // read the rewritten bytes, which no longer match its checksums.
        const auto& next = rebuilt.sameSamplesMoved ? first : second;
        ASSERT_TRUE(harkentest::WriteBytes(set.content,
            BuildSoundContent(PathSet::ContentId(), 2, rebuilt.nextStreamed, next, 0,
                              rebuilt.sameSamplesMoved)));
        ASSERT_EQ(VN_OK, Activate(set.members, report, 1));
        EXPECT_EQ(!rebuilt.nextStreamed, engine->registry.Lookup(kSound).Valid());
        ExpectSameAudible(rebuilt.sameSamplesMoved ? firstReference : secondReference,
                          PostAndCapture(engine, kBlocks), kFrames);
    }
}


} // namespace

TEST(CanonicalPackSetActivate, LargeInitProjects257VariablesAndUses65thAttenuation) {
    using namespace harken;
    using namespace harkentest::packfoundation;
    const auto initId = v2activation::PackId("Init");
    std::vector<VariableDefinitionV1> variables;
    for (unsigned i = 0; i < 257; ++i)
        variables.push_back(harkentest::MakeVariableDefinition(harkentest::ObjectId(10000+i), VariableKindV1::Smooth, 0, 8, 2));
    ContainerWorldInstallViewV1 world{};
    world.identity.projectId = v2activation::project;
    world.variables = variables.data();
    world.variableCount = variables.size();
    world.capacity.maxVariableDefinitions = variables.size();
    world.identity.capabilityMask = kWorldCapabilityVariableDefinitions;
    world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV4(world);
    std::vector<std::uint8_t> body;
    ASSERT_TRUE(EncodeCurrentWorldShippingBody(world, body));
    const auto bus = DefaultRuntimeBusFixture();
    PackCanonicalPartitionHeader header{};
    header.headerBytes = kPackBytes<HkPackCanonicalPartitionHeader>;
    header.bodyVintage = kCanonicalDefinitionPartitionBodyVintage;
    header.bodyBytes = body.size();
    header.bodyChecksum = Fnv1a64(body.data(), body.size());
    header.packStableId = initId;
    header.partitionRevision = 1;
    header.ownedDefinitionCount = variables.size();
    ApplyCanonicalBusTriple(&header, bus.triple);
    std::vector<std::uint8_t> partition(header.headerBytes + body.size());
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    header.headerChecksum = Fnv1a64(partition.data(), offsetof(HkPackCanonicalPartitionHeader, headerChecksum));
    SerializePackRow<HkPackCanonicalPartitionHeader>(header, partition.data());
    std::memcpy(partition.data() + header.headerBytes, body.data(), body.size());
    ImageBuilder builder(HK_PACK_KIND_INIT);
    builder.AddEntry(HK_PACK_ENTRY_KIND_PACK_REQUIREMENT_BLOCK, initId,
        RequirementPayload(initId, 1, 1, variables.size(), body.size(), bus.triple));
    builder.AddEntry(HK_PACK_ENTRY_KIND_CANONICAL_DEFINITION_PARTITION, initId, std::move(partition));
    builder.AddEntry(HK_PACK_ENTRY_KIND_BUS_DEFINITION_SNAPSHOT, 1, bus.snapshot);
    auto desc = harkentest::MakeAttenuationDesc(1, 10);
    desc.proximityFrequency = 250;
    for (unsigned i = 0; i < 65; ++i) {
        std::vector<std::uint8_t> payload(kPackBytes<HkPackAttenuation>);
        SerializePackRow<HkPackAttenuation>(desc, payload.data());
        builder.AddEntry(HK_PACK_ENTRY_KIND_ATTENUATION, harkentest::ObjectId(1000+i), std::move(payload), HK_PACK_ATTENUATION_VINTAGE);
    }
    layerpack::AddPolicy(builder, variables, 3);
    v2activation::Provider provider{builder.Build()};
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = initId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
    member.providerUserData = &provider;
    member.provide = v2activation::Provider::Read;
    member.release = v2activation::Provider::Release;
    const auto atten = harkentest::ObjectId(1064);
    v2activation::Provider content{v2activation::BuildPreview(false, false, atten, world.capacity)};
    auto contentMember = member;
    contentMember.packStableId = v2activation::PackId("action_" + ObjectIdString(v2activation::action));
    contentMember.packKind = VN_CANONICAL_PACK_SET_MEMBER_CONTENT;
    contentMember.providerUserData = &content;
    const std::array members{member, contentMember};
    {
        EngineSession session(CanonicalActivationConfig(2, 256, 48000));
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetMemberResultV1 rows[2]{};
        for (auto& row : rows) row.structSize = sizeof(row);
        VnCanonicalPackSetActivationReportV1 report{};
        report.structSize = sizeof(report);
        report.activationGeneration = UINT64_MAX;
        rows[0].handle = UINT64_MAX;
        rows[1].handle = UINT64_MAX;
        unsigned char originalReport[sizeof(report)], originalRows[sizeof(rows)];
        std::memcpy(originalReport, &report, sizeof(report));
        std::memcpy(originalRows, rows, sizeof(rows));
        for (unsigned nth : {1u, 2u}) {
            harken::detail::ArmLogicAllocFaultForTests(nth, harken::detail::LogicAllocSite::VariableValueStorage);
            const auto result = harkentest::ActivateCanonicalMembersV1(members.data(), members.size(), rows, report);
            harken::detail::DisarmLogicAllocFaultForTests();
            EXPECT_EQ(VN_OUT_OF_MEMORY, result);
            EXPECT_EQ(0, std::memcmp(originalReport, &report, sizeof(report)));
            EXPECT_EQ(0, std::memcmp(originalRows, rows, sizeof(rows)));
            EXPECT_EQ(0u, session.Engine()->variables.DefinitionCount());
            EXPECT_EQ(0u, session.Engine()->spatial.ProfileCount());
        }
        ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(members.data(), members.size(), rows, report));
        auto& e = *session.Engine();
        EXPECT_EQ(257u, e.variables.DefinitionCount());
        EXPECT_EQ(65u, e.packComposition.Published()->attenuationBindings.count);
        ASSERT_EQ(VN_OK, Vn_SetValue(variables.back().variableId, 7));
        harkentest::AdvanceVariableWrite(&e);
        float value = 0;
        ASSERT_TRUE(e.params.ScopedVariableValue(nullptr, 0, variables.back().variableId, &value));
        EXPECT_FLOAT_EQ(7, value);
        const auto generation = e.spatial.CurrentProfileGeneration(atten);
        ASSERT_NE(0u, generation);
        VnPostActionDesc post{};
        post.structSize = sizeof(post);
        post.actionId = v2activation::action;
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&post.emitter));
        ASSERT_EQ(VN_OK, Vn_SetEmitterPosition(post.emitter, {0, 0, -5.5f}));
        VnActionFiringHandle firing = 0;
        const auto baselineBlock = e.mixer.BlocksRendered();
        ASSERT_EQ(VN_OK, Vn_PostAction(&post, &firing));
        for (unsigned i = 0; i < 8; ++i) {
            e.nullBackend.Pump(1);
            ASSERT_EQ(VN_OK, Vn_Update());
        }
        ASSERT_GT(e.mixer.BlocksRendered(), baselineBlock);
        ASSERT_EQ(1u, e.voices.ActiveCount());
        unsigned observed = 0;
        e.ledger.ForEachPlayableOwnedLive([&](VnVoiceHandle render, const VoiceLedger::PlayableParentRef&) {
            Spatializer::SpatialVoiceState state{};
            float distance = 0;
            ASSERT_TRUE(e.spatial.CaptureVoice(render, &state, &distance));
            EXPECT_EQ(atten, state.attenuationId);
            EXPECT_EQ(generation, state.attenuationGeneration);
            EXPECT_NEAR(-6.0206f, distance, 0.0001f);
            ++observed;
        });
        EXPECT_EQ(1u, observed);
    }
    const auto mapRows = 65ull * sizeof(PackAttenuationBindingMapV1::Binding);
    for (const bool hasMemberOperations : {false, true}) {
        for (const auto allowance : {2ull * mapRows, 4ull * mapRows - 1u, 4ull * mapRows}) {
            SCOPED_TRACE(testing::Message() << "hasMemberOperations=" << hasMemberOperations << " rows=" << allowance);
            auto config = CanonicalActivationConfig(2, 256, 48000);
            config.maxPackDecodeStagingBytes = provider.bytes.size() + sizeof(PackAttenuationBindingMapV1)*4 +
                allowance;
            EngineSession session(config);
            ASSERT_EQ(VN_OK, session.InitResult());
            VnCanonicalPackSetMemberResultV1 row{};
            row.structSize = sizeof(row);
            VnCanonicalPackSetActivationReportV1 report{};
            VnResult result;
            allocation_probe::count = 0;
            allocation_probe::bytes = 0;
            allocation_probe::enabled = true;
            if (hasMemberOperations) {
                std::vector<VnCanonicalPackSetMemberV2> named{
                    v2activation::Member(initId, true, &provider)};
                result = v2activation::Activate(named, report);
            } else {
                result = harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report);
            }
            allocation_probe::enabled = false;
            const auto requestedBytes = allocation_probe::bytes;
            const auto allocationCount = allocation_probe::count;
            const auto key = std::string(hasMemberOperations ? "v2_" : "v1_") + std::to_string(allowance);
            RecordProperty(key + "_requested_bytes", std::to_string(requestedBytes));
            RecordProperty(key + "_allocation_count", std::to_string(allocationCount));
            RecordProperty(key + "_budget", std::to_string(config.maxPackDecodeStagingBytes));
            RecordProperty(key + "_result", static_cast<int>(result));
            // Encoded bytes and attenuation maps alone no longer cover decode staging.
            EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, result);
            EXPECT_EQ(0u, session.Engine()->variables.DefinitionCount());
            EXPECT_EQ(0u, session.Engine()->spatial.ProfileCount());
            EXPECT_EQ(nullptr, session.Engine()->packComposition.Published());
            EXPECT_EQ(provider.reads, provider.releases);
        }
        auto config = CanonicalActivationConfig(2, 256, 48000);
        config.maxPackDecodeStagingBytes = 4u * 1024u * 1024u;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        VnCanonicalPackSetActivationReportV1 report{};
        if (hasMemberOperations) {
            std::vector<VnCanonicalPackSetMemberV2> named{
                v2activation::Member(initId, true, &provider)};
            ASSERT_EQ(VN_OK, v2activation::Activate(named, report));
            std::vector<VnCanonicalPackSetMemberV2> kept{
                v2activation::Member(initId, true, nullptr,
                    report.initHandle, VN_PACK_MEMBER_KEEP)};
            ASSERT_EQ(VN_OK, v2activation::Activate(kept, report, report.resultSetRevision));
        } else {
            VnCanonicalPackSetMemberResultV1 row{};
            row.structSize = sizeof(row);
            ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report));
        }
        EXPECT_EQ(257u, session.Engine()->variables.DefinitionCount());
        EXPECT_EQ(65u, session.Engine()->spatial.ProfileCount());
    }
}

namespace buseffectfixture {

constexpr VnBusId busId = VN_OBJECT_ID(0, 2);
constexpr VnObjectId effectId = VN_OBJECT_ID(0, 9401);

std::vector<std::uint8_t> Build(std::uint32_t type, std::initializer_list<float> parameters,
                                bool bypass = false) {
    auto image = harken::NeutralMasterSnapshotImage();
    auto& header = image.busDefinitionSnapshotHeader;
    header.publicationCapabilityVintage = 5;
    header.runtimeCapabilityMask |= (UINT64_C(1) << 19) |
        (UINT64_C(1) << (32 + VN_EFFECT_GAIN)) | (UINT64_C(1) << (32 + VN_EFFECT_LIMITER)) |
        (UINT64_C(1) << (32 + VN_EFFECT_COMPRESSOR));
    header.compileTargetProfileFingerprint = harken::busfingerprint::ProfileFingerprintV1(
        header.profileVintage, header.renderSampleRateHz, header.mixLayout,
        header.deviceLayout, header.runtimeCapabilityMask);
    header.busCount = 2;
    header.downmixCount = 2;
    header.coefficientCount = 128;
    auto bus = image.busDefinitionBusesV2.front();
    bus.busId = busId;
    bus.parentId = VN_BUS_MASTER;
    bus.downmixFirst = 1;
    bus.effectCount = type != harken::kEffectTypeNone ? 1u : 0u;
    image.busDefinitionBusesV2.push_back(bus);
    auto downmix = image.busDefinitionDownmixesV2.front();
    downmix.busId = busId;
    downmix.coefficientFirst = 64;
    image.busDefinitionDownmixesV2.push_back(downmix);
    image.busDefinitionCoefficients.resize(128);
    harken::DefaultDownmixMatrix(VN_CHANNEL_LAYOUT_STEREO, VN_CHANNEL_LAYOUT_STEREO,
        image.busDefinitionCoefficients.data() + 64);
    if (type != harken::kEffectTypeNone) {
        harken::PackBusDefinitionEffect effect{};
        effect.busId = busId;
        effect.effectId = effectId;
        effect.effectType = type;
        effect.descriptorVintage = harken::FindPackEffectSchemaByType(type)->descriptorVintage;
        effect.flags = bypass ? 1u : 0u;
        effect.parameterCount = static_cast<std::uint32_t>(parameters.size());
        image.busDefinitionEffects.push_back(effect);
        for (float value : parameters)
            image.busDefinitionEffectParameters.push_back({
                static_cast<std::uint32_t>(image.busDefinitionEffectParameters.size()), value});
    }
    header.effectCount = static_cast<std::uint32_t>(image.busDefinitionEffects.size());
    header.effectParameterCount = static_cast<std::uint32_t>(image.busDefinitionEffectParameters.size());
    header.publishedBusFingerprint = harken::CanonicalVolumeBusFingerprint(image,
        image.busDefinitionEffects, image.busDefinitionEffectParameters);
    header.contentGeneration = header.publishedBusFingerprint;
    harkentest::packfoundation::RuntimeBusFixture fixture;
    fixture.buses = {{busId, VN_BUS_MASTER}};
    fixture.triple = harken::SnapshotBusTriple(header);
    fixture.snapshot = harken::EncodeBusDefinitionSnapshotPayload(image);
    return harkentest::BuildMasterOnlyInitBytes(harkentest::packfoundation::kInitPackStableId, fixture);
}

float SettledLevel(harken::Engine& engine) {
    engine.nullBackend.Pump(16);
    EXPECT_EQ(VN_OK, Vn_Update());
    const auto count = engine.nullBackend.BlockFrames() * engine.nullBackend.Channels();
    const auto* block = engine.nullBackend.LastBlock();
    float peak = 0.0f;
    for (std::uint32_t i = 0; i < count; ++i) peak = std::max(peak, std::abs(block[i]));
    EXPECT_GT(peak, 1e-4f);
    return peak;
}

}

TEST(CanonicalPackSetActivate, BusEffectsPreserveAudioAndResourcesAcrossReplacementRollbackAndUnload) {
    using namespace buseffectfixture;
    auto config = CanonicalActivationConfig(2, 256, 48000);
    config.gainEffectPoolCapacity = 1;
    config.limiterEffectPoolCapacity = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-bus-effect-transaction";
    const auto initial = harkentest::ActivateInitBytesV1(directory,
        Build(VN_EFFECT_GAIN, {-6.0f}, true), harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, initial.result);
    const auto bus = engine.buses.FindIndex(busId);
    ASSERT_NE(harken::kInvalidBusIndex, bus);
    const auto first = engine.BusEffectRefs(bus)[0];
    ASSERT_EQ(VN_EFFECT_GAIN, first.type);
    const auto samples = harkentest::MakeDC(48000, 0.8f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    constexpr auto sound = VN_OBJECT_ID(0, 9402);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    play.busId = busId;
    play.loopCount = 0;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    const float dry = SettledLevel(engine);
    const auto replace = [&](const std::vector<std::uint8_t>& bytes) -> VnResult {
        if (!harkentest::WriteBytes(initial.initPath, bytes)) return VN_DEVICE_ERROR;
        const auto* published = engine.packComposition.Published();
        VnCanonicalPackSetMemberV1 member{};
        member.structSize = sizeof(member);
        member.packStableId = harkentest::packfoundation::kInitPackStableId;
        member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
        member.expectedHandle = published->initHandle;
        member.utf8Path = initial.initPath.c_str();
        VnCanonicalPackSetMemberResultV1 row{};
        row.structSize = sizeof(row);
        VnCanonicalPackSetActivationReportV1 report{};
        return harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
            published->initHandle, published->ledger.setRevision);
    };
    ASSERT_EQ(VN_OK, replace(Build(VN_EFFECT_GAIN, {-12.0f})));
    EXPECT_EQ(first.poolIndex, engine.BusEffectRefs(bus)[0].poolIndex);
    EXPECT_EQ(first.generation, engine.BusEffectRefs(bus)[0].generation);
    const float attenuated = SettledLevel(engine);
    EXPECT_NEAR(dry * std::pow(10.0f, -12.0f / 20.0f), attenuated, 2e-3f);
    const auto beforeFailure = engine.packComposition.PublishedHandle();
    const auto commands = engine.commands.FreeSlots();
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto refused = replace(Build(VN_EFFECT_LIMITER, {-18.0f, 50.0f}));
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, refused);
    EXPECT_EQ(beforeFailure.get(), engine.packComposition.Published());
    EXPECT_EQ(commands, engine.commands.FreeSlots());
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    EXPECT_EQ(1u, engine.effectBank.InUseOf(VN_EFFECT_GAIN));
    EXPECT_NEAR(attenuated, SettledLevel(engine), 2e-3f);
    ASSERT_EQ(VN_OK, replace(Build(VN_EFFECT_LIMITER, {-18.0f, 50.0f})));
    const float limited = SettledLevel(engine);
    EXPECT_LT(limited, dry * 0.3f);
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_GAIN));
    EXPECT_EQ(1u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    ASSERT_EQ(VN_OK, replace(Build(harken::kEffectTypeNone, {})));
    EXPECT_NEAR(dry, SettledLevel(engine), 2e-3f);
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    ASSERT_EQ(VN_OK, replace(Build(VN_EFFECT_LIMITER, {-18.0f, 50.0f})));
    EXPECT_NEAR(limited, SettledLevel(engine), 2e-3f);
    const auto beforeUnload = engine.packComposition.PublishedHandle();
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::AfterAllPreparedBeforeCommit);
    const auto unloadRefused = UnloadSet(beforeUnload->initHandle, beforeUnload->ledger.setRevision);
    harken::SetPackStagingFaultForTests(harken::PackStagingFault::None);
    EXPECT_EQ(VN_PACK_RESIDENT_CAPACITY, unloadRefused);
    EXPECT_EQ(beforeUnload.get(), engine.packComposition.Published());
    EXPECT_NEAR(limited, SettledLevel(engine), 2e-3f);
    ASSERT_EQ(VN_OK, UnloadSet(beforeUnload->initHandle, beforeUnload->ledger.setRevision));
    EXPECT_NEAR(dry, SettledLevel(engine), 2e-3f);
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(0u, engine.effectBank.InUseOf(VN_EFFECT_LIMITER));
    EXPECT_EQ(harken::kInvalidBusIndex, engine.buses.FindIndex(busId));
}

TEST(CanonicalPackSetActivate, SleepingBusEffectDiffUsesLogicalIdentityAndFinalBatchReferences) {
    using namespace buseffectfixture;
    using namespace harken;
    for (unsigned change = 0; change != 3; ++change) {
        SCOPED_TRACE(change);
        auto config = CanonicalActivationConfig(2, 256, 48000);
        config.gainEffectPoolCapacity = config.limiterEffectPoolCapacity = 1;
        EngineSession session(config);
        ASSERT_EQ(VN_OK, session.InitResult());
        auto& engine = *session.Engine();
        const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-cold-bus-effect";
        const auto initial = harkentest::ActivateInitBytesV1(directory,
            Build(VN_EFFECT_GAIN, {-6.0f}), harkentest::packfoundation::kInitPackStableId);
        ASSERT_EQ(VN_OK, initial.result);
        engine.nullBackend.Pump(110);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto bus = engine.buses.FindRef(busId);
        ASSERT_NE(engine.buses.PendingSleep(), nullptr);
        engine.nullBackend.Pump(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        engine.nullBackend.Pump(1);
        ASSERT_EQ(VN_OK, Vn_Update());
        ASSERT_FALSE(engine.buses.AcceptedWorkRef(bus).Valid());
        ASSERT_EQ(engine.BusEffectRefs(bus.index)[0].type, kEffectTypeNone);
        ASSERT_EQ(engine.busControl.Effects().Get(bus.index, 0).type, VN_EFFECT_GAIN);
        ASSERT_EQ(engine.effectBank.InUseOf(VN_EFFECT_GAIN), 0u);
        const auto bytes = change == 0 ? Build(VN_EFFECT_GAIN, {-12.0f}) :
            change == 1 ? Build(VN_EFFECT_LIMITER, {-18.0f, 50.0f}) : Build(kEffectTypeNone, {});
        ASSERT_TRUE(harkentest::WriteBytes(initial.initPath, bytes));
        const auto* published = engine.packComposition.Published();
        VnCanonicalPackSetMemberV1 member{};
        member.structSize = sizeof(member);
        member.packStableId = harkentest::packfoundation::kInitPackStableId;
        member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
        member.expectedHandle = published->initHandle;
        member.utf8Path = initial.initPath.c_str();
        VnCanonicalPackSetMemberResultV1 result{};
        result.structSize = sizeof(result);
        VnCanonicalPackSetActivationReportV1 report{};
        ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &result, report,
            published->initHandle, published->ledger.setRevision));
        const auto expectedType = change == 0 ? VN_EFFECT_GAIN : change == 1 ? VN_EFFECT_LIMITER : kEffectTypeNone;
        EXPECT_EQ(engine.busControl.Effects().Get(bus.index, 0).type, expectedType);
        EXPECT_EQ(engine.BusEffectRefs(bus.index)[0].type, expectedType);
        engine.nullBackend.Pump(20);
        ASSERT_EQ(VN_OK, Vn_Update());
        const auto* work = engine.buses.BusState(bus.index);
        ASSERT_NE(work, nullptr);
        EXPECT_EQ(work->fxSlotEffectRef[0].type, expectedType);
        EXPECT_EQ(work->fxSlotEffectRef[0].poolIndex, engine.BusEffectRefs(bus.index)[0].poolIndex);
        EXPECT_EQ(work->fxSlotEffectRef[0].generation, engine.BusEffectRefs(bus.index)[0].generation);
        if (change == 0) {
            const auto* gain = static_cast<const GainState*>(work->fxSlots[0].state);
            EXPECT_TRUE(gain->hasRendered);
            EXPECT_NEAR(gain->gainLinear, std::pow(10.f, -12.f / 20), 1e-6f);
        }
        EXPECT_EQ(engine.effectBank.InUseOf(VN_EFFECT_GAIN), change == 0 ? 1u : 0u);
        EXPECT_EQ(engine.effectBank.InUseOf(VN_EFFECT_LIMITER), change == 1 ? 1u : 0u);
        EXPECT_EQ(engine.buses.ActivityFallbackCount(), 0u);
    }
}

TEST(CanonicalPackSetActivate, RetainedBusEffectAppliesCompleteParameterRevisionToAudio) {
    using namespace buseffectfixture;
    auto config = CanonicalActivationConfig(2, 256, 48000);
    config.compressorEffectPoolCapacity = 1;
    EngineSession session(config);
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-bus-effect-parameters";
    const auto initial = harkentest::ActivateInitBytesV1(directory,
        Build(VN_EFFECT_COMPRESSOR, {-6.0f, 2.0f, 1.0f, 10.0f, 0.0f, 0.0f}, true),
        harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, initial.result);
    const auto bus = engine.buses.FindIndex(busId);
    ASSERT_NE(harken::kInvalidBusIndex, bus);
    const auto retained = engine.BusEffectRefs(bus)[0];
    const auto samples = harkentest::MakeDC(48000, 0.8f);
    const auto pcm = harkentest::MonoDesc(samples, 48000);
    constexpr auto sound = VN_OBJECT_ID(0, 9403);
    ASSERT_EQ(VN_OK, Vn_RegisterPCM(sound, &pcm));
    auto play = harkentest::MakePlayDesc(sound);
    play.busId = busId;
    play.loopCount = 0;
    VnVoiceHandle voice = 0;
    ASSERT_EQ(VN_OK, harkentest::PlayRaw(&play, &voice));
    const float dry = SettledLevel(engine);
    ASSERT_TRUE(harkentest::WriteBytes(initial.initPath,
        Build(VN_EFFECT_COMPRESSOR, {-24.0f, 4.0f, 1.0f, 10.0f, 0.0f, 0.0f})));
    const auto* published = engine.packComposition.Published();
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = published->initHandle;
    member.utf8Path = initial.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    ASSERT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        published->initHandle, published->ledger.setRevision));
    EXPECT_EQ(retained.poolIndex, engine.BusEffectRefs(bus)[0].poolIndex);
    EXPECT_EQ(retained.generation, engine.BusEffectRefs(bus)[0].generation);
    EXPECT_FLOAT_EQ(-24.0f, engine.effectParamTargets.Reduce(
        harken::EffectParamTargetStore::Scope::Bus, bus, 0, 0));
    EXPECT_FLOAT_EQ(4.0f, engine.effectParamTargets.Reduce(
        harken::EffectParamTargetStore::Scope::Bus, bus, 0, 1));
    const float expectedDb = -24.0f + (20.0f * std::log10(dry) + 24.0f) / 4.0f;
    EXPECT_NEAR(std::pow(10.0f, expectedDb / 20.0f), SettledLevel(engine), 0.003f);
}

TEST(CanonicalPackSetActivate, BusEffectTransactionsRefuseForeignEffectsWithoutTakingOwnership) {
    using namespace buseffectfixture;
    EngineSession session(CanonicalActivationConfig(2, 256, 48000));
    ASSERT_EQ(VN_OK, session.InitResult());
    auto& engine = *session.Engine();
    const auto directory = std::filesystem::path(HARKEN_TEMP_DIR) / "canonical-bus-effect-foreign";
    const auto initial = harkentest::ActivateInitBytesV1(directory,
        Build(harken::kEffectTypeNone, {}), harkentest::packfoundation::kInitPackStableId);
    ASSERT_EQ(VN_OK, initial.result);
    VnGainDesc gain{};
    gain.structSize = sizeof(gain);
    gain.effectId = VN_OBJECT_ID(0, 9499);
    gain.gainDb = -6.0f;
    ASSERT_EQ(VN_OK, Vn_SetBusEffect(busId, 0, VN_EFFECT_GAIN,
        reinterpret_cast<const VnEffectDesc*>(&gain)));
    engine.nullBackend.Pump(1);
    const auto bus = engine.buses.FindIndex(busId);
    const auto foreign = engine.BusEffectRefs(bus)[0];
    const auto before = engine.packComposition.PublishedHandle();
    ASSERT_TRUE(harkentest::WriteBytes(initial.initPath, Build(VN_EFFECT_GAIN, {-12.0f})));
    VnCanonicalPackSetMemberV1 member{};
    member.structSize = sizeof(member);
    member.packStableId = harkentest::packfoundation::kInitPackStableId;
    member.packKind = VN_CANONICAL_PACK_SET_MEMBER_INIT;
    member.expectedHandle = initial.initHandle;
    member.utf8Path = initial.initPath.c_str();
    VnCanonicalPackSetMemberResultV1 row{};
    row.structSize = sizeof(row);
    VnCanonicalPackSetActivationReportV1 report{};
    EXPECT_EQ(VN_IN_USE, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        initial.initHandle, initial.report.resultSetRevision));
    EXPECT_EQ(VN_IN_USE, UnloadSet(initial.initHandle, initial.report.resultSetRevision));
    EXPECT_EQ(before.get(), engine.packComposition.Published());
    EXPECT_EQ(foreign.poolIndex, engine.BusEffectRefs(bus)[0].poolIndex);
    EXPECT_EQ(foreign.generation, engine.BusEffectRefs(bus)[0].generation);
    EXPECT_EQ(0u, engine.busControl.Effects().Get(bus, 0).owner);
    ASSERT_EQ(VN_OK, Vn_ClearBusEffect(busId, 0));
    engine.nullBackend.Pump(1);
    ASSERT_EQ(VN_OK, Vn_Update());
    EXPECT_EQ(VN_OK, harkentest::ActivateCanonicalMembersV1(&member, 1, &row, report,
        initial.initHandle, initial.report.resultSetRevision));
}
