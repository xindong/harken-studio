#ifndef HARKEN_CORE_MUSIC_PROGRAM_CODEC_H
#define HARKEN_CORE_MUSIC_PROGRAM_CODEC_H

#include "harken/core/MusicProgram.h"
#include "harken/core/detail/PackDecodeBudget.h"

namespace harken::music {

struct MusicProgramStorage {
    std::vector<Node> nodes;
    std::vector<Child> children;
    std::vector<Segment> segments;
    std::vector<Track> tracks;
    std::vector<Bounds> trackBounds;
    std::vector<Clip> clips;
    std::vector<Container> containers;
    std::vector<SelectionRow> rows;
    std::vector<Axis> axes;
    std::vector<MatchCell> matchCells;
    std::vector<BlendCell> blendCells;
    std::vector<Rule> rules;
    std::vector<GainCurve> curves;
    std::vector<CurvePoint> points;
    std::vector<CurveHandlePair> handles;
    std::vector<SegmentContext> isolatedContexts;
    std::vector<IsolatedStemBinding> isolatedStems;
    std::vector<Id> ancestors;
    MusicProgramView View() const noexcept;
};

U64 RequiredFeatures(const MusicProgramView&) noexcept;
WorldInstallStatus ValidateMusicLocal(const ContainerWorldInstallViewV1&,
    const ::harken::detail::PackDecodeBudget& = {}) noexcept;
bool AppendMusicBody(const MusicProgramView&, std::vector<std::uint8_t>& out);
bool DecodeMusicBody(RowsView<std::uint8_t> bytes, MusicProgramStorage& storage,
    ::harken::detail::PackDecodeCharge& staging, std::size_t& consumed);

} // namespace harken::music

#endif
