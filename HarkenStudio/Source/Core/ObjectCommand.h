#pragma once

#include "ObjectRegistry.h"
#include "ProjectTypes.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringView>

#include <iterator>
#include <optional>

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

struct RevisionToken
{
    quint64 instanceId;
    quint64 revision;
};

QString revisionToken(const ProjectData* project);
std::optional<RevisionToken> parseRevision(const QJsonValue& value);

struct PageWindow
{
    int skip = 0;
    int take = 100;
    QString revision;
    QString errorCode;
    QString errorMessage;
};

PageWindow readPage(const QJsonObject& args, const ProjectData* project);
QJsonObject pageResult(const QJsonArray& window, const PageWindow& page, qsizetype total);

template <typename Sources, typename ToJson>
QJsonObject paginateItems(const Sources& sources, const PageWindow& page, ToJson&& toJson)
{
    const auto total = static_cast<qsizetype>(std::size(sources));
    QJsonArray window;
    for (qsizetype index = page.skip; index < total && window.size() < page.take; ++index)
        window.append(toJson(sources[index]));
    return pageResult(window, page, total);
}

QJsonObject paginateItems(const QJsonArray& items, const PageWindow& page);

struct RequestedGuid
{
    bool present = false;
    QUuid guid;
    QString code;
    QString message;
};

RequestedGuid readCreateGuid(const ProjectData* project, const QJsonValue& id);

}
