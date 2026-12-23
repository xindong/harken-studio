
#include "ProjectItemMime.h"

#include "RefIdMime.h"

namespace harken::studio {
namespace ProjectItemMime {

void writeGuids(QMimeData* mime, const QList<QUuid>& guids)
{
    RefIdMime::writeGuids(mime, guids);
}

bool hasGuids(const QMimeData* mime)
{
    return RefIdMime::has(mime, RefDomain::ProjectObject);
}

QList<QUuid> readGuids(const QMimeData* mime)
{
    return RefIdMime::readGuids(mime);
}

QUuid readSingleGuid(const QMimeData* mime)
{
    const QList<QUuid> guids = readGuids(mime);
    return guids.size() == 1 ? guids.first() : QUuid();
}

}
}
