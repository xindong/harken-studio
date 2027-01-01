
#include "WaveformCache.h"
#include "AudioFormatCatalog.h"
#include "AssetRegistry.h"
#include "CacheArtifactWriter.h"
#include "SourceFileState.h"
#include "PathUtils.h"
#include "Utils/AudioFileReader.h"

#include "../ObjectRegistry.h"
#include "../ProjectTypes.h"

#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QDataStream>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSemaphore>
#include <QSet>
#include <QWaitCondition>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <QtConcurrent/QtConcurrent>

#include "Core/Build/PackagingBridge.h"

namespace harken::studio {

namespace {

constexpr uint32_t kVkdMagic = 0x41444B56;

// The working copy in the project cache: a header, then the finest level.
constexpr uint32_t kCacheVersion = 3;
constexpr uint32_t kCacheHeaderSize = 48;
constexpr uint32_t kCachedPeaks = 16384;
constexpr uint32_t kCachedFramesPerPeak = 256;

// The copy published next to a Pack. The integration reads this version only.
constexpr uint32_t kPublishedVersion = 2;
constexpr uint32_t kPublishedHeaderSize = 32;
constexpr uint32_t kPublishedSectionSize = 12;
constexpr uint32_t kPublishedWave = 0x45564157;
constexpr uint32_t kPublishedWaveHeaderSize = 24;
constexpr uint32_t kPublishedPeaks = 2048;

QMutex& waveformWriteMutex()
{
    static QMutex mutex;
    return mutex;
}

QHash<QString, quint64>& waveformRevisions()
{
    static QHash<QString, quint64> revisions;
    return revisions;
}

int waveformChangeDepth = 0;
int waveformActiveReads = 0;
QWaitCondition waveformReadersIdle;
std::atomic<quint64> waveformReadEpoch{0};
QSet<QString> deferredWaveforms;
QHash<QString, quint64> pendingWaveforms;

struct SharedWaveform
{
    qint64 sourceSize;
    qint64 sourceMtime;
    qint64 cacheSize;
    qint64 cacheMtime;
    std::weak_ptr<const WaveformPeakData> data;
};

QHash<QString, SharedWaveform>& sharedWaveforms()
{
    static QHash<QString, SharedWaveform> waveforms;
    return waveforms;
}

std::atomic<quint64>& waveformRevisionCounter()
{
    static std::atomic<quint64> counter{0};
    return counter;
}

QString normalizedAudioPath(const QString& audioFilePath)
{
    return PathUtils::normalizeToUnix(
        QDir::cleanPath(QFileInfo(audioFilePath).absoluteFilePath()));
}

quint64 beginWaveformGeneration(const QString& audioFilePath)
{
    QMutexLocker lock(&waveformWriteMutex());
    const QString path = normalizedAudioPath(audioFilePath);
    if (waveformChangeDepth != 0) {
        deferredWaveforms.insert(path);
        return 0;
    }
    const quint64 revision = waveformRevisionCounter().fetch_add(1, std::memory_order_relaxed) + 1;
    waveformRevisions()[path] = revision;
    pendingWaveforms.insert(path, revision);
    return revision;
}

bool isCurrentWaveformGeneration(const QString& audioFilePath, quint64 revision)
{
    return revision != 0 && waveformRevisions().value(normalizedAudioPath(audioFilePath)) == revision;
}

class WaveformReadScope
{
public:
    explicit WaveformReadScope(const QString& path = {}, quint64 revision = 0)
        : path_(path.isEmpty() ? QString() : normalizedAudioPath(path)), revision_(revision)
    {
        QMutexLocker lock(&waveformWriteMutex());
        if (waveformChangeDepth != 0
            || (!path.isEmpty() && !isCurrentWaveformGeneration(path, revision)))
            return;
        epoch_ = waveformReadEpoch.load(std::memory_order_relaxed);
        active_ = true;
        ++waveformActiveReads;
    }

    ~WaveformReadScope()
    {
        QMutexLocker lock(&waveformWriteMutex());
        if (revision_ != 0 && pendingWaveforms.value(path_) == revision_)
            pendingWaveforms.remove(path_);
        if (active_ && --waveformActiveReads == 0)
            waveformReadersIdle.wakeAll();
    }

    bool active() const { return active_; }
    bool cancelled() const
    {
        return epoch_ != waveformReadEpoch.load(std::memory_order_relaxed);
    }

private:
    QString path_;
    quint64 revision_ = 0;
    quint64 epoch_ = 0;
    bool active_ = false;
};

QString waveformCachePathForAudio(const QString& audioFilePath)
{
    const QString absPath = QDir::cleanPath(QFileInfo(audioFilePath).absoluteFilePath());
    const QString unixPath = PathUtils::normalizeToUnix(absPath);
    const QString marker = QStringLiteral("/") + QString::fromLatin1(PathUtils::AUDIO_SOURCES_DIR) + QStringLiteral("/");
    const int markerIndex = unixPath.indexOf(marker, 0, Qt::CaseInsensitive);
    if (markerIndex < 0) {
        return absPath + QStringLiteral(".vkd");
    }

    const QString projectRoot = unixPath.left(markerIndex);
    const QString relativeAudioPath = unixPath.mid(markerIndex + marker.size());
    const QString waveformRoot = PathUtils::getWaveformCacheDir(projectRoot);
    const QString vkdPath = QDir(waveformRoot).filePath(relativeAudioPath + QStringLiteral(".vkd"));
    QDir().mkpath(QFileInfo(vkdPath).absolutePath());
    return vkdPath;
}

QString waveformSourceHash(const QString& audioFilePath,
                           const QString& identityPath,
                           quint64 revision)
{
    const QString identity = normalizedAudioPath(identityPath);
    const auto epoch = waveformReadEpoch.load(std::memory_order_relaxed);
    const auto canceled = [&] {
        if (epoch != waveformReadEpoch.load(std::memory_order_relaxed))
            return true;
        QMutexLocker lock(&waveformWriteMutex());
        return waveformChangeDepth != 0 || revision == 0
            || waveformRevisions().value(identity) != revision;
    };
    if (canceled())
        return {};
    AudioFileReader file(audioFilePath);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.openReadOnly())
        return {};
    std::array<char, 64 * 1024> buffer;
    for (;;) {
        if (canceled())
            return {};
        const auto count = file.read(buffer.data(), static_cast<qint64>(buffer.size()));
        if (count < 0)
            return {};
        if (count == 0)
            break;
        hash.addData(QByteArrayView(buffer.data(), count));
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool readVerifiedWaveform(const QString& vkdPath, const QByteArray& expectedState, QByteArray& bytes)
{
    QFile waveform(vkdPath);
    if (expectedState.isEmpty() || !openSourceFile(waveform)
        || outputFileState(waveform) != expectedState)
        return false;
    bytes = waveform.readAll();
    return waveform.error() == QFileDevice::NoError;
}

struct CacheHeader
{
    quint32 version = 0;
    quint64 sourceSize = 0;
    qint64 sourceMtime = 0;
    quint32 channels = 0;
    quint32 sampleRate = 0;
    quint64 totalFrames = 0;
    quint32 framesPerPeak = 0;
    quint32 numPeaks = 0;
};

QByteArray encodeCache(const WaveformPeakData& data, qint64 sourceSize, qint64 sourceMtime)
{
    const WaveformLevel& level = data.levels.front();
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << kVkdMagic << kCacheVersion << quint64(sourceSize) << sourceMtime
           << data.numChannels << data.sampleRate << quint64(data.totalFrames)
           << level.framesPerPeak << level.numPeaks;
    bytes.append(reinterpret_cast<const char*>(level.peaks.data()),
                 qsizetype(level.peaks.size() * sizeof(WaveformPeak)));
    return bytes;
}

// The header of a cache file made from this very source file.
std::optional<CacheHeader> readCacheHeader(const QByteArray& bytes, const QFileInfo& source)
{
    CacheHeader header;
    quint32 magic = 0;
    QDataStream stream(bytes);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream >> magic >> header.version >> header.sourceSize >> header.sourceMtime
           >> header.channels >> header.sampleRate >> header.totalFrames
           >> header.framesPerPeak >> header.numPeaks;
    if (stream.status() != QDataStream::Ok || magic != kVkdMagic || header.version != kCacheVersion
        || header.sourceSize != quint64(source.size())
        || header.sourceMtime != source.lastModified().toMSecsSinceEpoch()
        || header.channels == 0 || header.sampleRate == 0 || header.framesPerPeak == 0
        || header.totalFrames == 0
        || header.numPeaks != (header.totalFrames + header.framesPerPeak - 1) / header.framesPerPeak)
        return std::nullopt;
    return header;
}

std::optional<WaveformPeakData> decodeCache(const QByteArray& bytes, const QFileInfo& source)
{
    const auto header = readCacheHeader(bytes, source);
    if (!header)
        return std::nullopt;
    const uint32_t lanes = WaveformPeakData::laneCount(header->channels);
    WaveformLevel level{header->framesPerPeak, header->numPeaks, {}};
    const size_t count = size_t(level.numPeaks) * lanes;
    if (size_t(bytes.size()) != kCacheHeaderSize + count * sizeof(WaveformPeak))
        return std::nullopt;
    level.peaks.resize(count);
    std::memcpy(level.peaks.data(), bytes.constData() + kCacheHeaderSize, count * sizeof(WaveformPeak));
    return WaveformPeakData{{}, header->channels, header->sampleRate, header->totalFrames,
                            buildWaveformLevels(std::move(level), lanes)};
}

QByteArray readFile(const QString& path, qint64 limit = std::numeric_limits<qint64>::max())
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return limit < file.size() ? file.read(limit) : file.readAll();
}

QByteArray encodePublished(const WaveformPeakData& data, const QFileInfo& source)
{
    const WaveformLevel& finest = data.levels.front();
    const uint64_t frames = (data.totalFrames + kPublishedPeaks - 1) / kPublishedPeaks;
    const WaveformLevel level = coarserWaveformLevel(finest, data.numChannels,
        uint32_t((frames + finest.framesPerPeak - 1) / finest.framesPerPeak));
    const uint32_t waveSize = kPublishedWaveHeaderSize + uint32_t(level.peaks.size() * sizeof(WaveformPeak));

    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream << kVkdMagic << kPublishedVersion << quint64(source.size())
           << source.lastModified().toMSecsSinceEpoch() << quint32(1) << quint32(0);
    stream << kPublishedWave << (kPublishedHeaderSize + kPublishedSectionSize) << waveSize;
    stream << level.numPeaks << level.framesPerPeak << data.numChannels << data.sampleRate
           << double(data.totalFrames) / data.sampleRate;
    bytes.append(reinterpret_cast<const char*>(level.peaks.data()),
                 qsizetype(level.peaks.size() * sizeof(WaveformPeak)));
    return bytes;
}

} // namespace


WaveformCache& WaveformCache::instance()
{
    static WaveformCache cache;
    return cache;
}

void WaveformCache::beginSourceFileChange()
{
    QMutexLocker lock(&waveformWriteMutex());
    if (++waveformChangeDepth != 1)
        return;
    waveformReadEpoch.fetch_add(1, std::memory_order_relaxed);
    for (auto it = pendingWaveforms.cbegin(); it != pendingWaveforms.cend(); ++it)
        deferredWaveforms.insert(it.key());
    pendingWaveforms.clear();
    waveformRevisions().clear();
    sharedWaveforms().clear();
    while (waveformActiveReads != 0)
        waveformReadersIdle.wait(&waveformWriteMutex());
}

void WaveformCache::endSourceFileChange(bool regenerate)
{
    QSet<QString> deferred;
    {
        QMutexLocker lock(&waveformWriteMutex());
        if (--waveformChangeDepth != 0)
            return;
        deferred.swap(deferredWaveforms);
    }
    if (regenerate) {
        for (const QString& path : deferred)
            if (QFileInfo(path).isFile())
                generateAsync(path);
    }
}

QString WaveformCache::cachePath(const QString& audioFilePath)
{
    return waveformCachePathForAudio(audioFilePath);
}

bool WaveformCache::remove(const QString& audioFilePath)
{
    QMutexLocker lock(&waveformWriteMutex());
    waveformRevisions().remove(normalizedAudioPath(audioFilePath));
    pendingWaveforms.remove(normalizedAudioPath(audioFilePath));
    deferredWaveforms.remove(normalizedAudioPath(audioFilePath));
    sharedWaveforms().remove(normalizedAudioPath(audioFilePath));
    QString path = cachePath(audioFilePath);
    QFile::remove(path + QStringLiteral(".source.json"));
    if (QFile::exists(path)) {
        return QFile::remove(path);
    }
    return true;
}

QFuture<bool> WaveformCache::generateAsync(const QString& audioFilePath)
{
    const quint64 revision = beginWaveformGeneration(audioFilePath);
    if (revision == 0) {
        QPromise<bool> result;
        result.start();
        result.addResult(false);
        result.finish();
        return result.future();
    }
    return QtConcurrent::run([audioFilePath, revision]() {
        return WaveformCache::generateForRevision(audioFilePath, revision);
    });
}

bool WaveformCache::generate(const QString& audioFilePath)
{
    return generateForRevision(audioFilePath, beginWaveformGeneration(audioFilePath));
}

bool WaveformCache::generateForRevision(const QString& audioFilePath,
                                         quint64 revision,
                                         const QString& originalPath,
                                         const QString& sourceContentHash)
{
    const QString identityPath = originalPath.isEmpty() ? audioFilePath : originalPath;
    const WaveformReadScope reading(identityPath, revision);
    if (!reading.active())
        return false;
    const QFileInfo fileInfo(audioFilePath);
    if (!fileInfo.exists()) {
        qWarning() << "[WaveformCache] Audio file not found:" << audioFilePath;
        return false;
    }
    if (!AudioFormatCatalog::containsExtension(fileInfo.suffix().toLower())) {
        qDebug() << "[WaveformCache] Unsupported format:" << fileInfo.suffix();
        return false;
    }

    const QString sourceHash = sourceContentHash.isEmpty()
        ? waveformSourceHash(audioFilePath, identityPath, revision) : sourceContentHash;
    if (sourceHash.isEmpty())
        return false;

    const qint64 sourceFileSize = fileInfo.size();
    const qint64 sourceMtime = fileInfo.lastModified().toMSecsSinceEpoch();
    WaveformPeakData data;
    std::optional<WaveformAccumulator> peaks;
    const bool decoded = bridge::streamAudioFile(audioFilePath, 0,
        [&](const float* samples, uint64_t frames, int channels, int sampleRate) {
            if (!peaks) {
                data.numChannels = uint32_t(channels);
                data.sampleRate = uint32_t(sampleRate);
                peaks.emplace(data.numChannels, 1, kCachedPeaks, kCachedFramesPerPeak);
            }
            peaks->add(samples, frames);
            return !reading.cancelled();
        });
    if (reading.cancelled())
        return false;
    if (!decoded || !peaks) {
        qWarning() << "[WaveformCache] Failed to decode:" << audioFilePath;
        return false;
    }
    data.totalFrames = peaks->frames();
    data.levels.push_back(peaks->finish());
    return publish(identityPath, encodeCache(data, sourceFileSize, sourceMtime), sourceFileSize, sourceMtime,
                   revision, sourceHash, audioFilePath != identityPath);
}

bool WaveformCache::readForBuild(const QString& inputPath,
                                const QString& originalPath,
                                const QString& sourceContentHash,
                                QByteArray& bytes,
                                const QByteArray& expectedWaveformState,
                                QByteArray* actualWaveformState)
{
    bytes.clear();
    const QFileInfo input(inputPath);
    if (!input.isFile() || originalPath.isEmpty() || sourceContentHash.isEmpty())
        return false;
    const QString vkdPath = cachePath(originalPath);
    QByteArray waveformState = expectedWaveformState;
    const auto readCached = [&](bool generated) {
        QByteArray cached;
        {
            QMutexLocker lock(&waveformWriteMutex());
            if (waveformChangeDepth != 0) return false;
            if (generated)
                cached = readFile(vkdPath);
            else if (!readVerifiedWaveform(vkdPath, waveformState, cached))
                return false;
        }
        const auto data = decodeCache(cached, input);
        if (!data)
            return false;
        bytes = encodePublished(*data, input);
        if (actualWaveformState) *actualWaveformState = waveformState;
        return true;
    };
    if (readCached(false))
        return true;
    if (!generateForRevision(inputPath, beginWaveformGeneration(originalPath), originalPath, sourceContentHash))
        return false;
    waveformState = packFileState(vkdPath);
    return readCached(true);
}

std::shared_ptr<const WaveformPeakData> WaveformCache::loadShared(const QString& audioFilePath)
{
    const QString path = normalizedAudioPath(audioFilePath);
    QMutexLocker lock(&waveformWriteMutex());
    auto& waveforms = sharedWaveforms();
    const QFileInfo sourceInfo(path);
    const QFileInfo cacheInfo(cachePath(path));
    if (!sourceInfo.exists() || !cacheInfo.exists()) {
        waveforms.remove(path);
        return {};
    }

    const qint64 sourceSize = sourceInfo.size();
    const qint64 sourceMtime = sourceInfo.lastModified().toMSecsSinceEpoch();
    const qint64 cacheSize = cacheInfo.size();
    const qint64 cacheMtime = cacheInfo.lastModified().toMSecsSinceEpoch();
    const auto existing = waveforms.constFind(path);
    if (existing != waveforms.cend()
        && existing->sourceSize == sourceSize && existing->sourceMtime == sourceMtime
        && existing->cacheSize == cacheSize && existing->cacheMtime == cacheMtime) {
        if (auto data = existing->data.lock())
            return data;
    }

    waveforms.removeIf([](QHash<QString, SharedWaveform>::iterator it) {
        return it->data.expired();
    });
    auto decoded = decodeCache(readFile(cacheInfo.filePath()), sourceInfo);
    if (!decoded) {
        waveforms.remove(path);
        return {};
    }
    decoded->path = audioFilePath;
    const auto data = std::make_shared<const WaveformPeakData>(*std::move(decoded));
    waveforms.insert(path, {sourceSize, sourceMtime, cacheSize, cacheMtime, data});
    return data;
}

WaveformCache::RangeRead WaveformCache::readRange(const QString& audioFilePath, uint64_t startFrame,
                                                  uint64_t frameCount, uint32_t framesPerPeak)
{
    const WaveformReadScope reading;
    if (!reading.active())
        return {{}, true};
    if (frameCount == 0 || framesPerPeak == 0)
        return {};

    std::optional<WaveformAccumulator> peaks;
    const bool decoded = bridge::streamAudioFile(audioFilePath, startFrame,
        [&](const float* samples, uint64_t frames, int channels, int) {
            if (!peaks)
                peaks.emplace(uint32_t(channels), framesPerPeak);
            peaks->add(samples, std::min(frames, frameCount - peaks->frames()));
            return peaks->frames() < frameCount && !reading.cancelled();
        });
    if (reading.cancelled())
        return {{}, true};
    return decoded && peaks ? RangeRead{peaks->finish()} : RangeRead{};
}

bool WaveformCache::isValid(const QString& audioFilePath)
{
    const QFileInfo source(audioFilePath);
    return source.exists() && readCacheHeader(readFile(cachePath(audioFilePath), kCacheHeaderSize), source).has_value();
}

bool WaveformCache::publish(const QString& audioFilePath,
                            const QByteArray& bytes,
                            qint64 sourceFileSize,
                            qint64 sourceMtime,
                            quint64 revision,
                            const QString& sourceContentHash,
                            bool capturedSource)
{
    const QString vkdPath = cachePath(audioFilePath);
    QMutexLocker lock(&waveformWriteMutex());
    const QFileInfo currentSource(audioFilePath);
    if (!isCurrentWaveformGeneration(audioFilePath, revision)
        || (!capturedSource && (!currentSource.exists()
            || currentSource.size() != sourceFileSize
            || currentSource.lastModified().toMSecsSinceEpoch() != sourceMtime))) {
        return false;
    }
    sharedWaveforms().remove(normalizedAudioPath(audioFilePath));
    if (!writeCacheArtifact(vkdPath, [&](QIODevice& file) { return file.write(bytes) == bytes.size(); })) {
        qWarning() << "[WaveformCache] Failed to publish VKD:" << vkdPath;
        return false;
    }
    QFile::remove(vkdPath + QStringLiteral(".source.json"));
    if (!capturedSource)
        AssetRegistry::instance().updateWaveformState(audioFilePath, sourceContentHash, packFileState(vkdPath));
    lock.unlock();
    emit instance().cacheReady(audioFilePath);
    return true;
}

QFuture<int> WaveformCache::rebuildAllAsync(const ProjectData* project,
                                              const QString& audioSourcesDir,
                                              int maxConcurrent)
{
    if (!project || audioSourcesDir.isEmpty()) {
        return QtConcurrent::run([]() { return 0; });
    }

    QStringList audioPaths;
    for (uint32_t sourceID : project->registry().referencedMedia()) {
        const AssetInfo* asset = AssetRegistry::instance().getAsset(sourceID);
        if (!asset) continue;
        QString absPath = asset->absolutePath;
        if (absPath.isEmpty() && !asset->relativePath.isEmpty())
            absPath = QDir(audioSourcesDir).filePath(asset->relativePath);
        if (QFileInfo::exists(absPath)) audioPaths.append(absPath);
    }

    QList<QPair<QString, quint64>> toRebuild;
    for (const QString& path : audioPaths) {
        if (!WaveformCache::isValid(path))
            toRebuild.append({path, beginWaveformGeneration(path)});
    }

    if (toRebuild.isEmpty()) {
        qDebug() << "[WaveformCache] rebuildAllAsync: all" << audioPaths.size()
                 << "VKDs up to date";
        return QtConcurrent::run([]() { return 0; });
    }

    qDebug() << "[WaveformCache] rebuildAllAsync:" << toRebuild.size()
             << "of" << audioPaths.size() << "need rebuild (max"
             << maxConcurrent << "concurrent)";

    return QtConcurrent::run([toRebuild, maxConcurrent]() -> int {
        QSemaphore sem(maxConcurrent);
        std::atomic<int> rebuilt{0};
        QList<QFuture<bool>> futures;

        for (const auto& [path, revision] : toRebuild) {
            sem.acquire();
            futures.append(QtConcurrent::run([path, revision, &sem, &rebuilt]() -> bool {
                bool ok = WaveformCache::generateForRevision(path, revision);
                if (ok)
                    rebuilt.fetch_add(1, std::memory_order_relaxed);
                else
                    qWarning() << "[WaveformCache] rebuildAllAsync: failed to generate VKD for"
                               << path;
                sem.release();
                return ok;
            }));
        }

        for (auto& f : futures)
            f.waitForFinished();

        int count = rebuilt.load(std::memory_order_relaxed);
        qDebug() << "[WaveformCache] rebuildAllAsync: completed," << count
                 << "files rebuilt";
        return count;
    });
}

}
