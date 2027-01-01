#include "WaveformPeaks.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace harken::studio {

namespace {

constexpr uint32_t kLevelStep = 4;
constexpr uint32_t kCoarsestPeaks = 256;
constexpr WaveformPeak kEmptyPeak{std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()};

WaveformPeak merged(WaveformPeak left, WaveformPeak right)
{
    return {std::min(left.low, right.low), std::max(left.high, right.high)};
}

}

const WaveformLevel& WaveformPeakData::levelFor(double framesPerColumn) const
{
    const auto next = std::find_if(levels.begin() + 1, levels.end(),
        [&](const WaveformLevel& level) { return level.framesPerPeak > framesPerColumn; });
    return *(next - 1);
}

WaveformLevel coarserWaveformLevel(const WaveformLevel& level, uint32_t lanes, uint32_t factor)
{
    WaveformLevel result{level.framesPerPeak * factor, (level.numPeaks + factor - 1) / factor, {}};
    result.peaks.reserve(size_t(result.numPeaks) * lanes);
    for (uint32_t lane = 0; lane < lanes; ++lane) {
        const WaveformPeak* source = level.lane(lane);
        for (uint32_t first = 0; first < level.numPeaks; first += factor) {
            WaveformPeak peak = source[first];
            for (uint32_t i = first + 1; i < std::min(first + factor, level.numPeaks); ++i)
                peak = merged(peak, source[i]);
            result.peaks.push_back(peak);
        }
    }
    return result;
}

std::vector<WaveformLevel> buildWaveformLevels(WaveformLevel finest, uint32_t lanes)
{
    std::vector<WaveformLevel> levels;
    levels.push_back(std::move(finest));
    while (levels.back().numPeaks > kCoarsestPeaks)
        levels.push_back(coarserWaveformLevel(levels.back(), lanes, kLevelStep));
    return levels;
}

WaveformAccumulator::WaveformAccumulator(uint32_t channels, uint32_t framesPerPeak,
                                         uint32_t maxPeaks, uint32_t maxFramesPerPeak)
    : channels_(channels)
    , framesPerPeak_(framesPerPeak)
    , maxPeaks_(maxPeaks)
    , maxFramesPerPeak_(maxFramesPerPeak)
    , open_(WaveformPeakData::laneCount(channels), kEmptyPeak)
    , lanes_(open_.size())
{
}

WaveformAccumulator::WaveformAccumulator(uint32_t channels, uint32_t framesPerPeak)
    : WaveformAccumulator(channels, framesPerPeak, std::numeric_limits<uint32_t>::max(), framesPerPeak)
{
}

void WaveformAccumulator::add(const float* interleaved, uint64_t frames)
{
    const auto include = [](WaveformPeak& peak, float sample) {
        peak.low = std::min(peak.low, sample);
        peak.high = std::max(peak.high, sample);
    };
    for (uint64_t frame = 0; frame < frames; ++frame, interleaved += channels_) {
        float sum = 0.0f;
        for (uint32_t channel = 0; channel < channels_; ++channel) {
            include(open_[channel], interleaved[channel]);
            sum += interleaved[channel];
        }
        if (channels_ > 1)
            include(open_[channels_], sum / float(channels_));
        if (++filled_ == framesPerPeak_)
            closePeak();
    }
    frames_ += frames;
}

void WaveformAccumulator::closePeak()
{
    if (lanes_.front().size() == maxPeaks_ && framesPerPeak_ < maxFramesPerPeak_) {
        // The peak still being filled now covers the first half of a wider one.
        widen();
        return;
    }
    for (size_t lane = 0; lane < lanes_.size(); ++lane)
        lanes_[lane].push_back(std::exchange(open_[lane], kEmptyPeak));
    filled_ = 0;
}

void WaveformAccumulator::widen()
{
    for (auto& lane : lanes_) {
        for (size_t i = 0; i < lane.size() / 2; ++i)
            lane[i] = merged(lane[i * 2], lane[i * 2 + 1]);
        lane.resize(lane.size() / 2);
    }
    framesPerPeak_ *= 2;
}

WaveformLevel WaveformAccumulator::finish()
{
    if (filled_ > 0) {
        for (size_t lane = 0; lane < lanes_.size(); ++lane)
            lanes_[lane].push_back(open_[lane]);
    }
    WaveformLevel level{framesPerPeak_, uint32_t(lanes_.front().size()), {}};
    level.peaks.reserve(size_t(level.numPeaks) * lanes_.size());
    for (const auto& lane : lanes_) {
        for (WaveformPeak peak : lane) {
            // Damaged float files can hold samples that are not numbers.
            if (!std::isfinite(peak.low) || !std::isfinite(peak.high) || peak.low > peak.high)
                peak = {};
            level.peaks.push_back(peak);
        }
    }
    return level;
}

}
