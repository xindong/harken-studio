
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QJsonObject>
#include <QJsonArray>
#include <QPointF>
#include <QHash>
#include <memory>
#include <vector>
#include <unordered_map>

#include "ProjectTypes.h"
#include "ObjectRegistry.h"
#include "ProjectUpgradeManager.h"
#include "Core/Build/PackagingBridge.h"

class QSaveFile;

namespace harken::studio {

class VBus;

class ProjectSerializer : public QObject
{
    Q_OBJECT

public:
    enum class LoadMode { RecoverTransactions, ReadOnly };

    explicit ProjectSerializer(QObject* parent = nullptr);
    ~ProjectSerializer() override;

    static const QString fileExtension() { return ".hsp"; }
    static const QString legacyPackExtension() { return harken::studio::bridge::packArtifactExtension(); }
    static const QString packExtension() { return ".vp"; }

    bool saveProject(const QString& filePath, ProjectData& project);
    bool saveProject(const QString& filePath, const ProjectData& project);
    bool prepareReferenceWrite(const ProjectData& project);
    QJsonObject projectDocument(const QString& filePath, const ProjectData& project,
                                const QMap<uint32_t, QString>* sourceAssetsOverride = nullptr);
    QJsonObject itemDocument(const ProjectItem& item, const QString& projectId,
                              int order = 0, const QJsonObject& serializedItem = {}) const;
    static QJsonObject preserveOmittedDefaults(QJsonObject document, const QJsonObject& previous);
    bool prepareProjectSave(const QString& filePath, const ProjectData& project,
                            const QString& stagingFilePath = {});
    bool commitProjectSave(QJsonObject* savedHeader = nullptr);
    void cancelProjectSave();
    bool loadProject(const QString& filePath, ProjectData& project,
                     bool allowUpgrade = false,
                     ProjectUpgradeProgressCallback upgradeProgress = {},
                     ProjectUpgradeApprovalCallback upgradeApproval = {},
                     ProjectContractReadContext* context = nullptr,
                     LoadMode mode = LoadMode::RecoverTransactions);

    const ProjectUpgradeResult& upgradeResult() const { return upgradeResult_; }
    void recordLoadedDocument(const QString& path, const QByteArray& bytes);
    const QHash<QString, QByteArray>& loadedDocuments() const { return loadedDocuments_; }
    bool takeCachedDocument(const QString& path, QByteArray* bytes, QJsonObject* object);
    static QByteArray hashLoadedDocuments(const QHash<QString, QByteArray>& documents);


    QJsonObject projectItemToJson(const ProjectItem& item, bool includeChildren = true) const;
    bool projectItemFromJson(const QJsonObject& json, ProjectItem& item) const;
    bool prepareReferenceRead(const QString& projectFilePath);
    bool prepareStandaloneReferenceRead(const QJsonArray& itemRoots);

    QJsonObject audioItemToJson(const ProjectItem& layer) const;
    bool        audioItemFromJson(const QJsonObject& json, ProjectItem& layer) const;
    bool        audioPackItemFromJson(const QJsonObject& json, ProjectItem& layer) const;
    QJsonObject audioBranchToJson(const ProjectItem& node, QJsonObject serializedItem = {}) const;
    bool        audioBranchFromJson(const QJsonObject& json,
                                    ProjectItem& node) const;

    QJsonObject actionPackToJson(const ProjectItem& event) const;
    bool        actionPackFromJson(const QJsonObject& json, ProjectItem& event) const;

    QJsonObject attenuationPackToJson(const ProjectItem& item) const;
    bool        attenuationPackFromJson(const QJsonObject& json, ProjectItem& item) const;
    QJsonObject conversionPackToJson(const ProjectItem& item) const;
    bool        conversionPackFromJson(const QJsonObject& json, ProjectItem& item) const;
    QJsonObject effectPackToJson(const ProjectItem& item) const;
    bool        effectPackFromJson(const QJsonObject& json, ProjectItem& item) const;

    QJsonObject variablePackToJson(const ProjectItem& item) const;
    bool        variablePackFromJson(const QJsonObject& json, ProjectItem& item) const;

    QJsonObject busPackToJson(const ProjectItem& busItem) const;

    ProjectItem* busPackFromJson(const QJsonObject& json,
                                      ProjectItem& bucketParent,
                                      QHash<QUuid, QUuid>& outParentEdges) const;

    QString lastError() const { return lastError_; }
    QStringList warnings() const { return warnings_; }

signals:
    void progressChanged(int percent, const QString& message);
    void errorOccurred(const QString& error);
    void warningOccurred(const QString& warning);

private:
    struct CachedFieldGroups
    {
        DefinitionFieldGroups input;
        QJsonObject json;
    };

    bool writeFieldGroups(const ProjectItem& item, QJsonObject& json) const;
    bool readFieldGroups(const QJsonObject& json, ProjectItem& item) const;

    struct ReferenceTarget
    {
        ProjectItem::Type type = ProjectItem::Type::None;
        QUuid guid;
        harken::studio::types::ObjectId runtimeId() const { return runtimeObjectId(guid); }
        QUuid documentId;
        QString name;
    };

    void resetReferenceReadState();
    bool registerReferenceReadTree(const QJsonObject& node,
                                   const QUuid& documentId,
                                   const QString& sourceLabel,
                                   bool documentPerObject = false);
    bool registerWriteItem(const ProjectItem& item, const QUuid& documentId);
    bool registerCallableName(const QString& name, ProjectItem::Type type, const QUuid& guid) const;
    bool registerReadGuid(const QUuid& guid, ProjectItem::Type type,
                          const QUuid& documentId, const QString& name) const;
    QJsonObject persistentGuidReference(const QUuid& guid,
                                        std::optional<ProjectItem::Type> expectedType = std::nullopt) const;
    QJsonObject persistentRuntimeReference(
        harken::studio::types::ObjectId runtimeStableId, ProjectItem::Type expectedType) const;
    bool transientGuidReference(const QJsonValue& value,
                                std::optional<ProjectItem::Type> expectedType,
                                QUuid* guidOut) const;
    bool transientRuntimeReference(const QJsonValue& value,
                                   ProjectItem::Type expectedType,
                                   harken::studio::types::ObjectId* runtimeStableId) const;
    QJsonObject persistentParentReference(const ProjectItem& item) const;
    bool loadParentReference(const QJsonObject& json, ParentRef* ref) const;
    RefJsonCodec makeRefJsonCodec() const;
    bool rewriteReferences(RefJsonScope scope, QJsonValue* target, bool encode) const;
    bool rewriteComponentReferences(QJsonObject* components, bool encode) const;
    bool removeRetiredPlayableProperties(QJsonObject* properties) const;
    bool encodePlayableReferences(QJsonObject* properties,
                                   bool allowFieldGroupFields = false) const;
    bool decodePlayableReferences(QJsonObject* properties,
                                   bool allowFieldGroupFields = false) const;
    static bool readS3RootIdentity(const QJsonObject& json, ProjectItem& item, const char* tag);

    mutable std::optional<CachedFieldGroups> cachedFieldGroups_;
    mutable QJsonObject validatedOccurrenceProperties_;
    mutable QString lastError_;
    mutable QStringList warnings_;
    std::unique_ptr<QSaveFile> pendingProjectSave_;
    QString pendingSaveFilePath_;
    QByteArray pendingSaveBytes_;
    QJsonObject pendingSaveHeader_;
    struct IngestedDocument
    {
        QByteArray bytes;
        QJsonObject object;
    };

    static QString documentKey(const QString& path);
    ProjectUpgradeResult upgradeResult_;
    QHash<QString, QByteArray> loadedDocuments_;
    QHash<QString, IngestedDocument> ingestedDocuments_;
    mutable QHash<QUuid, ReferenceTarget> referencesByGuid_;
    mutable QHash<QString, QUuid> callableNames_;
    mutable QHash<QUuid, ParentRef> parentOverrides_;
    mutable bool strictReferenceRead_ = false;
};

}
