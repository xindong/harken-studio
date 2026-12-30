
#pragma once

#include <QHashFunctions>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QUuid>
#include <cstdint>

namespace harken::studio {

enum class RefDomain : uint8_t { ProjectObject, AudioAsset };

struct RefId
{
    RefDomain domain = RefDomain::ProjectObject;
    QUuid guid;
    uint32_t sourceId = 0;

    static RefId projectObject(const QUuid& guid) { return {RefDomain::ProjectObject, guid, 0}; }
    static RefId audioAsset(uint32_t sourceId) { return {RefDomain::AudioAsset, {}, sourceId}; }

    bool isNull() const
    {
        return domain == RefDomain::AudioAsset ? sourceId == 0 : guid.isNull();
    }
    explicit operator bool() const { return !isNull(); }
    bool operator==(const RefId&) const = default;
};

inline QString noneLabel(const QString& typeName)
{
    return QObject::tr("None (%1)").arg(typeName);
}

inline size_t qHash(const RefId& id, size_t seed = 0) noexcept
{
    return id.domain == RefDomain::AudioAsset
        ? qHashMulti(seed, static_cast<uint8_t>(id.domain), id.sourceId)
        : qHashMulti(seed, static_cast<uint8_t>(id.domain), id.guid);
}

}

Q_DECLARE_METATYPE(harken::studio::RefDomain)
Q_DECLARE_METATYPE(harken::studio::RefId)
