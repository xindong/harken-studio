#pragma once

#include "ProjectTypes.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringView>

namespace harken::studio {

struct ResolvedObject
{
    ProjectItem* item = nullptr;
    QString code;
    QString message;
};

ResolvedObject resolveObject(const ProjectData* project, QStringView reference);
QJsonObject objectIdentity(const ProjectData* project, const ProjectItem* item);

struct PageWindow
{
    int skip = 0;
    int take = 100;
    bool revisionChanged = false;
};

PageWindow readPage(const QJsonObject& args, quint64 revision);
QJsonObject paginateItems(const QJsonArray& items, const PageWindow& page, quint64 revision);

struct RequestedGuid
{
    bool present = false;
    QUuid guid;
    QString code;
    QString message;
};

RequestedGuid readCreateGuid(const ProjectData* project, const QJsonValue& id);

}
