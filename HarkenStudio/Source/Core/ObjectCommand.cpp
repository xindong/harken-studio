#include "ObjectCommand.h"

#include "ItemTypeCatalog.h"
#include "ObjectRegistry.h"
#include "CommandErrors.h"

#include <algorithm>

namespace harken::studio {

namespace {

QString kindName(ObjectKind kind)
{
    switch (kind) {
    case ObjectKind::Item: return QStringLiteral("object");
    case ObjectKind::Clip: return QStringLiteral("Clip");
    case ObjectKind::Marker: return QStringLiteral("Marker");
    case ObjectKind::Binding: return QStringLiteral("Binding");
    case ObjectKind::Effect: return QStringLiteral("Effect entry");
    }
    return {};
}

QString referenceErrorMessage(const QString& code)
{
    if (code == CommandError::kInvalidReference) return QStringLiteral("Invalid object reference");
    if (code == CommandError::kAmbiguousReference) return QStringLiteral("Object reference is ambiguous");
    return QStringLiteral("Object not found");
}

}

ResolvedObject resolveObject(const ProjectData* project, QStringView reference)
{
    ResolvedObject result;
    if (!project) {
        result.code = CommandError::kNoProjectOpen;
        result.message = QStringLiteral("No project is currently open");
        return result;
    }
    const auto resolved = project->registry().resolve(reference);
    if (!resolved.errorCode.isEmpty()) {
        result.code = resolved.errorCode;
        result.message = referenceErrorMessage(resolved.errorCode);
        return result;
    }
    result.item = project->registry().item(resolved.guid);
    if (!result.item) {
        result.code = CommandError::kInvalidArguments;
        result.message = QStringLiteral("Reference identifies a %1; use its owner object")
            .arg(kindName(project->registry().entry(resolved.guid)->kind));
    }
    return result;
}

ResolvedChild resolveChild(const ProjectData* project, QStringView reference, ObjectKind kind, const ProjectItem* owner)
{
    ResolvedChild result;
    const auto resolved = project->registry().resolve(reference);
    if (!resolved.errorCode.isEmpty()) {
        result.code = resolved.errorCode;
        result.message = referenceErrorMessage(resolved.errorCode);
        return result;
    }
    const ObjectEntry* entry = project->registry().entry(resolved.guid);
    if (entry->kind != kind) {
        result.code = CommandError::kInvalidArguments;
        result.message = QStringLiteral("Reference must identify a %1").arg(kindName(kind));
        return result;
    }
    if (entry->item != owner) {
        result.code = CommandError::kInvalidArguments;
        result.message = QStringLiteral("%1 does not belong to the requested owner").arg(kindName(kind));
        return result;
    }
    result.guid = resolved.guid;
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
    return fields;
}

QString revisionToken(const ProjectData* project)
{
    if (!project) return QStringLiteral("0:0");
    const auto& registry = project->registry();
    return QString::number(registry.instanceId()) + ':' + QString::number(registry.revision());
}

std::optional<RevisionToken> parseRevision(const QJsonValue& value)
{
    const QString text = value.toString();
    const QStringView token(text);
    const auto separator = token.indexOf(':');
    if (separator < 1) return std::nullopt;
    const auto instance = token.first(separator);
    const auto revision = token.sliced(separator + 1);
    const RevisionToken parsed{instance.toULongLong(), revision.toULongLong()};
    if (instance != QString::number(parsed.instanceId) || revision != QString::number(parsed.revision))
        return std::nullopt;
    return parsed;
}

PageWindow readPage(const QJsonObject& args, const ProjectData* project)
{
    PageWindow window;
    window.skip = std::max(0, args.value(QStringLiteral("skip")).toInt(0));
    int take = args.contains(QStringLiteral("take")) ? args.value(QStringLiteral("take")).toInt(100) : 100;
    if (take < 1)
        take = 1;
    if (take > 1000)
        take = 1000;
    window.take = take;
    window.revision = revisionToken(project);
    const auto expected = args.value(QStringLiteral("revision"));
    if (!expected.isUndefined() && expected != window.revision) {
        if (!parseRevision(expected)) {
            window.errorCode = CommandError::kInvalidArguments;
            window.errorMessage = QStringLiteral("Invalid revision token");
        } else {
            window.errorCode = CommandError::kRevisionChanged;
            window.errorMessage = QStringLiteral("The project revision changed");
        }
    }
    return window;
}

QJsonObject pageResult(const QJsonArray& window, const PageWindow& page, qsizetype total)
{
    return {
        {QStringLiteral("items"), window},
        {QStringLiteral("total"), total},
        {QStringLiteral("has_more"), page.skip + window.size() < total},
        {QStringLiteral("revision"), page.revision}
    };
}

QJsonObject paginateItems(const QJsonArray& items, const PageWindow& page)
{
    return paginateItems(items, page, [](const QJsonValue& value) { return value; });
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
        result.code = CommandError::kInvalidReference;
        result.message = QStringLiteral("id must be a guid");
        return result;
    }
    if (project && project->registry().entry(result.guid)) {
        result.code = CommandError::kIdInUse;
        result.message = QStringLiteral("id is already used");
    }
    return result;
}

}
