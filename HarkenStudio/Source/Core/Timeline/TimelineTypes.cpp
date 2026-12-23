#include "TimelineTypes.h"

#include "TimelineCoordinates.h"
#include "../Components/VSegment.h"
#include "../Components/VTrack.h"
#include "../PlaybackReferenceValidation.h"
#include "../ProjectTypes.h"

#include <QJsonValue>
#include <QMetaType>
#include <QSet>
#include <QVariant>

#include <cmath>
#include <limits>

namespace harken::studio {
namespace {

bool readInt64(const QJsonValue& value, int64_t* out)
{
    if (!out || !value.isDouble()) return false;
    const QVariant raw = value.toVariant();
    if (raw.metaType().id() == QMetaType::LongLong) {
        *out = raw.toLongLong();
        return true;
    }
    if (raw.metaType().id() == QMetaType::ULongLong) {
        const qulonglong number = raw.toULongLong();
        if (number > static_cast<qulonglong>(std::numeric_limits<int64_t>::max()))
            return false;
        *out = static_cast<int64_t>(number);
        return true;
    }
    const double number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(number) || std::trunc(number) != number) return false;
    const double signedLimit = std::ldexp(1.0, 63);
    if (number < -signedLimit || number >= signedLimit)
        return false;
    *out = static_cast<int64_t>(number);
    return true;
}

std::optional<QUuid> readGuid(const QJsonValue& value)
{
    if (!value.isString()) return std::nullopt;
    const QUuid guid(value.toString());
    if (guid.isNull()) return std::nullopt;
    return guid;
}

void setError(QString* error, const QString& message)
{
    if (error) *error = message;
}

void writeBounds(const TimelineBounds& bounds, QJsonObject& json)
{
    if (!bounds.markers.empty()) json[QStringLiteral("markers")] = bounds.markers.toJson();
    if (bounds.exitFollowsContent) json[QStringLiteral("exitFollowsContent")] = true;
}

std::optional<TimelineBounds> readBounds(const QJsonObject& json)
{
    TimelineBounds bounds;
    bounds.exitFollowsContent = json.value(QStringLiteral("exitFollowsContent")).toBool();
    if (json.contains(QStringLiteral("markers"))) {
        auto markers = MarkerLedger::fromJson(json.value(QStringLiteral("markers")).toArray());
        if (!markers || !markers->validate()) return std::nullopt;
        bounds.markers = std::move(*markers);
    }
    return bounds;
}

}

QString markerKindName(MarkerKind kind)
{
    switch (kind) {
    case MarkerKind::Entry: return QStringLiteral("Entry");
    case MarkerKind::Exit: return QStringLiteral("Exit");
    case MarkerKind::Custom: return QStringLiteral("Custom");
    }
    return QString();
}

SegmentTimeSpec SegmentTimeSpec::musical(int64_t microsecondsPerQuarter,
                                     int32_t numerator,
                                     int32_t denominator)
{
    SegmentTimeSpec spec;
    spec.domain = TimelineDomain::Musical;
    spec.tempoMap.push_back({0, microsecondsPerQuarter});
    spec.meterMap.push_back({0, numerator, denominator});
    return spec;
}

QJsonObject Clip::toJson() const
{
    QJsonObject json;
    json[QStringLiteral("clipGuid")] = clipGuid.toString(QUuid::WithoutBraces);
    json[QStringLiteral("targetGuid")] = targetGuid.toString(QUuid::WithoutBraces);
    json[QStringLiteral("start")] = static_cast<qint64>(start);
    json[QStringLiteral("duration")] = static_cast<qint64>(duration);
    json[QStringLiteral("stableOccurrenceOrdinal")] =
        static_cast<qint64>(stableOccurrenceOrdinal);
    json[QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1)] =
        PlayablePropertyAuthoringV1::occurrenceToJson({});
    return json;
}

std::optional<Clip> Clip::fromJson(const QJsonObject& json, QString* error)
{
    Clip clip;
    const auto clipGuid = readGuid(json.value(QStringLiteral("clipGuid")));
    const auto targetGuid = readGuid(json.value(QStringLiteral("targetGuid")));
    int64_t ordinal = 0;
    const QLatin1String envelopeKey(
        harkenplayableproperties::studio::kEnvelopeJsonKeyV1);
    if (!clipGuid || !targetGuid
        || !readInt64(json.value(QStringLiteral("start")), &clip.start)
        || !readInt64(json.value(QStringLiteral("duration")), &clip.duration)
        || !readInt64(json.value(QStringLiteral("stableOccurrenceOrdinal")),
                      &ordinal)
        || ordinal < 0
        || ordinal > std::numeric_limits<uint32_t>::max()
        || !json.value(envelopeKey).isObject()) {
        setError(error, QStringLiteral("Clip requires valid GUID and integer fields"));
        return std::nullopt;
    }
    const QJsonObject envelope = json.value(envelopeKey).toObject();
    auto occurrence = PlayablePropertyAuthoringV1::occurrenceFromJson(
        envelope, error);
    if (!occurrence) return std::nullopt;
    PlatformOverrideLedgerV1 discardedOverrides;
    if (!PlayablePropertyAuthoringV1::platformOverridesFromJson(
            envelope.value(QLatin1String(
                PlayablePropertyAuthoringV1::kPlatformOverridesJsonKey)),
            &discardedOverrides,
            error))
        return std::nullopt;
    clip.clipGuid = *clipGuid;
    clip.targetGuid = *targetGuid;
    clip.stableOccurrenceOrdinal = static_cast<uint32_t>(ordinal);
    return clip;
}

QJsonObject Marker::toJson() const
{
    QJsonObject json;
    json[QStringLiteral("markerGuid")] = markerGuid.toString(QUuid::WithoutBraces);
    json[QStringLiteral("kind")] = markerKindName(kind);
    json[QStringLiteral("name")] = name;
    json[QStringLiteral("position")] = static_cast<qint64>(position);
    return json;
}

std::optional<Marker> Marker::fromJson(const QJsonObject& json, QString* error)
{
    Marker marker;
    const auto guid = readGuid(json.value(QStringLiteral("markerGuid")));
    if (!guid || !json.value(QStringLiteral("name")).isString()
        || !readInt64(json.value(QStringLiteral("position")), &marker.position)) {
        setError(error, QStringLiteral("Marker requires a valid GUID and integer position"));
        return std::nullopt;
    }
    marker.markerGuid = *guid;
    marker.name = json.value(QStringLiteral("name")).toString();
    const QString kind = json.value(QStringLiteral("kind")).toString();
    if (kind == QStringLiteral("Entry")) marker.kind = MarkerKind::Entry;
    else if (kind == QStringLiteral("Exit")) marker.kind = MarkerKind::Exit;
    else if (kind == QStringLiteral("Custom")) marker.kind = MarkerKind::Custom;
    else {
        setError(error, QStringLiteral("Unknown marker kind"));
        return std::nullopt;
    }
    return marker;
}

TimelineValidation TimelineValidation::success()
{
    return {};
}

TimelineValidation TimelineValidation::failure(TimelineError error,
                                               const QString& message,
                                               int index)
{
    return {error, message, index};
}

QJsonArray ClipLedger::toJson() const
{
    QJsonArray json;
    for (const Clip& clip : items) json.append(clip.toJson());
    return json;
}

QJsonObject ClipLedger::toJsonObject() const
{
    return {
        {QStringLiteral("occurrenceOrdinalHighWater"),
         static_cast<qint64>(occurrenceOrdinalHighWater)},
        {QStringLiteral("rows"), toJson()}
    };
}

bool ClipLedger::mintOccurrenceOrdinal(Clip* clip)
{
    if (!clip || occurrenceOrdinalHighWater > std::numeric_limits<uint32_t>::max())
        return false;
    clip->stableOccurrenceOrdinal =
        static_cast<uint32_t>(occurrenceOrdinalHighWater++);
    return true;
}

TimelineValidation ClipLedger::validateStructure() const
{
    QSet<QUuid> guids;
    QSet<uint32_t> ordinals;
    if (occurrenceOrdinalHighWater > UINT64_C(0x100000000))
        return TimelineValidation::failure(
            TimelineError::InvalidJson,
            QStringLiteral("Clip occurrence high-water is invalid"));
    for (size_t i = 0; i < items.size(); ++i) {
        const Clip& clip = items[i];
        if (clip.clipGuid.isNull() || clip.targetGuid.isNull())
            return TimelineValidation::failure(
                TimelineError::EmptyGuid, QStringLiteral("Clip GUIDs must not be empty"),
                static_cast<int>(i));
        if (guids.contains(clip.clipGuid))
            return TimelineValidation::failure(
                TimelineError::DuplicateGuid, QStringLiteral("Duplicate clip GUID"),
                static_cast<int>(i));
        guids.insert(clip.clipGuid);
        if (ordinals.contains(clip.stableOccurrenceOrdinal)
            || static_cast<uint64_t>(clip.stableOccurrenceOrdinal)
                >= occurrenceOrdinalHighWater)
            return TimelineValidation::failure(
                TimelineError::InvalidJson,
                QStringLiteral("Clip occurrence ordinal is invalid"),
                static_cast<int>(i));
        ordinals.insert(clip.stableOccurrenceOrdinal);
        if (clip.duration <= 0)
            return TimelineValidation::failure(
                TimelineError::NonPositiveDuration,
                QStringLiteral("Clip duration must be positive"), static_cast<int>(i));
        if (clip.start > std::numeric_limits<int64_t>::max() - clip.duration)
            return TimelineValidation::failure(
                TimelineError::CoordinateOverflow,
                QStringLiteral("Clip end overflows the timeline coordinate"),
                static_cast<int>(i));
    }
    return TimelineValidation::success();
}

TimelineValidation ClipLedger::validateTargets(
    const ProjectItem& owner, const TimelineItemResolver& resolve) const
{
    const TimelineValidation structure = validateStructure();
    if (!structure) return structure;
    if (owner.type != ProjectItem::Type::Track)
        return TimelineValidation::failure(
            TimelineError::MissingTimeline,
            QStringLiteral("Clip placement requires a Track timeline"));
    for (size_t i = 0; i < items.size(); ++i) {
        const ProjectItem* target = resolve ? resolve(items[i].targetGuid) : nullptr;
        QString reason;
        PlaybackReferenceError code;
        if (!validateDirectPlaybackTarget(owner, items[i].targetGuid, target, &reason, &code))
            return TimelineValidation::failure(
                code == PlaybackReferenceError::MissingTarget ? TimelineError::MissingTarget
                    : code == PlaybackReferenceError::InvalidOwnership ? TimelineError::InvalidOwnership
                                                                      : TimelineError::InvalidTargetType,
                QStringLiteral("Clip %1: %2")
                    .arg(items[i].clipGuid.toString(QUuid::WithoutBraces), reason),
                static_cast<int>(i));
    }
    return TimelineValidation::success();
}

std::optional<ClipLedger> ClipLedger::fromJson(const QJsonObject& json,
                                               QString* error)
{
    if (json.size() != 2
        || !json.value(QStringLiteral("rows")).isArray()) {
        setError(error, QStringLiteral("Clip ledger object is malformed"));
        return std::nullopt;
    }
    int64_t highWater = 0;
    if (!readInt64(json.value(QStringLiteral("occurrenceOrdinalHighWater")),
                   &highWater)
        || highWater < 0 || highWater > INT64_C(0x100000000)) {
        setError(error, QStringLiteral("Clip occurrence high-water is invalid"));
        return std::nullopt;
    }
    const QJsonArray rows = json.value(QStringLiteral("rows")).toArray();
    ClipLedger ledger;
    ledger.occurrenceOrdinalHighWater = static_cast<uint64_t>(highWater);
    ledger.items.reserve(static_cast<size_t>(rows.size()));
    for (qsizetype i = 0; i < rows.size(); ++i) {
        if (!rows[i].isObject()) {
            setError(error, QStringLiteral("Clip ledger entries must be objects"));
            return std::nullopt;
        }
        QString itemError;
        auto clip = Clip::fromJson(rows[i].toObject(), &itemError);
        if (!clip) {
            setError(error, QStringLiteral("Clip %1: %2").arg(i).arg(itemError));
            return std::nullopt;
        }
        ledger.items.push_back(*clip);
    }
    const TimelineValidation validation = ledger.validateStructure();
    if (!validation) {
        setError(error, validation.message);
        return std::nullopt;
    }
    return ledger;
}

std::optional<ClipLedger> ClipLedger::fromJson(const QJsonObject& json,
                                               const ProjectItem& owner,
                                               const TimelineItemResolver& resolve,
                                               QString* error)
{
    auto ledger = fromJson(json, error);
    if (!ledger) return std::nullopt;
    const TimelineValidation validation = ledger->validateTargets(owner, resolve);
    if (!validation) {
        setError(error, validation.message);
        return std::nullopt;
    }
    return ledger;
}

QJsonArray MarkerLedger::toJson() const
{
    QJsonArray json;
    for (const Marker& marker : items) json.append(marker.toJson());
    return json;
}

TimelineValidation MarkerLedger::validate() const
{
    QSet<QUuid> guids;
    const Marker* entry = nullptr;
    const Marker* exit = nullptr;
    for (size_t i = 0; i < items.size(); ++i) {
        const Marker& marker = items[i];
        if (marker.markerGuid.isNull())
            return TimelineValidation::failure(
                TimelineError::EmptyGuid, QStringLiteral("Marker GUID must not be empty"),
                static_cast<int>(i));
        if (guids.contains(marker.markerGuid))
            return TimelineValidation::failure(
                TimelineError::DuplicateGuid, QStringLiteral("Duplicate marker GUID"),
                static_cast<int>(i));
        guids.insert(marker.markerGuid);
        if (marker.kind != MarkerKind::Entry && marker.kind != MarkerKind::Exit
            && marker.kind != MarkerKind::Custom)
            return TimelineValidation::failure(
                TimelineError::InvalidJson, QStringLiteral("Unknown marker kind"),
                static_cast<int>(i));
        if (marker.kind == MarkerKind::Entry) {
            if (entry)
                return TimelineValidation::failure(
                    TimelineError::DuplicateMarkerKind,
                    QStringLiteral("A timeline may contain only one Entry marker"),
                    static_cast<int>(i));
            entry = &marker;
        } else if (marker.kind == MarkerKind::Exit) {
            if (exit)
                return TimelineValidation::failure(
                    TimelineError::DuplicateMarkerKind,
                    QStringLiteral("A timeline may contain only one Exit marker"),
                    static_cast<int>(i));
            exit = &marker;
        }
    }
    if (entry && entry->position != 0)
        return TimelineValidation::failure(
            TimelineError::MarkerOrder,
            QStringLiteral("The Entry marker is the zero point of its timeline"));
    if (exit && exit->position < 0)
        return TimelineValidation::failure(
            TimelineError::MarkerOrder,
            QStringLiteral("Entry marker must not follow Exit marker"));
    return TimelineValidation::success();
}

const Marker* MarkerLedger::find(MarkerKind kind) const
{
    for (const Marker& marker : items)
        if (marker.kind == kind) return &marker;
    return nullptr;
}

std::optional<MarkerLedger> MarkerLedger::fromJson(const QJsonArray& json, QString* error)
{
    MarkerLedger ledger;
    ledger.items.reserve(static_cast<size_t>(json.size()));
    for (qsizetype i = 0; i < json.size(); ++i) {
        if (!json[i].isObject()) {
            setError(error, QStringLiteral("Marker ledger entries must be objects"));
            return std::nullopt;
        }
        QString itemError;
        auto marker = Marker::fromJson(json[i].toObject(), &itemError);
        if (!marker) {
            setError(error, QStringLiteral("Marker %1: %2").arg(i).arg(itemError));
            return std::nullopt;
        }
        ledger.items.push_back(*marker);
    }
    return ledger;
}

QJsonObject VTrack::toJson() const
{
    QJsonObject json;
    if (!clips.empty()) json[QStringLiteral("clips")] = clips.toJson();
    if (clips.occurrenceOrdinalHighWater != 0)
        json[QStringLiteral("occurrenceOrdinalHighWater")] =
            static_cast<qint64>(clips.occurrenceOrdinalHighWater);
    writeBounds(*this, json);
    return json;
}

bool VTrack::fromJson(const QJsonObject& json)
{
    ClipLedger parsed;
    if (json.contains(QStringLiteral("clips"))) {
        if (!json.value(QStringLiteral("clips")).isArray()
            || !json.value(QStringLiteral("occurrenceOrdinalHighWater")).isDouble())
            return false;
        auto value = ClipLedger::fromJson(QJsonObject{
            {QStringLiteral("occurrenceOrdinalHighWater"),
             json.value(QStringLiteral("occurrenceOrdinalHighWater"))},
            {QStringLiteral("rows"), json.value(QStringLiteral("clips"))}
        });
        if (!value) return false;
        parsed = std::move(*value);
    } else if (json.contains(QStringLiteral("occurrenceOrdinalHighWater"))) {
        auto value = ClipLedger::fromJson(QJsonObject{
            {QStringLiteral("occurrenceOrdinalHighWater"),
             json.value(QStringLiteral("occurrenceOrdinalHighWater"))},
            {QStringLiteral("rows"), QJsonArray{}}
        });
        if (!value) return false;
        parsed = std::move(*value);
    }
    auto bounds = readBounds(json);
    if (!bounds) return false;
    clips = std::move(parsed);
    static_cast<TimelineBounds&>(*this) = std::move(*bounds);
    return true;
}

QJsonObject VSegment::toJson() const
{
    QJsonObject json{{QStringLiteral("time"), time.toJson()}};
    writeBounds(*this, json);
    return json;
}

bool VSegment::fromJson(const QJsonObject& json)
{
    for (auto it = json.begin(); it != json.end(); ++it)
        if (it.key() != QStringLiteral("time") && it.key() != QStringLiteral("markers")
            && it.key() != QStringLiteral("exitFollowsContent")) return false;
    const auto settings = json.contains(QStringLiteral("time"))
        ? TimeSettings::fromJson(json.value(QStringLiteral("time")).toObject()) : std::optional(TimeSettings{});
    auto bounds = readBounds(json);
    if (!settings || !bounds) return false;
    time = *settings;
    static_cast<TimelineBounds&>(*this) = std::move(*bounds);
    return true;
}

}
