#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "ComponentCatalog.h"
#include "ItemTypeCatalog.h"
#include "../FieldGroupJson.h"
#include "Tooling/Harkenizer/Core/PackBuildPlan.h"
#include "Tooling/Harkenizer/Core/ProjectBuildSnapshot.h"
#include "../PackGenerationRecord.h"
#include "../ObjectRegistry.h"
#include "../ProjectLanguageSemantics.h"
#include "../ProjectUpgradeManager.h"
#include "../ProjectUpgradeMessages.h"
#include "../RuntimeCapabilityMatrix.h"

#include <QDir>
#include <QJsonDocument>

namespace harken::studio {

void IPCServer::registerProjectHandlers()
{
    commandHandlers_["create_project"] = [this](const QJsonObject& args) { return handleCreateProject(args); };
    commandHandlers_["open_project"] = [this](const QJsonObject& args) { return handleOpenProject(args); };
    commandHandlers_["get_project_info"] = [this](const QJsonObject& args) { return handleGetProjectInfo(args); };

    commandHandlers_["list_packs"] = [this](const QJsonObject& args) { return handleListPacks(args); };

    commandHandlers_["list_items"] = [this](const QJsonObject& args) { return handleListItems(args); };
    commandHandlers_["get_item_info"] = [this](const QJsonObject& args) { return handleGetItemInfo(args); };
    commandHandlers_["get_action_pack_plan"] = [this](const QJsonObject& args) { return handleGetActionPackPlan(args); };
    commandHandlers_["get_runtime_capability_matrix"] = [this](const QJsonObject& args) { return handleGetRuntimeCapabilityMatrix(args); };
    commandHandlers_["get_last_pack_build_records"] = [this](const QJsonObject& args) { return handleGetLastPackBuildRecords(args); };

}

namespace {
constexpr qsizetype kMaximumPackPlanDimensionValues = 64;
constexpr qsizetype kMaximumPackPlanVariants = 64;

int indexedMediaCount(const ObjectRegistry& registry, const ProjectItem* root)
{
    int count = 0;
    const auto walk = [&](const auto& self, const ProjectItem* item) -> void {
        if (!item) return;
        count += static_cast<int>(registry.mediaReferencesFrom(item->guid()).size());
        for (const auto& child : item->children())
            self(self, child.get());
    };
    walk(walk, root);
    return count;
}

bool parsePackPlanDimension(const QJsonObject& args, const QString& key,
                            const QStringList& allowed, QStringList* values,
                            QString* error)
{
    const QJsonValue input = args.value(key);
    if (!input.isUndefined() && !input.isArray()) {
        *error = QStringLiteral("%1 must be an array of strings").arg(key);
        return false;
    }
    const QJsonArray array = input.toArray();
    if (array.size() > kMaximumPackPlanDimensionValues) {
        *error = QStringLiteral("%1 exceeds the maximum of %2 values")
                     .arg(key).arg(kMaximumPackPlanDimensionValues);
        return false;
    }
    for (const auto& entry : array) {
        if (!entry.isString()) {
            *error = QStringLiteral("%1 must contain only strings").arg(key);
            return false;
        }
        const QString value = key == QStringLiteral("platform_ids") ? entry.toString() : entry.toString().trimmed();
        if (value.isEmpty() || !allowed.contains(value)) {
            *error = QStringLiteral("%1 contains unsupported value '%2'").arg(key, value);
            return false;
        }
        if (!values->contains(value)) values->append(value);
    }
    return true;
}
}

QJsonObject IPCServer::handleGetActionPackPlan(const QJsonObject& args)
{
    if (!projectManager_ || !projectManager_->isProjectOpen())
        return errorResponse(QStringLiteral("NO_PROJECT_OPEN"), QStringLiteral("No project is currently open"));
    auto* project = projectManager_->currentProject();
    harken::studio::types::ObjectId stableId{};
    if (!parseObjectIdJson(args.value(QStringLiteral("actionStableId")), &stableId) || harken::studio::types::IsNull(stableId))
        return errorResponse(QStringLiteral("INVALID_ARGUMENTS"),
                             QStringLiteral("actionStableId must be an object UUID"));
    const ProjectItem* action = project
        ? project->registry().item(authoringUuid(stableId)) : nullptr;
    if (!action || action->type != ProjectItem::Type::Action)
        return errorResponse(QStringLiteral("ACTION_NOT_FOUND"),
                             QStringLiteral("Action stable identity was not found"));

    if (args.contains("platforms") || args.contains("platform"))
        return errorResponse("INVALID_ARGUMENTS", "Use platform_ids with project platform UUIDs");
    const QStringList allowedPlatforms = project->platformIds();
    const QStringList allowedLanguages =
        ProjectLanguageSemantics::buildLanguages(*project);
    QStringList platforms;
    QStringList languages;
    QString dimensionError;
    if (!parsePackPlanDimension(args, QStringLiteral("platform_ids"), allowedPlatforms,
                                &platforms, &dimensionError)
        || !parsePackPlanDimension(args, QStringLiteral("languages"), allowedLanguages,
                                   &languages, &dimensionError))
        return errorResponse(QStringLiteral("INVALID_ARGUMENTS"), dimensionError);

    const qsizetype platformCount = platforms.isEmpty()
        ? allowedPlatforms.size() : platforms.size();
    const qsizetype requestedLanguageCount = languages.isEmpty()
        ? allowedLanguages.size() : languages.size();
    const qsizetype languageCount = requestedLanguageCount == 0 ? 1 : requestedLanguageCount;
    if (platformCount > kMaximumPackPlanVariants
        || languageCount > kMaximumPackPlanVariants
        || platformCount * languageCount > kMaximumPackPlanVariants)
        return errorResponse(
            QStringLiteral("PACK_PLAN_LIMIT_EXCEEDED"),
            QStringLiteral("Pack plan query exceeds the maximum of %1 variants")
                .arg(kMaximumPackPlanVariants));

    QString snapshotError;
    const auto snapshot = ProjectBuildSnapshot::capture(*project, &snapshotError);
    if (!snapshot) return errorResponse(QStringLiteral("PACK_PLAN_FAILED"), snapshotError);
    const ActionClosureBuildContext closures(*project);
    auto plan = PackBuildPlanning::buildForAction(
        *project, stableId, platforms, languages, {}, false,
        projectManager_->packExportSelection(), {}, &closures);
    PackBuildPlanning::resolveMediaReferences(plan, snapshot->media, closures);
    QJsonArray variants;
    for (const auto& variant : plan.variants) {
        if (variant.actionStableId != stableId)
            continue;
        QJsonObject value = variant.closure.toJson(*project);
        value.insert(QStringLiteral("platform_id"), variant.variant.platform);
        value.insert(QStringLiteral("platform_name"), variant.platformDefinition.name);
        value.insert(QStringLiteral("base_platform"), ProjectPlatformSemantics::basePlatformName(variant.platformDefinition.basePlatform));
        value.insert(QStringLiteral("language"), variant.variant.language);
        value.insert(QStringLiteral("artifactName"), variant.artifactName);
        value.insert(QStringLiteral("relativePackPath"), variant.relativePackPath);
        value.insert(QStringLiteral("capability"), variant.capability.toJson());
        value.insert(QStringLiteral("mediaReferences"), variant.mediaReferencesJson());
        QJsonArray order;
        for (const auto id : variant.dependencyOrder)
            order.append(objectIdString(id));
        value.insert(QStringLiteral("dependencyOrder"), order);
        variants.append(value);
    }
    return successResponse(QJsonObject{{QStringLiteral("actionStableId"), objectIdString(stableId)},
                                       {QStringLiteral("variants"), variants}});
}

QJsonObject IPCServer::handleGetRuntimeCapabilityMatrix(const QJsonObject& args)
{
    const QString reference = args.contains(QStringLiteral("root_id"))
        ? args.value(QStringLiteral("root_id")).toString()
        : args.value(QStringLiteral("action_id")).toString();
    if (!reference.isEmpty()) {
        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(QStringLiteral("NO_PROJECT_OPEN"), QStringLiteral("No project is currently open"));
        auto* project = projectManager_->currentProject();
        const auto resolved = resolveObject(project, reference);
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        const auto operation = RuntimeCapabilityMatrix::parseOperation(
            args.value(QStringLiteral("operation")).toString(QStringLiteral("packBuild")));
        if (!operation)
            return errorResponse(QStringLiteral("INVALID_OPERATION"), QStringLiteral("Unknown runtime capability operation"));
        const QJsonObject variantJson = args.value(QStringLiteral("variant")).toObject();
        std::optional<BuildVariant> variant;
        if (!variantJson.isEmpty())
            variant = BuildVariant{variantJson.value(QStringLiteral("platform")).toString(),
                                   variantJson.value(QStringLiteral("language")).toString()};
        return successResponse(RuntimeCapabilityMatrix::assess(
            *resolved.item, *project, *operation, variant).toJson());
    }
    return successResponse(RuntimeCapabilityMatrix::toJson());
}

QJsonObject IPCServer::handleGetLastPackBuildRecords(const QJsonObject& args)
{
    Q_UNUSED(args);
    QJsonArray records;
    for (const auto& record : PackGenerationRecordStore::instance().records())
        records.append(record.toJson());
    return successResponse(QJsonObject{{QStringLiteral("records"), records}});
}


QJsonObject IPCServer::handleCreateProject(const QJsonObject& args)
{
    ActionResult res;
    if (ActionManager::instance().hasAction(QStringLiteral("create_project")))
    {
        res = ActionManager::instance().execute(
            QStringLiteral("create_project"), args, ActionSource::IPC);
    }
    else
    {
        if (!projectManager_)
            return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE",
                                 "ProjectManager is not available");

        ProjectConfig config;
        config.name = args.value("name").toString();
        config.location = args.value("location").toString();
        if (config.name.isEmpty() || config.location.isEmpty())
            return errorResponse("INVALID_ARGUMENTS", "Required: name, location");

        config.sampleRate = args.value("sample_rate").toInt(48000);

        const QString cc = args.value("channel_config").toString().toLower();
        if (cc == QStringLiteral("mono"))
            config.channelConfig = AudioChannelConfig::Mono;
        else if (cc == QStringLiteral("5_1"))
            config.channelConfig = AudioChannelConfig::Surround_5_1;
        else if (cc == QStringLiteral("7_1"))
            config.channelConfig = AudioChannelConfig::Surround_7_1;
        else if (cc == QStringLiteral("atmos_7_1_4"))
            config.channelConfig = AudioChannelConfig::Atmos_7_1_4;
        else
            config.channelConfig = AudioChannelConfig::Stereo_2_0;

        if (args.contains("target_platforms"))
            return errorResponse("UNSUPPORTED_PLATFORM_FORMAT", "Use platform instance definitions in 'platforms'");
        QString platformError;
        if (args.contains("platforms")
            && !ProjectPlatformSemantics::platformsFromJson(args.value("platforms"), &config.platforms, &platformError))
            return errorResponse("INVALID_ARGUMENTS", platformError);

        config.templateId = args.value("template_id").toString();
        if (args.value("template_data").isObject())
        {
            config.templateData = args.value("template_data").toObject();
        }
        else if (args.value("template_data").isString())
        {
            const auto doc = QJsonDocument::fromJson(
                args.value("template_data").toString().toUtf8());
            if (doc.isObject())
                config.templateData = doc.object();
        }

        const bool created = projectManager_->createProject(config);
        ProjectData* project = projectManager_->currentProject();
        res.success = created;
        if (created)
        {
            res.data = QJsonObject{
                {"success", true},
                {"path", project ? project->projectPath : QString()},
                {"template_applied", !config.templateId.isEmpty()
                                     && !config.templateData.isEmpty()}
            };
        }
        else
        {
            res.errorCode = QStringLiteral("CREATE_PROJECT_FAILED");
            res.errorMessage =
                QStringLiteral("Failed to create project (check location is writable)");
        }
    }

    if (!res.success) {
        return errorResponse(
            res.errorCode.isEmpty() ? QStringLiteral("CREATE_PROJECT_FAILED")
                                    : res.errorCode,
            res.errorMessage.isEmpty() ? QStringLiteral("Failed to create project")
                                       : res.errorMessage,
            QStringLiteral("Check name/location and that the location is writable."));
    }

    ProjectData* project = projectManager_ ? projectManager_->currentProject() : nullptr;
    if (!project)
        return errorResponse("NO_PROJECT_OPEN", "Project closed during command");

    if (projectOpener_)
        projectOpener_(project->projectPath, nullptr, nullptr);

    emit projectOpenedViaIPC(project->projectPath);

    QJsonObject data = res.data;
    if (!data.contains(QStringLiteral("path")))
        data["path"] = project->projectPath;
    data["success"] = true;
    return successResponse(data);
}


QJsonObject IPCServer::handleOpenProject(const QJsonObject& args)
{
    if (!projectManager_)
    {
        return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE", 
                             "ProjectManager is not available");
    }
    
    QString path = args["path"].toString();
    if (path.isEmpty())
    {
        return errorResponse("INVALID_ARGUMENTS", "Project path is required");
    }
    
    if (!projectOpener_) {
        const ProjectUpgradeAnalysis analysis = ProjectUpgradeManager().analyze(path);
        if (analysis.ok && analysis.upgradeRequired)
            return errorResponse(
                projectIssueCode(ProjectIssue::ProjectUpgradeSelectionRequired),
                ProjectUpgradeMessages::userMessage(ProjectIssue::ProjectUpgradeSelectionRequired));
    }
    QString openError;
    bool forwarded = false;
    const bool success = projectOpener_
        ? projectOpener_(path, &openError, &forwarded)
        : projectManager_->loadProject(path, false, &openError, &forwarded);
    if (forwarded)
        return successResponse(QJsonObject{
            {QStringLiteral("forwarded"), true},
            {QStringLiteral("path"), path}
        });
    
    if (!success)
    {
        const QString code = openError.section(QLatin1Char(':'), 0, 0).trimmed();
        const ProjectIssue issue = projectIssueFromCode(code);
        if (issue != ProjectIssue::None && projectIssueCode(issue) == code)
            return errorResponse(code, ProjectUpgradeMessages::userMessage(openError, true));
        return errorResponse("OPEN_PROJECT_FAILED", 
                             "Failed to open project",
                             "Check if the project file exists and is valid.");
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse("NO_PROJECT_OPEN", "Project closed during command");
    
    emit projectOpenedViaIPC(path);

    if (engine_ && engine_->isInitialized() && !engine_->isPlaying())
    {
        engine_->startOutput();
    }

    return handleGetProjectInfo({});
}




QJsonObject IPCServer::handleGetProjectInfo(const QJsonObject& args)
{
    Q_UNUSED(args);
    
    if (!projectManager_)
    {
        return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE", 
                             "ProjectManager is not available");
    }
    
    if (!projectManager_->isProjectOpen())
    {
        return successResponse(QJsonObject{
            {"project_open", false},
            {"closing", projectManager_->isClosing()}
        });
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse("NO_PROJECT_OPEN", "Project closed during command");

    QJsonArray packs;
    for (const auto* binding : project->allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        int childrenCount = static_cast<int>(binding->rootItem->children().size());
        int mediaCount = indexedMediaCount(project->registry(), binding->rootItem.get());
        packs.append(QJsonObject{
            {"name", binding->rootItem->name()},
            {"path", project->objectFilePath(binding->rootItem.get())},
            {"parent_folder", binding->parentFolder},
            {"guid", binding->rootItem->guid().toString(QUuid::WithoutBraces)},
            {"is_dirty", projectManager_->isItemDirty(*binding->rootItem)},
            {"children_count", childrenCount},
            {"media_count", mediaCount}
        });
    }

    QJsonArray actions;
    for (const QString& actionName : project->actionNames)
    {
        actions.append(actionName);
    }

    const QJsonArray platformsArr = ProjectPlatformSemantics::platformsToJson(project->platforms);
    QJsonObject defaultConversions;
    for (auto it = project->defaultConversionRefs.cbegin(); it != project->defaultConversionRefs.cend(); ++it)
        defaultConversions.insert(ProjectPlatformSemantics::idString(it.key()), it.value().toString(QUuid::WithoutBraces));

    return successResponse(QJsonObject{
        {"project_open", true},
        {"closing", projectManager_->isClosing()},
        {"name", project->name},
        {"path", project->projectPath},
        {"packs", packs},
        {"actions", actions},
        {"platforms", platformsArr},
        {"default_conversions", defaultConversions},
        {"sample_rate", project->sampleRate},
        {"revision", static_cast<qint64>(project->registry().revision())},
        {"channel_config", static_cast<int>(project->channelConfig)}
    });
}




QJsonObject IPCServer::handleListPacks(const QJsonObject& args)
{
    
    if (!projectManager_)
    {
        return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE", 
                             "ProjectManager is not available");
    }
    
    if (!projectManager_->isProjectOpen())
    {
        return errorResponse("NO_PROJECT_OPEN", 
                             "No project is currently open");
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse("NO_PROJECT_OPEN", "Project closed during command");
    
    QJsonArray packs;
    for (const auto* binding : project->allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        QJsonObject row = objectIdentity(project, binding->rootItem.get());
        row.insert(QStringLiteral("parent_folder"), binding->parentFolder);
        row.insert(QStringLiteral("is_dirty"), projectManager_->isItemDirty(*binding->rootItem));
        packs.append(row);
    }

    const quint64 revision = project->registry().revision();
    const auto page = readPage(args, revision);
    if (page.revisionChanged)
        return errorResponse(QStringLiteral("REVISION_CHANGED"), QStringLiteral("The project revision changed"));
    return successResponse(paginateItems(packs, page, revision));
}

ProjectItem* findItemByPath(ProjectItem* root, const QString& path)
{
    if (!root) return nullptr;
    std::vector<ProjectItem*> matches{root};
    for (const auto& part : path.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        std::vector<ProjectItem*> next;
        for (const auto* item : matches)
            for (const auto& child : item->children())
                if (child && child->name() == part) next.push_back(child.get());
        matches = std::move(next);
    }
    return matches.size() == 1 ? matches.front() : nullptr;
}

ProjectItem* findItemByNameRecursive(ProjectItem* item, const QString& name)
{
    if (!item) return nullptr;
    ProjectItem* match = nullptr;
    std::vector<ProjectItem*> pending{item};
    while (!pending.empty()) {
        auto* current = pending.back();
        pending.pop_back();
        if (!current) continue;
        if (current->name() == name) {
            if (match) return nullptr;
            match = current;
        }
        for (const auto& child : current->children()) pending.push_back(child.get());
    }
    return match;
}

ProjectItem* findItemByPathInProject(ProjectData* project, const QString& path)
{
    return project ? project->findItemBySelector(path) : nullptr;
}

const ProjectFileBinding* findBindingByFolder(ProjectData* project, const QString& folder)
{
    if (!project) return nullptr;
    for (auto* binding : project->allFileBindings())
    {
        if (binding && binding->parentFolder == folder)
            return binding;
    }
    return nullptr;
}


uint32_t itemShortID(const ProjectItem* item)
{
    return item ? fnv1a_hash(item->name()) : 0u;
}

ProjectItem* findItemByShortID(ProjectItem* root, uint32_t shortID)
{
    if (!root || shortID == 0) return nullptr;
    ProjectItem* match = nullptr;
    std::vector<ProjectItem*> pending{root};
    while (!pending.empty()) {
        auto* item = pending.back();
        pending.pop_back();
        if (!item) continue;
        if (itemShortID(item) == shortID) {
            if (match) return nullptr;
            match = item;
        }
        for (const auto& child : item->children()) pending.push_back(child.get());
    }
    return match;
}

static std::vector<ProjectItem*> findItemsByShortIDInProject(ProjectData* project, uint32_t shortID)
{
    std::vector<ProjectItem*> matches;
    if (!project || shortID == 0) return matches;
    std::vector<ProjectItem*> pending;
    for (const auto* binding : project->allFileBindings()) {
        if (binding) pending.push_back(binding->rootItem.get());
    }
    while (!pending.empty()) {
        auto* item = pending.back();
        pending.pop_back();
        if (!item) continue;
        if (itemShortID(item) == shortID) matches.push_back(item);
        for (const auto& child : item->children()) pending.push_back(child.get());
    }
    return matches;
}

ProjectItem* findItemByShortIDInProject(ProjectData* project, uint32_t shortID)
{
    const auto matches = findItemsByShortIDInProject(project, shortID);
    return matches.size() == 1 ? matches.front() : nullptr;
}

ProjectItem* findItemByLegacyHandle(ProjectData* project, uint32_t handle)
{
    if (!project || handle == 0) return nullptr;

    const auto matches = findItemsByShortIDInProject(project, handle);
    if (!matches.empty()) return matches.size() == 1 ? matches.front() : nullptr;

    return LegacySessionHandles::findItem(project, handle);
}


bool containsProjectItemPointer(const ProjectItem* root, const ProjectItem* target)
{
    if (!root || !target) return false;
    if (root == target) return true;

    for (const auto& child : root->children())
    {
        if (containsProjectItemPointer(child.get(), target))
        {
            return true;
        }
    }
    return false;
}

const ProjectFileBinding* findOwnerBindingForItem(ProjectData* project, ProjectItem* item)
{
    if (!project || !item) return nullptr;

    if (auto* binding = findFileBindingForItem(*project, item))
    {
        return binding;
    }

    for (auto* binding : project->allFileBindings())
    {
        if (!binding || !binding->rootItem) continue;
        if (containsProjectItemPointer(binding->rootItem.get(), item))
        {
            return binding;
        }
    }

    return nullptr;
}


QString buildItemFullPath(ProjectData* project, ProjectItem* item)
{
    return project ? project->itemPath(item) : QString();
}

ProjectItem* resolveItemByPathOrHandle(ProjectData* project,
                                       const QString& path,
                                       uint32_t handle)
{
    if (!project) return nullptr;
    if (!path.isEmpty())
    {
        return findItemByPathInProject(project, path);
    }
    if (handle != 0)
    {
        return findItemByLegacyHandle(project, handle);
    }
    return nullptr;
}


QString itemTypeToString(ProjectItem::Type type)
{
    return ItemTypeCatalog::ipcName(type);
}

std::optional<ProjectItem::Type> stringToItemType(const QString& typeStr)
{
    return ItemTypeCatalog::parseTypeName(typeStr, Qt::CaseSensitive, true);
}




QJsonObject IPCServer::handleListItems(const QJsonObject& args)
{
    if (!projectManager_)
    {
        return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE", 
                             "ProjectManager is not available");
    }
    
    if (!projectManager_->isProjectOpen())
    {
        return errorResponse("NO_PROJECT_OPEN", 
                             "No project is currently open");
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse("NO_PROJECT_OPEN", "Project closed during command");

    const ProjectItem* parent = nullptr;
    if (args.contains(QStringLiteral("parent_id"))) {
        const auto resolved = resolveObject(project, args.value(QStringLiteral("parent_id")).toString());
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        parent = resolved.item;
    }

    QJsonArray items;
    const auto append = [&](const ProjectItem* item) {
        if (!item) return;
        QJsonObject listed = objectIdentity(project, item);
        listed.insert(QStringLiteral("has_children"), !item->children().empty());
        listed.insert(QStringLiteral("source_id"), static_cast<qint64>(item->sourceID));
        if (item->type == ProjectItem::Type::Sound)
            listed.insert(QStringLiteral("asset_path"), item->sourcePath);
        items.append(listed);
    };
    if (!parent) {
        for (const auto* binding : project->allFileBindings())
            if (binding) append(binding->rootItem.get());
    } else {
        for (const auto& child : parent->children())
            append(child.get());
    }
    const quint64 revision = project->registry().revision();
    const auto page = readPage(args, revision);
    if (page.revisionChanged)
        return errorResponse(QStringLiteral("REVISION_CHANGED"), QStringLiteral("The project revision changed"));
    return successResponse(paginateItems(items, page, revision));
}


namespace {
QString componentTagName(ComponentType type)
{
    return ComponentCatalog::componentName(type);
}
}

QJsonObject IPCServer::handleGetItemInfo(const QJsonObject& args)
{
    if (!projectManager_)
    {
        return errorResponse("PROJECT_MANAGER_NOT_AVAILABLE", 
                             "ProjectManager is not available");
    }
    
    if (!projectManager_->isProjectOpen())
    {
        return errorResponse("NO_PROJECT_OPEN", 
                             "No project is currently open");
    }
    
    ProjectData* project = projectManager_->currentProject();
    if (!project) return errorResponse("NO_PROJECT_OPEN", "Project closed during command");
    const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
    if (!resolved.item)
        return errorResponse(resolved.code, resolved.message);
    ProjectItem* item = resolved.item;

    QJsonArray children;
    for (const auto& child : item->children())
    {
        QJsonObject listed = objectIdentity(project, child.get());
        listed.insert(QStringLiteral("source_id"), static_cast<qint64>(child->sourceID));
        children.append(listed);
    }

    QJsonObject info = objectIdentity(project, item);
    info.insert(QStringLiteral("notes"), item->notes);
    info.insert(QStringLiteral("asset_path"), item->type == ProjectItem::Type::Sound
        ? item->sourcePath
        : item->parent() ? QString{} : project->itemFolderPath(item));
    info.insert(QStringLiteral("source_id"), static_cast<qint64>(item->sourceID));
    info.insert(QStringLiteral("children"), children);

    QJsonObject components;
    item->components.forEach([&](const IComponent& c) {
        components.insert(componentTagName(c.getType()), c.toJson());
    });
    if (!components.isEmpty())
        info.insert("components", components);

    if (PlayablePropertyAuthoringV1::isDefinitionType(item->type))
        info.insert(QLatin1String(harkenplayableproperties::studio::kEnvelopeJsonKeyV1),
                    PlayablePropertyAuthoringV1::definitionToJson(*item));

    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        std::string fieldGroups;
        std::string error;
        if (!WriteFieldGroupsJson(item->fieldGroups, fieldGroups, error))
            return errorResponse("INVALID_FIELD_GROUPS", QString::fromStdString(error));
        const auto groups = QJsonDocument::fromJson(QByteArray::fromStdString(fieldGroups)).object();
        info.insert("fieldGroups", groups);
        info.insert("conversion", groups.value(QStringLiteral("shared")).toObject().value(QStringLiteral("conversion")));
    }

    return successResponse(info);
}


}
