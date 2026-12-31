#include "WaveformDetail.h"

#include "WaveformCache.h"

#include <QFutureWatcher>
#include <QTimer>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>
#include <cmath>

namespace harken::studio {

namespace {

constexpr uint32_t kTilePeaks = 4096;
constexpr qsizetype kTileBytes = 64 * 1024 * 1024;
constexpr int kInterruptedRetryMs = 200;

uint32_t detailFramesPerPeak(double framesPerColumn)
{
    uint32_t framesPerPeak = 64;
    while (framesPerPeak > 1 && framesPerPeak > framesPerColumn)
        framesPerPeak /= 4;
    return framesPerPeak;
}

}

WaveformDetail& WaveformDetail::instance()
{
    static WaveformDetail detail;
    return detail;
}

WaveformDetail::WaveformDetail()
    : tiles_(kTileBytes)
{
    pool_.setMaxThreadCount(2);
    connect(&WaveformCache::instance(), &WaveformCache::cacheReady, this, [this](const QString& path) {
        for (const TileKey& key : tiles_.keys())
            if (key.path == path)
                tiles_.remove(key);
        reading_.remove(path);
        unreadable_.remove(path);
    });
}

WaveformSlice WaveformDetail::mixSlice(const WaveformPeakData& data, double startFrame, double frameCount, int columns)
{
    const auto frameAt = [&](double frame) {
        return uint64_t(std::clamp(frame, 0.0, double(data.totalFrames)));
    };
    const uint64_t begin = frameAt(std::floor(startFrame));
    const uint64_t end = frameAt(std::ceil(startFrame + frameCount) + 1.0);
    if (columns <= 0 || begin >= end)
        return {};

    const double framesPerColumn = frameCount / columns;
    const WaveformLevel& level = data.levelFor(framesPerColumn);
    const WaveformPeak* cached = level.lane(data.mixLane());
    if (level.framesPerPeak == 1 || level.framesPerPeak <= framesPerColumn) {
        const uint64_t first = begin / level.framesPerPeak;
        return {first * level.framesPerPeak, level.framesPerPeak, true,
                {cached + first, cached + (end - 1) / level.framesPerPeak + 1}};
    }

    const uint32_t step = detailFramesPerPeak(framesPerColumn);
    const uint64_t tileFrames = uint64_t(step) * kTilePeaks;
    const uint64_t firstPeak = begin / step;
    const uint64_t lastPeak = (end - 1) / step;
    WaveformSlice slice{firstPeak * step, step, true, {}};
    slice.peaks.reserve(lastPeak - firstPeak + 1);
    for (uint64_t peak = firstPeak; peak <= lastPeak;) {
        const uint64_t tileEnd = std::min((peak / kTilePeaks + 1) * kTilePeaks, lastPeak + 1);
        const WaveformLevel* tile = tiles_.object({data.path, step, peak / kTilePeaks});
        if (tile) {
            const WaveformPeak* source = tile->lane(data.mixLane());
            const uint64_t offset = peak % kTilePeaks;
            slice.peaks.insert(slice.peaks.end(), source + offset, source + offset + (tileEnd - peak));
            peak = tileEnd;
        } else {
            // Until it is read, the closest detail from an earlier zoom step stands in.
            slice.complete = false;
            const WaveformPeak* source = cached;
            uint32_t sourceStep = level.framesPerPeak;
            uint64_t sourceStart = 0;
            for (uint32_t coarser = step * 4; coarser < level.framesPerPeak; coarser *= 4) {
                const uint64_t index = peak * step / coarser / kTilePeaks;
                if (const WaveformLevel* earlier = tiles_.object({data.path, coarser, index})) {
                    source = earlier->lane(data.mixLane());
                    sourceStep = coarser;
                    sourceStart = index * kTilePeaks;
                    break;
                }
            }
            for (; peak < tileEnd; ++peak)
                slice.peaks.push_back(source[peak * step / sourceStep - sourceStart]);
        }
    }

    // Half a view on both sides is read ahead, so that scrolling stays sharp.
    const uint64_t firstTile = frameAt(startFrame - frameCount / 2.0) / tileFrames;
    const uint64_t lastTile = (std::max(end, frameAt(startFrame + frameCount * 1.5)) - 1) / tileFrames;
    request(data, step, firstTile, lastTile);
    return slice;
}

void WaveformDetail::request(const WaveformPeakData& data, uint32_t framesPerPeak, uint64_t firstTile, uint64_t lastTile)
{
    const QString path = data.path;
    if (reading_.contains(path) || unreadable_.contains(path))
        return;
    while (firstTile <= lastTile && tiles_.contains({path, framesPerPeak, firstTile}))
        ++firstTile;
    while (lastTile > firstTile && tiles_.contains({path, framesPerPeak, lastTile}))
        --lastTile;
    if (firstTile > lastTile)
        return;

    const uint32_t lanes = WaveformPeakData::laneCount(data.numChannels);
    const uint64_t tileFrames = uint64_t(framesPerPeak) * kTilePeaks;
    const uint64_t start = firstTile * tileFrames;
    const uint64_t count = std::min((lastTile + 1) * tileFrames, data.totalFrames) - start;
    const quint64 read = ++lastRead_;
    reading_.insert(path, read);
    auto* watcher = new QFutureWatcher<WaveformCache::RangeRead>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [=, this] {
        watcher->deleteLater();
        if (reading_.value(path) != read)
            return;
        reading_.remove(path);
        const auto result = watcher->result();
        const WaveformLevel& level = result.level;
        if (result.interrupted) {
            QTimer::singleShot(kInterruptedRetryMs, this, [this, path] { emit ready(path); });
            return;
        }
        if (level.peaks.size() != size_t(level.numPeaks) * lanes
            || level.numPeaks != (count + framesPerPeak - 1) / framesPerPeak) {
            unreadable_.insert(path);
            return;
        }
        for (uint32_t first = 0; first < level.numPeaks; first += kTilePeaks) {
            const uint32_t peaks = std::min(kTilePeaks, level.numPeaks - first);
            auto* tile = new WaveformLevel{framesPerPeak, peaks, {}};
            tile->peaks.reserve(size_t(peaks) * lanes);
            for (uint32_t lane = 0; lane < lanes; ++lane)
                tile->peaks.insert(tile->peaks.end(), level.lane(lane) + first, level.lane(lane) + first + peaks);
            tiles_.insert({path, framesPerPeak, firstTile + first / kTilePeaks}, tile,
                          qsizetype(tile->peaks.size() * sizeof(WaveformPeak)));
        }
        emit ready(path);
    });
    watcher->setFuture(QtConcurrent::run(&pool_, [path, start, count, framesPerPeak] {
        return WaveformCache::readRange(path, start, count, framesPerPeak);
    }));
}

}
