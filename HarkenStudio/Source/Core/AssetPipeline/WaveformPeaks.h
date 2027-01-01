#pragma once

#include <QString>

#include <cstdint>
#include <vector>

namespace harken::studio {

struct WaveformPeak
{
    float low = 0.0f;
    float high = 0.0f;
};

// The extremes of a stretch of audio, one peak per framesPerPeak frames.
// Lanes hold the channels in order, followed by their mix when there is more than one.
struct WaveformLevel
{
    uint32_t framesPerPeak = 1;
    uint32_t numPeaks = 0;
    std::vector<WaveformPeak> peaks;

    const WaveformPeak* lane(uint32_t index) const { return peaks.data() + size_t(index) * numPeaks; }
};

struct WaveformPeakData
{
    QString path;
    uint32_t numChannels = 0;
    uint32_t sampleRate = 0;
    uint64_t totalFrames = 0;
    std::vector<WaveformLevel> levels; // The whole file, finest first.

    static uint32_t laneCount(uint32_t channels) { return channels > 1 ? channels + 1 : channels; }

    bool isValid() const { return totalFrames > 0 && numChannels > 0 && !levels.empty(); }
    uint32_t mixLane() const { return laneCount(numChannels) - 1; }
    // The coarsest level that has a peak for every column, or the finest one there is.
    const WaveformLevel& levelFor(double framesPerColumn) const;
};

WaveformLevel coarserWaveformLevel(const WaveformLevel& level, uint32_t lanes, uint32_t factor);
std::vector<WaveformLevel> buildWaveformLevels(WaveformLevel finest, uint32_t lanes);

class WaveformAccumulator
{
public:
    // Peaks keep framesPerPeak until there are more than maxPeaks, then widen up to maxFramesPerPeak.
    WaveformAccumulator(uint32_t channels, uint32_t framesPerPeak, uint32_t maxPeaks, uint32_t maxFramesPerPeak);
    WaveformAccumulator(uint32_t channels, uint32_t framesPerPeak);

    void add(const float* interleaved, uint64_t frames);
    uint64_t frames() const { return frames_; }
    WaveformLevel finish();

private:
    void closePeak();
    void widen();

    uint32_t channels_;
    uint32_t framesPerPeak_;
    uint32_t maxPeaks_;
    uint32_t maxFramesPerPeak_;
    uint32_t filled_ = 0;
    uint64_t frames_ = 0;
    std::vector<WaveformPeak> open_;
    std::vector<std::vector<WaveformPeak>> lanes_;
};

}
