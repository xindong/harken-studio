
#include "RefIdMime.h"

#include "ProjectItemMime.h"

#include <QMimeData>
#include <QtGlobal>

#include <cstring>

namespace harken::studio {
namespace RefIdMime {
namespace {

struct Formats {
    const char* single;
    const char* list;
};

Formats formats(RefDomain domain)
{
    switch (domain) {
    case RefDomain::ProjectObject:
        return {ProjectItemMime::kSingleFormat, ProjectItemMime::kListFormat};
    case RefDomain::AudioAsset:
        return {"application/x-harken-audio-asset", "application/x-harken-audio-assets"};
    }
    Q_UNREACHABLE_RETURN((Formats{}));
}

}

void writeGuids(QMimeData* mime, const QList<QUuid>& guids)
{
    if (!mime)
        return;
    QByteArray payload;
    for (const QUuid& guid : guids) {
        if (guid.isNull())
            continue;
        payload.append(guid.toRfc4122());
    }
    if (payload.isEmpty())
        return;
    const Formats fmt = formats(RefDomain::ProjectObject);
    mime->setData(QLatin1String(fmt.single), payload.left(16));
    mime->setData(QLatin1String(fmt.list), payload);
}

void writeSourceIds(QMimeData* mime, const QList<uint32_t>& ids)
{
    if (!mime)
        return;
    QByteArray payload;
    for (uint32_t id : ids) {
        if (id == 0)
            continue;
        payload.append(reinterpret_cast<const char*>(&id), sizeof(uint32_t));
    }
    if (payload.isEmpty())
        return;
    const Formats fmt = formats(RefDomain::AudioAsset);
    mime->setData(QLatin1String(fmt.single),
                  payload.left(static_cast<qsizetype>(sizeof(uint32_t))));
    mime->setData(QLatin1String(fmt.list), payload);
}

void write(QMimeData* mime, RefDomain domain, const QList<RefId>& ids)
{
    if (domain == RefDomain::ProjectObject) {
        QList<QUuid> guids;
        guids.reserve(ids.size());
        for (const RefId& id : ids)
            if (id.domain == RefDomain::ProjectObject && !id.guid.isNull())
                guids.append(id.guid);
        writeGuids(mime, guids);
        return;
    }
    QList<uint32_t> sourceIds;
    sourceIds.reserve(ids.size());
    for (const RefId& id : ids)
        if (id.domain == RefDomain::AudioAsset && id.sourceId != 0)
            sourceIds.append(id.sourceId);
    writeSourceIds(mime, sourceIds);
}

bool has(const QMimeData* mime, RefDomain domain)
{
    if (!mime)
        return false;
    const Formats fmt = formats(domain);
    return mime->hasFormat(QLatin1String(fmt.list))
        || mime->hasFormat(QLatin1String(fmt.single));
}

QList<QUuid> readGuids(const QMimeData* mime)
{
    QList<QUuid> guids;
    if (!mime)
        return guids;
    const Formats fmt = formats(RefDomain::ProjectObject);
    QByteArray payload = mime->data(QLatin1String(fmt.list));
    if (payload.isEmpty())
        payload = mime->data(QLatin1String(fmt.single));
    const qsizetype count = payload.size() / 16;
    guids.reserve(count);
    for (qsizetype i = 0; i < count; ++i) {
        const QUuid guid = QUuid::fromRfc4122(QByteArrayView(payload.constData() + i * 16, 16));
        if (!guid.isNull())
            guids.append(guid);
    }
    return guids;
}

QList<uint32_t> readSourceIds(const QMimeData* mime)
{
    QList<uint32_t> ids;
    if (!mime)
        return ids;
    const Formats fmt = formats(RefDomain::AudioAsset);
    QByteArray payload = mime->data(QLatin1String(fmt.list));
    if (payload.isEmpty())
        payload = mime->data(QLatin1String(fmt.single));
    const qsizetype count = payload.size() / static_cast<qsizetype>(sizeof(uint32_t));
    ids.reserve(count);
    for (qsizetype i = 0; i < count; ++i) {
        uint32_t id = 0;
        std::memcpy(&id, payload.constData() + i * sizeof(uint32_t), sizeof(uint32_t));
        if (id != 0)
            ids.append(id);
    }
    return ids;
}

QList<RefId> read(const QMimeData* mime, RefDomain domain)
{
    QList<RefId> refs;
    if (domain == RefDomain::ProjectObject) {
        const auto guids = readGuids(mime);
        refs.reserve(guids.size());
        for (const QUuid& guid : guids)
            refs.append(RefId::projectObject(guid));
        return refs;
    }
    const auto ids = readSourceIds(mime);
    refs.reserve(ids.size());
    for (uint32_t id : ids)
        refs.append(RefId::audioAsset(id));
    return refs;
}

RefId readSingle(const QMimeData* mime, RefDomain domain)
{
    const QList<RefId> ids = read(mime, domain);
    return ids.size() == 1 ? ids.first() : RefId{domain, {}, 0};
}

}
}
