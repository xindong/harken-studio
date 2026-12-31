
#pragma once

#include "WaveformPeaks.h"

#include <QByteArray>
#include <QFuture>
#include <QObject>
#include <QString>

#include <cstdint>
#include <memory>

namespace harken::studio {

struct ProjectData;

class WaveformCache : public QObject
{
    Q_OBJECT

public:
    struct RangeRead
    {
        WaveformLevel level;
        bool interrupted = false; // Source files were being changed. The same read can succeed later.
    };

    static WaveformCache& instance();

    static void beginSourceFileChange();
    static void endSourceFileChange(bool regenerate = true);

    static bool generate(const QString& audioFilePath);

    static QFuture<bool> generateAsync(const QString& audioFilePath);

    // The published VKD of a source, made from its cached waveform.
    static bool readForBuild(const QString& inputPath,
                            const QString& originalPath,
                            const QString& sourceContentHash,
                            QByteArray& bytes,
                            const QByteArray& expectedWaveformState = {},
                            QByteArray* actualWaveformState = nullptr);

    static std::shared_ptr<const WaveformPeakData> loadShared(const QString& audioFilePath);

    // Reads finer peaks than the cache keeps straight from the source. Has no peaks when it fails.
    static RangeRead readRange(const QString& audioFilePath, uint64_t startFrame, uint64_t frameCount,
                               uint32_t framesPerPeak);

    static bool isValid(const QString& audioFilePath);

    static QString cachePath(const QString& audioFilePath);

    static bool remove(const QString& audioFilePath);

    static QFuture<int> rebuildAllAsync(const struct ProjectData* project,
                                         const QString& audioSourcesDir,
                                         int maxConcurrent = 4);

signals:
    void cacheReady(const QString& audioFilePath);

private:
    WaveformCache() = default;

    static bool generateForRevision(const QString& audioFilePath,
                                    quint64 revision,
                                    const QString& originalPath = {},
                                    const QString& sourceContentHash = {});
    static bool publish(const QString& audioFilePath,
                        const QByteArray& bytes,
                        qint64 sourceFileSize,
                        qint64 sourceMtime,
                        quint64 revision,
                        const QString& sourceContentHash,
                        bool capturedSource);
};

}
