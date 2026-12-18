#include "ObjectCommand.h"

#include "ItemTypeCatalog.h"
#include "ObjectRegistry.h"

#include <algorithm>

namespace harken::studio {

ResolvedObject resolveObject(const ProjectData* project, QStringView reference)
{
    ResolvedObject result;
    if (!project) {
        result.code = QStringLiteral("NO_PROJECT_OPEN");
        result.message = QStringLiteral("No project is currently open");
        return result;
    }
    const auto resolved = project->registry().resolve(reference);
    if (!resolved.errorCode.isEmpty()) {
        result.code = resolved.errorCode;
        result.message = resolved.errorCode == QLatin1String("INVALID_REFERENCE")
            ? QStringLiteral("Invalid object reference")
            : QStringLiteral("Object not found");
        if (resolved.errorCode == QLatin1String("AMBIGUOUS_REFERENCE"))
            result.message = QStringLiteral("Object reference is ambiguous");
        return result;
    }
    result.item = project->registry().item(resolved.guid);
    if (!result.item) {
        result.code = QStringLiteral("OBJECT_NOT_FOUND");
        result.message = QStringLiteral("Object not found");
    }
    return result;
}

QJsonObject objectIdentity(const ProjectData* project, const ProjectItem* item)
{
    const QString id = item->guid().toString(QUuid::WithoutBraces).toLower();
    QJsonObject fields{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), item->name()},
        {QStringLiteral("type"), ItemTypeCatalog::ipcName(item->type)},
        {QStringLiteral("path"), project ? project->itemPath(item) : QString{}}
    };
    if (const ProjectItem* owner = item->parent())
        fields.insert(QStringLiteral("owner_id"), owner->guid().toString(QUuid::WithoutBraces).toLower());
    return fields;
}

PageWindow readPage(const QJsonObject& args, quint64 revision)
{
    PageWindow window;
    window.skip = std::max(0, args.value(QStringLiteral("skip")).toInt(0));
    int take = args.contains(QStringLiteral("take")) ? args.value(QStringLiteral("take")).toInt(100) : 100;
    if (take < 1)
        take = 1;
    if (take > 1000)
        take = 1000;
    window.take = take;
    if (args.contains(QStringLiteral("revision")))
        window.revisionChanged = static_cast<quint64>(args.value(QStringLiteral("revision")).toInteger()) != revision;
    return window;
}

QJsonObject paginateItems(const QJsonArray& items, const PageWindow& page, quint64 revision)
{
    QJsonArray window;
    const int total = items.size();
    for (int index = page.skip; index < total && window.size() < page.take; ++index)
        window.append(items.at(index));
    return {
        {QStringLiteral("items"), window},
        {QStringLiteral("total"), total},
        {QStringLiteral("has_more"), page.skip + window.size() < total},
        {QStringLiteral("revision"), static_cast<qint64>(revision)}
    };
}

RequestedGuid readCreateGuid(const ProjectData* project, const QJsonValue& id)
{
    RequestedGuid result;
    if (id.isUndefined() || id.isNull())
        return result;
    result.present = true;
    QString text = id.toString().trimmed();
    if (text.size() >= 2 && text.front() == QLatin1Char('{') && text.back() == QLatin1Char('}'))
        text = text.mid(1, text.size() - 2);
    result.guid = QUuid::fromString(text);
    if (result.guid.isNull()) {
        result.code = QStringLiteral("INVALID_REFERENCE");
        result.message = QStringLiteral("id must be a guid");
        return result;
    }
    if (project && project->registry().entry(result.guid)) {
        result.code = QStringLiteral("ID_IN_USE");
        result.message = QStringLiteral("id is already used");
    }
    return result;
}

}
