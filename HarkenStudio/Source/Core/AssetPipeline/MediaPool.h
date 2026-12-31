
#pragma once

#include "../ProjectPlatform.h"
#include <QObject>
#include <QVector>
#include <QMap>
#include <QHash>
#include <QSet>
#include <QFutureWatcher>
#include <cstdint>
#include <atomic>
#include <memory>

namespace harken::studio {

class AssetRegistry;
class AssetImporter;

struct MediaInfo {
    uint32_t    sourceID = 0;
    QString     relativePath;
    QString     absolutePath;
    MediaStatus status = MediaStatus::Available;
    AudioMetadata metadata;
    bool        isOrphaned = false;
};

struct PoolStats {
    uint32_t totalMedia = 0;
    uint32_t availableCount = 0;
    uint32_t missingCount = 0;
    uint32_t orphanedCount = 0;
    uint64_t totalOriginalBytes = 0;

    QJsonObject toJson() const {
        QJsonObject obj;
        obj["total_media"] = static_cast<qint64>(totalMedia);
        obj["available_count"] = static_cast<qint64>(availableCount);
        obj["missing_count"] = static_cast<qint64>(missingCount);
        obj["orphaned_count"] = static_cast<qint64>(orphanedCount);
        obj["total_original_bytes"] = static_cast<qint64>(totalOriginalBytes);
        return obj;
    }
};

class MediaPool : public QObject
{
    Q_OBJECT

public:
    static MediaPool& instance();

    void beginSourceFileChange();
    void endSourceFileChange();

    // Project root is owned by AssetRegistry; MediaPool reads through it so the
    // two never drift out of sync.
    QString projectRoot() const;


    MediaInfo getMediaInfo(uint32_t sourceID) const;
    QVector<MediaInfo> getAllMedia() const;
    QVector<MediaInfo> getMediaByStatus(MediaStatus status) const;


    MediaStatus computeStatus(uint32_t sourceID, ProjectPlatformId platform = {}) const;
    QMap<uint32_t, MediaStatus> batchGetStatus(const QVector<uint32_t>& sourceIDs,
                                                ProjectPlatformId platform = {}) const;

    int rescan(ProjectPlatformId platform = {});

    PoolStats getStats(ProjectPlatformId platform = {}) const;


    MediaStatus cachedStatus(uint32_t sourceID) const;

    void refreshStatusCacheAsync(ProjectPlatformId platform = {});

    bool refreshSourceFile(uint32_t sourceID, const QString& absolutePath);
    void refreshWaveform(uint32_t sourceID);

signals:
    void mediaStatusChanged(uint32_t sourceID, harken::studio::MediaStatus newStatus);
    void mediaHotSwapped(uint32_t sourceID, const QString& path);
    void statusCacheRefreshed();
    void waveformReady(uint32_t sourceID);

private:
    explicit MediaPool(QObject* parent = nullptr);
    ~MediaPool() override = default;

    MediaPool(const MediaPool&) = delete;
    MediaPool& operator=(const MediaPool&) = delete;

    enum class SourceFileChange { Availability, Contents };
    void synchronizeSourceFiles(const QStringList& paths, SourceFileChange change);
    void synchronizeSourceFilesAsync(const QStringList& paths);
    void trackSourceFileTask(const QFuture<void>& future);
    void commitSourceFile(uint32_t sourceID, const QString& absolutePath,
                          const AudioMetadata& metadata, const QString& contentHash,
                          uint64_t lastModified);

    bool isSourceFileMissing(const AssetInfo& info) const;
    bool isReferencedByAnyObject(uint32_t sourceID) const;
    quint64 currentMediaRevision() const;

    MediaStatus computeStatusInternal(uint32_t sourceID, ProjectPlatformId platform) const;
    void rebuildStatusCache(ProjectPlatformId platform = {}) const;
    void ensureStatusCacheValid(ProjectPlatformId platform = {}) const;
    mutable QHash<uint32_t, MediaStatus> statusCache_;
    mutable bool statusCacheValid_ = false;
    mutable ProjectPlatformId statusCachePlatform_ = {};
    mutable quint64 statusCacheMediaRevision_ = 0;

    std::atomic<bool> asyncRefreshRunning_{false};
    QFutureWatcherBase* sourceRefreshWatcher_ = nullptr;
    QList<QFuture<void>> sourceFileFutures_;
    QStringList sourceRefreshPaths_;
    QSet<QString> deferredSourceRefreshPaths_;
    QSet<uint32_t> deferredWaveformIds_;
    ProjectPlatformId deferredStatusPlatform_;
    bool deferredStatusRefresh_ = false;
    bool projectClosedDuringFileChange_ = false;
    int sourceFileChangeDepth_ = 0;
    uint64_t sourceFileGeneration_ = 0;
    uint64_t sourceRefreshGeneration_ = 0;
    uint64_t cacheGeneration_ = 0;
};

}
