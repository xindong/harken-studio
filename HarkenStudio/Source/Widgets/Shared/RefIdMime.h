
#pragma once

#include "RefDomain.h"

#include <QList>
#include <QUuid>
#include <cstdint>

class QMimeData;

namespace harken::studio {
namespace RefIdMime {

void write(QMimeData* mime, RefDomain domain, const QList<RefId>& ids);
void writeGuids(QMimeData* mime, const QList<QUuid>& guids);
void writeSourceIds(QMimeData* mime, const QList<uint32_t>& sourceIds);
bool has(const QMimeData* mime, RefDomain domain);
QList<RefId> read(const QMimeData* mime, RefDomain domain);
RefId readSingle(const QMimeData* mime, RefDomain domain);
QList<QUuid> readGuids(const QMimeData* mime);
QList<uint32_t> readSourceIds(const QMimeData* mime);

}
}
