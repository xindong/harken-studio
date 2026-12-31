
#include "MediaPool.h"
#include "AssetRegistry.h"
#include "../ProjectPlatformActivity.h"
#include "AssetImporter.h"
#include "SourceFileSystem.h"
#include "PathUtils.h"
#include "WaveformCache.h"
#include "Core/Build/PackagingBridge.h"
#include "../ProjectManager.h"
#include "../ObjectRegistry.h"
#include "../PlatformContextService.h"
#include <QFutureWatcher>

#include <QFileInfo>
#include <QDir>
#include <QFile>
#include <QDebug>
#include <QDateTime>
#include <QScopeGuard>
#include <QtConcurrent>
#include <utility>

namespace harken::studio {


MediaPool& MediaPool::instance()
{
    static MediaPool inst;
    return inst;
}

void MediaPool::beginSourceFileChange()
{
    if (++sourceFileChangeDepth_ != 1)
        return;
    projectClosedDuringFileChange_ = false;
    ++sourceRefreshGeneration_;
    sourceRefreshWatcher_ = nullptr;
    for (const auto& path : sourceRefreshPaths_)
        deferredSourceRefreshPaths_.insert(path);
    sourceRefreshPaths_.clear();
    deferredStatusRefresh_ |= asyncRefreshRunning_.load();
    for (auto& future : sourceFileFutures_)
        future.cancel();
    for (auto& future : sourceFileFutures_)
        future.waitForFinished();
    sourceFileFutures_.clear();
    asyncRefreshRunning_.store(false);
    WaveformCache::beginSourceFileChange();
    ++sourceFileGeneration_;
}

void MediaPool::endSourceFileChange()
{
    if (--sourceFileChangeDepth_ != 0)
        return;
    const bool resume = !projectClosedDuringFileChange_;
    WaveformCache::endSourceFileChange(resume);
    const auto paths = std::exchange(deferredSourceRefreshPaths_, {});
    const auto waveforms = std::exchange(deferredWaveformIds_, {});
    const bool refreshStatus = std::exchange(deferredStatusRefresh_, false);
    if (!resume)
        return;
    if (!paths.isEmpty())
        synchronizeSourceFilesAsync(paths.values());
    for (const auto sourceID : waveforms)
        refreshWaveform(sourceID);
    if (refreshStatus)
        refreshStatusCacheAsync(deferredStatusPlatform_);
}

void MediaPool::trackSourceFileTask(const QFuture<void>& future)
{
    sourceFileFutures_.removeIf([](const auto& previous) { return previous.isFinished(); });
    sourceFileFutures_.append(future);
}

MediaPool::MediaPool(QObject* parent)
    : QObject(parent)
{
    connect(&WaveformCache::instance(), &WaveformCache::cacheReady, this, [this](const QString& path) {
        const auto* asset = AssetRegistry::instance().findAssetByPath(path);
        if (asset && WaveformCache::isValid(path))
            emit waveformReady(asset->sourceID);
    });
    auto& pm = ProjectManager::instance();
    const auto synchronize = [this](SourceFileChange change) {
        return [this, change](const QStringList& paths) { synchronizeSourceFiles(paths, change); };
    };
    connect(&pm, &ProjectManager::externalFilesAdded, this, synchronize(SourceFileChange::Availability));
    connect(&pm, &ProjectManager::externalFilesRemoved, this, synchronize(SourceFileChange::Availability));
    connect(&pm, &ProjectManager::externalFilesModified, this, synchronize(SourceFileChange::Contents));
    connect(&pm, &ProjectManager::projectOpened, this, [this](ProjectData*) {
        statusCache_.clear();
        statusCacheValid_ = false;
        statusCacheMediaRevision_ = 0;
        ++cacheGeneration_;
        synchronizeSourceFilesAsync(ProjectManager::instance().fileWatcher()->sourceFiles());
        refreshStatusCacheAsync();
    });
    connect(&pm, &ProjectManager::projectClosed, this, [this]() {
        projectClosedDuringFileChange_ = sourceFileChangeDepth_ != 0;
        for (auto& future : sourceFileFutures_)
            future.cancel();
        sourceRefreshWatcher_ = nullptr;
        sourceRefreshPaths_.clear();
        deferredSourceRefreshPaths_.clear();
        deferredWaveformIds_.clear();
        deferredStatusRefresh_ = false;
        ++sourceFileGeneration_;
        ++sourceRefreshGeneration_;
        statusCache_.clear();
        statusCacheValid_ = false;
        statusCacheMediaRevision_ = 0;
        ++cacheGeneration_;
    });

    const auto invalidatePlatforms = [this]() {
        statusCache_.clear();
        statusCacheValid_ = false;
        ++cacheGeneration_;
        refreshStatusCacheAsync();
    };
    connect(&pm, &ProjectManager::targetPlatformsChanged, this, invalidatePlatforms);
    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, invalidatePlatforms);
    connect(&AssetRegistry::instance(), &AssetRegistry::assetModified, this, invalidatePlatforms);
    connect(&AssetRegistry::instance(), &AssetRegistry::assetModified, this, [this](uint32_t sourceID) {
        if (sourceFileChangeDepth_ != 0)
            deferredWaveformIds_.insert(sourceID);
    });
    connect(&AssetRegistry::instance(), &AssetRegistry::assetRegistered, this, invalidatePlatforms);
    connect(&AssetRegistry::instance(), &AssetRegistry::assetUnregistered, this, invalidatePlatforms);

    connect(this, &MediaPool::mediaStatusChanged, this, [this](uint32_t sourceID, MediaStatus) {
        statusCache_.remove(sourceID);
    });
    connect(this, &MediaPool::mediaHotSwapped, this, [this](uint32_t sourceID, const QString&) {
        statusCache_.remove(sourceID);
    });
}


QString MediaPool::projectRoot() const
{
    return AssetRegistry::instance().projectRoot();
}


MediaInfo MediaPool::getMediaInfo(uint32_t sourceID) const
{
    MediaInfo info;
    info.sourceID = sourceID;

    const AssetInfo* asset = AssetRegistry::instance().getAsset(sourceID);
    if (!asset) {
        info.status = MediaStatus::Missing;
        return info;
    }

    info.relativePath   = asset->relativePath;
    info.absolutePath   = asset->absolutePath;
    info.metadata       = asset->metadata;
    info.isOrphaned     = asset->isOrphaned;

    const QString runtimePath = harken::studio::bridge::mediaRegistryFindPath(sourceID);
    if (!runtimePath.isEmpty()) {
        info.absolutePath = runtimePath;
    }

    info.status = computeStatus(sourceID);
    return info;
}

QVector<MediaInfo> MediaPool::getAllMedia() const
{
    QVector<MediaInfo> result;
    QList<uint32_t> ids = AssetRegistry::instance().getAllSourceIDs();
    result.reserve(ids.size());

    for (uint32_t id : ids) {
        result.append(getMediaInfo(id));
    }

    return result;
}

QVector<MediaInfo> MediaPool::getMediaByStatus(MediaStatus status) const
{
    QVector<MediaInfo> result;
    QList<uint32_t> ids = AssetRegistry::instance().getAllSourceIDs();

    for (uint32_t id : ids) {
        MediaInfo mi = getMediaInfo(id);
        if (mi.status == status) {
            result.append(std::move(mi));
        }
    }

    return result;
}


MediaStatus MediaPool::computeStatus(uint32_t sourceID, ProjectPlatformId platform) const
{
    if (platform.isNull()) platform = PlatformContextService::instance().context().primary;
    if (statusCacheMediaRevision_ != currentMediaRevision())
        ensureStatusCacheValid(platform);
    if (statusCacheValid_ && statusCachePlatform_ == platform) {
        auto it = statusCache_.find(sourceID);
        if (it != statusCache_.end())
            return it.value();
    }

    return computeStatusInternal(sourceID, platform);
}

MediaStatus MediaPool::computeStatusInternal(uint32_t sourceID, ProjectPlatformId) const
{
    const AssetInfo* asset = AssetRegistry::instance().getAsset(sourceID);
    if (!asset)
        return MediaStatus::Missing;

    if (isSourceFileMissing(*asset))
        return MediaStatus::Missing;

    if (asset->isOrphaned || !isReferencedByAnyObject(sourceID))
        return MediaStatus::Orphaned;

    return MediaStatus::Available;
}

MediaStatus MediaPool::cachedStatus(uint32_t sourceID) const
{
    auto it = statusCache_.find(sourceID);
    if (statusCachePlatform_ == PlatformContextService::instance().context().primary
        && it != statusCache_.end()) {
        if (it.value() == MediaStatus::Missing || statusCacheMediaRevision_ == currentMediaRevision())
            return it.value();
        const AssetInfo* asset = AssetRegistry::instance().getAsset(sourceID);
        return asset && !asset->isOrphaned && isReferencedByAnyObject(sourceID)
            ? MediaStatus::Available : MediaStatus::Orphaned;
    }
    return AssetRegistry::instance().contains(sourceID) ? MediaStatus::Available : MediaStatus::Missing;
}

QMap<uint32_t, MediaStatus> MediaPool::batchGetStatus(
    const QVector<uint32_t>& sourceIDs, ProjectPlatformId platform) const
{
    QMap<uint32_t, MediaStatus> result;
    for (uint32_t id : sourceIDs) {
        result[id] = computeStatus(id, platform);
    }
    return result;
}

int MediaPool::rescan(ProjectPlatformId platform)
{
    if (platform.isNull()) platform = PlatformContextService::instance().context().primary;
    statusCacheValid_ = false;
    ++cacheGeneration_;
    const int queued = AssetRegistry::instance().getAllSourceIDs().size();
    refreshStatusCacheAsync(platform);
    return queued;
}


PoolStats MediaPool::getStats(ProjectPlatformId platform) const
{
    if (platform.isNull()) platform = PlatformContextService::instance().context().primary;
    ensureStatusCacheValid(platform);

    PoolStats stats;
    QList<uint32_t> ids = AssetRegistry::instance().getAllSourceIDs();
    stats.totalMedia = static_cast<uint32_t>(ids.size());

    for (uint32_t id : ids) {
        const AssetInfo* asset = AssetRegistry::instance().getAsset(id);
        if (!asset) continue;

        stats.totalOriginalBytes += asset->metadata.fileSize;

        MediaStatus s = statusCache_.value(id, MediaStatus::Available);
        switch (s) {
            case MediaStatus::Available:   ++stats.availableCount; break;
            case MediaStatus::Missing:    ++stats.missingCount; break;
            case MediaStatus::Orphaned:   ++stats.orphanedCount; break;
            default: break;
        }
    }

    return stats;
}


bool MediaPool::isSourceFileMissing(const AssetInfo& info) const
{
    if (projectRoot().isEmpty())
        return true;

    QString absPath = info.absolutePath;
    if (absPath.isEmpty()) {
        absPath = PathUtils::toAbsolutePath(
            info.relativePath, PathUtils::getAudioSourcesDir(projectRoot()));
    }

    return !QFileInfo(absPath).isFile();
}

bool MediaPool::isReferencedByAnyObject(uint32_t sourceID) const
{
    const ProjectData* project = ProjectManager::instance().currentProject();
    if (!project || sourceID == 0)
        return false;
    return project->registry().isMediaReferenced(sourceID);
}

quint64 MediaPool::currentMediaRevision() const
{
    const ProjectData* project = ProjectManager::instance().currentProject();
    return project ? project->registry().mediaRevision() : 0;
}


void MediaPool::rebuildStatusCache(ProjectPlatformId platform) const
{
    const quint64 mediaRevision = currentMediaRevision();
    statusCache_.clear();
    QList<uint32_t> ids = AssetRegistry::instance().getAllSourceIDs();
    statusCache_.reserve(ids.size());

    for (uint32_t id : ids) {
        statusCache_[id] = computeStatusInternal(id, platform);
    }

    statusCachePlatform_ = platform;
    statusCacheMediaRevision_ = mediaRevision;
    statusCacheValid_ = true;
}

void MediaPool::ensureStatusCacheValid(ProjectPlatformId platform) const
{
    if (!statusCacheValid_ || statusCachePlatform_ != platform
        || statusCacheMediaRevision_ != currentMediaRevision()) {
        rebuildStatusCache(platform);
    }
}


void MediaPool::refreshStatusCacheAsync(ProjectPlatformId platform)
{
    if (sourceFileChangeDepth_ != 0) {
        deferredStatusRefresh_ = true;
        deferredStatusPlatform_ = platform;
        return;
    }
    if (platform.isNull()) platform = PlatformContextService::instance().context().primary;
    bool expected = false;
    if (!asyncRefreshRunning_.compare_exchange_strong(expected, true))
        return;

    const quint64 mediaRevision = currentMediaRevision();
    QList<uint32_t> ids = AssetRegistry::instance().getAllSourceIDs();
    QHash<uint32_t, bool> refCacheSnapshot;
    refCacheSnapshot.reserve(ids.size());
    for (uint32_t id : ids)
        refCacheSnapshot.insert(id, isReferencedByAnyObject(id));
    QString projRoot = projectRoot();

    auto mediaSnapshot = AssetRegistry::instance().buildSnapshot(false);

    uint64_t startGeneration = cacheGeneration_;
    const auto sourceGeneration = sourceFileGeneration_;

    const auto future = QtConcurrent::run([this, platform, ids, refCacheSnapshot,
                       mediaSnapshot = std::move(mediaSnapshot), projRoot, startGeneration,
                       sourceGeneration, mediaRevision](QPromise<void>& promise) mutable {
        bool publicationQueued = false;
        const auto finish = qScopeGuard([&] {
            if (!publicationQueued)
                asyncRefreshRunning_.store(false);
        });
        try {
        QHash<uint32_t, MediaStatus> newCache;
        newCache.reserve(ids.size());

        for (uint32_t id : ids) {
            if (promise.isCanceled())
                return;
            auto snapIt = mediaSnapshot.assets.find(id);
            if (snapIt == mediaSnapshot.assets.end()) {
                newCache[id] = MediaStatus::Missing;
                continue;
            }
            AssetInfo& snap = snapIt.value();

            QString absPath = snap.absolutePath;
            if (absPath.isEmpty() && !projRoot.isEmpty()) {
                absPath = PathUtils::toAbsolutePath(
                    snap.relativePath, PathUtils::getAudioSourcesDir(projRoot));
            }
            if (!QFileInfo(absPath).isFile()) {
                newCache[id] = MediaStatus::Missing;
                continue;
            }

            if (snap.isOrphaned || !refCacheSnapshot.value(id, false)) {
                newCache[id] = MediaStatus::Orphaned;
                continue;
            }

            newCache[id] = MediaStatus::Available;
        }

        QMetaObject::invokeMethod(this, [this, platform, startGeneration, sourceGeneration,
                                       mediaRevision, cache = std::move(newCache)]() {
            if (sourceGeneration != sourceFileGeneration_)
                return;
            if (cacheGeneration_ != startGeneration || mediaRevision != currentMediaRevision()) {
                asyncRefreshRunning_.store(false);
                refreshStatusCacheAsync();
                return;
            }
            statusCache_ = std::move(cache);
            statusCachePlatform_ = platform;
            statusCacheMediaRevision_ = mediaRevision;
            statusCacheValid_ = true;
            asyncRefreshRunning_.store(false);
            emit statusCacheRefreshed();
        }, Qt::QueuedConnection);
        publicationQueued = true;

        } catch (...) {
            asyncRefreshRunning_.store(false);
            qWarning() << "[MediaPool] Async status refresh failed with exception";
        }
    });
    trackSourceFileTask(future);
}


void MediaPool::synchronizeSourceFiles(const QStringList& paths, SourceFileChange change)
{
    if (sourceFileChangeDepth_ != 0) {
        for (const auto& path : paths)
            deferredSourceRefreshPaths_.insert(path);
        return;
    }
    auto& registry = AssetRegistry::instance();
    AssetImporter importer;
    const QDir audioRoot(PathUtils::getAudioSourcesDir(projectRoot()));
    for (const QString& path : paths) {
        if (!AssetImporter::isFormatSupported(path)) continue;
        const AssetInfo* asset = registry.findAssetByPath(path);
        if (asset) {
            const uint32_t sourceID = asset->sourceID;
            const QString hash = asset->contentHash;
            if (registry.sourceFileExists(sourceID)) {
                if (!refreshSourceFile(sourceID, path)) continue;
                // A file that is back needs announcing even with the same contents. One that was only touched does not.
                if (change == SourceFileChange::Availability && registry.getAsset(sourceID)->contentHash == hash)
                    emit registry.assetModified(sourceID);
            } else {
                emit registry.assetModified(sourceID);
            }
        } else if (QFileInfo(path).isFile()) {
            AssetInfo info;
            info.metadata = importer.analyzeFile(path);
            if (info.metadata.sampleRate == 0 || info.metadata.totalSamples == 0) continue;
            info.contentHash = AssetImporter::computeContentHash(path);
            if (info.contentHash.isEmpty()) continue;
            info.sourceID = registry.allocateStableID();
            info.relativePath = audioRoot.relativeFilePath(path);
            info.absolutePath = path;
            info.lastModified = QFileInfo(path).lastModified().toSecsSinceEpoch();
            if (registry.registerAsset(info, false)) {
                harken::studio::bridge::mediaRegistryRegister(info.sourceID, path);
                refreshWaveform(info.sourceID);
            }
        }
    }
}

void MediaPool::synchronizeSourceFilesAsync(const QStringList& paths)
{
    if (sourceFileChangeDepth_ != 0) {
        for (const auto& path : paths)
            deferredSourceRefreshPaths_.insert(path);
        return;
    }
    if (sourceRefreshWatcher_) sourceRefreshWatcher_->cancel();
    sourceRefreshPaths_ = paths;
    const auto generation = ++sourceRefreshGeneration_;
    struct SourceRefresh {
        QString path;
        std::optional<AssetInfo> original;
        AudioMetadata metadata;
        QString contentHash;
        qint64 size = 0;
        QDateTime modified;
    };
    QVector<SourceRefresh> sources;
    const auto& registry = AssetRegistry::instance();
    for (const auto& path : paths) {
        if (!AssetImporter::isFormatSupported(path)) continue;
        SourceRefresh source;
        source.path = path;
        if (const auto* asset = registry.findAssetByPath(path))
            source.original = *asset;
        sources.append(std::move(source));
    }
    auto* watcher = new QFutureWatcher<SourceRefresh>(this);
    sourceRefreshWatcher_ = watcher;
    connect(watcher, &QFutureWatcher<SourceRefresh>::finished, this, [this, watcher, generation]() {
        if (generation == sourceRefreshGeneration_) {
            sourceRefreshWatcher_ = nullptr;
            sourceRefreshPaths_.clear();
        }
        watcher->deleteLater();
    });
    connect(watcher, &QFutureWatcher<SourceRefresh>::resultReadyAt, this, [this, watcher, generation](int index) {
        if (watcher->isCanceled() || generation != sourceRefreshGeneration_) return;
        const auto source = watcher->resultAt(index);
        const QFileInfo file(source.path);
        if (!file.isFile() || file.size() != source.size || file.lastModified() != source.modified)
            return;
        auto& registry = AssetRegistry::instance();
        const auto* current = registry.findAssetByPath(source.path);
        if (source.original) {
            const auto& original = *source.original;
            if (!current || current->sourceID != original.sourceID
                || current->relativePath != original.relativePath
                || current->absolutePath != original.absolutePath
                || current->contentHash != original.contentHash
                || current->lastModified != original.lastModified
                || !audioMetadataEqual(current->metadata, original.metadata))
                return;
            commitSourceFile(original.sourceID, source.path, source.metadata, source.contentHash,
                static_cast<uint64_t>(source.modified.toSecsSinceEpoch()));
        } else if (!current) {
            AssetInfo info;
            info.sourceID = registry.allocateStableID();
            info.relativePath = QDir(PathUtils::getAudioSourcesDir(projectRoot())).relativeFilePath(source.path);
            info.absolutePath = source.path;
            info.metadata = source.metadata;
            info.contentHash = source.contentHash;
            info.lastModified = static_cast<uint64_t>(source.modified.toSecsSinceEpoch());
            if (registry.registerAsset(info, false)) {
                harken::studio::bridge::mediaRegistryRegister(info.sourceID, source.path);
                refreshWaveform(info.sourceID);
            }
        }
    });
    const auto future = QtConcurrent::run([sources = std::move(sources)](QPromise<SourceRefresh>& promise) {
        AssetImporter importer;
        for (auto source : sources) {
            if (promise.isCanceled()) return;
            const QFileInfo before(source.path);
            if (!before.isFile()) continue;
            source.size = before.size();
            source.modified = before.lastModified();
            source.metadata = importer.analyzeFile(source.path);
            if (source.metadata.sampleRate == 0 || source.metadata.totalSamples == 0) continue;
            if (promise.isCanceled()) return;
            source.contentHash = AssetImporter::computeContentHash(source.path);
            if (source.contentHash.isEmpty()) continue;
            const QFileInfo after(source.path);
            if (!after.isFile() || after.size() != source.size || after.lastModified() != source.modified)
                continue;
            promise.addResult(std::move(source));
        }
    });
    watcher->setFuture(future);
    trackSourceFileTask(QFuture<void>(future));
}

void MediaPool::refreshWaveform(uint32_t sourceID)
{
    if (sourceFileChangeDepth_ != 0) {
        deferredWaveformIds_.insert(sourceID);
        return;
    }
    const auto* asset = AssetRegistry::instance().getAsset(sourceID);
    if (!asset || WaveformCache::isValid(asset->absolutePath)) return;
    WaveformCache::generateAsync(asset->absolutePath);
}

bool MediaPool::refreshSourceFile(uint32_t sourceID, const QString& absolutePath)
{
    if (!AssetRegistry::instance().getAsset(sourceID)
        || !QFileInfo::exists(absolutePath))
        return false;

    AssetImporter importer;
    importer.setProjectRoot(projectRoot());
    const AudioMetadata metadata = importer.analyzeFile(absolutePath);
    if (metadata.sampleRate == 0 || metadata.totalSamples == 0)
        return false;
    const QString contentHash = AssetImporter::computeContentHash(absolutePath);
    if (contentHash.isEmpty())
        return false;

    const uint64_t lastModified = static_cast<uint64_t>(
        QFileInfo(absolutePath).lastModified().toSecsSinceEpoch());
    commitSourceFile(sourceID, absolutePath, metadata, contentHash, lastModified);
    return true;
}

void MediaPool::commitSourceFile(uint32_t sourceID, const QString& absolutePath,
                                 const AudioMetadata& metadata, const QString& contentHash,
                                 uint64_t lastModified)
{
    const bool changed = AssetRegistry::instance().updateSourceFile(
        sourceID, metadata, absolutePath, contentHash, lastModified);
    if (changed) {
        WaveformCache::remove(absolutePath);
    }
    refreshWaveform(sourceID);
    harken::studio::bridge::mediaRegistryRegister(sourceID, absolutePath);
    if (changed)
        emit mediaStatusChanged(sourceID, MediaStatus::Available);
    emit mediaHotSwapped(sourceID, absolutePath);
}

}
