#pragma once

#include "Common/MusicHost.h"

namespace harkentest::musichost {
using harkentest::ObjectId;
using Ref = PlayableRefV1;
using Kind = PlayableKindV1;

constexpr auto frame(double seconds) { return static_cast<std::uint64_t>(seconds * rate + .5); }
inline constexpr m::Fade oneSecond{.enabled = 1, .durationNs = 1000000000};
inline constexpr m::Endpoint firstChild{m::EndpointKind::Child, 0};
inline constexpr m::Endpoint secondChild{m::EndpointKind::Child, 1};

struct ScoreBuilder {
    Fixture& pack;
    m::MusicProgramStorage& music;
    unsigned serial = 14000;
    VnVariableId inner = ObjectId(13999);

    explicit ScoreBuilder(Fixture& f, bool startOutside = false) : pack(f), music(f.music) {
        pack.variable = harkentest::MakeVariableDefinition(pack.variableId, VariableKindV1::Smooth,
                                                          0, 1, startOutside ? 1 : 0);
        pack.variables.push_back(harkentest::MakeVariableDefinition(inner, VariableKindV1::Smooth, 0, 1, 0));
    }

    Ref Add(Kind kind, m::U32 detail, std::initializer_list<Ref> inputs) {
        const auto self = pack.AddProperty(kind, ObjectId(serial++));
        const m::U32 first = static_cast<m::U32>(music.children.size());
        m::U32 i = 0;
        for (auto child : inputs) {
            if (kind != Kind::Segment) pack.AddOccurrence(self, child, i);
            for (auto& node : music.nodes) if (node.self.stableId == child.stableId) node.parent = self.stableId;
            music.children.push_back({i++, child});
        }
        music.nodes.push_back({self, {}, 0, {first, i}, detail});
        return self;
    }

    Ref Part(float left, float right, unsigned seconds, bool pickup = false, unsigned tail = 0, bool label = false) {
        const auto frames = (seconds + tail) * rate + (pickup ? rate / 2 : 0);
        auto data = Fixture::Stereo(frames, left, right);
        if (label) {
            for (unsigned i = 0; i < frames; ++i) {
                const auto gain = 1 + (i / rate) * .0625f;
                data[i] *= gain;
                data[frames + i] *= gain;
            }
        }
        if (pickup) {
            std::fill_n(data.begin(), rate / 2, left * .5f);
            std::fill_n(data.begin() + frames, rate / 2, right * .5f);
        }
        const auto id = pack.samples.empty() ? pack.soundId : ObjectId(serial++);
        const auto sound = pack.AddSound(id, std::move(data));
        const auto index = static_cast<m::U32>(music.tracks.size());
        const m::I64 start = pickup ? -960 : 0;
        const m::I64 end = 1920 * (seconds + tail);
        music.tracks.push_back({m::absent, {static_cast<m::U32>(music.clips.size()), 1}});
        music.clips.push_back({ObjectId(serial++), 7, 9 + index, 0, 0, 0, start, end - start});
        const auto track = Add(Kind::Track, index, {sound});
        const auto segmentIndex = static_cast<m::U32>(music.segments.size());
        music.segments.push_back({{start, end, seconds * 1920}, {}});
        return Add(Kind::Segment, segmentIndex, {track});
    }

    // Both tracks start on the Segment's first frame.
    Ref Stems(double seconds, std::array<float, 2> first, std::array<float, 2> second) {
        const auto end = static_cast<m::I64>(seconds * 1920);
        const auto track = [&](const std::array<float, 2>& level) {
            const auto sound = Sound(seconds, level[0], level[1]);
            const auto index = static_cast<m::U32>(music.clips.size());
            music.clips.push_back({ObjectId(serial++), 7, 9 + index, 0, 0, 0, 0, end});
            music.tracks.push_back({m::absent, {index, 1}});
            return Add(Kind::Track, static_cast<m::U32>(music.tracks.size() - 1), {sound});
        };
        const auto a = track(first);
        const auto b = track(second);
        music.segments.push_back({{0, end, end}, {}});
        return Add(Kind::Segment, static_cast<m::U32>(music.segments.size() - 1), {a, b});
    }

    Ref Group(std::initializer_list<Ref> items, VnVariableId variable, std::initializer_list<m::Rule> rules) {
        const auto index = static_cast<m::U32>(music.containers.size());
        auto& c = music.containers.emplace_back();
        c.mode = m::Mode::Queue;
        c.rows = {static_cast<m::U32>(music.rows.size()), static_cast<m::U32>(items.size())};
        c.rules = {static_cast<m::U32>(music.rules.size()), static_cast<m::U32>(rules.size())};
        if (variable != VnObjectId{}) {
            c.mode = m::Mode::Match;
            c.response = m::Response::Live;
            c.axes = {static_cast<m::U32>(music.axes.size()), 1};
            music.axes.push_back({0, 0, variable});
        }
        for (auto rule : rules) {
            rule.stableRuleOrdinal = static_cast<m::U32>(music.rules.size());
            music.rules.push_back(rule);
        }
        for (m::U32 i = 0; i < items.size(); ++i) {
            music.rows.push_back({i, i, i, i});
            if (c.mode == m::Mode::Match) {
                music.rows.back().conditions = {static_cast<m::U32>(music.matchCells.size()), 1};
                music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(i)});
            }
        }
        return Add(Kind::Container, index, items);
    }

    Ref Loop(Ref segment) {
        const auto queue = Group({segment}, {}, {});
        music.rows.back().repeat = {0, 1};
        return queue;
    }

    Ref Sound(double seconds, float left, float right) {
        const auto id = pack.samples.empty() ? pack.soundId : ObjectId(serial++);
        return pack.AddSound(id, Fixture::Stereo(frame(seconds), left, right));
    }

    void Range(float highest, float initial = 0) {
        pack.variable = harkentest::MakeVariableDefinition(pack.variableId, VariableKindV1::Smooth,
            0, highest, initial);
    }

    void ExtraCondition(m::U32 value, m::U32 child) {
        auto& c = music.containers.back();
        const auto ordinal = c.rows.count++;
        auto& row = music.rows.emplace_back();
        row.authoredOrder = row.stableRowOrdinal = ordinal;
        row.childOrdinal = row.occurrenceOrdinal = child;
        row.conditions = {static_cast<m::U32>(music.matchCells.size()), 1};
        music.matchCells.push_back({DiscreteCellKindV1::Exact, static_cast<std::int32_t>(value)});
    }
};

inline void Sample(const Host& host, std::uint64_t at, float left, float right) {
    ASSERT_LT(at, host.pcm.size());
    EXPECT_NEAR(left, host.pcm[at], .00001f) << "left frame " << at;
    EXPECT_NEAR(right, host.right[at], .00001f) << "right frame " << at;
}

inline void WriteAt(Host& host, std::uint64_t at, VnVariableId id, float value) {
    ASSERT_NO_FATAL_FAILURE(host.RenderTo(at));
    ASSERT_EQ(VN_OK, Vn_SetValue(id, value));
}
} // namespace harkentest::musichost
