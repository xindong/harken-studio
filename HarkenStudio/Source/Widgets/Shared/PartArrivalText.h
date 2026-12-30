#pragma once

#include <QList>
#include <QStringList>

namespace harken::studio {

struct ProjectItem;

namespace PartArrivalText {

QString wrapped(const QStringList& names);
QString detached(const QStringList& names);
QString preview(const QList<ProjectItem*>& items, const ProjectItem* destination);
QString importPreview(int files, const ProjectItem* destination);

}
}
