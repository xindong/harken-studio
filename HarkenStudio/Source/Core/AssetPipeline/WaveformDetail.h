#pragma once

#include "WaveformPeaks.h"

#include <QCache>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QThreadPool>

namespace harken::studio {

// One lane of peaks around a visible range.
struct WaveformSlice
{
    uint64_t startFrame = 0;
    uint32_t framesPerPeak = 1;
    bool complete = true; // False while parts still stand in from a coarser level.
    std::vector<WaveformPeak> peaks;
};

// Gives every view the peaks its zoom needs. The cached waveform answers right away.
// Closer than that, the source is read in the background and ready() follows.
class WaveformDetail : public QObject
{
    Q_OBJECT

public:
    static WaveformDetail& instance();

    WaveformSlice mixSlice(const WaveformPeakData& data, double startFrame, double frameCount, int columns);

signals:
    void ready(const QString& audioFilePath);

private:
    struct TileKey
    {
        QString path;
        uint32_t framesPerPeak = 0;
        uint64_t index = 0;
        bool operator==(const TileKey&) const = default;
    };
    friend size_t qHash(const TileKey& key, size_t seed)
    {
        return qHashMulti(seed, key.path, key.framesPerPeak, key.index);
    }

    WaveformDetail();
    void request(const WaveformPeakData& data, uint32_t framesPerPeak, uint64_t firstTile, uint64_t lastTile);

    QCache<TileKey, WaveformLevel> tiles_;
    QHash<QString, quint64> reading_;
    QSet<QString> unreadable_;
    quint64 lastRead_ = 0;
    QThreadPool pool_;
};

}
