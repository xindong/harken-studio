#include "Common/VoiceLimitFixture.h"
#include "harken/render/Voice.h"
#include "harken/render/VoiceLimits.h"

#include <gtest/gtest.h>

#include <memory>
#include <numeric>
#include <random>
#include <tuple>

namespace {
using namespace harkentest::limits;
using Limits = harken::VoiceLimits;
using Program = harken::VoiceLimitProgram;

// Straightforward reference model: copy the set of incumbents on every
// attempt and enumerate each pool completely, with no shared counters,
// caches, cursors or rollback links. Compare the entire decision stream.
TEST(VoiceLimitModel, RevisionsEmittersTiesAndFailedPreflightsMatchSetSimulation) {
    constexpr unsigned count = 64;
    std::mt19937 generator(0x52A9);
    const auto random = [&] { return static_cast<unsigned>(generator()); };
    auto voices = std::make_unique<harken::VoiceRenderContext[]>(count);
    Limits rules;
    ASSERT_TRUE(rules.Reserve(count));
    ASSERT_TRUE(rules.PrepareRows(count));
    std::uint64_t serial = 0;
    for (unsigned pass = 1; pass <= 128; ++pass) {
        SCOPED_TRACE(pass);
        Chain nodes;
        for (unsigned n = 0; n < 8; ++n)
            nodes.push_back({harkentest::ObjectId(400 + n), 1u + random() % 6u,
                static_cast<std::uint16_t>(random() % 2), static_cast<std::uint16_t>(random() % 2)});
        const auto global = pass % 3 ? 4u + random() % 13u : 0u;
        std::vector<Leaf> leaves;
        for (unsigned i = 0; i < 16; ++i) {
            auto& chain = leaves.emplace_back(Sound(i), Chain{}).chain;
            for (unsigned n = 0; n < nodes.size(); ++n)
                if (random() % 3 == 0) chain.push_back(nodes[n]);
        }
        std::array<unsigned, count> variant{}, offsets{}, ends{}, sorted{};
        std::array<VnVoiceHandle, count> handles{};
        std::iota(sorted.begin(), sorted.end(), 0);
        const auto bind = [&](unsigned i) {
            auto& identity = voices[i].authoredVoice;
            identity = {};
            variant[i] = random() % leaves.size();
            identity.sound = Sound(variant[i]);
            // Include equal slots from distinct emitter generations.
            identity.emitter = (random() % 3u) * (UINT64_C(1) << 32) + random() % 2u;
            identity.trigger = random() % 7;
            identity.step = random() % 4;
            offsets[i] = (random() % 12u) * 8;
            ends[i] = random() % 3 ? UINT32_MAX : offsets[i] + 8 * (1u + random() % 4u);
            handles[i] = (static_cast<std::uint64_t>(pass) << 32) | i;
            identity.expansion = rules.Bind(handles[i], identity.sound);
        };
        for (unsigned i = 0; i < count / 2; ++i) bind(i);
        harken::detail::PackDecodeCharge budget(harken::detail::MakePackDecodeBudget(1u << 20));
        std::shared_ptr<const harken::VoiceLimitImage> image;
        ASSERT_EQ(VN_OK, harken::DecodeVoiceLimits(Image(global, leaves),
            harken::VoiceLimitSource::Preview, budget, image));
        std::unique_ptr<Program> prepared;
        const auto* owner = image.get();
        ASSERT_EQ(VN_OK, Program::Prepare(*image, {&owner, 1}, count, count, budget, prepared, rules.Bindings()));
        rules.Publish(std::move(prepared));
        // Reuse slots between preparation and the audio cut. An older
        // generation in the shadow must never lend its chain to these.
        for (unsigned i = count / 2; i < count; ++i) bind(i);
        rules.BeginBlock();
        rules.Reset();
        const auto reserved = [pass](unsigned i) { return (i + pass) % 3 == 0; };
        for (unsigned i = count; i-- > 0;) {
            Limits::Row row{voices.get() + i, handles[i], offsets[i], ends[i]};
            row.reservesRender = reserved(i);
            rules.Append(row);
        }
        std::sort(sorted.begin(), sorted.end(), [&](unsigned i, unsigned j) {
            const auto& x = voices[i].authoredVoice;
            const auto& y = voices[j].authoredVoice;
            return std::tie(offsets[i], x.trigger, x.step, i) <
                   std::tie(offsets[j], y.trigger, y.step, j);
        });
        std::array<std::uint32_t, count> pending{};
        pending.fill(UINT32_MAX);
        const auto preflight = [](void* context, const Limits::Row& row, std::uint32_t later) noexcept {
            const auto index = static_cast<std::uint32_t>(row.instance);
            if (index >= count) return false;
            static_cast<std::uint32_t*>(context)[index] = later;
            return index % 9 != 0;
        };
        rules.Plan(preflight, pending.data());
        std::vector<unsigned> alive;
        std::array<std::uint64_t, count> order{};
        std::vector<VnVoiceLimitEventV1> expected;
        for (unsigned rank = 0; rank < count; ++rank) {
            const auto i = sorted[rank];
            const auto& row = rules.Rows()[rank];
            ASSERT_EQ(handles[i], row.instance);
            order[i] = ++serial;
            std::erase_if(alive, [&](unsigned n) { return ends[n] <= offsets[i]; });
            auto survivors = alive;
            std::vector<VnVoiceLimitEventV1> victims;
            const auto event = [&](unsigned n, const Node& node) {
                const auto& identity = voices[n].authoredVoice;
                return VnVoiceLimitEventV1{identity.sound, node.id, identity.emitter, handles[n], order[n],
                    pass, offsets[i], node.behavior, node.scope, node.maximum};
            };
            bool rejected = false;
            for (const auto& node : leaves[variant[i]].chain) {
                const auto member = [&](unsigned n) {
                    const auto& chain = leaves[variant[n]].chain;
                    return (!node.scope || voices[i].authoredVoice.emitter == voices[n].authoredVoice.emitter) &&
                        std::find(chain.begin(), chain.end(), node) != chain.end();
                };
                if (std::count_if(survivors.begin(), survivors.end(), member) < node.maximum) continue;
                if (node.behavior == HK_PACK_VOICE_LIMIT_REJECT_NEW) {
                    expected.push_back(event(i, node));
                    rejected = true;
                    break;
                }
                auto victim = std::find_if(survivors.begin(), survivors.end(), member);
                ASSERT_NE(victim, survivors.end());
                victims.push_back(event(*victim, node));
                survivors.erase(victim);
            }
            if (!rejected && global && survivors.size() >= global) {
                expected.push_back(event(i, {platform, global, VN_VOICE_LIMIT_SCOPE_PLATFORM, 0}));
                rejected = true;
            }
            // A veto bypasses preflight. Every other cut protects all
            // later grants, even ones whose own preflight will fail.
            const auto later = std::count_if(sorted.begin() + rank + 1, sorted.end(), reserved);
            EXPECT_EQ(rejected ? UINT32_MAX : static_cast<std::uint32_t>(later), pending[i]);
            if (rejected) EXPECT_EQ(Limits::Decision::Reject, row.decision);
            else if (i % 9 == 0) EXPECT_EQ(Limits::Decision::ResourceFailure, row.decision);
            else {
                EXPECT_EQ(Limits::Decision::Start, row.decision);
                expected.insert(expected.end(), victims.begin(), victims.end());
                alive = std::move(survivors);
                alive.push_back(i);
            }
        }
        rules.Commit(pass);
        VnVoiceLimitEventV1 received[count]{};
        std::uint32_t size{};
        std::uint64_t lost{};
        ASSERT_EQ(VN_OK, rules.Drain(received, count, &size, &lost));
        ASSERT_EQ(0u, lost);
        ASSERT_EQ(expected.size(), size);
        for (unsigned i = 0; i < size; ++i) {
            const auto& x = expected[i];
            const auto& y = received[i];
            EXPECT_EQ(std::tie(x.soundId, x.limitId, x.emitter, x.instance, x.order, x.blockIndex,
                               x.offsetFrames, x.behavior, x.scope, x.maxInstances),
                      std::tie(y.soundId, y.limitId, y.emitter, y.instance, y.order, y.blockIndex,
                               y.offsetFrames, y.behavior, y.scope, y.maxInstances));
        }
    }
}

} // namespace
