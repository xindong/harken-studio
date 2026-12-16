
#include "ProjectSerializer.h"
#include "Components/VSpatial.h"
#include "AssetPipeline/PathUtils.h"
#include "AssetPipeline/AssetRegistry.h"
#include "PlayablePropertyAuthoringV1.h"
#include "PlaybackReferenceValidation.h"
#include "ActionStepUtils.h"
#include "ProjectPreflight/ProjectPreflight.h"
#include "ItemTypeCatalog.h"
#include "MigrationManager.h"
#include "ProjectDocument.h"
#include "ProjectContract.h"
#include "ProjectLocator.h"
#include "FieldGroupJson.h"
#include "FieldGroupEditing.h"
#include "ProjectTransaction.h"
#include "ProjectUpgradeManager.h"
#include "ProjectUpgradeMessages.h"
#include "NameValidator.h"
#include "RuntimeU64Json.h"
#include "Component.h"
#include "ComponentCatalog.h"
#include "ContainerBehaviorSemantics.h"
#include "ProjectLanguageSemantics.h"
#include "Components/VAudio.h"
#include "Components/VMixNode.h"
#include "Components/VAction.h"
#include "Components/VBus.h"
#include "Components/VSelection.h"
#include "Components/VSound.h"
#include "Components/VAttenuation.h"
#include "Components/VConversion.h"
#include "Components/VEffect.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSaveFile>
#include <QDir>
#include <QDirIterator>
#include <QDebug>
#include <QThread>
#include <algorithm>
#include <functional>
#include <limits>

namespace harken::studio {

namespace {

QString componentTypeName(ComponentType type)
{
    return ComponentCatalog::componentName(type);
}

std::optional<ProjectItem::Type> itemTypeFromJson(const QJsonObject& json)
{
    const QString raw = json.value(QStringLiteral("type")).toString();
    const auto type = ItemTypeCatalog::parseTypeName(
        raw, Qt::CaseSensitive, false);
    if (!type) {
        qWarning() << "[ProjectSerializer] Unknown item type value" << raw
                   << "for item" << json["name"].toString() << "-- rejecting.";
        return std::nullopt;
    }
    return *type;
}

struct ComponentFields {
    QStringList definition;
    QStringList fieldGroup;
};

const QHash<QString, ComponentFields>& componentAuthorityFields()
{
    static const QHash<QString, ComponentFields> fieldsByComponent = [] {
        QHash<QString, ComponentFields> result;
        for (const auto& field : PlayablePropertyAuthoringV1::fields()) {
            if (PlayablePropertyAuthoringV1::isComponentStored(field.id)) continue;
            auto& fields = result[QLatin1String(field.component)].definition;
            fields.append(QLatin1String(field.storageField));
            fields.append(QLatin1String(field.jsonKey));
        }
        for (const auto& field : harkenplayableproperties::studio::kJsonFieldsV1) {
            if (!FieldGroupForProperty(
                    static_cast<harkenplayableproperties::PlayablePropertyIdV1>(field.id)))
                continue;
            auto& fields = result[QLatin1String(field.component)].fieldGroup;
            fields.append(QLatin1String(field.storageField));
            fields.append(QLatin1String(field.jsonKey));
            fields.append(QLatin1String(field.fieldName));
        }
        for (const auto& entry : {std::pair{"mixnode", "outputBusId"},
                                  std::pair{"mixnode", "outputBusRef"},
                                  std::pair{"mixnode", "effects"},
                                  std::pair{"mixnode", "effectsPlatforms"},
                                  std::pair{"mixnode", "sidechains"},
                                  std::pair{"audio", "outputBusOverride"},
                                  std::pair{"audio", "overrideBits"},
                                  std::pair{"spatial", "attenuation"},
                                  std::pair{"spatial", "attenuationGuid"}})
            result[QLatin1String(entry.first)].fieldGroup.append(QLatin1String(entry.second));
        for (auto& fields : result) {
            fields.definition.removeDuplicates();
            fields.fieldGroup.removeDuplicates();
        }
        return result;
    }();
    return fieldsByComponent;
}

const QHash<QString, QSet<QString>>& excludedComponentFields(ProjectItem::Type type)
{
    static const QHash<QString, QSet<QString>> empty;
    if (!PlayablePropertyAuthoringV1::isDefinitionType(type)) return empty;
    static const auto definitionFields = [] {
        const auto& fieldsByComponent = componentAuthorityFields();
        QHash<QString, QSet<QString>> result;
        for (auto fields = fieldsByComponent.cbegin(); fields != fieldsByComponent.cend(); ++fields)
            if (!fields->definition.isEmpty())
                result.insert(fields.key(), QSet<QString>(fields->definition.cbegin(), fields->definition.cend()));
        return result;
    }();
    static const auto groupedFields = [] {
        const auto& fieldsByComponent = componentAuthorityFields();
        auto result = definitionFields;
        for (auto fields = fieldsByComponent.cbegin(); fields != fieldsByComponent.cend(); ++fields)
            if (!fields->fieldGroup.isEmpty())
                result[fields.key()].unite(QSet<QString>(fields->fieldGroup.cbegin(), fields->fieldGroup.cend()));
        return result;
    }();
    return PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type)
        ? groupedFields : definitionFields;
}

void stripPlayableDefinitionComponentAuthority(ProjectItem::Type type,
                                                QJsonObject& components)
{
    if (!PlayablePropertyAuthoringV1::isDefinitionType(type)) return;
    const auto& fieldsByComponent = componentAuthorityFields();
    const bool grouped = PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(type);
    for (auto fields = fieldsByComponent.cbegin(); fields != fieldsByComponent.cend(); ++fields) {
        const bool stripGrouped = grouped && !fields->fieldGroup.isEmpty();
        if (fields->definition.isEmpty() && !stripGrouped) continue;
        auto value = components.find(fields.key());
        if (value == components.end() || (!value->isObject() && !stripGrouped)) continue;
        auto component = value->toObject();
        for (const auto& field : fields->definition) component.remove(field);
        if (stripGrouped)
            for (const auto& field : fields->fieldGroup) component.remove(field);
        if (component.isEmpty()) components.erase(value);
        else value.value() = component;
    }
}

bool hasPlayableDefinitionComponentAuthority(ProjectItem::Type type,
                                             const QJsonObject& components)
{
    if (!PlayablePropertyAuthoringV1::isDefinitionType(type)) return false;
    for (const auto& field : harken::studio::PlayablePropertyAuthoringV1::fields()) {
        if (PlayablePropertyAuthoringV1::isComponentStored(field.id)) continue;
        const QJsonObject component = components.value(
            QLatin1String(field.component)).toObject();
        if (component.contains(QLatin1String(field.storageField))
            || component.contains(QLatin1String(field.jsonKey)))
            return true;
    }
    return false;
}

}

bool ProjectSerializer::readFieldGroups(const QJsonObject& json, ProjectItem& item) const
{
    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)) {
        item.fieldGroups = {};
        return true;
    }
    auto groups = json.value(QStringLiteral("fieldGroups")).toObject();
    if (!rewriteFieldGroupEffectReferences(&groups, false)) return false;
    std::string detail;
    if (ReadFieldGroupsJson(QJsonDocument(groups)
            .toJson(QJsonDocument::Compact).toStdString(), item.fieldGroups, detail))
        return true;
    lastError_ = QString::fromStdString(detail);
    return false;
}

bool ProjectSerializer::writeFieldGroups(const ProjectItem& item, QJsonObject& json) const
{
    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type)) {
        if (item.fieldGroups == DefinitionFieldGroups{}) return true;
        lastError_ = QStringLiteral("This object type cannot author fieldGroups");
        return false;
    }
    if (cachedFieldGroups_ && cachedFieldGroups_->input == item.fieldGroups) {
        json[QStringLiteral("fieldGroups")] = cachedFieldGroups_->json;
        return true;
    }
    std::string text;
    std::string detail;
    if (!WriteFieldGroupsJson(item.fieldGroups, text, detail)) {
        lastError_ = QString::fromStdString(detail);
        return false;
    }
    auto object = QJsonDocument::fromJson(QByteArray::fromStdString(text)).object();
    if (!rewriteFieldGroupEffectReferences(&object, true)) return false;
    cachedFieldGroups_ = CachedFieldGroups{item.fieldGroups, object};
    json[QStringLiteral("fieldGroups")] = std::move(object);
    return true;
}

ProjectSerializer::ProjectSerializer(QObject* parent)
    : QObject(parent)
{
}

ProjectSerializer::~ProjectSerializer() = default;

void ProjectSerializer::recordLoadedDocument(const QString& path, const QByteArray& bytes)
{
    loadedDocuments_.insert(QDir::cleanPath(QFileInfo(path).absoluteFilePath()), bytes);
}

bool ProjectSerializer::registerWriteItem(const ProjectItem& item,
                                          const QUuid& documentId)
{
    if (!NameValidator::validateItemName(item.name(), item.type)) {
        lastError_ = QStringLiteral("Project contains an invalid object name: %1").arg(item.name());
        return false;
    }
    if (!registerCallableName(item.name(), item.type, item.guid())) return false;
    if (item.guid().isNull() || item.objectID == 0) {
        lastError_ = QStringLiteral("Project contains an object without a valid identity");
        return false;
    }
    if (referencesByGuid_.contains(item.guid())) {
        lastError_ = QStringLiteral("Project contains a duplicate object GUID: %1")
                         .arg(item.guid().toString(QUuid::WithoutBraces));
        return false;
    }
    if (referencesByObjectId_.contains(item.objectID)) {
        lastError_ = QStringLiteral("Project contains a duplicate temporary object handle: %1")
                         .arg(item.objectID);
        return false;
    }
    const ReferenceTarget target{item.objectID, item.type,
                                 item.guid(), documentId, item.name()};
    referencesByGuid_.insert(item.guid(), target);
    referencesByObjectId_.insert(item.objectID, target);
    if (!harken::studio::types::IsNull(item.runtimeId())) {
        if (referencesByRuntimeStableId_.contains(item.runtimeId())) {
            lastError_ = QStringLiteral("Project contains a duplicate runtime identity: %1")
                             .arg(objectIdString(item.runtimeId()));
            return false;
        }
        referencesByRuntimeStableId_.insert(item.runtimeId(), target);
    }
    return true;
}

bool ProjectSerializer::prepareReferenceWrite(const ProjectData& project)
{
    lastError_.clear();
    strictReferenceRead_ = false;
    referencesByObjectId_.clear();
    referencesByRuntimeStableId_.clear();
    referencesByGuid_.clear();
    callableNames_.clear();
    parentOverrides_.clear();
    nextTransientObjectId_ = 1;

    std::function<bool(const ProjectItem*, const QUuid&)> registerTree =
        [&](const ProjectItem* item, const QUuid& documentId) {
            if (!item) return true;
            if (const PhysicalFolder* folder = project.objectFolder(item)) {
                if (!ItemTypeCatalog::isFolderAddressable(item->type)
                    || project.folderBucket(folder) != ItemTypeCatalog::folderNameOf(ItemTypeCatalog::bucketOf(item->type))) {
                    lastError_ = QStringLiteral("Project object '%1' is stored in a folder that is not registered in its bucket")
                                     .arg(item->name());
                    return false;
                }
            }
            if (!registerWriteItem(*item, documentId)) return false;
            for (const auto& child : item->children()) {
                const QUuid childDocument = child ? child->guid() : documentId;
                if (!registerTree(child.get(), childDocument)) return false;
            }
            return true;
        };

    for (const ProjectFileBinding* binding : project.allFileBindings()) {
        if (!binding || !binding->rootItem) continue;
        if (!registerTree(binding->rootItem.get(), binding->rootItem->guid()))
            return false;
        ProjectItem& root = *binding->rootItem;
        ParentRef parent = root.parentRef;
        if (root.type == ProjectItem::Type::Bus) {
            parent.kind = root.parent() ? ParentRef::Kind::Bus : ParentRef::Kind::Root;
            parent.guid = root.parent() ? root.parent()->guid() : QUuid{};
        } else if (ItemTypeCatalog::isFolderAddressable(root.type)) {
            parent = ParentRef{};
        }
        if (parent.hasGuid()) {
            const auto target = referencesByGuid_.constFind(parent.guid);
            if (target == referencesByGuid_.cend()) {
                lastError_ = QStringLiteral("Project object '%1' points to a missing parent")
                                 .arg(root.name());
                return false;
            }
            parent.documentId = target->documentId;
        }
        parentOverrides_.insert(root.guid(), parent);
    }
    return true;
}

bool ProjectSerializer::registerCallableName(const QString& name, ProjectItem::Type type,
                                         const QUuid& guid) const
{
    if (type != ProjectItem::Type::Action && type != ProjectItem::Type::Variable) return true;
    if (!NameValidator::validateItemName(name, type)) {
        lastError_ = QStringLiteral("Project contains an invalid callable object name: %1").arg(name);
        return false;
    }
    const QString key = ItemTypeCatalog::canonicalName(type) + QChar('\0') + name;
    const auto existing = callableNames_.constFind(key);
    if (existing != callableNames_.cend() && existing.value() != guid) {
        lastError_ = QStringLiteral("Project contains a duplicate %1 name: %2")
                         .arg(ItemTypeCatalog::canonicalName(type), name);
        return false;
    }
    callableNames_.insert(key, guid);
    return true;
}

bool ProjectSerializer::registerReadGuid(const QUuid& guid,
                                         ProjectItem::Type type,
                                         const QUuid& documentId,
                                         const QString& name) const
{
    if (!registerCallableName(name, type, guid)) return false;
    if (guid.isNull()) {
        lastError_ = QStringLiteral("Project contains an object without a valid GUID");
        return false;
    }
    if (referencesByGuid_.contains(guid)) {
        lastError_ = QStringLiteral("Project contains a duplicate object GUID: %1")
                         .arg(guid.toString(QUuid::WithoutBraces));
        return false;
    }
    if (nextTransientObjectId_ == 0
        || nextTransientObjectId_ == std::numeric_limits<uint32_t>::max()) {
        lastError_ = QStringLiteral("Project contains too many objects to open safely");
        return false;
    }
    const uint32_t objectId = nextTransientObjectId_++;
    const ReferenceTarget target{objectId, type, guid,
                                 documentId, name};
    referencesByGuid_.insert(guid, target);
    referencesByObjectId_.insert(objectId, target);
    referencesByRuntimeStableId_.insert(runtimeObjectId(guid), target);
    return true;
}

void ProjectSerializer::resetReferenceReadState()
{
    strictReferenceRead_ = true;
    referencesByObjectId_.clear();
    referencesByRuntimeStableId_.clear();
    referencesByGuid_.clear();
    callableNames_.clear();
    parentOverrides_.clear();
    nextTransientObjectId_ = 1;
}

bool ProjectSerializer::registerReferenceReadTree(
    const QJsonObject& node, const QUuid& documentId,
    const QString& sourceLabel, bool documentPerObject)
{
    const auto type = itemTypeFromJson(node);
    if (!type) {
        lastError_ = QStringLiteral("Project data contains an unknown object type in %1")
                         .arg(sourceLabel);
        return false;
    }
    if (!registerReadGuid(
            QUuid::fromString(node.value(QStringLiteral("guid")).toString()),
            *type, documentId, node.value(QStringLiteral("name")).toString()))
        return false;
    for (const QJsonValue& child : node.value(QStringLiteral("children")).toArray()) {
        if (!child.isObject())
            return false;
        const QJsonObject childObject = child.toObject();
        QUuid childDocumentId = documentId;
        if (documentPerObject) {
            const auto childType = itemTypeFromJson(childObject);
            if (!childType)
                return false;
            childDocumentId = QUuid::fromString(
                childObject.value(QStringLiteral("guid")).toString());
        }
        if (!registerReferenceReadTree(
                childObject, childDocumentId, sourceLabel,
                documentPerObject))
            return false;
    }
    return true;
}

bool ProjectSerializer::prepareReferenceRead(const QString& projectFilePath)
{
    resetReferenceReadState();

    QStringList paths{QFileInfo(projectFilePath).absoluteFilePath()};
    const QDir projectDirectory(QFileInfo(projectFilePath).absolutePath());
    QDirIterator iterator(projectDirectory.absolutePath(),
                          {QStringLiteral("*.vp")}, QDir::Files,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const QString path = iterator.next();
        const QString relative = QDir::fromNativeSeparators(projectDirectory.relativeFilePath(path));
        if (relative.startsWith(QStringLiteral(".cache/folder-operations/"))) continue;
        paths.append(path);
    }
    std::sort(paths.begin() + 1, paths.end(),
              [](const QString& left, const QString& right) {
                  return left.compare(right, Qt::CaseInsensitive) < 0;
              });

    for (const QString& path : paths) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            lastError_ = QStringLiteral("Cannot read project data file: %1").arg(path);
            return false;
        }
        QJsonParseError parseError;
        const QJsonDocument json = QJsonDocument::fromJson(file.readAll(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
            lastError_ = QStringLiteral("Project data file contains invalid JSON: %1")
                             .arg(path);
            return false;
        }
        const QJsonObject envelope = json.object()
                                         .value(QStringLiteral("harkenDocument"))
                                         .toObject();
        const QString documentType = envelope.value(QStringLiteral("type")).toString();
        ProjectDocumentData document;
        QString documentError;
        if (!ProjectDocument::parse(json.object(), documentType, &document, &documentError)) {
            lastError_ = QStringLiteral("%1: %2").arg(path, documentError);
            return false;
        }
        if (documentType == QLatin1String("project.root")) continue;

        if (!registerReferenceReadTree(document.content, QUuid::fromString(document.id), path))
            return false;
    }
    return true;
}

bool ProjectSerializer::prepareStandaloneReferenceRead(
    const QJsonArray& itemRoots)
{
    for (const QJsonValue& value : itemRoots) {
        if (!value.isObject()) {
            lastError_ = QStringLiteral("Standalone project data contains a non-object item");
            return false;
        }
        if (!ProjectDocument::validateFieldGroupAuthoring(value.toObject(), &lastError_))
            return false;
    }
    resetReferenceReadState();
    for (const QJsonValue& value : itemRoots) {
        const QJsonObject root = value.toObject();
        const QUuid documentId = QUuid::fromString(
            root.value(QStringLiteral("guid")).toString());
        if (!registerReferenceReadTree(
                root, documentId, QStringLiteral("standalone project data"),
                true))
            return false;
    }
    return true;
}

uint32_t ProjectSerializer::transientObjectIdForGuid(const QUuid& guid) const
{
    const auto target = referencesByGuid_.constFind(guid);
    return target == referencesByGuid_.cend() ? 0 : target->objectId;
}

harken::studio::types::ObjectId ProjectSerializer::transientRuntimeStableIdForGuid(
    const QUuid& guid) const
{
    const auto target = referencesByGuid_.constFind(guid);
    return target == referencesByGuid_.cend() ? harken::studio::types::ObjectId{} : target->runtimeId();
}

uint32_t ProjectSerializer::transientObjectId(const QUuid& guid) const
{
    const auto target = referencesByGuid_.constFind(guid);
    if (target != referencesByGuid_.cend()) return target->objectId;
    if (strictReferenceRead_) {
        lastError_ = QStringLiteral("Project references an object that is not registered: %1")
                         .arg(guid.toString(QUuid::WithoutBraces));
        return 0;
    }
    if (!registerReadGuid(guid, ProjectItem::Type::None, guid, QString()))
        return 0;
    return referencesByGuid_.value(guid).objectId;
}

QJsonObject ProjectSerializer::persistentReference(
    uint32_t objectId, std::optional<ProjectItem::Type> expectedType) const
{
    if (objectId == 0) return {};
    const auto target = referencesByObjectId_.constFind(objectId);
    if (target == referencesByObjectId_.cend()) {
        lastError_ = QStringLiteral("Project contains a reference to a missing object");
        return {};
    }
    if (expectedType && target->type != *expectedType) {
        lastError_ = QStringLiteral("Project contains a reference to the wrong object type");
        return {};
    }
    QJsonObject reference{{QStringLiteral("id"),
                           target->guid.toString(QUuid::WithoutBraces)}};
    if (!target->documentId.isNull())
        reference[QStringLiteral("documentId")] =
            target->documentId.toString(QUuid::WithoutBraces);
    return reference;
}

QJsonObject ProjectSerializer::persistentRuntimeReference(
    harken::studio::types::ObjectId runtimeStableId, ProjectItem::Type expectedType) const
{
    if (harken::studio::types::IsNull(runtimeStableId)) return {};
    const auto target = referencesByRuntimeStableId_.constFind(runtimeStableId);
    if (target == referencesByRuntimeStableId_.cend()) {
        lastError_ = QStringLiteral("Project contains a reference to a missing object");
        return {};
    }
    if (target->type != expectedType) {
        lastError_ = QStringLiteral("Project contains a reference to the wrong object type");
        return {};
    }
    QJsonObject reference{{QStringLiteral("id"),
                           target->guid.toString(QUuid::WithoutBraces)}};
    if (!target->documentId.isNull())
        reference[QStringLiteral("documentId")] =
            target->documentId.toString(QUuid::WithoutBraces);
    return reference;
}

bool ProjectSerializer::transientReference(
    const QJsonValue& value, std::optional<ProjectItem::Type> expectedType,
    uint32_t* objectId, QString* targetName) const
{
    if (!objectId || !value.isObject()) return false;
    const QJsonObject reference = value.toObject();
    const QUuid guid = QUuid::fromString(reference.value(QStringLiteral("id")).toString());
    const auto target = referencesByGuid_.constFind(guid);
    if (guid.isNull() || target == referencesByGuid_.cend()) {
        lastError_ = QStringLiteral("Project contains a reference to a missing object");
        return false;
    }
    if (expectedType && target->type != *expectedType) {
        lastError_ = QStringLiteral("Project contains a reference to the wrong object type");
        return false;
    }
    if (reference.contains(QStringLiteral("documentId"))) {
        const QUuid documentId = QUuid::fromString(
            reference.value(QStringLiteral("documentId")).toString());
        if (documentId.isNull() || documentId != target->documentId) {
            lastError_ = QStringLiteral("Project reference points to the wrong document");
            return false;
        }
    }
    *objectId = target->objectId;
    if (targetName) *targetName = target->name;
    return true;
}

bool ProjectSerializer::transientRuntimeReference(
    const QJsonValue& value, ProjectItem::Type expectedType,
    harken::studio::types::ObjectId* runtimeStableId) const
{
    if (!runtimeStableId) return false;
    if (value.isNull()) {
        *runtimeStableId = {};
        return true;
    }
    uint32_t objectId = 0;
    if (!transientReference(value, expectedType, &objectId)) return false;
    const auto target = referencesByObjectId_.constFind(objectId);
    if (target == referencesByObjectId_.cend() || harken::studio::types::IsNull(target->runtimeId())) {
        lastError_ = QStringLiteral("Project reference target has no runtime identity");
        return false;
    }
    *runtimeStableId = target->runtimeId();
    return true;
}

QJsonObject ProjectSerializer::persistentParentReference(const ProjectItem& item) const
{
    ParentRef ref = parentOverrides_.value(item.guid(), item.parentRef);
    if ((item.type == ProjectItem::Type::Bus || ref.kind == ParentRef::Kind::Item)
        && item.parent()) {
        ref.kind = item.type == ProjectItem::Type::Bus
            ? ParentRef::Kind::Bus : ParentRef::Kind::Item;
        ref.guid = item.parent()->guid();
    }
    if (ref.hasGuid()) {
        const auto target = referencesByGuid_.constFind(ref.guid);
        if (target == referencesByGuid_.cend()) {
            lastError_ = QStringLiteral("Project object '%1' points to a missing parent")
                             .arg(item.name());
            return {};
        }
        ref.documentId = target->documentId;
    }
    return ref.toJson();
}

bool ProjectSerializer::loadParentReference(const QJsonObject& json,
                                            ParentRef* ref) const
{
    if (!ref) return false;
    const auto parsed = ParentRef::fromJson(json);
    if (!parsed) return false;
    if (parsed->hasGuid()) {
        uint32_t ignored = 0;
        if (!transientReference(json, std::nullopt, &ignored)) return false;
    }
    *ref = *parsed;
    return true;
}

bool ProjectSerializer::rewriteRouteReferences(QJsonArray* rows, bool encode) const
{
    const QString id = QStringLiteral("targetBusID");
    const QString ref = QStringLiteral("targetBusRef");
    const auto rewrite = [&](QJsonObject& owner) {
        if (encode) {
            const auto target = static_cast<uint32_t>(owner.value(id).toInteger(0));
            const QJsonObject reference = persistentReference(target, ProjectItem::Type::Bus);
            if (target == 0 || reference.isEmpty()) return false;
            owner.remove(id);
            owner[ref] = reference;
            return true;
        }
        uint32_t target = 0;
        if (!transientReference(owner.value(ref), ProjectItem::Type::Bus, &target)) return false;
        owner.remove(ref);
        owner[id] = static_cast<qint64>(target);
        return true;
    };
    for (qsizetype index = 0; index < rows->size(); ++index) {
        if (!(*rows)[index].isObject()) return false;
        auto row = (*rows)[index].toObject();
        if (!rewrite(row)) return false;
        if (row.contains(QStringLiteral("platforms"))) {
            if (!row.value(QStringLiteral("platforms")).isObject()) return false;
            auto platforms = row.value(QStringLiteral("platforms")).toObject();
            for (auto it = platforms.begin(); it != platforms.end(); ++it) {
                if (!it.value().isObject()) return false;
                auto cells = it.value().toObject();
                if (cells.contains(encode ? id : ref) && !rewrite(cells)) return false;
                it.value() = cells;
            }
            row[QStringLiteral("platforms")] = platforms;
        }
        (*rows)[index] = row;
    }
    return true;
}

bool ProjectSerializer::rewriteEffectReferences(QJsonArray* effects, bool encode) const
{
    if (!effects) return false;
    if (encode) {
        QJsonArray result;
        for (const QJsonValue& value : *effects) {
            if (!value.isObject()) return false;
            QJsonObject effect = value.toObject();
            const auto parsed = EffectEntry::fromJson(effect);
            if (!EffectChainSemantics::validate(parsed)) {
                lastError_ = QStringLiteral("Project contains an invalid Effect entry");
                return false;
            }
            if (parsed.mode == EffectMode::Custom) {
                result.append(effect);
                continue;
            }
            const QUuid guid = QUuid::fromString(
                effect.value(QStringLiteral("effectGuid")).toString());
            const auto target = referencesByGuid_.constFind(guid);
            if (guid.isNull() || target == referencesByGuid_.cend()) {
                lastError_ = QStringLiteral("Project contains a reference to a missing Effect");
                return false;
            }
            const QJsonObject reference = persistentReference(
                target->objectId, ProjectItem::Type::Effect);
            if (reference.isEmpty()) return false;
            effect.remove(QStringLiteral("effectGuid"));
            effect[QStringLiteral("effectRef")] = reference;
            result.append(effect);
        }
        *effects = result;
    } else {
        QJsonArray result;
        for (const QJsonValue& value : *effects) {
            if (!value.isObject()) return false;
            QJsonObject effect = value.toObject();
            if (effect.value(QStringLiteral("mode")) == QStringLiteral("custom")) {
                if (!EffectChainSemantics::validate(EffectEntry::fromJson(effect))) {
                    lastError_ = QStringLiteral("Project contains an invalid custom Effect");
                    return false;
                }
                result.append(effect);
                continue;
            }
            if (effect.contains(QStringLiteral("effectGuid"))) {
                lastError_ = QStringLiteral("Project contains an invalid serialized Effect reference");
                return false;
            }
            const QJsonValue reference = effect.value(QStringLiteral("effectRef"));
            uint32_t id = 0;
            if (!transientReference(reference, ProjectItem::Type::Effect, &id))
                return false;
            effect.remove(QStringLiteral("effectRef"));
            effect[QStringLiteral("effectGuid")] =
                reference.toObject().value(QStringLiteral("id"));
            if (!EffectChainSemantics::validate(EffectEntry::fromJson(effect))) {
                lastError_ = QStringLiteral("Project contains an invalid preset Effect");
                return false;
            }
            result.append(effect);
        }
        *effects = result;
    }
    return true;
}

bool ProjectSerializer::rewriteFieldGroupEffectReferences(QJsonObject* groups, bool encode) const
{
    if (!groups) return false;
    const auto rewrite = [&](QJsonObject& scoped) {
        auto state = scoped.value(QStringLiteral("effect")).toObject();
        auto values = state.value(QStringLiteral("values")).toObject();
        if (!values.contains(QStringLiteral("effects"))) return true;
        if (!values.value(QStringLiteral("effects")).isArray()) return false;
        auto effects = values.value(QStringLiteral("effects")).toArray();
        if (!rewriteEffectReferences(&effects, encode)) return false;
        values[QStringLiteral("effects")] = effects;
        state[QStringLiteral("values")] = values;
        scoped[QStringLiteral("effect")] = state;
        return true;
    };
    auto shared = groups->value(QStringLiteral("shared")).toObject();
    if (!rewrite(shared)) return false;
    (*groups)[QStringLiteral("shared")] = shared;
    if (groups->contains(QStringLiteral("platforms"))) {
        auto platforms = groups->value(QStringLiteral("platforms")).toObject();
        for (const auto& key : platforms.keys()) {
            auto scoped = platforms.value(key).toObject();
            if (!rewrite(scoped)) return false;
            platforms[key] = scoped;
        }
        (*groups)[QStringLiteral("platforms")] = platforms;
    }
    return true;
}

bool ProjectSerializer::encodeComponentReferences(QJsonObject* components) const
{
    if (!components) return false;
    const QString actionKey = componentTypeName(ComponentType::Action);
    if (components->value(actionKey).isObject()) {
        QJsonObject action = components->value(actionKey).toObject();
        if (action.contains(QStringLiteral("steps"))) {
            if (!action.value(QStringLiteral("steps")).isArray()) return false;
            QJsonArray steps = action.value(QStringLiteral("steps")).toArray();
            if (!encodeActionReferences(&steps)) return false;
            action[QStringLiteral("steps")] = steps;
        }
        (*components)[actionKey] = action;
    }

    const QString mixKey = componentTypeName(ComponentType::MixNode);
    if (components->value(mixKey).isObject()) {
        QJsonObject mix = components->value(mixKey).toObject();
        if (mix.contains(QStringLiteral("outputBusId"))) {
            const uint32_t id = static_cast<uint32_t>(
                mix.value(QStringLiteral("outputBusId")).toInteger(0));
            const QJsonObject reference = persistentReference(id, ProjectItem::Type::Bus);
            if (id != 0 && reference.isEmpty()) return false;
            mix.remove(QStringLiteral("outputBusId"));
            if (!reference.isEmpty())
                mix[QStringLiteral("outputBusRef")] = reference;
        }
        for (const auto* key : {"sends", "sidechains"}) {
            const QLatin1String name(key);
            if (!mix.contains(name)) continue;
            if (!mix.value(name).isArray()) return false;
            auto rows = mix.value(name).toArray();
            if (!rewriteRouteReferences(&rows, true)) return false;
            mix[name] = rows;
        }
        if (mix.contains(QStringLiteral("effects"))) {
            if (!mix.value(QStringLiteral("effects")).isArray()) return false;
            auto effects = mix.value(QStringLiteral("effects")).toArray();
            if (!rewriteEffectReferences(&effects, true)) return false;
            mix[QStringLiteral("effects")] = effects;
        }

        if (mix.contains(QStringLiteral("effectsPlatforms"))) {
            if (!mix.value(QStringLiteral("effectsPlatforms")).isObject()) return false;
            auto platforms = mix.value(QStringLiteral("effectsPlatforms")).toObject();
            for (const auto& key : platforms.keys()) {
                if (!platforms.value(key).isArray()) return false;
                const QUuid platform(key);
                if (platform.isNull() || platform.toString(QUuid::WithoutBraces) != key) return false;
                auto effects = platforms.value(key).toArray();
                if (!rewriteEffectReferences(&effects, true)) return false;
                platforms[key] = effects;
            }
            mix[QStringLiteral("effectsPlatforms")] = platforms;
        }
        (*components)[mixKey] = mix;
    }

    const QString timelineKey = componentTypeName(ComponentType::Track);
    if (components->value(timelineKey).isObject()) {
        QJsonObject timeline = components->value(timelineKey).toObject();
        if (timeline.contains(QStringLiteral("clips"))) {
            if (!timeline.value(QStringLiteral("clips")).isArray()) return false;
            QJsonArray clips;
            for (const QJsonValue& value : timeline.value(QStringLiteral("clips")).toArray()) {
                if (!value.isObject()) return false;
                QJsonObject clip = value.toObject();
                QJsonObject properties = clip.value(
                    QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1))
                                             .toObject();
                if (!encodePlayableReferences(&properties)) return false;
                clip[QLatin1String(
                    harkenplayableproperties::studio::kEnvelopeJsonKeyV1)] = properties;
                clips.append(clip);
            }
            timeline[QStringLiteral("clips")] = clips;
        }
        (*components)[timelineKey] = timeline;
    }
    return true;
}

bool ProjectSerializer::decodeComponentReferences(QJsonObject* components) const
{
    if (!components) return false;
    const QString actionKey = componentTypeName(ComponentType::Action);
    if (components->value(actionKey).isObject()) {
        QJsonObject action = components->value(actionKey).toObject();
        if (action.contains(QStringLiteral("steps"))) {
            if (!action.value(QStringLiteral("steps")).isArray()) return false;
            QJsonArray steps = action.value(QStringLiteral("steps")).toArray();
            if (!decodeActionReferences(&steps)) return false;
            action[QStringLiteral("steps")] = steps;
        }
        (*components)[actionKey] = action;
    }

    const QString mixKey = componentTypeName(ComponentType::MixNode);
    if (components->value(mixKey).isObject()) {
        QJsonObject mix = components->value(mixKey).toObject();
        mix.remove(QStringLiteral("makeUpGain"));
        if (mix.contains(QStringLiteral("outputBusRef"))) {
            uint32_t id = 0;
            if (!transientReference(mix.value(QStringLiteral("outputBusRef")),
                                    ProjectItem::Type::Bus, &id))
                return false;
            mix.remove(QStringLiteral("outputBusRef"));
            mix[QStringLiteral("outputBusId")] = static_cast<qint64>(id);
        }
        for (const auto* key : {"sends", "sidechains"}) {
            const QLatin1String name(key);
            if (!mix.contains(name)) continue;
            if (!mix.value(name).isArray()) return false;
            auto rows = mix.value(name).toArray();
            if (!rewriteRouteReferences(&rows, false)) return false;
            mix[name] = rows;
        }
        if (mix.contains(QStringLiteral("effects"))) {
            if (!mix.value(QStringLiteral("effects")).isArray()) return false;
            auto effects = mix.value(QStringLiteral("effects")).toArray();
            if (!rewriteEffectReferences(&effects, false)) return false;
            mix[QStringLiteral("effects")] = effects;
        }

        if (mix.contains(QStringLiteral("effectsPlatforms"))) {
            if (!mix.value(QStringLiteral("effectsPlatforms")).isObject()) return false;
            auto platforms = mix.value(QStringLiteral("effectsPlatforms")).toObject();
            for (const auto& key : platforms.keys()) {
                if (!platforms.value(key).isArray()) return false;
                const QUuid platform(key);
                if (platform.isNull() || platform.toString(QUuid::WithoutBraces) != key) return false;
                auto effects = platforms.value(key).toArray();
                if (!rewriteEffectReferences(&effects, false)) return false;
                platforms[key] = effects;
            }
            mix[QStringLiteral("effectsPlatforms")] = platforms;
        }
        (*components)[mixKey] = mix;
    }

    const QString timelineKey = componentTypeName(ComponentType::Track);
    if (components->value(timelineKey).isObject()) {
        QJsonObject timeline = components->value(timelineKey).toObject();
        if (timeline.contains(QStringLiteral("clips"))) {
            if (!timeline.value(QStringLiteral("clips")).isArray()) return false;
            QJsonArray clips;
            for (const QJsonValue& value : timeline.value(QStringLiteral("clips")).toArray()) {
                if (!value.isObject()) return false;
                QJsonObject clip = value.toObject();
                const QLatin1String key(
                    harkenplayableproperties::studio::kEnvelopeJsonKeyV1);
                if (!clip.value(key).isObject()) return false;
                QJsonObject properties = clip.value(key).toObject();
                if (!decodePlayableReferences(&properties)) return false;
                clip[key] = properties;
                clips.append(clip);
            }
            timeline[QStringLiteral("clips")] = clips;
        }
        (*components)[timelineKey] = timeline;
    }
    return true;
}

bool ProjectSerializer::removeRetiredPlayableProperties(QJsonObject* properties) const
{
    if (!properties) return false;
    ProjectDocument::discardRetiredMakeUpGain(properties);
    const QString key = QStringLiteral("spatial.attenuationCurveType");
    const QString graphKey = QStringLiteral("signalGraph");
    const QString presenceKey = QStringLiteral("presence");
    const QString presence = properties->value(presenceKey).toString();
    bool validPresence = false;
    const uint64_t bits = presence.toULongLong(&validPresence, 16);
    constexpr uint64_t curveBit = UINT64_C(0x1000);
    constexpr uint64_t graphBit = UINT64_C(0x8000);
    const bool curve = properties->contains(key) || (bits & curveBit) != 0;
    const bool graph = properties->contains(graphKey) || (bits & graphBit) != 0;
    if (!curve && !graph) return true;
    const uint64_t remainingBits = bits & ~(curveBit | graphBit);
    if (!validPresence
        || PlayablePropertyAuthoringV1::encodePresence(bits) != presence
        || !PlayablePropertyAuthoringV1::decodePresence(
            PlayablePropertyAuthoringV1::encodePresence(remainingBits))) {
        lastError_ = curve
            ? QStringLiteral("Retired spatial.attenuationCurveType has an invalid value or presence")
            : QStringLiteral("Retired signalGraph has an invalid presence");
        return false;
    }
    if (curve) {
        const QJsonValue value = properties->value(key);
        if ((bits & curveBit) == 0 || !value.isDouble()
            || value.toInt(-1) < 0 || value.toInt(-1) > 2
            || value.toDouble() != value.toInt(-1)) {
            lastError_ = QStringLiteral("Retired spatial.attenuationCurveType has an invalid value or presence");
            return false;
        }
    }
    properties->remove(key);
    properties->remove(graphKey);
    (*properties)[presenceKey] = PlayablePropertyAuthoringV1::encodePresence(remainingBits);
    return true;
}

bool ProjectSerializer::rewritePlayableReferenceFields(QJsonObject* properties,
                                                       bool encode) const
{
    if (!properties) return false;
    using Role = harkenplayableproperties::PlayablePropertyReferenceRoleV1;
    for (const auto& field : harken::studio::PlayablePropertyAuthoringV1::fields()) {
        const QLatin1String key(field.jsonKey);
        if (!properties->contains(key)) continue;
        if (field.referenceRole == Role::OutputBus
            || field.referenceRole == Role::Attenuation) {
            const ProjectItem::Type expectedType =
                field.referenceRole == Role::OutputBus
                    ? ProjectItem::Type::Bus
                    : ProjectItem::Type::Attenuation;
            if (encode) {
                const QJsonValue value = properties->value(key);
                if (!value.isString()) return false;
                harken::studio::types::ObjectId stableId{};
                if (!parseObjectIdJson(value, &stableId)) return false;
                if (harken::studio::types::IsNull(stableId)) {
                    (*properties)[key] = QJsonValue::Null;
                    continue;
                }
                const QJsonObject reference = persistentRuntimeReference(
                    stableId, expectedType);
                if (reference.isEmpty()) return false;
                (*properties)[key] = reference;
            } else {
                harken::studio::types::ObjectId stableId = {};
                if (!transientRuntimeReference(
                        properties->value(key), expectedType, &stableId))
                    return false;
                (*properties)[key] = objectIdString(stableId);
            }
            continue;
        }
        if (field.id != 8) continue;
        const QJsonValue value = properties->value(key);
        if (!value.isArray()) return false;
        auto sends = value.toArray();
        if (!rewriteRouteReferences(&sends, encode)) return false;
        (*properties)[key] = sends;
    }
    return true;
}

bool ProjectSerializer::encodePlayableReferences(QJsonObject* properties,
                                                  bool allowFieldGroupFields) const
{
    if (!properties || properties->isEmpty()) {
        lastError_ = QStringLiteral("Playable property authoring is invalid");
        return false;
    }
    if (!allowFieldGroupFields && validatedOccurrenceProperties_ != *properties) {
        std::string detail;
        if (!ValidateOccurrenceFieldGroupExclusionJson(
                QJsonDocument(*properties).toJson(QJsonDocument::Compact).toStdString(), detail)) {
            lastError_ = QString::fromStdString(detail);
            return false;
        }
        validatedOccurrenceProperties_ = *properties;
    }
    if (!rewritePlayableReferenceFields(properties, true)) return false;
    const QLatin1String overlaysKey(
        PlayablePropertyAuthoringV1::kPlatformOverridesJsonKey);
    if (!properties->contains(overlaysKey)) return true;
    const QJsonValue overlaysValue = properties->value(overlaysKey);
    if (!overlaysValue.isArray()) return false;
    QJsonArray rewritten;
    for (const QJsonValue& rowValue : overlaysValue.toArray()) {
        if (!rowValue.isObject()) return false;
        QJsonObject row = rowValue.toObject();
        if (!rewritePlayableReferenceFields(&row, true)) return false;
        rewritten.append(row);
    }
    (*properties)[overlaysKey] = rewritten;
    return true;
}

bool ProjectSerializer::decodePlayableReferences(QJsonObject* properties,
                                                  bool allowFieldGroupFields) const
{
    if (!properties) return false;
    if (!allowFieldGroupFields) {
        std::string detail;
        if (!ValidateOccurrenceFieldGroupExclusionJson(
                QJsonDocument(*properties).toJson(QJsonDocument::Compact).toStdString(), detail)) {
            lastError_ = QString::fromStdString(detail);
            return false;
        }
    }
    if (!removeRetiredPlayableProperties(properties)) return false;
    if (!rewritePlayableReferenceFields(properties, false)) return false;
    const QLatin1String overlaysKey(
        PlayablePropertyAuthoringV1::kPlatformOverridesJsonKey);
    if (!properties->contains(overlaysKey)) return true;
    const QJsonValue overlaysValue = properties->value(overlaysKey);
    if (!overlaysValue.isArray()) return false;
    QJsonArray rewritten;
    for (const QJsonValue& rowValue : overlaysValue.toArray()) {
        if (!rowValue.isObject()) return false;
        QJsonObject row = rowValue.toObject();
        if (!removeRetiredPlayableProperties(&row)) return false;
        if (!rewritePlayableReferenceFields(&row, false)) return false;
        rewritten.append(row);
    }
    (*properties)[overlaysKey] = rewritten;
    return true;
}

bool ProjectSerializer::encodeActionReferences(QJsonArray* actions) const
{
    if (!actions) return false;
    QJsonArray encoded;
    for (const QJsonValue& value : *actions) {
        QJsonObject action = value.toObject();
        const auto type = VActionStep::typeFromString(
            action.value(QStringLiteral("type")).toString());
        if (!type) return false;
        const uint32_t targetId = static_cast<uint32_t>(
            action.value(QStringLiteral("targetObjectID")).toInteger(0));
        action.remove(QStringLiteral("targetObjectID"));
        action.remove(QStringLiteral("targetName"));
        if (targetId != 0) {
            const auto target = referencesByObjectId_.constFind(targetId);
            if (target == referencesByObjectId_.cend()
                || !EditorUtils::canActionStepReferenceObject(
                    *type, target->type, targetId, 0)) {
                lastError_ = QStringLiteral("Action contains an invalid target reference");
                return false;
            }
            const QJsonObject reference = persistentReference(targetId);
            if (reference.isEmpty()) return false;
            action[QStringLiteral("targetRef")] = reference;
        }
        if (action.value(QStringLiteral("quantize")).isObject()) {
            QJsonObject quantize = action.value(QStringLiteral("quantize")).toObject();
            const uint32_t referenceId = static_cast<uint32_t>(
                quantize.value(QStringLiteral("referenceObjectID")).toInteger(0));
            quantize.remove(QStringLiteral("referenceObjectID"));
            quantize.remove(QStringLiteral("referenceName"));
            if (referenceId != 0) {
                const auto target = referencesByObjectId_.constFind(referenceId);
                const bool validType = target != referencesByObjectId_.cend()
                    && (target->type == ProjectItem::Type::Sound
                        || target->type == ProjectItem::Type::Container
                        || target->type == ProjectItem::Type::Track
                        || target->type == ProjectItem::Type::Segment);
                if (!validType) {
                    lastError_ = QStringLiteral("Action contains an invalid timing reference");
                    return false;
                }
                const QJsonObject reference = persistentReference(referenceId);
                if (reference.isEmpty()) return false;
                quantize[QStringLiteral("referenceRef")] = reference;
            }
            action[QStringLiteral("quantize")] = quantize;
        }
        encoded.append(action);
    }
    *actions = encoded;
    return true;
}

bool ProjectSerializer::decodeActionReferences(QJsonArray* actions) const
{
    if (!actions) return false;
    QJsonArray decoded;
    for (const QJsonValue& value : *actions) {
        QJsonObject action = value.toObject();
        const auto type = VActionStep::typeFromString(
            action.value(QStringLiteral("type")).toString());
        if (!type) return false;
        uint32_t targetId = 0;
        QString targetName;
        if (action.contains(QStringLiteral("targetRef"))) {
            if (!transientReference(action.value(QStringLiteral("targetRef")),
                                    std::nullopt, &targetId, &targetName))
                return false;
            const auto target = referencesByObjectId_.constFind(targetId);
            if (target == referencesByObjectId_.cend()
                || !EditorUtils::canActionStepReferenceObject(
                    *type, target->type, targetId, 0)) {
                lastError_ = QStringLiteral("Action contains a target of the wrong type");
                return false;
            }
        }
        action.remove(QStringLiteral("targetRef"));
        action[QStringLiteral("targetObjectID")] = static_cast<qint64>(targetId);
        action[QStringLiteral("targetName")] = targetName;
        if (action.value(QStringLiteral("quantize")).isObject()) {
            QJsonObject quantize = action.value(QStringLiteral("quantize")).toObject();
            uint32_t referenceId = 0;
            QString referenceName;
            if (quantize.contains(QStringLiteral("referenceRef"))) {
                if (!transientReference(quantize.value(QStringLiteral("referenceRef")),
                                        std::nullopt, &referenceId, &referenceName))
                    return false;
                const auto target = referencesByObjectId_.constFind(referenceId);
                const bool validType = target != referencesByObjectId_.cend()
                    && (target->type == ProjectItem::Type::Sound
                        || target->type == ProjectItem::Type::Container
                        || target->type == ProjectItem::Type::Track
                        || target->type == ProjectItem::Type::Segment);
                if (!validType) {
                    lastError_ = QStringLiteral("Action contains a timing target of the wrong type");
                    return false;
                }
            }
            quantize.remove(QStringLiteral("referenceRef"));
            quantize[QStringLiteral("referenceObjectID")] =
                static_cast<qint64>(referenceId);
            quantize[QStringLiteral("referenceName")] = referenceName;
            action[QStringLiteral("quantize")] = quantize;
        }
        decoded.append(action);
    }
    *actions = decoded;
    return true;
}

bool ProjectSerializer::saveProject(const QString& filePath, ProjectData& project)
{
    if (!prepareProjectSave(filePath, project)) return false;
    return commitProjectSave(&project.documentHeader);
}

bool ProjectSerializer::saveProject(const QString& filePath, const ProjectData& project)
{
    ProjectData copy = project;
    return saveProject(filePath, copy);
}

QJsonObject ProjectSerializer::projectDocument(const QString& filePath,
                                              const ProjectData& project)
{
    if (!PathUtils::isValidPackBuildOutputDir(project.packBuildOutputDir, filePath)) {
        lastError_ = PathUtils::packBuildOutputLocationError();
        return {};
    }
    if (!PathUtils::isValidWaveformBuildOutputDir(project.buildWaveformOutputDir, filePath)) {
        lastError_ = tr("Waveform output must use a valid directory outside the project root and object directories.");
        return {};
    }
    QJsonObject root;
    
    QJsonObject metadata;
    metadata["name"] = project.name;
    root["metadata"] = metadata;
    root["audio"] = QJsonObject{
        {"renderSampleRate", project.sampleRate},
        {"channelConfig", static_cast<int>(project.channelConfig)},
    };
    QJsonObject defaultConversions;
    for (auto it = project.defaultConversionRefs.cbegin(); it != project.defaultConversionRefs.cend(); ++it) {
        if (!ProjectPlatformSemantics::find(project.platforms, it.key())) {
            lastError_ = QStringLiteral("Default Conversion references an unknown platform");
            return {};
        }
        const auto target = referencesByGuid_.constFind(it.value());
        if (target == referencesByGuid_.cend()) {
            lastError_ = QStringLiteral("Default Conversion does not exist");
            return {};
        }
        const auto reference = persistentReference(target->objectId, ProjectItem::Type::Conversion);
        if (reference.isEmpty()) return {};
        defaultConversions[ProjectPlatformSemantics::idString(it.key())] = reference;
    }
    auto audio = root["audio"].toObject();
    audio["defaultConversions"] = defaultConversions;
    root["audio"] = audio;
    root["deployPlatforms"] = ProjectPlatformSemantics::platformsToJson(project.platforms);

    emit progressChanged(20, tr("Saving project structure..."));

    QJsonObject sourceAssets;
    for (auto it = project.sourceAssets.cbegin(); it != project.sourceAssets.cend(); ++it)
        sourceAssets[QString::number(it.key())] = it.value();
    QMap<uint32_t, QString> validatedSources;
    if (!AssetRegistry::sourceAssetsFromJson(sourceAssets, validatedSources)) {
        lastError_ = QStringLiteral("Invalid source asset references");
        emit errorOccurred(lastError_);
        return {};
    }
    root[QStringLiteral("sourceAssets")] = sourceAssets;


    emit progressChanged(40, tr("Saving project metadata..."));



    const QStringList projectLanguages =
        ProjectLanguageSemantics::dropSfxNames(project.projectLanguages);
    if (!projectLanguages.isEmpty()) {
        QJsonArray langArray;
        for (const auto& lang : projectLanguages)
            langArray.append(lang);
        root["deployLanguages"] = langArray;
    }
    if (!project.defaultLanguage.isEmpty())
        root["defaultLanguage"] = project.defaultLanguage;

    if (!project.packBuildOutputDir.isEmpty()) {
        root["packBuildOutputDir"] = PathUtils::normalizePackBuildOutputDir(project.packBuildOutputDir, filePath);
    }
    if (!project.buildAutoCleanRedundantExports)
        root["buildAutoCleanRedundantExports"] = false;
    if (project.buildExportProjectData)
        root["buildExportProjectData"] = true;
    if (project.buildExportPackMetadata)
        root["buildExportPackMetadata"] = true;
    if (project.buildExportWaveforms)
        root["buildExportWaveforms"] = true;
    if (!project.buildWaveformOutputDir.isEmpty())
        root["buildWaveformOutputDir"] = PathUtils::normalizePackBuildOutputDir(project.buildWaveformOutputDir, filePath);

    return ProjectDocument::create(
        QStringLiteral("project.root"), project.projectId, project.projectId, root,
        project.documentHeader);
}

bool ProjectSerializer::prepareProjectSave(const QString& filePath,
                                            ProjectData& project,
                                            const QString& stagingFilePath)
{
    if (!PathUtils::isValidPackBuildOutputDir(project.packBuildOutputDir, filePath)) {
        lastError_ = tr("Pack output must use a valid directory path. ")
            + PathUtils::packBuildOutputLocationError();
        emit errorOccurred(lastError_);
        return false;
    }
    if (!PathUtils::isValidWaveformBuildOutputDir(project.buildWaveformOutputDir, filePath)) {
        lastError_ = tr("Waveform output must use a valid directory outside the project root and object directories.");
        emit errorOccurred(lastError_);
        return false;
    }
    if (!validatePlaybackReferences(project, &lastError_)) {
        emit errorOccurred(lastError_);
        return false;
    }
    const auto groupValidation = validateFieldGroupProject(project);
    if (!groupValidation.ok()) {
        lastError_ = groupValidation.diagnostics.front().message;
        emit errorOccurred(lastError_);
        return false;
    }
    if (project.projectId.isEmpty())
        project.projectId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (QUuid::fromString(project.projectId).isNull()) {
        lastError_ = QStringLiteral("Project identity is invalid");
        emit errorOccurred(lastError_);
        return false;
    }
    if (!ProjectPlatformSemantics::validateProject(project, &lastError_)) {
        emit errorOccurred(lastError_);
        return false;
    }
    if (!prepareReferenceWrite(project)) {
        emit errorOccurred(lastError_);
        return false;
    }
    emit progressChanged(0, tr("Preparing project data..."));

    const QJsonObject document = projectDocument(filePath, project);
    if (document.isEmpty()) return false;

    cancelProjectSave();
    const QString outputFilePath = stagingFilePath.isEmpty() ? filePath : stagingFilePath;
    pendingProjectSave_ = std::make_unique<QSaveFile>(outputFilePath);
    if (!pendingProjectSave_->open(QIODevice::WriteOnly | QIODevice::Text))
    {
        lastError_ = tr("Cannot open file for writing: %1")
                         .arg(pendingProjectSave_->errorString());
        emit errorOccurred(lastError_);
        pendingProjectSave_.reset();
        return false;
    }

    QJsonDocument doc(document);
    const QByteArray bytes = doc.toJson(QJsonDocument::Indented);
    if (pendingProjectSave_->write(bytes) != bytes.size()) {
        lastError_ = tr("Cannot write project file: %1")
                         .arg(pendingProjectSave_->errorString());
        emit errorOccurred(lastError_);
        cancelProjectSave();
        return false;
    }

    pendingSaveFilePath_ = outputFilePath;
    pendingSaveBytes_ = bytes;
    pendingSaveHeader_ = document.value(QStringLiteral("harkenDocument")).toObject();
    return true;
}

bool ProjectSerializer::commitProjectSave(QJsonObject* savedHeader)
{
    if (!pendingProjectSave_) return false;
    // QSaveFile::commit() removes its temp file on a failed rename, so a
    // failed attempt can't be retried on the same object. On Windows the
    // rename can be transiently denied (e.g. AV scanning the temp file), so
    // rebuild the pending file from the already-serialized bytes and retry.
    constexpr int kMaxAttempts = 3;
    constexpr int kRetryDelayMs = 50;
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        std::unique_ptr<QSaveFile> file = std::move(pendingProjectSave_);
        if (file->commit()) {
            if (savedHeader) *savedHeader = pendingSaveHeader_;
            pendingSaveHeader_ = {};
            pendingSaveFilePath_.clear();
            pendingSaveBytes_.clear();
            emit progressChanged(100, tr("Project saved successfully"));
            return true;
        }
        lastError_ = tr("Cannot commit project file: %1").arg(file->errorString());
        if (attempt == kMaxAttempts) break;

        QThread::msleep(kRetryDelayMs);
        pendingProjectSave_ = std::make_unique<QSaveFile>(pendingSaveFilePath_);
        if (!pendingProjectSave_->open(QIODevice::WriteOnly | QIODevice::Text)
            || pendingProjectSave_->write(pendingSaveBytes_) != pendingSaveBytes_.size())
        {
            lastError_ = tr("Cannot write project file: %1")
                             .arg(pendingProjectSave_->errorString());
            pendingProjectSave_.reset();
            break;
        }
    }
    emit errorOccurred(lastError_);
    pendingSaveFilePath_.clear();
    pendingSaveBytes_.clear();
    pendingSaveHeader_ = {};
    return false;
}

void ProjectSerializer::cancelProjectSave()
{
    if (!pendingProjectSave_) return;
    pendingProjectSave_->cancelWriting();
    pendingProjectSave_.reset();
    pendingSaveFilePath_.clear();
    pendingSaveBytes_.clear();
    pendingSaveHeader_ = {};
}

bool ProjectSerializer::loadProject(const QString& filePath, ProjectData& destinationProject,
                                    bool allowUpgrade,
                                    ProjectUpgradeProgressCallback upgradeProgress,
                                    ProjectUpgradeApprovalCallback upgradeApproval,
                                    ProjectContractReadContext* context,
                                    LoadMode mode)
{
    ProjectContractReadContext localContext;
    if (!context) context = &localContext;
    ProjectData project = destinationProject;
    warnings_.clear();
    lastError_.clear();
    loadedDocuments_.clear();
    upgradeResult_ = {};
    emit progressChanged(0, tr("Reading project file..."));

    const auto location = ProjectLocator::locate(filePath);
    if (!location.ok()) {
        lastError_ = projectIssueCode(location.issue);
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }
    if (mode == LoadMode::ReadOnly && ProjectTransaction::recoveryRequired(location.projectFilePath)) {
        lastError_ = QStringLiteral("Project recovery is required. Open the project in Studio before building.");
        emit errorOccurred(lastError_);
        return false;
    }
    const auto modelProbe = ProjectContractRegistry::instance().probe(location.projectFilePath, context);
    if (!modelProbe.ok) {
        lastError_ = modelProbe.blockingErrors.isEmpty()
            ? modelProbe.detail : modelProbe.blockingErrors.first();
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }

    const bool boundUpgradeOpen = static_cast<bool>(upgradeApproval);
    if (!boundUpgradeOpen && mode == LoadMode::RecoverTransactions) {
        QString recoveryError;
        const auto recoveryProgress = [&upgradeProgress](
            int completedFiles, int totalFiles,
            qint64 completedBytes, qint64 totalBytes) {
            if (upgradeProgress) {
                upgradeProgress({ProjectUpgradePhase::RollingBack,
                                 completedFiles, totalFiles,
                                 completedBytes, totalBytes, {}});
            }
        };
        if (!ProjectTransaction::recover(filePath, &recoveryError,
                                         recoveryProgress)) {
            lastError_ = recoveryError;
            emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
            return false;
        }
    }

    ProjectUpgradeManager upgradeManager;
    ProjectUpgradeAnalysis analysis = boundUpgradeOpen
        ? upgradeManager.analyzeForProjectOpen(filePath, upgradeProgress, context)
        : upgradeManager.analyze(filePath, upgradeProgress, context);
    if (!analysis.ok) {
        lastError_ = analysis.blockingErrors.isEmpty()
                         ? QStringLiteral("Project governance analysis failed")
                         : analysis.blockingErrors.first();
        if (analysis.issue == ProjectIssue::ProjectUpgradeFilesNotWritable)
            lastError_ = projectIssueCode(analysis.issue) + QLatin1Char(':') + analysis.detail;
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }
    const QString resolvedProjectFilePath = analysis.projectFilePath;
    if (analysis.upgradeRequired) {
        if (!allowUpgrade || mode == LoadMode::ReadOnly) {
            const PreflightReport preflight = ProjectPreflight::run(
                resolvedProjectFilePath, analysis.targetSchema, context);
            if (!preflight.blockingErrors.isEmpty()) {
                lastError_ = preflight.blockingErrors.first();
                emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
                return false;
            }
            if (analysis.sourceSchema < analysis.targetSchema) {
                lastError_ = ProjectPreflight::schemaMismatchError(
                    analysis.sourceSchema, analysis.targetSchema);
            } else {
                lastError_ = QStringLiteral(
                    "Project upgrade requires explicit user approval before opening");
            }
            emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
            return false;
        }
        if (!upgradeApproval || !upgradeApproval(analysis)) {
            lastError_ = projectIssueCode(
                ProjectIssue::ProjectChangedDuringUpgrade);
            emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
            return false;
        }
        const ProjectUpgradeResult upgrade = upgradeManager.execute(
            analysis,
            [](const QString& stagedProjectFile, QString* error) {
                ProjectSerializer stagedSerializer;
                ProjectData stagedProject;
                if (stagedSerializer.loadProject(stagedProjectFile, stagedProject, false))
                    return true;
                if (error)
                    *error = stagedSerializer.lastError();
                return false;
            },
            upgradeProgress);
        if (!upgrade.ok) {
            lastError_ = upgrade.error;
            emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
            return false;
        }
        upgradeResult_ = upgrade;
        warnings_.append(upgrade.warnings);
        const PreflightReport preflight = ProjectPreflight::run(resolvedProjectFilePath, 0, context);
        if (!preflight.blockingErrors.isEmpty()) {
            lastError_ = preflight.blockingErrors.first();
            emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
            return false;
        }
    }
    if (!prepareReferenceRead(resolvedProjectFilePath)) {
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }

    QFile file(resolvedProjectFilePath);
    if (!file.open(QIODevice::ReadOnly))
    {
        lastError_ = tr("Cannot open file for reading: %1").arg(file.errorString());
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }

    QByteArray data = file.readAll();
    file.close();

    emit progressChanged(20, tr("Parsing JSON..."));

    QJsonParseError parseError;
    QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
    {
        lastError_ = tr("JSON parse error: %1").arg(parseError.errorString());
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }

    ProjectDocumentData projectDocument;
    QString documentError;
    if (!ProjectDocument::parse(doc.object(), QStringLiteral("project.root"),
                                &projectDocument, &documentError)) {
        lastError_ = documentError;
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }
    QJsonObject root = projectDocument.content;

    project.projectId = projectDocument.id;
    project.documentHeader = projectDocument.header;
    if (!AssetRegistry::sourceAssetsFromJson(root.value(QStringLiteral("sourceAssets")),
                                            project.sourceAssets)) {
        lastError_ = QStringLiteral("Invalid source asset references");
        emit errorOccurred(lastError_);
        return false;
    }
    if (project.projectId.isEmpty()) {
        lastError_ = QStringLiteral("Project identity is missing");
        emit errorOccurred(ProjectUpgradeMessages::userMessage(lastError_, true));
        return false;
    }

    emit progressChanged(40, tr("Loading metadata..."));

    QJsonObject metadata = root["metadata"].toObject();
    project.name = metadata["name"].toString();

    if (!ProjectPlatformSemantics::platformsFromJson(root["deployPlatforms"], &project.platforms, &lastError_))
        return false;
    const QJsonObject audio = root["audio"].toObject();
    project.defaultConversionRefs.clear();
    const auto defaultConversions = audio.value(QStringLiteral("defaultConversions")).toObject();
    for (auto it = defaultConversions.begin(); it != defaultConversions.end(); ++it) {
        const auto platform = ProjectPlatformSemantics::parseId(it.key());
        if (!platform || !ProjectPlatformSemantics::find(project.platforms, *platform)) {
            lastError_ = QStringLiteral("Default Conversion references an unknown platform");
            return false;
        }
        uint32_t objectId = 0;
        if (!transientReference(it.value(), ProjectItem::Type::Conversion, &objectId))
            return false;
        project.defaultConversionRefs.insert(*platform, QUuid(it.value().toObject().value(QStringLiteral("id")).toString()));
    }
    if (audio.contains("renderSampleRate")) {
        project.sampleRate = audio["renderSampleRate"].toInt(project.sampleRate);
    }
    if (audio.contains("channelConfig")) {
        project.channelConfig = static_cast<AudioChannelConfig>(
            audio["channelConfig"].toInt(static_cast<int>(project.channelConfig)));
    }
    emit progressChanged(60, tr("Loading project structure..."));

    project.projectPath = resolvedProjectFilePath;


    emit progressChanged(70, tr("Loading project metadata..."));


    QStringList loadedLanguages;
    for (const auto& v : root["deployLanguages"].toArray())
        loadedLanguages.append(v.toString());
    project.projectLanguages = ProjectLanguageSemantics::dropSfxNames(loadedLanguages);
    project.defaultLanguage = root["defaultLanguage"].toString();

    project.packBuildOutputDir = PathUtils::normalizePackBuildOutputDir(
        root["packBuildOutputDir"].toString(), project.projectPath);
    if (!PathUtils::isValidPackBuildOutputDir(project.packBuildOutputDir, project.projectPath, true)) {
        lastError_ = tr("Pack output must use a valid directory path distinct from the project root.");
        return false;
    }
    if (!PathUtils::isValidPackBuildOutputDir(project.packBuildOutputDir, project.projectPath))
        warnings_.append(PathUtils::packBuildOutputLocationError());

    project.buildAutoCleanRedundantExports = root["buildAutoCleanRedundantExports"].toBool(true);
    project.buildExportProjectData = root["buildExportProjectData"].toBool(false);
    project.buildExportPackMetadata = root["buildExportPackMetadata"].toBool(false);
    project.buildExportWaveforms = root["buildExportWaveforms"].toBool(false);
    project.buildWaveformOutputDir = PathUtils::normalizePackBuildOutputDir(
        root["buildWaveformOutputDir"].toString(), project.projectPath);
    const QString waveformOutputRoot = PathUtils::waveformBuildOutputRoot(
        project.projectPath, project.buildWaveformOutputDir);
    if (!PathUtils::isValidPackBuildOutputDir(waveformOutputRoot, project.projectPath, true)
        || PathUtils::isProjectObjectDirectory(waveformOutputRoot, project.projectPath)) {
        lastError_ = tr("Waveform output must use a valid directory outside the project root and object directories.");
        return false;
    }
    if (!PathUtils::isValidWaveformBuildOutputDir(project.buildWaveformOutputDir, project.projectPath))
        warnings_.append(tr("The stored waveform output directory is no longer permitted. "
            "Correct it in Project Settings > Publish before saving. ")
            + PathUtils::packBuildOutputLocationError());

    project.nextObjectID = nextTransientObjectId_;

    recordLoadedDocument(resolvedProjectFilePath, data);
    destinationProject = std::move(project);
    emit progressChanged(100, tr("Project loaded successfully"));
    return true;
}


QJsonObject ProjectSerializer::projectItemToJson(const ProjectItem& item, bool includeChildren) const
{
    QJsonObject json;
    if (!writeFieldGroups(item, json)) return {};
    json["name"] = item.name();
    json["type"] = ItemTypeCatalog::canonicalName(item.type);

    json["guid"] = item.guid().toString(QUuid::WithoutBraces);

    json["parentRef"] = persistentParentReference(item);
    if (json.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    if (!item.notes.isEmpty()) {
        json["notes"] = item.notes;
    }

    if (item.color != 0) {
        json["color"] = static_cast<qint64>(item.color);
    }

    if (!PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item.type))
        json["outputBusOverride"] = item.outputBusOverride;

    QJsonObject compsObj;
    const auto& excluded = excludedComponentFields(item.type);
    item.components.forEach([&](const IComponent& c) {
        const auto name = componentTypeName(c.getType());
        const auto fields = excluded.constFind(name);
        QJsonObject cj = fields == excluded.cend() ? c.toJson() : c.toJsonExcluding(*fields);
        if (!cj.isEmpty()) compsObj[name] = std::move(cj);
    });
    if (!encodeComponentReferences(&compsObj)) return {};
    if (!compsObj.isEmpty())
        json["components"] = compsObj;

    if (PlayablePropertyAuthoringV1::isDefinitionType(item.type)) {
        QJsonObject properties = PlayablePropertyAuthoringV1::definitionToJson(item);
        if (!encodePlayableReferences(&properties, item.type == ProjectItem::Type::Bus)) return {};
        json[QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1)] =
            properties;
    }

    QJsonArray children;
    if (includeChildren)
        for (const auto& child : item.children())
        {
            const auto childJson = projectItemToJson(*child);
            if (childJson.isEmpty()) return {};
            children.append(childJson);
        }
    json["children"] = children;

    return json;
}

bool ProjectSerializer::projectItemFromJson(const QJsonObject& json, ProjectItem& item) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    item.name_ = json["name"].toString();
    const auto type = itemTypeFromJson(json);
    if (!type) return false;
    item.type = *type;
    if (!NameValidator::validateItemName(item.name(), item.type)) {
        lastError_ = QStringLiteral("Invalid object name: %1").arg(item.name());
        return false;
    }
    if (!readFieldGroups(json, item)) return false;
    item.sourcePath.clear();

    if (!json.value(QStringLiteral("guid")).isString()) return false;
    item.guid_ = QUuid::fromString(json["guid"].toString());
    if (item.guid().isNull()) return false;
    if (!referencesByGuid_.contains(item.guid())
        && !registerReadGuid(item.guid(), item.type, item.guid(), item.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(item.guid());
    if (registered == referencesByGuid_.cend() || registered->type != item.type)
        return false;
    item.objectID = registered->objectId;

    if (json.contains("parentRef")) {
        if (!loadParentReference(json["parentRef"].toObject(), &item.parentRef)) {
            qWarning() << "[ProjectSerializer] Invalid parentRef for item"
                       << item.name() << "-- rejecting.";
            return false;
        }
    } else return false;

    item.notes = json.value("notes").toString();
    item.color = static_cast<uint32_t>(json.value("color").toInteger(0));

    item.outputBusOverride = json["outputBusOverride"].toBool();

    const QLatin1String propertiesKey(
        harkenplayableproperties::studio::kEnvelopeJsonKeyV1);
    QJsonObject properties = json.value(propertiesKey).toObject();
    QJsonObject compsObj = json.value(QStringLiteral("components")).toObject();
    if (PlayablePropertyAuthoringV1::isDefinitionType(item.type)
        && !json.value(propertiesKey).isObject())
        return false;

    item.attachDefaultComponents();
    if (auto* spatial = item.comp<VSpatial>()) {
        spatial->spatializationMix = 1.0f;
        spatial->spatializationMixPresent = false;
    }
    if (json.contains("components")) {
        if (!json.value("components").isObject()) return false;
        if (!decodeComponentReferences(&compsObj)) return false;
        if (hasPlayableDefinitionComponentAuthority(item.type, compsObj))
            return false;
        bool componentsValid = true;
        item.components.forEach([&](IComponent& c) {
            QString key = componentTypeName(c.getType());
            if (compsObj.contains(key)) {
                if (!compsObj.value(key).isObject()
                    || !c.fromJson(compsObj[key].toObject()))
                    componentsValid = false;
            }
        });
        if (!componentsValid) return false;
    }
    if (PlayablePropertyAuthoringV1::isDefinitionType(item.type)) {
        if (!decodePlayableReferences(&properties, item.type == ProjectItem::Type::Bus)
            || !PlayablePropertyAuthoringV1::definitionFromJson(
                properties, item))
            return false;
    }
    if (item.type == ProjectItem::Type::Bus)
        if (auto* mix = item.comp<VMixNode>())
            mix->outputBusId = 0;

    QJsonArray children = json["children"].toArray();
    for (const QJsonValue& val : children)
    {
        ProjectItem childItem("", ProjectItem::Type::None);
        if (!projectItemFromJson(val.toObject(), childItem)) return false;
        auto childPtr = std::make_shared<ProjectItem>(std::move(childItem));
        childPtr->components.forEach([&childPtr](IComponent& c) { c.setHostItem(childPtr.get()); });
        childPtr->parent_ = &item;
        item.children_.push_back(childPtr);

        std::function<void(ProjectItem*)> fixChildParents = [&fixChildParents](ProjectItem* parent) {
            for (const auto& grandChild : parent->children_) {
                grandChild->parent_ = parent;
                fixChildParents(grandChild.get());
            }
        };
        fixChildParents(childPtr.get());
    }

    if (json.contains(QStringLiteral("childOccurrences"))) return false;

    return true;
}


namespace {

void setOptionalObject(QJsonObject& parent, const QJsonObject& previous,
                       const QString& key, const QJsonObject& value)
{
    if (value.isEmpty() && !previous.contains(key))
        parent.remove(key);
    else
        parent.insert(key, value);
}

void preserveItemDefaults(QJsonObject& item, const QJsonObject& previous)
{
    static const auto defaultFilter = FilterSemantics::toJson(FilterState{});
    const auto componentsKey = QStringLiteral("components");
    const auto mixKey = QStringLiteral("mixnode");
    const auto filterKey = QStringLiteral("filter");
    const auto oldComponents = previous.value(componentsKey).toObject();
    auto components = item.value(componentsKey).toObject();
    auto mix = components.value(mixKey).toObject();
    if (!oldComponents.value(mixKey).toObject().contains(filterKey)
        && mix.value(filterKey) == defaultFilter) {
        mix.remove(filterKey);
        setOptionalObject(components, oldComponents, mixKey, mix);
        setOptionalObject(item, previous, componentsKey, components);
    }
    auto children = item.value(QStringLiteral("children")).toArray();
    const auto oldChildren = previous.value(QStringLiteral("children")).toArray();
    if (children.isEmpty() || oldChildren.isEmpty() || children == oldChildren) return;
    QHash<QString, QJsonObject> byGuid;
    for (const auto& value : oldChildren) {
        const auto child = value.toObject();
        byGuid.insert(child.value(QStringLiteral("guid")).toString(), child);
    }
    for (qsizetype index = 0; index < children.size(); ++index) {
        auto child = children.at(index).toObject();
        const auto old = byGuid.constFind(child.value(QStringLiteral("guid")).toString());
        if (old == byGuid.cend()) continue;
        preserveItemDefaults(child, old.value());
        children[index] = child;
    }
    item.insert(QStringLiteral("children"), children);
}

}

QJsonObject ProjectSerializer::preserveOmittedDefaults(QJsonObject document, const QJsonObject& previous)
{
    if (previous.isEmpty() || document.isEmpty() || document == previous) return document;
    const auto header = document.value(QStringLiteral("harkenDocument")).toObject();
    const auto oldHeader = previous.value(QStringLiteral("harkenDocument")).toObject();
    if (header.value(QStringLiteral("id")) != oldHeader.value(QStringLiteral("id"))
        || header.value(QStringLiteral("type")) != oldHeader.value(QStringLiteral("type")))
        return document;
    auto content = document.value(QStringLiteral("content")).toObject();
    const auto oldContent = previous.value(QStringLiteral("content")).toObject();
    const auto type = header.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("project.root")) {
        auto audio = content.value(QStringLiteral("audio")).toObject();
        const auto key = QStringLiteral("defaultConversions");
        if (audio.value(key) != QJsonObject{}
            || oldContent.value(QStringLiteral("audio")).toObject().contains(key)) return document;
        audio.remove(key);
        content.insert(QStringLiteral("audio"), audio);
    } else if (type == QStringLiteral("project.layer") || type == QStringLiteral("project.bus")) {
        preserveItemDefaults(content, oldContent);
    } else {
        return document;
    }
    document.insert(QStringLiteral("content"), content);
    return document;
}

QJsonObject ProjectSerializer::itemDocument(const ProjectItem& item,
                                           const QString& projectId, int order,
                                           const QJsonObject& serializedItem) const
{
    QJsonObject content;
    QString type;
    switch (ItemTypeCatalog::bucketOf(item.type)) {
    case ItemTypeCatalog::Bucket::Layers:
        content = audioBranchToJson(item, serializedItem);
        type = QStringLiteral("project.layer");
        if (!content.isEmpty()) content.insert(QStringLiteral("order"), order);
        break;
    case ItemTypeCatalog::Bucket::Actions:
        content = actionPackToJson(item);
        type = QStringLiteral("project.action");
        break;
    case ItemTypeCatalog::Bucket::Attenuations:
        content = attenuationPackToJson(item);
        type = QStringLiteral("project.attenuation");
        break;
    case ItemTypeCatalog::Bucket::Conversions:
        content = conversionPackToJson(item);
        type = QStringLiteral("project.conversion");
        break;
    case ItemTypeCatalog::Bucket::Effects:
        content = effectPackToJson(item);
        type = QStringLiteral("project.effect");
        break;
    case ItemTypeCatalog::Bucket::Variables:
        content = variablePackToJson(item);
        type = QStringLiteral("project.variable");
        break;
    case ItemTypeCatalog::Bucket::Busses:
        content = busPackToJson(item);
        type = QStringLiteral("project.bus");
        break;
    default:
        return {};
    }
    if (content.isEmpty()) return {};
    return ProjectDocument::create(type, item.guid().toString(QUuid::WithoutBraces),
                                   projectId, content, item.documentHeader);
}

QJsonObject ProjectSerializer::audioItemToJson(const ProjectItem& layer) const
{
    const bool isBucketRoot =
        ItemTypeCatalog::bucketOf(layer.type) == ItemTypeCatalog::Bucket::Layers;
    if (!isBucketRoot)
    {
        qWarning() << "[AudioPack] audioItemToJson called on non-Layers-bucket type:"
                   << layer.name() << "type=" << static_cast<int>(layer.type);
        return {};
    }
    return audioBranchToJson(layer);
}

bool ProjectSerializer::audioItemFromJson(const QJsonObject& json, ProjectItem& layer) const
{
    return audioBranchFromJson(json, layer);
}

bool ProjectSerializer::audioPackItemFromJson(
    const QJsonObject& json,
    ProjectItem& layer) const
{
    return audioBranchFromJson(json, layer);
}

QJsonObject ProjectSerializer::audioBranchToJson(const ProjectItem& node, QJsonObject json) const
{
    if (json.isEmpty()) json = projectItemToJson(node, false);
    if (json.isEmpty()) return {};

    QJsonArray children;
    for (const auto& child : node.children())
    {
        if (!child) continue;
        if (ItemTypeCatalog::bucketOf(child->type) == ItemTypeCatalog::Bucket::Layers)
            continue;
        if (!ItemTypeCatalog::canBeChildOf(child->type, node.type))
        {
            qWarning() << "[AudioPack] Child" << child->name()
                       << "type=" << static_cast<int>(child->type)
                       << "is not allowed under" << node.name()
                       << "type=" << static_cast<int>(node.type);
            return {};
        }
        const QJsonObject childJson = audioBranchToJson(*child);
        if (childJson.isEmpty()) return {};
        children.append(childJson);
    }
    json["children"] = children;

    return json;
}

bool ProjectSerializer::audioBranchFromJson(
    const QJsonObject& json,
    ProjectItem& node) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    node.name_     = json["name"].toString();
    const auto type = itemTypeFromJson(json);
    if (!type) return false;
    node.type     = *type;
    if (!NameValidator::validateItemName(node.name(), node.type)) {
        lastError_ = QStringLiteral("Invalid object name: %1").arg(node.name());
        return false;
    }
    if (!readFieldGroups(json, node)) return false;
    node.sourcePath.clear();

    if (!json.value(QStringLiteral("guid")).isString())
        return false;
    node.guid_ = QUuid::fromString(json["guid"].toString());
    if (node.guid().isNull())
        return false;
    if (!referencesByGuid_.contains(node.guid())
        && !registerReadGuid(node.guid(), node.type, node.guid(), node.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(node.guid());
    if (registered == referencesByGuid_.cend() || registered->type != node.type)
        return false;
    node.objectID = registered->objectId;
    if (json.contains("parentRef")) {
        if (!loadParentReference(json["parentRef"].toObject(), &node.parentRef)) {
            qWarning() << "[AudioPack] Invalid parentRef for item"
                       << node.name() << "-- rejecting.";
            return false;
        }
    } else return false;
    node.notes = json.value("notes").toString();
    node.color = static_cast<uint32_t>(json.value("color").toInteger(0));

    node.outputBusOverride = json["outputBusOverride"].toBool();

    const QLatin1String propertiesKey(
        harkenplayableproperties::studio::kEnvelopeJsonKeyV1);
    QJsonObject properties = json.value(propertiesKey).toObject();
    QJsonObject compsObj = json.value(QStringLiteral("components")).toObject();
    if (PlayablePropertyAuthoringV1::isDefinitionType(node.type)
        && !json.value(propertiesKey).isObject())
        return false;

    node.attachDefaultComponents();
    if (auto* spatial = node.comp<VSpatial>()) {
        spatial->spatializationMix = 1.0f;
        spatial->spatializationMixPresent = false;
    }
    if (json.contains("components"))
    {
        if (!json.value("components").isObject()) return false;
        if (!decodeComponentReferences(&compsObj)) return false;
        if (hasPlayableDefinitionComponentAuthority(node.type, compsObj))
            return false;
        bool componentsValid = true;
        node.components.forEach([&](IComponent& c) {
            QString key = componentTypeName(c.getType());
            if (compsObj.contains(key)) {
                if (!compsObj.value(key).isObject()
                    || !c.fromJson(compsObj[key].toObject()))
                    componentsValid = false;
            }
        });
        if (!componentsValid) return false;
    }
    if (PlayablePropertyAuthoringV1::isDefinitionType(node.type)) {
        if (!decodePlayableReferences(&properties, node.type == ProjectItem::Type::Bus)
            || !PlayablePropertyAuthoringV1::definitionFromJson(
                properties, node))
            return false;
    }
    if (node.type == ProjectItem::Type::Bus)
        if (auto* mix = node.comp<VMixNode>())
            mix->outputBusId = 0;

    const QJsonArray children = json["children"].toArray();
    for (const QJsonValue& val : children)
    {
        ProjectItem childItem("", ProjectItem::Type::None);
        if (!audioBranchFromJson(val.toObject(), childItem)) return false;
        if (childItem.type == ProjectItem::Type::Layer)
        {
            qWarning() << "[AudioPack] Nested Layer entry inside"
                       << node.name() << "subtree (boundary violation)";
            return false;
        }
        if (!ItemTypeCatalog::canBeChildOf(childItem.type, node.type))
        {
            qWarning() << "[AudioPack] Child" << childItem.name()
                       << "type=" << static_cast<int>(childItem.type)
                       << "is not allowed under" << node.name()
                       << "type=" << static_cast<int>(node.type);
            return false;
        }
        auto childPtr = std::make_shared<ProjectItem>(std::move(childItem));
        childPtr->components.forEach([&childPtr](IComponent& c) { c.setHostItem(childPtr.get()); });
        childPtr->parent_ = &node;
        node.children_.push_back(childPtr);

        std::function<void(ProjectItem*)> fixChildParents = [&fixChildParents](ProjectItem* parent) {
            for (const auto& grandChild : parent->children_) {
                grandChild->parent_ = parent;
                fixChildParents(grandChild.get());
            }
        };
        fixChildParents(childPtr.get());
    }

    if (json.contains(QStringLiteral("childOccurrences"))) return false;

    return true;
}


QJsonObject ProjectSerializer::actionPackToJson(const ProjectItem& event) const
{
    if (event.type != ProjectItem::Type::Action)
    {
        qWarning() << "[ActionPack] actionPackToJson called on non-Action:" << event.name()
                   << "type=" << static_cast<int>(event.type);
        return {};
    }

    QJsonObject obj;
    if (!writeFieldGroups(event, obj)) return {};
    obj[QStringLiteral("guid")]     = event.guid().toString(QUuid::WithoutBraces);
    obj[QStringLiteral("type")]     = QStringLiteral("Action");
    obj[QStringLiteral("name")]     = event.name();
    if (!event.notes.isEmpty())
        obj[QStringLiteral("notes")] = event.notes;
    obj[QStringLiteral("parentRef")] = persistentParentReference(event);
    if (obj.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    const auto* comp = event.comp<VAction>();
    if (!comp) {
        lastError_ = QStringLiteral("Action has no action data");
        return {};
    }
    QJsonArray actions = comp->toJson().value(QStringLiteral("steps")).toArray();
    if (!encodeActionReferences(&actions)) return {};
    obj[QStringLiteral("actions")] = actions;

    return obj;
}

bool ProjectSerializer::actionPackFromJson(const QJsonObject& json, ProjectItem& event) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    if (json.value(QStringLiteral("type")).toString() != QStringLiteral("Action"))
    {
        qWarning() << "[ActionPack] Skipping non-Action payload (type="
                   << json.value(QStringLiteral("type")).toString() << ")";
        return false;
    }

    const QString name = json.value(QStringLiteral("name")).toString();
    NameValidator::Result vr;
    if (!NameValidator::validateItemName(name, ProjectItem::Type::Action, &vr))
    {
        qWarning() << "[ActionPack] Invalid action name in payload:" << name
                   << "(" << NameValidator::resultMessage(vr) << ")";
        return false;
    }

    event.name_ = name;
    event.notes = json.value(QStringLiteral("notes")).toString();
    event.type = ProjectItem::Type::Action;
    if (!json.value(QStringLiteral("guid")).isString())
        return false;
    event.guid_ = QUuid::fromString(json.value(QStringLiteral("guid")).toString());
    if (event.guid().isNull())
        return false;
    if (!referencesByGuid_.contains(event.guid())
        && !registerReadGuid(event.guid(), event.type, event.guid(), event.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(event.guid());
    if (registered == referencesByGuid_.cend()
        || registered->type != ProjectItem::Type::Action)
        return false;
    event.objectID = registered->objectId;

    if (json.contains(QStringLiteral("parentRef")))
    {
        if (!loadParentReference(json.value(QStringLiteral("parentRef")).toObject(),
                                 &event.parentRef))
        {
            qWarning() << "[ActionPack] Invalid parentRef for" << event.name()
                       << "-- rejecting.";
            return false;
        }
    }
    else
        return false;

    event.attachDefaultComponents();
    if (auto* comp = event.comp<VAction>())
    {
        QJsonObject compJson;
        if (json.contains(QStringLiteral("actions"))) {
            QJsonArray actions = json.value(QStringLiteral("actions")).toArray();
            if (!decodeActionReferences(&actions)) return false;
            compJson[QStringLiteral("steps")] = actions;
        }

        comp->fromJson(compJson);
    }

    return true;
}


namespace {

void writeS3RootIdentity(QJsonObject& obj, const ProjectItem& item)
{
    obj[QStringLiteral("guid")]       = item.guid().toString(QUuid::WithoutBraces);
    obj[QStringLiteral("type")]       = ItemTypeCatalog::canonicalName(item.type);
    obj[QStringLiteral("name")]       = item.name();
    if (!item.notes.isEmpty())
        obj[QStringLiteral("notes")] = item.notes;
    if (item.color != 0)
        obj[QStringLiteral("color")] = static_cast<qint64>(item.color);
}

}

bool ProjectSerializer::readS3RootIdentity(const QJsonObject& json, ProjectItem& item, const char* tag)
{
    const QString name = json.value(QStringLiteral("name")).toString();
    NameValidator::Result vr;
    if (!NameValidator::validateItemName(name, item.type, &vr))
    {
        qWarning() << "[S3Pack]" << tag << "Invalid name in payload:" << name
                   << "(" << NameValidator::resultMessage(vr) << ")";
        return false;
    }

    item.name_     = name;
    if (!json.value(QStringLiteral("guid")).isString())
        return false;
    item.guid_ = QUuid::fromString(json.value(QStringLiteral("guid")).toString());
    if (item.guid_.isNull())
        return false;
    item.notes = json.value(QStringLiteral("notes")).toString();
    item.color = static_cast<uint32_t>(json.value(QStringLiteral("color")).toInteger(0));
    return true;
}

namespace {

QJsonObject componentsToJsonDict(const ProjectItem& item)
{
    QJsonObject compsObj;
    item.components.forEach([&](const IComponent& c) {
        QJsonObject cj = c.toJson();
        if (!cj.isEmpty()) compsObj[componentTypeName(c.getType())] = cj;
    });
    return compsObj;
}

void readComponentsFromJsonDict(const QJsonObject& compsObj, ProjectItem& item)
{
    item.components.forEach([&](IComponent& c) {
        const QString key = componentTypeName(c.getType());
        if (compsObj.contains(key))
            c.fromJson(compsObj.value(key).toObject());
    });
}

}

QJsonObject ProjectSerializer::attenuationPackToJson(const ProjectItem& item) const
{
    if (item.type != ProjectItem::Type::Attenuation)
    {
        qWarning() << "[AttenuationPack] called on non-Attenuation:"
                   << item.name() << "type=" << static_cast<int>(item.type);
        return {};
    }

    QJsonObject obj;
    if (!writeFieldGroups(item, obj)) return {};
    writeS3RootIdentity(obj, item);
    obj[QStringLiteral("parentRef")] = persistentParentReference(item);
    if (obj.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    QJsonObject compsObj = componentsToJsonDict(item);
    if (!encodeComponentReferences(&compsObj)) return {};
    if (!compsObj.isEmpty())
        obj[QStringLiteral("components")] = compsObj;

    return obj;
}

bool ProjectSerializer::attenuationPackFromJson(const QJsonObject& json, ProjectItem& item) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    const QString storedType = json.value(QStringLiteral("type")).toString();
    if (storedType != QStringLiteral("Attenuation"))
    {
        qWarning() << "[AttenuationPack] Skipping wrong-typed payload (type="
                   << storedType << ")";
        return false;
    }
    item.type = ProjectItem::Type::Attenuation;
    if (!readS3RootIdentity(json, item, "Attenuation")) return false;
    if (item.guid().isNull()) return false;
    if (!referencesByGuid_.contains(item.guid())
        && !registerReadGuid(item.guid(), item.type, item.guid(), item.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(item.guid());
    if (registered == referencesByGuid_.cend() || registered->type != item.type)
        return false;
    item.objectID = registered->objectId;
    if (!json.value(QStringLiteral("parentRef")).isObject()
        || !loadParentReference(json.value(QStringLiteral("parentRef")).toObject(),
                                &item.parentRef))
        return false;

    item.attachDefaultComponents();
    if (json.contains(QStringLiteral("components")))
    {
        QJsonObject components = json.value(QStringLiteral("components")).toObject();
        if (!decodeComponentReferences(&components)) return false;
        const auto key = componentTypeName(ComponentType::Attenuation);
        if (components.contains(key)
            && !item.comp<VAttenuation>()->fromJson(components.value(key).toObject())) {
            lastError_ = QStringLiteral("Invalid Attenuation fields");
            return false;
        }
    }

    item.children_.clear();
    return true;
}

QJsonObject ProjectSerializer::conversionPackToJson(const ProjectItem& item) const
{
    if (item.type != ProjectItem::Type::Conversion) return {};
    const auto* conversion = item.comp<VConversion>();
    if (!conversion) return {};
    QJsonObject obj;
    writeS3RootIdentity(obj, item);
    obj[QStringLiteral("parentRef")] = persistentParentReference(item);
    if (obj.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};
    obj[QStringLiteral("components")] = QJsonObject{
        {componentTypeName(ComponentType::Conversion), conversion->toJson()}};
    return obj;
}

bool ProjectSerializer::conversionPackFromJson(const QJsonObject& json, ProjectItem& item) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)
        || json.value(QStringLiteral("type")).toString() != QStringLiteral("Conversion"))
        return false;
    item.type = ProjectItem::Type::Conversion;
    if (!readS3RootIdentity(json, item, "Conversion") || item.guid().isNull()) return false;
    if (!referencesByGuid_.contains(item.guid())
        && !registerReadGuid(item.guid(), item.type, item.guid(), item.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(item.guid());
    if (registered == referencesByGuid_.cend() || registered->type != item.type) return false;
    item.objectID = registered->objectId;
    if (!json.value(QStringLiteral("parentRef")).isObject()
        || !loadParentReference(json.value(QStringLiteral("parentRef")).toObject(), &item.parentRef))
        return false;
    item.attachDefaultComponents();
    const auto components = json.value(QStringLiteral("components")).toObject();
    const auto value = components.value(componentTypeName(ComponentType::Conversion));
    if (!value.isObject() || !item.comp<VConversion>()->fromJson(value.toObject())) {
        lastError_ = QStringLiteral("Invalid Conversion fields");
        return false;
    }
    item.children_.clear();
    return true;
}

QJsonObject ProjectSerializer::effectPackToJson(const ProjectItem& item) const
{
    if (item.type != ProjectItem::Type::Effect)
    {
        qWarning() << "[EffectPack] called on non-Effect:"
                   << item.name() << "type=" << static_cast<int>(item.type);
        return {};
    }

    QJsonObject obj;
    if (!writeFieldGroups(item, obj)) return {};
    writeS3RootIdentity(obj, item);
    obj[QStringLiteral("parentRef")] = persistentParentReference(item);
    if (obj.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    QJsonObject compsObj = componentsToJsonDict(item);
    if (!encodeComponentReferences(&compsObj)) return {};
    if (!compsObj.isEmpty())
        obj[QStringLiteral("components")] = compsObj;

    return obj;
}

bool ProjectSerializer::effectPackFromJson(const QJsonObject& json, ProjectItem& item) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    const QString storedType = json.value(QStringLiteral("type")).toString();
    if (storedType != QStringLiteral("Effect"))
    {
        qWarning() << "[EffectPack] Skipping wrong-typed payload (type="
                   << storedType << ")";
        return false;
    }
    item.type = ProjectItem::Type::Effect;
    if (!readS3RootIdentity(json, item, "Effect")) return false;
    if (item.guid().isNull()) return false;
    if (!referencesByGuid_.contains(item.guid())
        && !registerReadGuid(item.guid(), item.type, item.guid(), item.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(item.guid());
    if (registered == referencesByGuid_.cend() || registered->type != item.type)
        return false;
    item.objectID = registered->objectId;
    if (!json.value(QStringLiteral("parentRef")).isObject()
        || !loadParentReference(json.value(QStringLiteral("parentRef")).toObject(),
                                &item.parentRef))
        return false;

    item.attachDefaultComponents();
    if (json.contains(QStringLiteral("components")))
    {
        QJsonObject components = json.value(QStringLiteral("components")).toObject();
        if (!decodeComponentReferences(&components)) return false;
        const auto key = componentTypeName(ComponentType::Effect);
        if (components.contains(key)
            && !item.comp<VEffect>()->fromJson(components.value(key).toObject())) {
            lastError_ = QStringLiteral("Invalid Effect fields");
            return false;
        }
    }

    item.children_.clear();
    return true;
}

QJsonObject ProjectSerializer::variablePackToJson(const ProjectItem& item) const
{
    if (item.type != ProjectItem::Type::Variable)
    {
        qWarning() << "[VariablePack] called on non-Variable:"
                   << item.name() << "type=" << static_cast<int>(item.type);
        return {};
    }

    QJsonObject obj;
    if (!writeFieldGroups(item, obj)) return {};
    writeS3RootIdentity(obj, item);
    obj[QStringLiteral("parentRef")] = persistentParentReference(item);
    if (obj.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    QJsonObject compsObj = componentsToJsonDict(item);
    if (!encodeComponentReferences(&compsObj)) return {};
    if (!compsObj.isEmpty())
        obj[QStringLiteral("components")] = compsObj;

    return obj;
}

bool ProjectSerializer::variablePackFromJson(const QJsonObject& json, ProjectItem& item) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return false;
    const QString storedType = json.value(QStringLiteral("type")).toString();
    if (storedType != QStringLiteral("Variable"))
    {
        qWarning() << "[VariablePack] Skipping wrong-typed payload (type="
                   << storedType << ")";
        return false;
    }
    item.type = ProjectItem::Type::Variable;
    if (!readS3RootIdentity(json, item, "Variable")) return false;
    if (item.guid().isNull()) return false;
    if (!referencesByGuid_.contains(item.guid())
        && !registerReadGuid(item.guid(), item.type, item.guid(), item.name()))
        return false;
    const auto registered = referencesByGuid_.constFind(item.guid());
    if (registered == referencesByGuid_.cend() || registered->type != item.type)
        return false;
    item.objectID = registered->objectId;
    if (!json.value(QStringLiteral("parentRef")).isObject()
        || !loadParentReference(json.value(QStringLiteral("parentRef")).toObject(),
                                &item.parentRef))
        return false;

    item.attachDefaultComponents();
    if (json.contains(QStringLiteral("components")))
    {
        QJsonObject components = json.value(QStringLiteral("components")).toObject();
        if (!decodeComponentReferences(&components)) return false;
        auto variable = components.value(QStringLiteral("variable")).toObject();
        auto labels = variable.value(QStringLiteral("labels")).toArray();
        for (int i = 0; i < labels.size(); ++i) {
            auto label = labels[i].toObject();
            if (!label.contains(QStringLiteral("id"))) {
                label.insert(QStringLiteral("id"), QUuid::createUuidV5(item.guid(),
                    QByteArray("variable-label-") + QByteArray::number(i)).toString(QUuid::WithoutBraces));
                labels[i] = label;
            }
        }
        if (!labels.isEmpty()) {
            variable.insert(QStringLiteral("labels"), labels);
            components.insert(QStringLiteral("variable"), variable);
        }
        readComponentsFromJsonDict(components, item);
    }

    item.children_.clear();
    return true;
}


QJsonObject ProjectSerializer::busPackToJson(
    const ProjectItem& busItem) const
{
    const auto* bc = busItem.comp<harken::studio::VBus>();
    if (!bc)
    {
        qWarning() << "[BusPack] Bus ProjectItem missing VBus:"
                   << busItem.name();
        return {};
    }

    QJsonObject root;
    if (!writeFieldGroups(busItem, root)) return {};
    root[QStringLiteral("type")]       = QStringLiteral("Bus");
    root[QStringLiteral("guid")]       = busItem.guid().toString(QUuid::WithoutBraces);
    root[QStringLiteral("name")]       = busItem.name();
    if (!busItem.notes.isEmpty())
        root[QStringLiteral("notes")] = busItem.notes;

    root[QStringLiteral("parentRef")] = persistentParentReference(busItem);
    if (root.value(QStringLiteral("parentRef")).toObject().isEmpty()) return {};

    QJsonObject compsObj = componentsToJsonDict(busItem);
    if (!encodeComponentReferences(&compsObj)) return {};
    stripPlayableDefinitionComponentAuthority(busItem.type, compsObj);
    root[QStringLiteral("components")] = compsObj;
    if (PlayablePropertyAuthoringV1::isDefinitionType(busItem.type)) {
        QJsonObject properties =
            PlayablePropertyAuthoringV1::definitionToJson(busItem);
        if (!encodePlayableReferences(&properties, true)) return {};
        root[QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1)] =
            properties;
    }

    return root;
}

ProjectItem* ProjectSerializer::busPackFromJson(
    const QJsonObject& json,
    ProjectItem& bucketParent,
    std::unordered_map<uint32_t, uint32_t>& outParentEdges) const
{
    if (!ProjectDocument::validateFieldGroupAuthoring(json, &lastError_)) return nullptr;
    if (json.value(QStringLiteral("type")).toString() != QStringLiteral("Bus"))
    {
        qWarning() << "[BusPack] Skipping non-Bus payload (type="
                   << json.value(QStringLiteral("type")).toString() << ")";
        return nullptr;
    }

    QJsonObject compsObj = json.value(QStringLiteral("components")).toObject();
    if (!compsObj.value(QStringLiteral("bus")).isObject())
    {
        qWarning() << "[BusPack] Missing components.bus in payload.";
        return nullptr;
    }

    auto item = std::make_shared<ProjectItem>(
        QString(), ProjectItem::Type::Bus);
    item->attachDefaultComponents();

    if (!json.value(QStringLiteral("guid")).isString())
        return nullptr;
    item->guid_ = QUuid::fromString(json.value(QStringLiteral("guid")).toString());
    if (item->guid_.isNull())
        return nullptr;
    item->name_ = json.value(QStringLiteral("name")).toString(item->name_);
    item->notes = json.value(QStringLiteral("notes")).toString();
    const auto registered = referencesByGuid_.constFind(item->guid_);
    if (registered == referencesByGuid_.cend()
        || registered->type != ProjectItem::Type::Bus)
        return nullptr;
    const uint32_t objId = registered->objectId;
    item->objectID = objId;

    const QJsonObject parentRef = json.value(QStringLiteral("parentRef")).toObject();
    ParentRef ref;
    if (!loadParentReference(parentRef, &ref))
    {
        qWarning() << "[BusPack] Unknown parent_ref.kind '"
                   << parentRef.value(QStringLiteral("kind")).toString()
                   << "' for Bus" << item->name() << "-- rejecting.";
        return nullptr;
    }
    item->parentRef = ref;
    if (ref.kind == ParentRef::Kind::Bus)
    {
        const uint32_t parentId = transientObjectId(ref.guid);
        if (parentId == 0 || parentId == objId) return nullptr;
        outParentEdges[objId] = parentId;
    }
    else if (!ref.isRoot())
    {
        qWarning() << "[BusPack] Unexpected parent_ref.kind for Bus" << item->name()
                   << "-- rejecting.";
        return nullptr;
    }
    if (!decodeComponentReferences(&compsObj)) return nullptr;
    if (hasPlayableDefinitionComponentAuthority(item->type, compsObj)) {
        qWarning() << "[BusPack] Playable fields remain in components for Bus"
                   << item->name() << "-- rejecting.";
        return nullptr;
    }
    readComponentsFromJsonDict(compsObj, *item);
    if (PlayablePropertyAuthoringV1::isDefinitionType(item->type)) {
        const QLatin1String key(
            harkenplayableproperties::studio::kEnvelopeJsonKeyV1);
        QJsonObject properties = json.value(key).toObject();
        if (!json.value(key).isObject()
            || !decodePlayableReferences(&properties, true)
            || !PlayablePropertyAuthoringV1::definitionFromJson(
                properties, *item))
            return nullptr;
    }
    if (auto* mix = item->comp<VMixNode>())
        mix->outputBusId = 0;

    item->parent_ = &bucketParent;
    bucketParent.children_.push_back(item);

    return item.get();
}

}
