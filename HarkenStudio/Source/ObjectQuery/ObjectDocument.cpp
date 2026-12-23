#include "ObjectDocument.h"

#include "../Core/ComponentCatalog.h"
#include "../Core/Components/VSelection.h"
#include "../Core/Components/VTime.h"
#include "../Core/FieldGroupJson.h"
#include "../Core/FieldGroups.h"
#include "../Core/ObjectCommand.h"
#include "../Core/PartLayer.h"
#include "../Core/PlayablePropertyAuthoringV1.h"
#include "../Core/ProjectTypes.h"
#include "../Core/Timeline/TimeInheritance.h"
#include "../Core/TransitionSemantics.h"

#include <QJsonArray>
#include <QJsonDocument>

#include <string>

namespace harken::studio {

namespace {

bool parseArrayIndex(QStringView token, qsizetype& out)
{
    if (token.isEmpty())
        return false;
    if (token.size() > 1 && token.front() == QLatin1Char('0'))
        return false;
    qsizetype value = 0;
    for (QChar ch : token) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
            return false;
        const int digit = ch.unicode() - '0';
        if (value > (std::numeric_limits<qsizetype>::max() - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool decodePointerToken(QStringView raw, QString& out)
{
    out.clear();
    out.reserve(raw.size());
    for (qsizetype i = 0; i < raw.size(); ++i) {
        const QChar ch = raw.at(i);
        if (ch != QLatin1Char('~')) {
            out.append(ch);
            continue;
        }
        if (i + 1 >= raw.size())
            return false;
        const QChar next = raw.at(++i);
        if (next == QLatin1Char('0'))
            out.append(QLatin1Char('~'));
        else if (next == QLatin1Char('1'))
            out.append(QLatin1Char('/'));
        else
            return false;
    }
    return true;
}

}

std::optional<QJsonObject> buildObjectDocument(const ProjectData& project,
                                               const ProjectItem& item,
                                               QString* error)
{
    QJsonArray children;
    for (const auto& child : item.children()) {
        QJsonObject listed = objectIdentity(&project, child.get());
        listed.insert(QStringLiteral("source_id"), static_cast<qint64>(child->sourceID));
        children.append(listed);
    }

    QJsonObject info = objectIdentity(&project, &item);
    info.insert(QStringLiteral("notes"), item.notes);
    info.insert(QStringLiteral("asset_path"), item.type == ProjectItem::Type::Sound
        ? item.sourcePath
        : item.parent() ? QString{} : project.itemFolderPath(&item));
    info.insert(QStringLiteral("source_id"), static_cast<qint64>(item.sourceID));
    info.insert(QStringLiteral("children"), children);

    QJsonObject components;
    item.components.forEach([&](const IComponent& c) {
        components.insert(ComponentCatalog::componentName(c.getType()), c.toJson());
    });
    if (!components.isEmpty())
        info.insert(QStringLiteral("components"), components);

    if (const auto* time = item.comp<VTime>(); time && TimeInheritance::carriesTime(item))
        info.insert(QStringLiteral("effective_time"), QJsonObject{
            {QStringLiteral("tempo"), time->effective.tempo()},
            {QStringLiteral("timeSignature"), time->effective.timeSignature()}});
    if (const auto* selection = item.comp<VSelection>(); selection && TransitionSemantics::applies(*selection))
        info.insert(QStringLiteral("effective_transitions"), TransitionSemantics::effectiveJson(*selection));
    if (const auto* segment = PartLayer::owningSegment(item))
        info.insert(QStringLiteral("owning_segment_id"), segment->guid().toString(QUuid::WithoutBraces));

    if (PlayablePropertyAuthoringV1::isDefinitionType(item.type))
        info.insert(QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1),
                    PlayablePropertyAuthoringV1::definitionToJson(item));

    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)) {
        std::string fieldGroups;
        std::string serializeError;
        if (!WriteFieldGroupsJson(item.fieldGroups, fieldGroups, serializeError)) {
            if (error)
                *error = QString::fromStdString(serializeError);
            return std::nullopt;
        }
        const auto groups = QJsonDocument::fromJson(QByteArray::fromStdString(fieldGroups)).object();
        info.insert(QStringLiteral("fieldGroups"), groups);
        info.insert(QStringLiteral("conversion"),
                    groups.value(QStringLiteral("shared")).toObject().value(QStringLiteral("conversion")));
    }

    return info;
}

bool isValidJsonPointer(QStringView pointer)
{
    if (pointer.isEmpty())
        return true;
    if (pointer.front() != QLatin1Char('/'))
        return false;
    QString decoded;
    qsizetype pos = 1;
    while (pos <= pointer.size()) {
        qsizetype next = pointer.indexOf(QLatin1Char('/'), pos);
        if (next < 0)
            next = pointer.size();
        if (!decodePointerToken(pointer.mid(pos, next - pos), decoded))
            return false;
        if (next == pointer.size())
            break;
        pos = next + 1;
    }
    return true;
}

QJsonValue resolveJsonPointer(const QJsonValue& root,
                              QStringView pointer,
                              bool* valid)
{
    if (valid)
        *valid = true;
    if (pointer.isEmpty())
        return root;
    if (pointer.front() != QLatin1Char('/')) {
        if (valid)
            *valid = false;
        return QJsonValue::Undefined;
    }

    QJsonValue current = root;
    QString token;
    qsizetype pos = 1;
    while (pos <= pointer.size()) {
        qsizetype next = pointer.indexOf(QLatin1Char('/'), pos);
        if (next < 0)
            next = pointer.size();
        if (!decodePointerToken(pointer.mid(pos, next - pos), token)) {
            if (valid)
                *valid = false;
            return QJsonValue::Undefined;
        }
        if (current.isObject()) {
            const QJsonObject obj = current.toObject();
            const auto it = obj.constFind(token);
            if (it == obj.constEnd())
                current = QJsonValue::Undefined;
            else
                current = it.value();
        } else if (current.isArray()) {
            qsizetype index = 0;
            const QJsonArray arr = current.toArray();
            if (!parseArrayIndex(token, index) || index >= arr.size())
                current = QJsonValue::Undefined;
            else
                current = arr.at(index);
        } else {
            current = QJsonValue::Undefined;
        }
        if (next == pointer.size())
            break;
        pos = next + 1;
    }
    return current;
}

}
