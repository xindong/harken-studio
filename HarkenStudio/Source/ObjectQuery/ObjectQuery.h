#pragma once

#include <QJsonObject>
#include <QString>

namespace harken::studio {

struct ProjectData;

struct ObjectQueryResult
{
    bool ok = false;
    QJsonObject data;
    QString errorCode;
    QString errorMessage;
};

ObjectQueryResult queryObjects(const ProjectData& project, const QJsonObject& args);
ObjectQueryResult getObjectReferences(const ProjectData& project, const QJsonObject& args);

}
