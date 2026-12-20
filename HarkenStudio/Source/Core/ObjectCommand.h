#pragma once

#include "ObjectRegistry.h"
#include "ProjectTypes.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringView>

#include <iterator>

namespace harken::studio {

struct ResolvedObject
{
    ProjectItem* item = nullptr;
    QString code;
    QString message;
};

ResolvedObject resolveObject(const ProjectData* project, QStringView reference);

struct ResolvedChild
{
    QUuid guid;
    QString code;
    QString message;
};

ResolvedChild resolveChild(const ProjectData* project, QStringView reference, ObjectKind kind, const ProjectItem* owner);
QJsonObject objectIdentity(const ProjectData* project, const ProjectItem* item);

struct PageWindow
{
    int skip = 0;
    int take = 100;
    bool revisionChanged = false;
};

PageWindow readPage(const QJsonObject& args, quint64 revision);
QJsonObject pageResult(const QJsonArray& window, const PageWindow& page, qsizetype total, quint64 revision);

template <typename Sources, typename ToJson>
QJsonObject paginateItems(const Sources& sources, const PageWindow& page, quint64 revision, ToJson&& toJson)
{
    const auto total = static_cast<qsizetype>(std::size(sources));
    QJsonArray window;
    for (qsizetype index = page.skip; index < total && window.size() < page.take; ++index)
        window.append(toJson(sources[index]));
    return pageResult(window, page, total, revision);
}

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
