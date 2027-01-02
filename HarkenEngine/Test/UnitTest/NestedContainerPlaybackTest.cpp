#include "Common/CompletionProgressTestAccess.h"
#include "Common/ObjectIdTestSupport.h"
#include "Common/TestUtil.h"
#include "harken/core/CurrentWorldArtifact.h"
#include "harken/core/MediaContentRevision.h"
#include "harken/core/detail/CurrentWorldValidation.h"

#include "playback/CompletionRecords.h"

#include <gtest/gtest.h>

#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <thread>
#include <vector>

namespace harken::detail {
void SetSourceAcknowledgedHookForTest(void (*hook)(void*), void* context) noexcept;
}

namespace {
using namespace harken;
using harkentest::ObjectId;
using PropertyKind = playableproperties::ContentPropertyKindV1;

enum class Layer { Sequence, Queue, Match, Blend, Mixed, Draw, Rotation };
using enum Layer;
constexpr auto kStep = ObjectId(61);
constexpr auto kBlend = ObjectId(62);
constexpr auto kInnerStep = ObjectId(63);
constexpr auto kLevel = ObjectId(64);
constexpr auto kLeafStep = ObjectId(65);
constexpr auto kAction = ObjectId(500);
constexpr auto kReset = ObjectId(512);
constexpr std::uint32_t kRate = 48000;

// A mixed layer selects its left child at step 0
// and independently enables its right child above the blend midpoint.
struct NestedWorld {
    static constexpr std::uint32_t kMaxLeaves = 16;
    ContainerWorldInstallViewV1 world{};
    VariableDefinitionV1 variables[5]{};
    PlayablePropertyProgramViewV1 properties[2 * kMaxLeaves - 1]{};
    PlayableOccurrencePropertyViewV1 occurrences[2 * (kMaxLeaves - 1)]{};
    ContainerProgramViewV3 nodes[kMaxLeaves - 1]{};
    std::optional<Layer> nodeLayers[kMaxLeaves - 1]{};
    ContainerChildProgramViewV2 children[kMaxLeaves - 1][4]{};
    GridAxisV1 step{0, 0, kStep}, blend{0, 0, kBlend}, innerStep{0, 0, kInnerStep};
    GridAxisV1 leafStep{0, 0, kLeafStep};
    DiscreteGridCellV1 exact[2]{{DiscreteCellKindV1::Exact, 0}, {DiscreteCellKindV1::Exact, 1}};
    ContinuousGridCellV1 intervals[2]{};
    DiscreteGridRowViewV1 matches[kMaxLeaves - 1][2]{};
    ContinuousGridRowViewV1 blends[kMaxLeaves - 1][2]{};
    ActionStepProgramViewV1 play{};
    ActionStepProgramViewV1 reset{};
    ActionProgramViewV1 actions[2]{};
    std::optional<std::uint32_t> resetNode;
    std::uint32_t rootWidth = 2;
    std::uint32_t leafWidth = 2;
    std::uint32_t leaves = 0;
    std::uint32_t clipFrames = 0;
    std::uint32_t queueCycles = 1;
    std::uint32_t leafFrames[kMaxLeaves]{};
    std::int64_t delayNs = 0;

    std::uint32_t Duration(std::uint32_t leaf) const {
        return leafFrames[leaf] == 0 ? clipFrames : leafFrames[leaf];
    }

    static float Signal(std::uint32_t leaf) {
        // Separate the voice count from the bit mask of active leaves.
        return 1.0f / 8 + static_cast<float>(1u << leaf) / 524288;
    }

    static PlayablePropertyPayloadViewV1 Defaults() {
        PlayablePropertyPayloadViewV1 result{};
        result.values[3].bits = 1;
        result.values[11].bits = result.values[16].bits = std::bit_cast<std::uint32_t>(1.f);
        return result;
    }

    void Build(std::initializer_list<Layer> layers, bool live, bool separateSteps) {
        ASSERT_GE(layers.size(), 1u);
        ASSERT_LE(layers.size(), 4u);
        if (clipFrames == 0) clipFrames = live ? kRate : 1024u;
        ASSERT_GE(rootWidth, 2u);
        ASSERT_LE(rootWidth, std::size(children[0]));
        ASSERT_GE(leafWidth, 2u);
        ASSERT_LE(leafWidth, std::size(children[0]));
        struct Position { std::uint32_t parent, depth; } positions[kMaxLeaves - 1]{};
        world.containerCount = 1;
        leaves = 0;
        for (std::uint32_t i = 0; i < world.containerCount; ++i) {
            const auto depth = positions[i].depth;
            if (depth + 1 == layers.size()) {
                nodes[i].childCount = leafWidth;
                leaves += leafWidth;
                continue;
            }
            const auto width = i == 0 ? rootWidth : 2u;
            nodes[i].childCount = width;
            ASSERT_LE(world.containerCount + width, std::size(nodes));
            for (std::uint32_t j = 0; j < width; ++j)
                positions[world.containerCount++] = {i, depth + 1};
        }
        ASSERT_LE(leaves, kMaxLeaves);
        world.sourceBodyVintage = kCurrentWorldBodyVintageV20;
        world.variableCount = 5;
        world.variables = variables;
        for (std::uint32_t i = 0; i < world.variableCount; ++i) {
            auto& variable = variables[i];
            variable.variableId = ObjectId(61 + i);
            variable.kind = i % 2 == 0 ? VariableKindV1::Step : VariableKindV1::Smooth;
            variable.rangeMax = 1;
        }
        intervals[0].kind = intervals[1].kind = ContinuousCellKindV1::Interval;
        intervals[0].lowerInclusive = intervals[0].upperInclusive = intervals[1].upperInclusive = 1;
        intervals[0].upper = intervals[1].lower = .5f;
        intervals[1].upper = 1;
        world.playableProperties = properties;
        world.playablePropertyCount = leaves + world.containerCount;
        for (std::uint32_t i = 0; i < world.playablePropertyCount; ++i) {
            auto& property = properties[i];
            property.stableId = ObjectId(100 + i);
            property.contentPropertyKind = i < leaves ? PropertyKind::Sound : PropertyKind::Container;
            property.compatibilityFingerprint = i + 1;
            property.contentRevision = 1;
            property.routeStableId = VN_BUS_MASTER;
            property.authoredStableOrder = i;
            property.payload = Defaults();
            property.payload.presentMask = kResolvedSectionGroupPropertyMaskV1;
            property.payload.values[6].objectId = VN_BUS_MASTER;
            if (i < leaves) {
                const auto data = harkentest::MakeDC(Duration(i), Signal(i));
                const float* channels[]{data.data()};
                ASSERT_TRUE(ComputeMediaPcmContentRevisionV1(kRate, 1, data.size(), channels, 1,
                    &property.contentRevision));
                const auto pcm = harkentest::MonoDesc(data, kRate);
                ASSERT_EQ(VN_OK, Vn_RegisterPCM(property.stableId, &pcm));
            }
            property.programSemanticFingerprint = ComputePlayablePropertyFingerprintV1(property);
        }

        world.playableOccurrences = occurrences;
        world.playableOccurrenceCount = world.playablePropertyCount - 1;
        world.containers = nodes;
        std::uint32_t edge = 0;
        const auto layerAt = [&](std::uint32_t i) {
            return nodeLayers[i].value_or(layers.begin()[positions[i].depth]);
        };
        for (std::uint32_t i = 0; i < world.containerCount; ++i) {
            const auto layer = layerAt(i);
            const auto& property = properties[leaves + i];
            auto& node = nodes[i];
            node.containerStableId = property.stableId;
            node.programSemanticFingerprint = property.programSemanticFingerprint;
            node.authoredStableOrder = i;
            node.children = children[i];
            if (node.childCount != 2) ASSERT_EQ(Queue, layer);
            node.mode = layer == Queue ? ContainerModeV1::SequenceQueue :
                layer == Sequence ? ContainerModeV1::Sequence :
                layer == Draw || layer == Rotation ? ContainerModeV1::Random : ContainerModeV1::VariableControl;
            if (layer == Rotation) node.randomDiscipline = RandomDisciplineV1::Rotation;
            if (layer == Draw || layer == Rotation) node.avoidLastN = 1;
            if (layer == Queue && queueCycles != 1) {
                node.queueCycle = QueueCycleV1::Loop;
                node.queueCycleCount = queueCycles;
            }
            if (layer == Match || layer == Mixed) {
                const GridAxisV1* choices[]{&step, &innerStep, &leafStep};
                std::uint32_t axis = 0;
                if (separateSteps) {
                    for (auto child = i; child > 0; child = positions[child].parent) {
                        const auto parent = layerAt(positions[child].parent);
                        if (parent == Match || parent == Mixed) ++axis;
                    }
                }
                ASSERT_LT(axis, 3u);
                node.discreteAxes = choices[axis];
                node.discreteAxisCount = 1;
                node.discreteRows = matches[i];
                node.discreteRowCount = layer == Mixed ? 1 : 2;
                if (live) node.discreteTiming = 1;
            }
            if (layer == Blend || layer == Mixed) {
                node.continuousAxes = &blend;
                node.continuousAxisCount = 1;
                node.continuousRows = blends[i];
                node.continuousRowCount = layer == Mixed ? 1 : 2;
                node.maxActiveRows = node.maxLiveRows = node.continuousRowCount;
            }
            if (node.continuousRowCount != 0 || node.discreteTiming == 1) node.evaluationPeriodFrames = 64;
            for (std::uint32_t j = 0; j < node.childCount; ++j) {
                const auto next = edge + 1;
                const bool sound = next >= world.containerCount;
                const auto& childProperty = properties[sound ? next - world.containerCount : leaves + next];
                auto& child = children[i][j];
                child.stableChildOrdinal = 7 + j;
                child.authoredStableOrder = j;
                if (layer == Draw) child.frequencyWeight = 1 + j;
                if (layer == Rotation) child.orderWeight = 1 + j;
                auto& target = child.playable;
                target.kind = sound ? PlayableKindV1::Sound : PlayableKindV1::Container;
                target.stableId = childProperty.stableId;
                target.contentRevision = childProperty.contentRevision;
                target.compatibilityFingerprint = childProperty.compatibilityFingerprint;
                target.expectedProgramSemanticFingerprint = childProperty.programSemanticFingerprint;
                target.routeStableId = VN_BUS_MASTER;
                if (layer == Queue) {
                    child.queueStopPolicy = QueueStopPolicyV1::AdvanceQueue;
                    if (sound) {
                        child.timingHint.kind = ChildTimingHintKindV2::InlineSound;
                        auto& hint = child.timingHint.payload.inlineSound;
                        hint.startOffset = {AuthoredTimeDomainV1::SourceFrames, 0, 1};
                        hint.duration = {AuthoredTimeDomainV1::NaturalMediaEnd, 0, 1};
                    }
                }
                if (node.mode == ContainerModeV1::VariableControl) {
                    matches[i][j] = {j + 1, j, 7 + j, 1, &exact[j]};
                    const auto side = layer == Mixed ? 1u : j;
                    blends[i][j] = {j + 3, j, 7 + side, 1, &intervals[side]};
                }
                auto& occurrence = occurrences[edge++];
                occurrence.parentKind = PropertyKind::Container;
                occurrence.parentStableId = property.stableId;
                occurrence.parentProgramSemanticFingerprint = property.programSemanticFingerprint;
                occurrence.stableOccurrenceOrdinal = child.stableChildOrdinal;
                occurrence.childPlayable = target;
                occurrence.payload = Defaults();
                occurrence.occurrenceSemanticFingerprint = ComputePlayableOccurrenceFingerprintV1(occurrence);
            }
        }

        play.opcode = ActionOpcodeV1::Play;
        play.target.kind = ActionTargetKindV1::Container;
        play.target.stableId = nodes[0].containerStableId;
        play.target.expectedProgramSemanticFingerprint = nodes[0].programSemanticFingerprint;
        play.delay = play.fade = play.cooldown = {AuthoredTimeDomainV1::AbsoluteNanoseconds, 0, 1};
        play.delay.numerator = delayNs;
        auto& action = actions[0];
        action.directFeatureMask = action.transitiveFeatureMask = delayNs == 0 ? 0u : 1u;
        action.actionStableId = kAction;
        action.steps = &play;
        action.stepCount = action.expandedStepOccurrenceCount = action.expandedFiringCount = 1;
        action.programSemanticFingerprint = ComputeActionProgramFingerprintV1(action);
        if (resetNode) {
            ASSERT_LT(*resetNode, world.containerCount);
            reset = play;
            reset.opcode = ActionOpcodeV1::Reset;
            reset.scope = ActionScopeV1::Emitter;
            reset.target.stableId = nodes[*resetNode].containerStableId;
            reset.target.expectedProgramSemanticFingerprint = nodes[*resetNode].programSemanticFingerprint;
            auto& control = actions[1];
            control = action;
            control.actionStableId = kReset;
            control.steps = &reset;
            control.programSemanticFingerprint = ComputeActionProgramFingerprintV1(control);
        }
        world.actionCount = resetNode ? 2u : 1u;
        world.actions = actions;
        world.capacity.maxActionDefinitions = world.capacity.maxActionStepsTotal = world.actionCount;
        world.capacity.maxActionStepsPerDefinition = 1;
        world.capacity.maxActionTriggerDepth = world.capacity.maxActionExpandedWork = 1;
        world.identity.capabilityMask = harken::detail::ComputeCurrentWorldLocalCapabilityMaskV1(world);
        world.identity.runtimeSemanticFingerprint = ComputeCurrentWorldFingerprintV7(world);
        ASSERT_EQ(WorldInstallStatus::Ok, ValidateCurrentWorldV1(world));
    }
};

struct Playback {
    const std::uint32_t frames;
    NestedWorld data;
    harkentest::EngineSession session;
    VnActionFiringHandle firing = 0;
    VnEmitterHandle emitter = 0;
    VnVariableTicketV1 ticket{};
    bool overlapReceipts = false;
    std::uint32_t resetBlock = 0;
    VnResult resetResult = VN_OK;

    explicit Playback(std::uint32_t block = 128)
        : frames(block), session(harkentest::MakeNullConfig(32, block, kRate)) {}

    void Install(std::initializer_list<Layer> layers, bool live = false, bool separateSteps = false) {
        ASSERT_EQ(VN_OK, session.InitResult());
        ASSERT_NO_FATAL_FAILURE(data.Build(layers, live, separateSteps));
        ASSERT_EQ(WorldInstallStatus::Ok, InstallContainerWorldV1(*session.Engine(), data.world).status);
        ASSERT_EQ(VN_OK, Vn_CreateEmitter(&emitter));
    }

    void BindRootGain() {
        constexpr float halfGain = -6.0205999f;
        VnBindingDesc binding{};
        binding.structSize = sizeof(binding);
        binding.variableId = kLevel;
        binding.targetScopeKind = VN_TARGET_SCOPE_VOICE;
        binding.targetId = VN_TARGET_VOICE_VOLUME;
        binding.curve.structSize = sizeof(binding.curve);
        binding.curve.pointCount = 2;
        binding.curve.points[0] = {0, 0};
        binding.curve.points[1] = {1, halfGain};
        binding.curve.handles[0] = {0, 0, 1, halfGain};
        ASSERT_EQ(VN_OK, Vn_RegisterBinding(ObjectId(501), &binding));
        VnBindingAttachDesc attach{};
        attach.structSize = sizeof(attach);
        attach.scopeKind = binding.targetScopeKind;
        attach.objectId = data.nodes[0].containerStableId;
        ASSERT_EQ(VN_OK, Vn_AttachBinding(ObjectId(501), &attach));
    }

    void Write(float step, float blend, float inner = 0, float leaf = 0) {
        VnVariableWriteV1 writes[]{
            {kStep, step, 0}, {kBlend, blend, 0}, {kInnerStep, inner, 0}, {kLeafStep, leaf, 0}};
        VnVariableBatchDescV1 batch{sizeof(batch), 4, 0, 0, writes};
        ASSERT_EQ(VN_OK, Vn_SetValues(&batch, &ticket));
        ASSERT_NE(0u, ticket.sequence);
    }

    void Pump(std::uint32_t count) {
        for (std::uint32_t i = 0; i < count; ++i) {
            ASSERT_EQ(VN_OK, Vn_Update());
            auto& engine = *session.Engine();
            const auto before = engine.mixer.BlocksRendered();
            engine.nullBackend.Pump(1);
            // A logic pass can take its fence just before audio finishes a block.
            if (overlapReceipts) harken_api::ServiceImmediateLaneReceipts(engine, before);
        }
        ASSERT_EQ(VN_OK, Vn_Update());
        VnRuntimeFaultInfoV1 fault{sizeof(fault)};
        ASSERT_EQ(VN_OK, Vn_GetRuntimeFaultInfo(&fault));
        ASSERT_EQ(0u, fault.category) << "runtime fault at line " << fault.line;
    }

    void Post(std::uint64_t seed = 502) {
        ASSERT_NO_FATAL_FAILURE(Pump(6));
        VnPostActionDesc request{sizeof(request)};
        request.actionId = kAction;
        request.emitter = emitter;
        request.callerSeed = seed;
        ASSERT_EQ(VN_OK, Vn_PostAction(&request, &firing));
        ASSERT_NE(0u, firing);
    }

    void ExpectMix(std::initializer_list<std::uint32_t> leaves, std::uint32_t blocks = 29) {
        ASSERT_NO_FATAL_FAILURE(Pump(blocks));
        const VnVariableTicketQueryDescV1 query{sizeof(query), 0, ticket};
        VnVariableTicketQueryResultV1 result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryVariableTicket(&query, &result));
        ASSERT_EQ(VN_VARIABLE_TICKET_FOUND, result.status);
        ASSERT_EQ(VN_VARIABLE_OUTCOME_APPLIED, result.outcome);
        VnActionFiringInfo info{sizeof(info)};
        ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
        ASSERT_EQ(VN_ACTION_OUTCOME_PENDING, info.outcome);
        ASSERT_GT(info.livePlayableCount, 0u);
        float expected = 0;
        for (auto leaf : leaves) expected += NestedWorld::Signal(leaf);
        const auto* block = session.Engine()->nullBackend.LastBlock();
        if (expected > 0) {
            const std::vector<float> output(block, block + 2 * frames);
            HARKENTEST_ASSERT_NON_SILENT(output);
        }
        for (std::uint32_t i = 0; i < frames * 2; ++i)
            ASSERT_NEAR(expected, block[i], 1e-6f) << "sample " << i;
    }

    void Finish(std::initializer_list<std::uint32_t> order = {}, bool gapless = false,
                std::initializer_list<std::uint32_t> parallel = {},
                void (*afterOnset)(Playback&) = nullptr) {
        std::vector<float> expected;
        for (const auto lane : {order, parallel}) {
            std::size_t offset = 0;
            for (const auto leaf : lane) {
                const auto end = offset + data.Duration(leaf);
                if (expected.size() < end) expected.resize(end);
                while (offset < end) expected[offset++] += NestedWorld::Signal(leaf);
            }
        }
        const bool natural = !expected.empty();
        if (!natural) { ASSERT_EQ(VN_OK, Vn_StopActionFiring(firing, 0)); }
        VnActionFiringInfo info{sizeof(info)};
        std::vector<float> audible;
        const auto limit = 128 + expected.size() / frames;
        VnActionFiringHandle control = 0;
        for (std::size_t block = 0; block < limit; ++block) {
            if (data.resetNode && block == resetBlock) {
                VnPostActionDesc request{sizeof(request)};
                request.actionId = kReset;
                request.emitter = emitter;
                request.callerSeed = 300;
                ASSERT_EQ(resetResult, Vn_PostAction(&request, &control));
                ASSERT_EQ(resetResult == VN_OK, control != 0);
            }
            ASSERT_NO_FATAL_FAILURE(Pump(1));
            const auto* samples = session.Engine()->nullBackend.LastBlock();
            if (natural) {
                for (std::uint32_t frame = 0; frame < frames; ++frame) {
                    ASSERT_FLOAT_EQ(samples[2 * frame], samples[2 * frame + 1]);
                    if (gapless && !audible.empty() && audible.size() < expected.size()) {
                        ASSERT_NE(0.f, samples[2 * frame]) << "gap after " << audible.size() << " frames";
                    }
                    if (samples[2 * frame] != 0) audible.push_back(samples[2 * frame]);
                }
                if (afterOnset && !audible.empty()) {
                    ASSERT_NO_FATAL_FAILURE(afterOnset(*this));
                    afterOnset = nullptr;
                }
            }
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(firing, &info));
            if (info.state == VN_ACTION_FIRING_TERMINAL_RETAINED) break;
        }
        ASSERT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
        ASSERT_EQ(natural ? VN_ACTION_OUTCOME_SUCCEEDED : VN_ACTION_OUTCOME_CANCELLED, info.outcome);
        ASSERT_EQ(0u, info.livePlayableCount);
        ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(firing));
        if (data.resetNode && resetResult == VN_OK) {
            ASSERT_NE(0u, control);
            VnActionFiringInfo resetInfo{sizeof(resetInfo)};
            ASSERT_EQ(VN_OK, Vn_QueryActionFiring(control, &resetInfo));
            ASSERT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, resetInfo.state);
            ASSERT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, resetInfo.outcome);
            VnActionStepResult step{sizeof(step)};
            ASSERT_EQ(VN_OK, Vn_QueryActionStep(control, 0, &step));
            ASSERT_EQ(VN_OK, step.result);
            ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(control));
        }
        ASSERT_NO_FATAL_FAILURE(Pump(4));
        EXPECT_EQ(0u, session.Engine()->voices.ActiveCount());
        EXPECT_EQ(0u, session.Engine()->playableInstances.LiveCount());
        EXPECT_EQ(0u, session.Engine()->queueInstances.LiveCount());
        if (natural) {
            HARKENTEST_ASSERT_NON_SILENT(audible);
            ASSERT_EQ(expected.size(), audible.size());
            for (std::size_t i = 0; i < expected.size(); ++i)
                ASSERT_NEAR(expected[i], audible[i], 1e-6f) << "audible frame " << i;
        }
    }
};

TEST(NestedContainerPlayback, QueuedMixedLayerStopsItsInnerQueueWhenTheMatchClears) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Mixed, Queue}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    play.Finish();
}

TEST(NestedContainerPlayback, ClearingAQueuedMatchKeepsOnlyTheContinuousQueue) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Mixed, Queue}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0, 2}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({2}));
    play.Finish();
}

TEST(NestedContainerPlayback, OuterQueueFollowsTheLastShortInnerMemberWithoutSilence) {
    Playback play(512);
    play.data.nodeLayers[1] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 4}, true);
}

TEST(NestedContainerPlayback, AdjacentInnerQueuesCanShareOneAudioBlock) {
    Playback play(512);
    play.data.clipFrames = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 4, 6}, true);
}

TEST(NestedContainerPlayback, NaturalQueueHandoffKeepsThePostSeedForAWeightedDraw) {
    for (const auto seed : {1u, 2u}) {
        Playback play(256);
        play.data.nodeLayers[2] = Draw;
        ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
        ASSERT_NO_FATAL_FAILURE(play.Post(seed));
        const std::uint32_t expected = seed == 1 ? 4u : 6u;
        ASSERT_NO_FATAL_FAILURE(play.Finish({0, expected}, true));
    }
}

TEST(NestedContainerPlayback, QueuedRotationKeepsTheSelectedSequenceBesideAnUnselectedMatch) {
    Playback play(256);
    play.data.nodeLayers[2] = Rotation;
    play.data.nodeLayers[5] = Match;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post(1));
    play.Finish({0, 6}, true);
}

TEST(NestedContainerPlayback, ResetBeforeArmAcknowledgementKeepsTheFirstQueueMember) {
    Playback play(64);
    play.data.clipFrames = 65;
    play.data.nodeLayers[3] = Queue;
    play.data.resetNode = 3;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4}, true);
}

TEST(NestedContainerPlayback, ResetOfAPublishedSuccessorPreservesTheCurrentEntry) {
    Playback play(64);
    play.data.clipFrames = 129;
    play.data.nodeLayers[3] = Queue;
    play.data.resetNode = 3;
    play.resetBlock = 2;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4}, true);
}

TEST(NestedContainerPlayback, ResetReturnsTheWithdrawnContinuationAfterTheWindowAdvances) {
    Playback play(64);
    play.data.clipFrames = 16401;
    play.data.nodeLayers[3] = Queue;
    play.data.resetNode = 3;
    play.resetBlock = 11;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4}, true);
}

TEST(NestedContainerPlayback, InnerResetKeepsItsFollowingMemberInTheSameBlock) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.nodeLayers[1] = Queue;
    play.data.resetNode = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 4}, true);
}

TEST(NestedContainerPlayback, OuterResetReusesTheReaderOfAPublishedEntry) {
    Playback play(64);
    play.data.clipFrames = 63;
    play.data.nodeLayers[1] = Queue;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 1, 3, 4}, true);
}

TEST(NestedContainerPlayback, ResetAcrossAdjacentPagesStartsTheLastGrandchildOnTime) {
    Playback play(256);
    play.data.clipFrames = 63;
    play.data.nodeLayers[1] = Queue;
    play.data.nodeLayers[4] = Queue;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 3, 1, 2, 3, 4}, true);
}

TEST(NestedContainerPlayback, RejectedResetRollsBackItsUnpublishedQueueMember) {
    Playback play(64);
    play.data.clipFrames = 63;
    play.data.nodeLayers[1] = Queue;
    play.data.nodeLayers[3] = Queue;
    play.data.nodeLayers[4] = Queue;
    play.data.resetNode = 0;
    play.resetBlock = 3;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4}, true);
}

TEST(NestedContainerPlayback, WithdrawnQueueSliceDoesNotRejectAReusedDecisionSlot) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 387;
    play.data.nodeLayers[4] = Queue;
    play.data.resetNode = 1;
    play.resetBlock = 6;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 6}, true);
}

TEST(NestedContainerPlayback, LongFirstSoundKeepsTheLastQueuedFrameAdjacent) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 16401;
    play.data.nodeLayers[3] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4}, true);
}

TEST(NestedContainerPlayback, ResetKeepsAShortInnerExitOnTheSamePage) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 63;
    play.data.leafFrames[1] = 16401;
    play.data.nodeLayers[1] = Queue;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 1, 3, 4}, true);
}

TEST(NestedContainerPlayback, FiledQueuePreparesItsNextArmBeforeTheFirstStarts) {
    Playback play(128);
    play.data.clipFrames = 127;
    play.data.leafFrames[1] = 16401;
    play.data.leafFrames[2] = 129;
    play.data.nodeLayers[1] = Queue;
    play.data.nodeLayers[3] = Queue;
    play.data.nodeLayers[4] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Sequence, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3}, true);
}

TEST(NestedContainerPlayback, ResetPreparesTheLastGrandchildAcrossTwoTimelineWindows) {
    Playback play(64);
    play.data.clipFrames = 63;
    play.data.leafFrames[1] = 16401;
    play.data.leafFrames[2] = 65;
    play.data.nodeLayers[1] = Queue;
    play.data.nodeLayers[4] = Queue;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 3, 1, 2, 3, 4}, true);
}

TEST(NestedContainerPlayback, SameBlockQueueRetirementKeepsThePredecessorReceipt) {
    Playback play(256);
    play.data.clipFrames = 1;
    play.data.leafFrames[4] = 24001;
    play.data.nodeLayers[1] = Sequence;
    play.data.nodeLayers[5] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 4, 5, 6}, true);
}

TEST(NestedContainerPlayback, LongResetDoesNotFreezeTheFollowingQueueEntry) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.leafFrames[2] = 48013;
    play.data.nodeLayers[1] = Queue;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 1, 3, 4}, true);
}

TEST(NestedContainerPlayback, ConsumedQueuePagesDoNotBlockTheNextWindow) {
    Playback play(128);
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 15871;
    play.data.leafFrames[1] = 255;
    play.data.leafFrames[2] = 125;
    play.data.leafFrames[4] = 129;
    play.data.nodeLayers[3] = Queue;
    play.data.resetNode = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 0, 1, 2, 4, 6}, true);
}

TEST(NestedContainerPlayback, OuterQueueFollowsTheThirdMemberOfItsChild) {
    Playback play(128);
    play.data.clipFrames = 1;
    play.data.leafWidth = 3;
    play.data.leafFrames[1] = 129;
    play.data.leafFrames[4] = 16401;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5}, true);
}

TEST(NestedContainerPlayback, ThirdSoundKeepsAnArmedSecondSoundAsItsPredecessor) {
    Playback play(64);
    play.data.clipFrames = 1;
    play.data.leafWidth = 3;
    play.data.leafFrames[0] = 320;
    play.data.leafFrames[1] = 63;
    play.data.leafFrames[2] = 65;
    ASSERT_NO_FATAL_FAILURE(play.Install({Sequence, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2}, true);
}

TEST(NestedContainerPlayback, OneFrameChildrenKeepTheirLastPreparedQueueBoundary) {
    Playback play(128);
    play.data.clipFrames = 1;
    play.data.leafWidth = 4;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5, 6, 7}, true);
}

TEST(NestedContainerPlayback, ResetInTheEntryBlockPreservesAnAlreadyDueQueue) {
    Playback play(64);
    play.data.leafWidth = 3;
    play.data.clipFrames = 1;
    play.data.resetNode = 0;
    play.resetBlock = 5;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2}, true);
}

TEST(NestedContainerPlayback, ResetKeepsTheFollowerOfTheReplacementSound) {
    Playback play(128);
    play.data.leafWidth = 3;
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 16401;
    play.data.resetNode = 0;
    play.resetBlock = 129;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2}, true);
}

TEST(NestedContainerPlayback, InnerQueueResetBeforeTheFirstFrameKeepsAllThreeChildren) {
    Playback play(128);
    play.data.leafWidth = 3;
    play.data.clipFrames = 128;
    play.data.leafFrames[0] = 129;
    play.data.leafFrames[1] = 127;
    play.data.leafFrames[3] = 129;
    play.data.leafFrames[4] = 127;
    play.data.resetNode = 1;
    play.resetBlock = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5}, true);
}

TEST(NestedContainerPlayback, RefusedOuterResetReturnsItsPrivateQueue) {
    Playback play(128);
    play.data.leafWidth = 3;
    play.data.clipFrames = 128;
    play.data.leafFrames[0] = 129;
    play.data.leafFrames[1] = 127;
    play.data.leafFrames[3] = 129;
    play.data.leafFrames[4] = 127;
    play.data.resetNode = 0;
    play.resetBlock = 1;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5}, true);
}

TEST(NestedContainerPlayback, RefusedOuterResetReleasesTheNestedSequenceTarget) {
    Playback play(64);
    play.data.leafWidth = 3;
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 320;
    play.data.leafFrames[1] = 63;
    play.data.leafFrames[2] = 129;
    play.data.leafFrames[6] = 64;
    play.data.leafFrames[7] = 127;
    play.data.leafFrames[8] = 65;
    play.data.resetNode = 0;
    play.resetBlock = 3;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 6, 7, 8}, true);
}

TEST(NestedContainerPlayback, ResetCannotMoveACommittedParentExit) {
    Playback play(512);
    play.data.leafWidth = 3;
    play.data.clipFrames = 1;
    play.data.leafFrames[0] = 2049;
    play.data.leafFrames[1] = 2560;
    play.data.leafFrames[2] = 511;
    play.data.leafFrames[3] = 513;
    play.data.leafFrames[4] = 1024;
    play.data.leafFrames[5] = 1535;
    play.data.resetNode = 1;
    play.resetBlock = 10;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5}, true);
}

TEST(NestedContainerPlayback, ResetBeforeTheNestedEntryPreservesTheEntireInitialBlock) {
    Playback play(64);
    play.data.leafWidth = 3;
    play.data.clipFrames = 1;
    play.data.resetNode = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}, true);
}

TEST(NestedContainerPlayback, InnerResetKeepsACommittedVariableEntry) {
    Playback play(128);
    play.data.leafWidth = 4;
    play.data.clipFrames = 1;
    play.data.leafFrames[1] = 129;
    play.data.leafFrames[2] = 16401;
    play.data.leafFrames[4] = 129;
    play.data.leafFrames[7] = 129;
    play.data.leafFrames[10] = 129;
    play.data.leafFrames[13] = 129;
    play.data.resetNode = 3;
    play.resetBlock = 130;
    play.resetResult = VN_BACKPRESSURE;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Blend, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 2, 3, 8, 9, 10, 11}, true);
}

TEST(NestedContainerPlayback, MatchWaitsForQueueReceiptsBeyondTheObservedBlock) {
    Playback play(64);
    play.data.clipFrames = 127;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.overlapReceipts = true;
    play.Finish({0, 1}, true);
}

TEST(NestedContainerPlayback, MixedBranchesKeepBothOneFrameQueuesAcrossTheReceiptFence) {
    Playback play(64);
    play.data.clipFrames = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Mixed, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.overlapReceipts = true;
    play.Finish({0, 1}, true, {2, 3});
}

void CheckQueueInstallationOverlap(unsigned pauseAt) {
    Playback play(64);
    play.data.clipFrames = 127;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_EQ(VN_OK, Vn_Update());

    struct Gate {
        unsigned remaining;
        std::atomic<bool> reached{}, resume{}, done{};
    } gate{pauseAt};
    harken::detail::SetSourceAcknowledgedHookForTest(+[](void* opaque) {
        auto& state = *static_cast<Gate*>(opaque);
        if (state.remaining == 0 || --state.remaining != 0) return;
        state.reached.store(true);
        state.reached.notify_one();
        state.resume.wait(false);
    }, &gate);
    auto& engine = *play.session.Engine();
    std::thread audio([&] {
        engine.nullBackend.Pump(1);
        gate.done.store(true);
        gate.reached.store(true);
        gate.reached.notify_one();
    });
    gate.reached.wait(false);
    const bool overlapped = !gate.done.load();
    const auto result = Vn_Update();
    gate.resume.store(true);
    gate.resume.notify_one();
    audio.join();
    harken::detail::SetSourceAcknowledgedHookForTest(nullptr, nullptr);
    ASSERT_TRUE(overlapped);
    ASSERT_EQ(VN_OK, result);
    play.Finish({0, 1}, true);
}

TEST(NestedContainerPlayback, QueueWaitsForFirstSourceInstallationAfterAcknowledgement) {
    CheckQueueInstallationOverlap(1);
}

TEST(NestedContainerPlayback, QueueWaitsForSecondSourceInstallationAfterAcknowledgement) {
    CheckQueueInstallationOverlap(2);
}

TEST(NestedContainerPlayback, QueueKeepsItsSourceWhileAudioPublishesProgress) {
    Playback play(64);
    play.data.clipFrames = 127;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_EQ(VN_OK, Vn_Update());
    auto& engine = *play.session.Engine();
    engine.nullBackend.Pump(1);
    CompletionProgressRow* progress = nullptr;
    for (auto& row : engine.playableServices) {
        if (row.queueMode && row.HasFeatureArrays()) {
            progress = engine.timelineOccurrences.CompletionProgressOf(row.QueuePayload().queueCurrentOccurrence);
            if (progress != nullptr) break;
        }
    }
    ASSERT_NE(nullptr, progress);
    using Access = harken::detail::CompletionProgressTestAccess;
    const auto sequence = Access::Seqlock(*progress);
    ASSERT_NE(0u, sequence);
    ASSERT_EQ(0u, sequence & 1u);
    Access::SeedSeqlock(*progress, sequence + 1);
    const auto result = Vn_Update();
    Access::SeedSeqlock(*progress, sequence);
    ASSERT_EQ(VN_OK, result);
    play.Finish({0, 1}, true);
}

TEST(NestedContainerPlayback, FirstMatchWaitsForTheMutedBranchToReleaseItsOldController) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install({Mixed, Match, Match}, true, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({}, 33));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({2}, 33));
    play.Finish();
}

TEST(NestedContainerPlayback, FirstMatchAndAudibleBranchPromoteTheirNewLeavesTogether) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install({Mixed, Match, Match}, true, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({4}, 33));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({2, 6}, 33));
    play.Finish();
}

TEST(NestedContainerPlayback, QueueHandoffKeepsTheSelectedMatchGapless) {
    Playback play(256);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({1, 3}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsThreeOneFrameMatchesGapless) {
    Playback play(64);
    play.data.rootWidth = 3;
    play.data.clipFrames = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 4}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsThreeInnerQueuesOfOneFrameMatchesGapless) {
    Playback play(64);
    play.data.rootWidth = 3;
    play.data.clipFrames = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2, 4, 6, 8, 10}, true);
}

TEST(NestedContainerPlayback, QueueHandoffFollowsTheShortTailOfALongQueueInsideAMatch) {
    Playback play(64);
    play.data.rootWidth = 3;
    play.data.clipFrames = 1;
    play.data.leafFrames[1] = 65;
    play.data.leafFrames[4] = 16401;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4, 5, 8, 9}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsUnevenInnerQueuesOfMatchesGapless) {
    Playback play(256);
    play.data.rootWidth = 3;
    play.data.leafFrames[1] = 511;
    play.data.leafFrames[3] = 512;
    play.data.leafFrames[5] = 1025;
    play.data.leafFrames[7] = 255;
    play.data.leafFrames[9] = 768;
    play.data.leafFrames[11] = 1281;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({1, 3, 5, 7, 9, 11}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsTheSelectedBlendGapless) {
    Playback play(256);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Blend}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({1, 3}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsTheBlendGaplessWhenTheMatchIsSilent) {
    Playback play(256);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Mixed}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({1, 3}, true);
}

TEST(NestedContainerPlayback, QueueHandoffKeepsBothMixedBranchesGapless) {
    Playback play(256);
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Mixed}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2}, true, {1, 3});
}

TEST(NestedContainerPlayback, QueueHandoffReadsTheStepAgainForTheNextMatch) {
    Playback play(256);
    play.data.leafFrames[0] = 4097;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 3}, true, {}, [](Playback& active) { active.Write(1, 0); });
}

TEST(NestedContainerPlayback, QueueStartsAndAdvancesThroughSequenceAndMatch) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 4}, true);
}

TEST(NestedContainerPlayback, SequenceReceivesCompletionOfQueueInsideMatch) {
    Playback play;
    // A long clip places the successor beyond the first scheduling horizon.
    play.data.clipFrames = 16384;
    ASSERT_NO_FATAL_FAILURE(play.Install({Sequence, Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1});
}

TEST(NestedContainerPlayback, BothInnerQueuesPlayThroughTheirMatchParents) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4, 5}, true);
}

TEST(NestedContainerPlayback, PreparingAQueuedSuccessorPreservesTheFirstSequence) {
    Playback play;
    play.data.nodeLayers[2] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 4, 6});
}

TEST(NestedContainerPlayback, FirstSequenceFinishesItsInnerQueueBeforeTheQueuedSuccessor) {
    Playback play;
    play.data.nodeLayers[2] = Queue;
    play.data.nodeLayers[3] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 4, 6});
}

TEST(NestedContainerPlayback, StopBeforeSequenceOnsetRetainsTheDelegatedQueueReceipt) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(4));
    play.Finish();
}

TEST(NestedContainerPlayback, CancellingNestedQueuesDuringPreparationReturnsAllSources) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(1));
    play.Finish();
}

TEST(NestedContainerPlayback, StoppingABlendBeforeOnsetRetiresThePendingMatchAndQueue) {
    Playback play;
    play.data.nodeLayers[2] = Queue;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(1));
    play.Finish();
}

TEST(NestedContainerPlayback, StoppingAfterAMatchPreservesTheFollowingQueueReceipt) {
    Playback play;
    play.data.nodeLayers[2] = Sequence;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(16));
    play.Finish();
}

TEST(NestedContainerPlayback, StoppingDuringMatchPreparationAlsoRetiresTheInitialSequence) {
    Playback play(512);
    play.data.nodeLayers[1] = Queue;
    play.data.nodeLayers[4] = Match;
    ASSERT_NO_FATAL_FAILURE(play.Install({Sequence, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(4));
    play.Finish();
}

TEST(NestedContainerPlayback, StoppingTheIncomingQueueReturnsBothPendingEntries) {
    Playback play(512);
    play.data.nodeLayers[2] = Queue;
    play.data.nodeLayers[6] = Match;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(13));
    play.Finish();
}

TEST(NestedContainerPlayback, UnselectedMatchCannotInsertSilenceBetweenKnownQueueMembers) {
    Playback play(512);
    play.data.nodeLayers[6] = Match;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 4}, true);
}

TEST(NestedContainerPlayback, QueueInsideMatchCanAdvanceWithinItsFirstAudioBlock) {
    Playback play;
    play.data.clipFrames = 127;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1}, true);
}

TEST(NestedContainerPlayback, QueueBelowTwoMatchesAdvancesBeyondTheInitialTimelineWindow) {
    Playback play;
    play.data.clipFrames = 16401;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1}, true);
}

TEST(NestedContainerPlayback, SimultaneousQueuesOnBlendRowsKeepTheirOwnStarts) {
    Playback play;
    play.data.clipFrames = 127;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({2, 3}, true);
}

TEST(NestedContainerPlayback, StopBeforeTheForwardedQueueStartsKeepsTheOriginalReceipt) {
    Playback play;
    play.data.clipFrames = 16385;
    ASSERT_NO_FATAL_FAILURE(play.Install({Sequence, Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.Pump(2));
    play.Finish();
}

void CheckLoopingBranch(std::initializer_list<Layer> layers, std::uint32_t clipFrames,
                        std::uint32_t phases, bool startRight = false) {
    Playback play;
    play.data.clipFrames = clipFrames;
    play.data.queueCycles = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install(layers, true));
    for (std::uint32_t phase = 0; phase < phases; ++phase) {
        SCOPED_TRACE(phase);
        const bool right = startRight != ((phase & 1u) != 0);
        ASSERT_NO_FATAL_FAILURE(play.Write(right ? 1.f : 0.f, right ? 1.f : 0.f));
        if (phase == 0) { ASSERT_NO_FATAL_FAILURE(play.Post()); }
        std::uint32_t first = 0;
        for (const auto layer : layers) {
            first = first * 2u + (right && layer != Sequence && layer != Queue ? 1u : 0u);
        }
        for (std::uint32_t block = 0; block < 48; ++block) {
            ASSERT_NO_FATAL_FAILURE(play.Pump(1));
            if (block < 32) continue;
            const auto* output = play.session.Engine()->nullBackend.LastBlock();
            for (std::uint32_t frame = 0; frame < play.frames; ++frame) {
                const auto sample = output[2 * frame];
                ASSERT_FLOAT_EQ(sample, output[2 * frame + 1]);
                ASSERT_TRUE(std::abs(sample - NestedWorld::Signal(first)) < 1e-6f ||
                            std::abs(sample - NestedWorld::Signal(first + 1u)) < 1e-6f)
                    << "block " << block << " frame " << frame << " sample " << sample;
            }
        }
    }
    play.Finish();
}

TEST(NestedContainerPlayback, MatchCanLeaveAQueueBeforeItsFirstBoundary) {
    CheckLoopingBranch({Match, Queue}, 8000, 2);
}

TEST(NestedContainerPlayback, BlendFollowsBothQueueMembersAcrossTheControlFrame) {
    CheckLoopingBranch({Blend, Queue}, 129, 2);
}

TEST(NestedContainerPlayback, NonmatchingDiscreteQueueLeavesItsContinuousSiblingPlaying) {
    CheckLoopingBranch({Mixed, Queue}, 127, 2);
}

TEST(NestedContainerPlayback, QueueSwitchBackUsesThePromotedMemberWhileThePriorMatchDrains) {
    CheckLoopingBranch({Match, Match, Queue}, 128, 3);
}

TEST(NestedContainerPlayback, ReentrySharesVoiceCapacityWithTheActiveQueues) {
    CheckLoopingBranch({Blend, Blend, Mixed, Queue}, 127, 2, true);
}

TEST(NestedContainerPlayback, PendingMixedExitDoesNotBlockSiblingAutomation) {
    CheckLoopingBranch({Mixed, Mixed, Queue}, 1920, 3, true);
}

TEST(NestedContainerPlayback, DeferredBoundaryIncludesTheInnermostPendingGain) {
    CheckLoopingBranch({Blend, Blend, Blend, Queue}, 3584, 2);
}

TEST(NestedContainerPlayback, LongSuccessorCannotHoldThePreviousMatchOpen) {
    CheckLoopingBranch({Match, Match, Queue}, 16385, 3);
}

TEST(NestedContainerPlayback, ParallelQueuesRefillAfterTheInitialVoiceBudget) {
    Playback play;
    play.data.clipFrames = 35;
    play.data.queueCycles = 5;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Blend, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({6, 7, 6, 7, 6, 7, 6, 7, 6, 7}, true);
}

void CheckRetargetRetry(Layer outer) {
    Playback play;
    play.data.clipFrames = 16385;
    play.data.queueCycles = 0;
    ASSERT_NO_FATAL_FAILURE(play.Install({outer, Blend, Blend, Queue}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({14}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, outer == Mixed ? 1.f : 0.f));
    auto& engine = *play.session.Engine();
    CommandQueue::BatchReservation held;
    ASSERT_TRUE(engine.commands.ReserveBatch(1, &held));
    play.Pump(6);
    engine.commands.CancelReservedBatch(&held);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    if (outer == Mixed) {
        ASSERT_NO_FATAL_FAILURE(play.ExpectMix({6, 14}));
    } else {
        ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    }
    play.Finish();
}

TEST(NestedContainerPlayback, ReentryRetriesWhenADeepQueueCannotReserveCommands) {
    CheckRetargetRetry(Mixed);
}

TEST(NestedContainerPlayback, ReplacementRetriesWhenADeepQueueCannotReserveCommands) {
    CheckRetargetRetry(Match);
}

void CheckQueueUnderBackpressure(std::initializer_list<Layer> layers, std::uint32_t blockFrames,
                                 bool reserveOnly = false) {
    Playback play(blockFrames);
    play.data.clipFrames = 28 * blockFrames;
    play.data.queueCycles = 0;
    constexpr auto bus = ObjectId(702);
    ASSERT_EQ(VN_OK, Vn_CreateBus(bus, VN_BUS_MASTER));
    ASSERT_NO_FATAL_FAILURE(play.Pump(1));
    ASSERT_NO_FATAL_FAILURE(play.Install(layers, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({(1u << layers.size()) - 1u}, 48));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    auto& engine = *play.session.Engine();
    if (reserveOnly) {
        CommandQueue::BatchReservation held;
        ASSERT_TRUE(engine.commands.ReserveBatch(1, &held));
        play.Pump(3);
        engine.commands.CancelReservedBatch(&held);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
    } else {
        for (int block = 0; block < 3; ++block) {
            VnResult result = VN_OK;
            for (std::uint32_t i = 0; i <= engine.commands.Capacity() && result == VN_OK; ++i)
                result = Vn_SetBusOutputVolume(bus, i % 2 ? -0.5f : 0.f, 0);
            ASSERT_EQ(VN_BACKPRESSURE, result);
            const auto update = Vn_Update();
            ASSERT_TRUE(update == VN_OK || update == VN_BACKPRESSURE);
            engine.nullBackend.Pump(1);
        }
    }
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}, 23));
    play.Finish();
}

TEST(NestedContainerPlayback, OccupiedCommandReservationDefersTheNextQueueMember) {
    CheckQueueUnderBackpressure({Blend, Queue}, 512, true);
}

TEST(NestedContainerPlayback, FullCommandQueueKeepsTheLoopAlive) {
    CheckQueueUnderBackpressure({Blend, Queue}, 512);
}

TEST(NestedContainerPlayback, FullCommandQueueCanRetryAnIncomingMatch) {
    CheckQueueUnderBackpressure({Blend, Match, Queue}, 128);
}

TEST(NestedContainerPlayback, LeavingMixedSelectionStopsTheSequenceOwnedQueue) {
    CheckLoopingBranch({Mixed, Sequence, Queue}, 127, 2);
}

TEST(NestedContainerPlayback, RetargetedSequenceWaitsForItsMatchToFinishBeforeReportingSuccess) {
    Playback play;
    play.data.clipFrames = 4096;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Sequence, Match, Queue}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}, 23));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({10}, 24));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({11}, 32));
    ASSERT_NO_FATAL_FAILURE(play.Pump(48));
    VnActionFiringInfo info{sizeof(info)};
    ASSERT_EQ(VN_OK, Vn_QueryActionFiring(play.firing, &info));
    ASSERT_EQ(VN_ACTION_FIRING_TERMINAL_RETAINED, info.state);
    ASSERT_EQ(VN_ACTION_OUTCOME_SUCCEEDED, info.outcome);
    ASSERT_EQ(0u, info.livePlayableCount);
    ASSERT_EQ(VN_OK, Vn_ReleaseActionFiring(play.firing));
    ASSERT_NO_FATAL_FAILURE(play.Pump(4));
    EXPECT_EQ(0u, play.session.Engine()->voices.ActiveCount());
    EXPECT_EQ(0u, play.session.Engine()->playableInstances.LiveCount());
}

TEST(NestedContainerPlayback, OneFrameCyclesBelowMatchFinishEvenWhenAudioOutrunsPromotion) {
    Playback play;
    play.data.clipFrames = 1;
    play.data.queueCycles = 3;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 0, 1, 0, 1}, true);
}

TEST(NestedContainerPlayback, DelayedQueueCyclesDoNotInsertSilenceAtTheActionBoundary) {
    Playback play;
    play.data.delayNs = 4000000;
    play.data.clipFrames = 1;
    play.data.queueCycles = 2;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 1, 0, 1}, true);
}

TEST(NestedContainerPlayback, ParallelShortQueuesKeepTheirOwnLookaheadAcrossCycles) {
    Playback play;
    play.data.clipFrames = 127;
    play.data.queueCycles = 4;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Blend, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({6, 7, 6, 7, 6, 7, 6, 7}, true);
}

TEST(NestedContainerPlayback, LongPlayingSiblingDoesNotBlockTheNextQueueBoundary) {
    Playback play;
    play.data.delayNs = 4000000;
    play.data.clipFrames = 16385;
    play.data.leafFrames[1] = 127;
    play.data.leafFrames[2] = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Mixed, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    // Both queues start in the middle of a block. One advances a frame
    // later, while the other crosses the initial scheduling window.
    play.Finish({0, 1}, true, {2, 3});
}

TEST(NestedContainerPlayback, OneFrameQueuesUnderNestedBlendsKeepTheSelectedSide) {
    Playback play;
    play.data.clipFrames = 1;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Blend, Queue}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({6, 7}, true);
}

TEST(NestedContainerPlayback, BoundQueueRootStartsOnFirstPost) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Queue, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.BindRootGain());
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2});
}

TEST(NestedContainerPlayback, ShortQueueMembersReleaseThroughBothMatchLayers) {
    Playback play(256);
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Queue, Match}));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({0, 2});
}

TEST(NestedContainerPlayback, UnmatchedDiscreteSideDoesNotAdvanceInitialSequence) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Match, Mixed, Sequence}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    play.Finish({6});
}

struct Selection {
    float step, blend;
    std::initializer_list<std::uint32_t> leaves;
    float innerStep = 0;
    float leafStep = 0;
};

void CheckSelections(std::initializer_list<Layer> layers, std::initializer_list<Selection> states,
    bool separateSteps = false) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install(layers, true, separateSteps));
    for (const auto& state : states) {
        SCOPED_TRACE(&state - states.begin());
        ASSERT_NO_FATAL_FAILURE(play.Write(state.step, state.blend, state.innerStep, state.leafStep));
        if (play.firing == 0) {
            ASSERT_NO_FATAL_FAILURE(play.Post());
        }
        ASSERT_NO_FATAL_FAILURE(play.ExpectMix(state.leaves));
    }
    play.Finish();
}

TEST(NestedContainerPlayback, MixedReentryKeepsTheIndependentBlendBranch) {
    CheckSelections({Mixed, Mixed}, {
        {0, 0, {0}}, {1, 1, {3}}, {0, 0, {0}}, {0, 1, {0, 1, 2, 3}}});
}

TEST(NestedContainerPlayback, ThreeBlendsUpdateExistingVoicesWithoutSerialAudioWaits) {
    Playback play;
    play.data.clipFrames = 32768;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Blend, Blend}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({7}, 26));
    play.Finish();
}

TEST(NestedContainerPlayback, EveryBlendLayerAppliesItsOwnWeight) {
    CheckSelections({Blend, Blend, Blend}, {{0, 0, {0}}, {0, 1, {7}}});
}

TEST(NestedContainerPlayback, OuterBlendFollowsReplacedInnerControllers) {
    CheckSelections({Blend, Match, Blend}, {
        {0, 0, {0}}, {1, 0, {2}}, {0, 0, {0}}, {0, 1, {5}}});
}

TEST(NestedContainerPlayback, ReplacedSilentControllerCannotRestartWithTheNextMatch) {
    CheckSelections({Blend, Match, Mixed}, {{1, 0, {}}, {0, 1, {4, 5}}});
}

TEST(NestedContainerPlayback, OuterMatchStopsTheLeafCurrentlySelectedByTheInnerVariable) {
    CheckSelections({Mixed, Match}, {
        {0, 0, {0}}, {0, 0, {1}, 1}, {1, 0, {}, 1}, {0, 1, {1, 3}, 1}}, true);
}

TEST(NestedContainerPlayback, ReusedChildEvaluatesTheSameBlendChangeAsItsParent) {
    // Replace the root and an inner match, then change the leaf and blend together.
    CheckSelections({Match, Blend, Match, Match}, {
        {1, 1, {15}, 1, 1}, {0, 1, {4}, 0, 0}, {0, 0, {3}, 1, 1}, {0, 1, {6}, 1, 0}}, true);
}

TEST(NestedContainerPlayback, UnmatchedQueueMemberStopsItsSequenceWithoutFailingTheAction) {
    CheckSelections({Queue, Mixed, Sequence}, {{0, 0, {0}}, {1, 0, {}}});
}

TEST(NestedContainerPlayback, BlendFollowsTheReenteredSequenceAfterTwoMatches) {
    CheckSelections({Blend, Match, Sequence}, {
        {0, 0, {0}}, {1, 0, {2}}, {0, 0, {1}}, {0, 1, {5}}});
}

TEST(NestedContainerPlayback, MatchingANewSequenceCanPrepareItsNestedQueues) {
    CheckSelections({Match, Sequence, Queue, Queue}, {{0, 0, {0}}, {1, 0, {8}}});
}

TEST(NestedContainerPlayback, QueueMemberCanSwitchBackAfterItsNestedMatchRetires) {
    CheckSelections({Queue, Match, Match, Match}, {{0, 0, {0}}, {1, 0, {7}}, {0, 0, {0}}});
}

TEST(NestedContainerPlayback, SilentOuterMatchStopsTheQueueSelectedByItsInnerMatch) {
    CheckSelections({Mixed, Match, Queue}, {{0, 0, {0}}, {1, 0, {}}});
}

TEST(NestedContainerPlayback, StoppingAfterSequenceReentryReleasesOldMatchReferences) {
    CheckSelections({Blend, Match, Sequence, Match}, {{0, 0, {0}}, {1, 0, {5}}, {0, 0, {2}}});
}

TEST(NestedContainerPlayback, SwitchingBackThroughThreeMatchesRestartsTheSelectedSequence) {
    CheckSelections({Match, Match, Match, Sequence}, {{0, 0, {0}}, {1, 0, {14}}, {0, 0, {1}}});
}

TEST(NestedContainerPlayback, MutingOuterMatchStopsTheCurrentSoundBelowASequence) {
    CheckSelections({Mixed, Sequence, Match}, {
        {0, 0, {0}}, {0, 0, {1}, 1}, {1, 0, {}}}, true);
}

TEST(NestedContainerPlayback, MiddleMatchCanReenterAfterInnermostSequenceChanged) {
    CheckSelections({Match, Match, Match, Sequence}, {
        {0, 0, {0}}, {0, 0, {2}, 0, 1}, {0, 0, {4}, 1}, {0, 0, {1}}}, true);
}

TEST(NestedContainerPlayback, ReenteringMixedLayersPreservesTheSequenceAcrossSilentMatches) {
    CheckSelections({Mixed, Mixed, Match, Sequence}, {
        {1, 0, {}}, {0, 0, {0}}, {1, 0, {}, 0, 1}, {0, 0, {1}},
        {1, 0, {}, 1}, {0, 0, {0}}}, true);
}

TEST(NestedContainerPlayback, ReplacedQueuesBelowTwoBlendLayersDoNotAccumulate) {
    Playback play;
    ASSERT_NO_FATAL_FAILURE(play.Install({Blend, Blend, Match, Queue}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    const auto active = play.session.Engine()->playableInstances.LiveCount();
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({2}));
    EXPECT_EQ(active, play.session.Engine()->playableInstances.LiveCount());
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({12}));
    EXPECT_EQ(active, play.session.Engine()->playableInstances.LiveCount());
    play.Finish();
}

TEST(NestedContainerPlayback, QueueMemberReentersWhileTheOtherSideChangesBlend) {
    CheckSelections({Queue, Mixed, Blend, Sequence}, {
        {0, 1, {2, 6}}, {1, 0, {}}, {0, 1, {3, 6}}});
}

struct TimedWrite {
    float step, blend;
    std::uint32_t blocks;
};

void CheckBurst(std::initializer_list<Layer> layers, const Selection& initial,
    std::initializer_list<TimedWrite> changes, const Selection& final, std::uint32_t block = 64) {
    Playback play(block);
    ASSERT_NO_FATAL_FAILURE(play.Install(layers, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(initial.step, initial.blend));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix(initial.leaves));
    std::vector<VnVariableTicketV1> tickets;
    for (const auto& change : changes) {
        ASSERT_NO_FATAL_FAILURE(play.Write(change.step, change.blend));
        tickets.push_back(play.ticket);
        ASSERT_NO_FATAL_FAILURE(play.Pump(change.blocks));
    }
    ASSERT_NO_FATAL_FAILURE(play.Write(final.step, final.blend));
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix(final.leaves));
    for (const auto ticket : tickets) {
        VnVariableTicketQueryDescV1 query{sizeof(query), 0, ticket};
        VnVariableTicketQueryResultV1 result{sizeof(result)};
        ASSERT_EQ(VN_OK, Vn_QueryVariableTicket(&query, &result));
        ASSERT_EQ(VN_VARIABLE_TICKET_FOUND, result.status);
        EXPECT_TRUE(result.outcome == VN_VARIABLE_OUTCOME_APPLIED || result.outcome == VN_VARIABLE_OUTCOME_SUPERSEDED);
    }
    play.Finish();
}

TEST(NestedContainerPlayback, SupersedingAPendingExitRetainsTheCurrentSequence) {
    CheckBurst({Mixed, Sequence}, {0, 0, {0}}, {{1, 0, 2}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, StopRetiresAnExitWithNoRemainingMemberArms) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install({Mixed, Sequence}, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 0));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({0}));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 0));
    ASSERT_NO_FATAL_FAILURE(play.Pump(6));
    play.Finish();
}

TEST(NestedContainerPlayback, SupersedingBlendRestoresTheLastAppliedSideAfterInitialRetirement) {
    CheckBurst({Blend, Mixed}, {1, 1, {3}}, {{0, 0, 2}, {1, 0, 1}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, SupersededQueueStartCannotBlockTheNextVariableWrite) {
    CheckBurst({Match, Queue}, {0, 0, {0}}, {{1, 0, 4}, {0, 0, 7}}, {0, 1, {0}});
}

TEST(NestedContainerPlayback, SupersededControllerReleasesItsPendingQueueStart) {
    CheckBurst({Match, Match, Match, Queue}, {0, 1, {0}},
        {{1, 1, 7}, {0, 0, 3}, {0, 0, 6}}, {1, 0, {14}}, 128);
}

TEST(NestedContainerPlayback, RetiringBlendDoesNotWaitOnAnArmNowOwnedByAnotherBranch) {
    CheckBurst({Match, Blend}, {0, 0, {0}}, {{0, 1, 4}, {1, 0, 6}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, RestoredSilentSideCannotCancelItsOwnBlend) {
    CheckBurst({Mixed}, {1, 1, {1}}, {{0, 0, 5}, {1, 0, 1}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, SupersedingAnExitKeepsTheLastPromotedSubtreeAlive) {
    CheckBurst({Mixed, Mixed}, {1, 1, {3}}, {{0, 0, 8}, {1, 0, 7}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, StopReclaimsThePendingDecisionsOfBothMixedLayers) {
    CheckBurst({Mixed, Mixed}, {1, 1, {3}}, {{0, 0, 6}, {1, 0, 1}}, {0, 0, {0}});
}

TEST(NestedContainerPlayback, BlendFollowsTheIncomingLeafOfAnOverlappingMatch) {
    CheckBurst({Blend, Match}, {1, 1, {3}}, {{0, 0, 6}, {0, 1, 1}}, {0, 0, {0}}, 128);
}

TEST(NestedContainerPlayback, PendingBlendWriteDoesNotDelayTheLastMatchByAnotherCut) {
    CheckBurst({Blend, Mixed}, {1, 1, {3}}, {{0, 0, 6}, {1, 0, 1}}, {0, 0, {0}});
}

void CheckInterruptedEntry(std::initializer_list<Layer> layers) {
    Playback play(64);
    ASSERT_NO_FATAL_FAILURE(play.Install(layers, true));
    ASSERT_NO_FATAL_FAILURE(play.Write(1, 1));
    ASSERT_NO_FATAL_FAILURE(play.Post());
    ASSERT_NO_FATAL_FAILURE(play.ExpectMix({1}));
    ASSERT_NO_FATAL_FAILURE(play.Write(0, 1));
    ASSERT_NO_FATAL_FAILURE(play.Pump(7));
    play.Finish();
}

TEST(NestedContainerPlayback, StopDuringMixedReentryReleasesThePreparedLeaf) {
    ASSERT_NO_FATAL_FAILURE(CheckInterruptedEntry({Mixed}));
    ASSERT_NO_FATAL_FAILURE(CheckInterruptedEntry({Queue, Mixed}));
}

} // namespace
