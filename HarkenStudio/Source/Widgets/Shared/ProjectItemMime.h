
#pragma once

#include <QList>
#include <QUuid>

class QMimeData;

namespace harken::studio {
namespace ProjectItemMime {

inline constexpr char kSingleFormat[] = "application/x-harken-project-item";
inline constexpr char kListFormat[]   = "application/x-harken-project-items";

void writeGuids(QMimeData* mime, const QList<QUuid>& guids);
bool hasGuids(const QMimeData* mime);
QList<QUuid> readGuids(const QMimeData* mime);
QUuid readSingleGuid(const QMimeData* mime);

}
}
