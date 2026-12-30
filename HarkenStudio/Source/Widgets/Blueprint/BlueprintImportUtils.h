
#pragma once

#include <QList>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <QUuid>

#include <optional>

namespace harken::studio {

struct ProjectItem;

namespace Blueprint {

QString commonPrefix(const QStringList& filePaths);

QPointF snapToGrid(QPointF scenePoint, double cellPx = 20.0);

// Imports into `target`, or to the first level without one. Nothing when the import failed.
std::optional<QList<ProjectItem*>> importAudioFiles(const QStringList& files, const QUuid& target);

}
}
