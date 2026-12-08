#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"

#include "AssetPipeline/AssetConverter.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/BuildSourceInputs.h"
#include "AssetPipeline/CacheArtifactWriter.h"
#include "Core/Build/PackagingBridge.h"
#include "Core/SoundSourceSemantics.h"
#include "Tooling/Harkenizer/ResourceCompiler/ResidentVorbis.h"
#include <harken/HarkenDevelopment.h>
#include <harken_studio_build/PackFormat.h>
#include <harken_pack/RuntimeMediaImage.h>
#include <bit>

#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSet>

#include <vorbis/codec.h>

#include <algorithm>
#include <cmath>
#include <future>
#include <limits>

namespace harken::studio::SoundSourceDerivative {
namespace {


float encoderQuality(int level)
{
    return static_cast<float>(level) / kMaxVorbisQuality;
}

void fail(QString* error, const QString& message)
{
    if (error) *error = message;
}

std::optional<FrameRange> loopRange(const SoundSourceDef& source, const FrameRange& trim)
{
    if (!source.loopRegion) return std::nullopt;
    const auto start = std::clamp(source.loopRegion->startFrame, trim.start, trim.end);
    const auto end = std::clamp(source.loopRegion->endFrame, start, trim.end);
    return end > start ? std::optional<FrameRange>(FrameRange{start - trim.start, end - trim.start})
        : std::nullopt;
}

std::optional<uint64_t> scheduleFrames(double seconds, uint32_t sampleRate)
{
    const auto offset = seconds * sampleRate;
    if (seconds < 0.0 || !std::isfinite(offset)
        || offset >= static_cast<double>(std::numeric_limits<int64_t>::max())) return std::nullopt;
    return static_cast<uint64_t>(std::llround(offset));
}

QByteArray longId(const QByteArray& recipe)
{
    const auto hash = QCryptographicHash::hash(recipe, QCryptographicHash::Sha256);
    return QUuid::fromRfc4122(hash.first(16)).toByteArray(QUuid::WithoutBraces);
}

void writeFadeCurve(QDataStream& stream, const SoundSourceFadeDef& fade)
{
    stream << static_cast<quint32>(fade.curve.size());
    for (const auto& point : fade.curve)
        stream << point.x << point.value;
    stream << static_cast<quint32>(fade.handles.size());
    for (const auto& handles : fade.handles)
        stream << handles.h1x << handles.h1y << handles.h2x << handles.h2y;
}

QByteArray requestKey(const QString& inputFingerprint, const SoundSourceDef& source,
                      double scheduleOffsetSec, const std::optional<ResolvedConversion>& conversion,
                      const AudioMetadata& metadata)
{
    if (inputFingerprint.isEmpty() || !std::isfinite(scheduleOffsetSec) || scheduleOffsetSec < 0.0)
        return {};
    const auto format = conversion ? conversion->format : ConversionFormat::PCM;
    if (format != ConversionFormat::PCM && format != ConversionFormat::Vorbis) return {};
    if (format == ConversionFormat::Vorbis && (!conversion->vorbisQuality || !validVorbisQuality(*conversion->vorbisQuality))) return {};
    const auto range = mapFrameRange(source, metadata.totalSamples);
    const auto targetSampleRateHz = conversion ? conversion->sampleRate : 0;
    const auto outputRate = targetSampleRateHz != 0 ? targetSampleRateHz : metadata.sampleRate;
    const auto offset = scheduleFrames(scheduleOffsetSec, outputRate);
    if (!range || outputRate == 0 || !offset) return {};
    const auto loop = loopRange(source, *range);
    QByteArray request;
    QDataStream stream(&request, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.writeRawData(HK_RUNTIME_MEDIA_MAGIC, sizeof(HkRuntimeMediaHeader::magic));
    stream << static_cast<quint32>(HK_RUNTIME_MEDIA_VERSION) << static_cast<quint32>(kMediaCacheArtifactVersion)
           << inputFingerprint << static_cast<quint64>(range->start) << static_cast<quint64>(range->end)
           << static_cast<quint64>(loop ? loop->start : 0) << static_cast<quint64>(loop ? loop->end : 0)
           << static_cast<quint64>(*offset)
           << static_cast<quint8>(format)
           << static_cast<quint32>(outputRate == metadata.sampleRate ? 0 : outputRate);
    if (format == ConversionFormat::Vorbis)
        stream << encoderQuality(*conversion->vorbisQuality) << QString::fromUtf8(vorbis_version_string())
               << static_cast<quint32>(kVorbisSeekGrainFrames)
               << static_cast<quint32>(VorbisEncoder::kFormatVersion);
    const auto canonicalSource = SoundSourceSemantics::canonicalized(source, metadata.totalSamples);
    for (const auto* fade : {&canonicalSource.fadeIn, &canonicalSource.fadeOut}) {
        stream << static_cast<quint64>(fade->durationFrames);
        if (fade->durationFrames != 0) writeFadeCurve(stream, *fade);
    }
    return longId(request);
}

static_assert(std::endian::native == std::endian::little);

QString artifactPath(const QString& outputDir, const QString& key)
{
    return QDir(outputDir).filePath(mediaArtifactFileName(key));
}

bool readHeader(QFile& file, ConversionFormat format, HkRuntimeMediaHeader& header, QByteArray& directory)
{
    if (file.read(reinterpret_cast<char*>(&header), sizeof(header)) != sizeof(header) ||
        !runtime_media::ValidHeader(header, static_cast<uint64_t>(file.size())) ||
        header.sampleFormat != (format == ConversionFormat::PCM ? HK_PACK_SAMPLE_FORMAT_F32_PLANAR :
            HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT)) return false;
    const auto bytes = header.payloadOffset - sizeof(header);
    directory = file.read(static_cast<qint64>(bytes));
    return uint64_t(directory.size()) == bytes && header.metadataHash == runtime_media::MetadataHash(header, directory.constData());
}

bool pcmRevision(MaterializedArtifact& artifact)
{
    bridge::PackMediaDesc desc;
    desc.interleavedSamples = artifact.samples;
    desc.sampleRate = artifact.sampleRate;
    desc.channels = artifact.channels;
    desc.format = bridge::PackMediaFormat::PcmFloat;
    desc.loopable = artifact.loopable;
    desc.loopStartFrame = artifact.loopStartFrame;
    desc.loopEndFrame = artifact.loopEndFrame;
    return bridge::computePackMediaContentRevision(desc, &artifact.revision);
}

bool encodeArtifact(MaterializedArtifact& artifact)
{
    const bool pcm = artifact.format == ConversionFormat::PCM;
    const runtime_media::Info info{artifact.sampleRate, artifact.channels,
        pcm ? HK_PACK_SAMPLE_FORMAT_F32_PLANAR : HK_PACK_SAMPLE_FORMAT_VORBIS_RESIDENT,
        artifact.frameCount, artifact.loopStartFrame, artifact.loopEndFrame};
    const std::span<const uint8_t> input = pcm
        ? std::span(reinterpret_cast<const uint8_t*>(artifact.samples->data()), artifact.samples->size() * sizeof(float))
        : std::span<const uint8_t>(artifact.residentVorbis->bytes);
    HkRuntimeMediaHeader header;
    if (!runtime_media::MakeHeader(info, input.size(), header) ||
        header.payloadOffset + header.payloadBytes > uint64_t(std::numeric_limits<qsizetype>::max())) return false;
    artifact.cacheImage.resize(static_cast<qsizetype>(header.payloadOffset + header.payloadBytes));
    if (!runtime_media::WriteImage(header, input, runtime_media::PcmOrder::Interleaved,
            {reinterpret_cast<uint8_t*>(artifact.cacheImage.data()), static_cast<size_t>(artifact.cacheImage.size())}))
        return false;
    artifact.outputBytes = artifact.cacheImage.size();
    artifact.contentHash = QString::fromLatin1(QCryptographicHash::hash(artifact.cacheImage, QCryptographicHash::Sha256).toHex());
    return true;
}

std::optional<MaterializedArtifact> loadArtifact(const QString& outputDir, const QByteArray& key,
                                                ConversionFormat format)
{
    if (outputDir.isEmpty()) return std::nullopt;
    MaterializedArtifact artifact;
    artifact.format = format;
    artifact.cacheKey = QString::fromLatin1(key);
    artifact.path = artifactPath(outputDir, artifact.cacheKey);
    QFile file(artifact.path);
    HkRuntimeMediaHeader header;
    QByteArray directory;
    if (!file.open(QIODevice::ReadOnly) || !readHeader(file, format, header, directory)) return std::nullopt;
    const auto imageBytes = header.payloadOffset + header.payloadBytes;
    if (imageBytes > uint64_t(std::numeric_limits<qsizetype>::max())) return std::nullopt;
    artifact.cacheImage.resize(static_cast<qsizetype>(imageBytes));
    auto* base = artifact.cacheImage.data();
    std::memcpy(base, &header, sizeof(header));
    std::memcpy(base + sizeof(header), directory.constData(), directory.size());
    auto* payload = base + header.payloadOffset;
    if (file.read(payload, header.payloadBytes) != static_cast<qint64>(header.payloadBytes) ||
        build::Fnv1a64(payload, header.payloadBytes) != header.payloadChecksum) return std::nullopt;
    for (uint64_t i = 0; i < header.checkBlockCount; ++i) {
        const auto offset = i * header.checkBlockBytes;
        const auto size = std::min<uint64_t>(header.checkBlockBytes, header.payloadBytes - offset);
        if (build::Fnv1a64(payload + offset, size) != build::LoadLE64(
                reinterpret_cast<const uint8_t*>(directory.constData()) + i * sizeof(uint64_t))) return std::nullopt;
    }
    artifact.sampleRate = header.sampleRate;
    artifact.channels = static_cast<uint16_t>(header.channelCount);
    artifact.frameCount = header.frameCount;
    artifact.loopStartFrame = header.loopStartFrame;
    artifact.loopEndFrame = header.loopEndFrame;
    artifact.loopable = header.loopEndFrame != 0;
    if (format == ConversionFormat::PCM) {
        auto samples = std::make_shared<std::vector<float>>(header.frameCount * header.channelCount);
        for (uint64_t start = 0; start < header.frameCount; start += HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES) {
            const auto count = std::min<uint64_t>(HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES, header.frameCount - start);
            for (uint32_t ch = 0; ch < header.channelCount; ++ch) {
                for (uint64_t i = 0; i < HK_RUNTIME_MEDIA_PCM_CHUNK_FRAMES; ++i) {
                    uint32_t bits = build::LoadLE32(reinterpret_cast<const uint8_t*>(payload));
                    payload += sizeof(float);
                    if (i < count) {
                        (*samples)[(start + i) * header.channelCount + ch] = std::bit_cast<float>(bits);
                    } else if (bits != 0) {
                        return std::nullopt;
                    }
                }
            }
        }
        artifact.samples = std::move(samples);
        if (!pcmRevision(artifact)) return std::nullopt;
    } else {
        const auto* data = reinterpret_cast<const uint8_t*>(payload);
        if (header.payloadBytes < sizeof(HkPackVorbisHeader)) return std::nullopt;
        HkPackVorbisHeader vorbis;
        std::memcpy(&vorbis, data, sizeof(vorbis));
        if (vorbis.sampleRate != header.sampleRate || vorbis.channels != header.channelCount ||
            vorbis.frameCount != header.frameCount || vorbis.loopStartFrame != header.loopStartFrame ||
            vorbis.loopEndFrame != header.loopEndFrame) return std::nullopt;
        const VnPackByteSpan blob{sizeof(blob), 0, data, header.payloadBytes};
        if (VnPreview_ValidateResidentVorbis(&blob) != VN_OK) return std::nullopt;
        auto resident = std::make_shared<VorbisEncoder::ResidentVorbisBlob>();
        resident->bytes.assign(data, data + header.payloadBytes);
        resident->checksum = header.payloadChecksum;
        artifact.revision = resident->revision();
        artifact.residentVorbis = std::move(resident);
    }
    artifact.cacheHit = true;
    artifact.outputBytes = artifact.cacheImage.size();
    artifact.contentHash = QString::fromLatin1(QCryptographicHash::hash(artifact.cacheImage, QCryptographicHash::Sha256).toHex());
    return artifact;
}

bool publishArtifact(MaterializedArtifact& artifact, const QString& outputDir, bool& published, QString* error)
{
    if (outputDir.isEmpty()) {
        artifact.path.clear();
        return true;
    }
    const auto path = artifactPath(outputDir, artifact.cacheKey);
    if (artifact.path == path && QFileInfo(path).isFile()) return true;
    const auto matchesPublished = [&] {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size() != artifact.cacheImage.size()) return false;
        qsizetype offset = 0;
        while (offset < artifact.cacheImage.size()) {
            const auto block = file.read(std::min<qsizetype>(65536, artifact.cacheImage.size() - offset));
            if (block.isEmpty() || std::memcmp(block.constData(), artifact.cacheImage.constData() + offset,
                                               block.size()) != 0) return false;
            offset += block.size();
        }
        return true;
    };
    if (matchesPublished()) {
        artifact.path = path;
        return true;
    }
    if (writeCacheArtifact(path, [&](QIODevice& file) {
        return file.write(artifact.cacheImage) == artifact.cacheImage.size();
    })) {
        published = true;
    } else if (!matchesPublished()) {
        fail(error, QStringLiteral("Failed to write converted media cache: %1").arg(path));
        return false;
    }
    artifact.path = path;
    return true;
}

}

MaterializationEvents& MaterializationEvents::instance()
{
    static MaterializationEvents events;
    return events;
}

std::optional<CachedMediaProperties> inspectCachedArtifact(const QString& key,
    const QString& outputDir, ConversionFormat format)
{
    if (key.isEmpty() || outputDir.isEmpty()) return std::nullopt;
    const auto path = artifactPath(outputDir, key);
    QFile file(path);
    HkRuntimeMediaHeader header;
    QByteArray directory;
    if (!file.open(QIODevice::ReadOnly) || !readHeader(file, format, header, directory)) return std::nullopt;
    return CachedMediaProperties{path, header.sampleRate, static_cast<uint16_t>(header.channelCount),
        header.frameCount, static_cast<uint64_t>(file.size())};
}

QString mediaId(const SoundSourceDef& source, const QString& language, double scheduleOffsetSec,
                const QUuid& conversionPreset)
{
    QByteArray identity;
    QDataStream stream(&identity, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    stream << static_cast<quint32>(source.sourceId) << (language.isEmpty() ? QByteArray("") : language.toUtf8())
           << static_cast<quint64>(source.trimStartFrame) << source.trimEndFrame.has_value();
    if (source.trimEndFrame) stream << static_cast<quint64>(*source.trimEndFrame);
    const bool authoredLoop = source.loopRegion && source.loopProvenance == SoundLoopProvenance::Authored;
    stream << authoredLoop;
    if (authoredLoop)
        stream << static_cast<quint64>(source.loopRegion->startFrame) << static_cast<quint64>(source.loopRegion->endFrame);
    for (const auto* fade : {&source.fadeIn, &source.fadeOut}) {
        stream << static_cast<quint64>(fade->durationFrames);
        writeFadeCurve(stream, *fade);
    }
    stream << (scheduleOffsetSec == 0.0 ? 0.0 : scheduleOffsetSec) << conversionPreset;
    return QString::fromLatin1(longId(identity));
}

QString cacheKey(const QString& inputFingerprint, const SoundSourceDef& source,
                 double scheduleOffsetSec, const std::optional<ResolvedConversion>& conversion,
                 const AudioMetadata& metadata)
{
    return QString::fromLatin1(requestKey(inputFingerprint, source, scheduleOffsetSec, conversion, metadata));
}

std::optional<MaterializedArtifact> MaterializationCache::find(const QByteArray& request)
{
    QMutexLocker lock(&mutex_);
    const auto found = artifacts_.constFind(request);
    if (found == artifacts_.cend()) return std::nullopt;
    return *found;
}

void MaterializationCache::insert(const QByteArray& request, const MaterializedArtifact& artifact)
{
    QMutexLocker lock(&mutex_);
    artifacts_.insert(request, artifact);
}

std::optional<MaterializedArtifact> MaterializationCache::getOrCreate(const QByteArray& request,
    const std::function<std::optional<MaterializedArtifact>(QString*)>& create, QString* error,
    const QString& outputDir)
{
    struct Result
    {
        std::optional<MaterializedArtifact> artifact;
        QString error;
    };
    struct Task
    {
        std::shared_future<Result> result;
        size_t clients = 0;
        QMutex publication;
        QSet<QString> publishedPaths;
    };
    static QMutex pendingMutex;
    static QHash<QByteArray, std::shared_ptr<Task>> pending;
    std::promise<Result> promise;
    std::shared_ptr<Task> task;
    bool producer = false;
    {
        QMutexLocker lock(&pendingMutex);
        const auto found = pending.constFind(request);
        if (found != pending.cend()) {
            task = *found;
        } else {
            task = std::make_shared<Task>();
            task->result = promise.get_future().share();
            pending.insert(request, task);
            producer = true;
        }
        ++task->clients;
    }
    const auto release = qScopeGuard([&] {
        QMutexLocker lock(&pendingMutex);
        if (--task->clients == 0) pending.remove(request);
    });
    if (producer) {
        try {
            Result result;
            result.artifact = find(request);
            if (result.artifact) result.artifact->cacheHit = true;
            else result.artifact = create(&result.error);
            if (result.artifact) insert(request, *result.artifact);
            promise.set_value(std::move(result));
        } catch (...) {
            promise.set_exception(std::current_exception());
        }
    }
    const auto& result = task->result.get();
    if (error && !result.artifact) *error = result.error;
    auto artifact = result.artifact;
    if (artifact && !producer) {
        artifact->cacheHit = true;
        insert(request, *artifact);
    }
    if (artifact) {
        bool published = false;
        {
            QMutexLocker lock(&task->publication);
            const auto path = outputDir.isEmpty() ? QString{} : artifactPath(outputDir, artifact->cacheKey);
            if (task->publishedPaths.contains(path)) {
                artifact->path = path;
            } else {
                if (!publishArtifact(*artifact, outputDir, published, error)) return std::nullopt;
                task->publishedPaths.insert(artifact->path);
            }
        }
        insert(request, *artifact);
        if (published) emit MaterializationEvents::instance().artifactReady(artifact->path);
    }
    return artifact;
}

void MaterializationCache::clear()
{
    QMutexLocker lock(&mutex_);
    artifacts_.clear();
}

std::optional<uint64_t> MaterializationCache::contentRevision(const MaterializedArtifact& artifact)
{
    return artifact.samples || artifact.residentVorbis
        ? std::optional<uint64_t>(artifact.revision) : std::nullopt;
}

std::optional<FrameRange> mapFrameRange(const SoundSourceDef& source, uint64_t totalFrames)
{
    if (totalFrames == 0) return std::nullopt;
    const uint64_t start = std::min(source.trimStartFrame, totalFrames);
    const uint64_t end = std::clamp(source.trimEndFrame.value_or(totalFrames), start, totalFrames);
    if (end <= start) return std::nullopt;
    return FrameRange{start, end};
}

std::optional<PreparedMedia> prepare(const QString& inputPath,
                                     const SoundSourceDef& source,
                                     double scheduleOffsetSec,
                                     const std::optional<ResolvedConversion>& conversion,
                                     QString* error)
{
    if (conversion && conversion->format != ConversionFormat::PCM
        && conversion->format != ConversionFormat::Vorbis) {
        fail(error, QStringLiteral("Conversion format is invalid"));
        return std::nullopt;
    }
    if (!std::isfinite(scheduleOffsetSec) || scheduleOffsetSec < 0.0) {
        fail(error, QStringLiteral("Schedule offset is invalid"));
        return std::nullopt;
    }
    std::vector<float> samples;
    int channels = 0;
    int sampleRate = 0;
    if (!harken::studio::bridge::decodeAudioFileInterleaved(inputPath, samples,
                                                         channels, sampleRate)) {
        fail(error, QStringLiteral("failed to decode source"));
        return std::nullopt;
    }
    if (channels < 1 || channels > 8 || sampleRate <= 0
        || samples.size() % static_cast<size_t>(channels) != 0) {
        fail(error, QStringLiteral("source format is not supported"));
        return std::nullopt;
    }
    const bool vorbis = conversion && conversion->format == ConversionFormat::Vorbis;
    if (vorbis && !VorbisEncoder::supportsChannels(channels)) {
        fail(error, QStringLiteral("Vorbis supports 1, 2, 4, 6 or 8 channels"));
        return std::nullopt;
    }
    const uint64_t totalFrames = static_cast<uint64_t>(
        samples.size() / static_cast<size_t>(channels));
    const auto range = mapFrameRange(source, totalFrames);
    if (!range) {
        fail(error, QStringLiteral("trim range is empty"));
        return std::nullopt;
    }
    const auto begin = samples.begin()
        + static_cast<std::ptrdiff_t>(range->start * static_cast<uint64_t>(channels));
    const auto end = samples.begin()
        + static_cast<std::ptrdiff_t>(range->end * static_cast<uint64_t>(channels));
    std::vector<float> trimmed = range->start == 0 && range->end == totalFrames
        ? std::move(samples) : std::vector<float>(begin, end);
    SoundSourceSemantics::applyFadeEnvelope(trimmed, static_cast<uint32_t>(channels),
                                           source, totalFrames, range->start);
    LoopInfo loop;
    if (const auto region = loopRange(source, *range)) {
        loop.enabled = true;
        loop.loopStart = region->start;
        loop.loopEnd = region->end - 1;
    }
    const auto targetSampleRateHz = conversion ? conversion->sampleRate : 0;
    if (targetSampleRateHz != 0 && targetSampleRateHz != static_cast<uint32_t>(sampleRate)) {
        if (!vorbis && channels > 2) {
            fail(error, QStringLiteral("Only nonempty mono and stereo media are supported"));
            return std::nullopt;
        }
        if (!AssetConverter::processSamples(trimmed, sampleRate, channels, targetSampleRateHz, loop, error))
            return std::nullopt;
    } else if (loop.enabled) {
        ++loop.loopEnd;
    }
    const uint32_t outputRate = static_cast<uint32_t>(sampleRate);
    const double offset = scheduleOffsetSec * outputRate;
    const auto mappedOffset = scheduleFrames(scheduleOffsetSec, outputRate);
    const size_t availableFrames = (trimmed.max_size() - trimmed.size())
        / static_cast<size_t>(channels);
    if (!mappedOffset || offset >= static_cast<double>(availableFrames)) {
        fail(error, QStringLiteral("schedule offset is too large"));
        return std::nullopt;
    }
    const uint64_t offsetFrames = *mappedOffset;
    if (offsetFrames > 0) {
        trimmed.insert(trimmed.begin(),
                       static_cast<size_t>(offsetFrames) * static_cast<size_t>(channels),
                       0.0f);
    }

    const uint64_t loopStart = loop.enabled ? offsetFrames + loop.loopStart : 0;
    const uint64_t loopEnd = loop.enabled ? offsetFrames + loop.loopEnd : 0;
    return PreparedMedia{std::move(trimmed), *range, outputRate,
                         static_cast<uint16_t>(channels), loopStart, loopEnd};
}

std::optional<MaterializedArtifact> materialize(const QString& inputPath,
                                                const SoundSourceDef& source,
                                                double scheduleOffsetSec,
                                                ProjectPlatformId platform,
                                                const QString& outputDir,
                                                const std::optional<ResolvedConversion>& conversion,
                                                QString* error,
                                                MaterializationCache* cache,
                                                const BuildSourceInput* input,
                                                const std::function<std::shared_ptr<const BuildSourceInput>(QString*)>&
                                                    captureSource)
{
    if (conversion && conversion->format != ConversionFormat::PCM
        && conversion->format != ConversionFormat::Vorbis) {
        fail(error, QStringLiteral("Conversion format is invalid"));
        return std::nullopt;
    }
    if (platform.isNull()) {
        fail(error, QStringLiteral("Platform ID is required for derivative media"));
        return std::nullopt;
    }
    std::shared_ptr<const BuildSourceInput> directInput;
    if (!input) {
        BuildSourceInputs directInputs;
        AssetInfo asset;
        asset.sourceID = source.sourceId;
        asset.absolutePath = inputPath;
        directInput = directInputs.capture(asset, error);
        if (!directInput) return std::nullopt;
        input = directInput.get();
    }
    const QString inputRevision = input->contentHash;
    const auto metadata = input->metadata;
    const auto key = requestKey(inputRevision, source, scheduleOffsetSec, conversion, metadata);
    if (key.isEmpty()) {
        fail(error, QStringLiteral("Cannot identify converted media input"));
        return std::nullopt;
    }
    const auto format = conversion ? conversion->format : ConversionFormat::PCM;
    const auto create = [&](QString* creationError) -> std::optional<MaterializedArtifact> {
        if (auto cached = loadArtifact(outputDir, key, format)) return cached;
        std::shared_ptr<const BuildSourceInput> captured;
        if (captureSource) {
            captured = captureSource(creationError);
            if (!captured) return std::nullopt;
            if (requestKey(captured->contentHash, source, scheduleOffsetSec, conversion,
                           captured->metadata) != key) {
                fail(creationError, QStringLiteral("Source changed during media conversion"));
                return std::nullopt;
            }
            input = captured.get();
        }
        auto media = prepare(input->inputPath, source, scheduleOffsetSec, conversion, creationError);
        if (!media) return std::nullopt;
        MaterializedArtifact artifact;
        artifact.format = format;
        artifact.cacheKey = QString::fromLatin1(key);
        artifact.sampleRate = media->sampleRate;
        artifact.channels = media->channels;
        artifact.loopStartFrame = media->loopStartFrame;
        artifact.loopEndFrame = media->loopEndFrame;
        artifact.loopable = media->loopEndFrame != 0;
        artifact.frameCount = media->samples.size() / artifact.channels;
        if (format == ConversionFormat::Vorbis) {
            auto encoded = VorbisEncoder::encode(media->samples, media->sampleRate, media->channels,
                encoderQuality(*conversion->vorbisQuality), media->loopStartFrame, media->loopEndFrame, creationError);
            if (!encoded) return std::nullopt;
            artifact.residentVorbis = VorbisEncoder::prepareResidentVorbis(*encoded, creationError);
            if (!artifact.residentVorbis) return std::nullopt;
            artifact.revision = artifact.residentVorbis->revision();
        } else {
            artifact.samples = std::make_shared<const std::vector<float>>(std::move(media->samples));
            if (!pcmRevision(artifact)) {
                fail(creationError, QStringLiteral("Cannot compute converted media revision"));
                return std::nullopt;
            }
        }
        if (!encodeArtifact(artifact)) {
            fail(creationError, QStringLiteral("Cannot encode runtime media"));
            return std::nullopt;
        }
        return artifact;
    };
    MaterializationCache localCache;
    return (cache ? *cache : localCache).getOrCreate(key, create, error, outputDir);
}

}
