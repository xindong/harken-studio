#include "../PropertyEditSession.h"
#include "Tooling/Harkenizer/Core/ProjectBuildSnapshot.h"
#include "Tooling/Harkenizer/Core/ProjectPackBuildService.h"
#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "../ObjectRegistry.h"
#include "AudioEngine.h"
#include "AssetPipeline/PathUtils.h"
#include "AssetPipeline/WaveformCache.h"
#include "PackGenerationRecord.h"
#include "PackBuildRunner.h"
#include "RuntimeU64Json.h"
#include "../CommandErrors.h"
#include <harken_studio_build/PackImage.h>

#include <QDir>
#include <QFileInfo>

#include <algorithm>
#include <map>
#include <memory>
#include <cmath>
#include <limits>

namespace harken::studio {


namespace {

template <typename T>
bool readPod(const QByteArray& bytes, qsizetype offset, T& out)
{
    if (offset < 0 || offset + static_cast<qsizetype>(sizeof(T)) > bytes.size())
        return false;
    std::memcpy(&out, bytes.constData() + offset, sizeof(T));
    return true;
}


}

void IPCServer::registerAssetHandlers()
{
    commandHandlers_["export_pack"] = [this](const QJsonObject& args) { return handleExportPack(args); };
    commandHandlers_["get_pack_build_status"] = [this](const QJsonObject& args) { return handleGetPackBuildStatus(args); };
    commandHandlers_["cancel_pack_build"] = [this](const QJsonObject& args) { return handleCancelPackBuild(args); };
    commandHandlers_["get_pack_info"] = [this](const QJsonObject& args) { return handleGetPackInfo(args); };
    commandHandlers_["validate_pack"] = [this](const QJsonObject& args) { return handleValidatePack(args); };
    commandHandlers_["get_pack_dependencies"] = [this](const QJsonObject& args) { return handleGetPackDependencies(args); };
    commandHandlers_["get_unused_assets"] = [this](const QJsonObject& args) { return handleGetUnusedAssets(args); };

    commandHandlers_["get_available_languages"] = [this](const QJsonObject& args) {
        Q_UNUSED(args);
        QJsonArray arr;
        arr.append("English");
        arr.append("Japanese");
        arr.append("Chinese(Simplified)");
        arr.append("Chinese(Traditional)");
        arr.append("Korean");
        arr.append("French");
        arr.append("German");
        arr.append("Spanish");
        arr.append("Italian");
        arr.append("Portuguese");
        arr.append("Russian");
        return successResponse(QJsonObject{{"languages", arr}});
    };

    commandHandlers_["list_project_languages"] = [this](const QJsonObject& args) -> QJsonObject {
        if (!ProjectManager::instance().isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project open");
        QJsonArray arr;
        for (const auto& lang : ProjectManager::instance().getProjectLanguages())
            arr.append(lang);
        auto* project = ProjectManager::instance().currentProject();
        const auto page = readPage(args, project);
        if (!page.errorCode.isEmpty())
            return errorResponse(page.errorCode, page.errorMessage);
        QJsonObject result = paginateItems(arr, page);
        result.insert(QStringLiteral("default_language"), ProjectManager::instance().getDefaultLanguage());
        return successResponse(result);
    };

    commandHandlers_["get_asset_info"] = [this](const QJsonObject& args) { return handleGetAssetInfo(args); };
    commandHandlers_["list_assets"] = [this](const QJsonObject& args) { return handleListAssets(args); };


    commandHandlers_["get_media_status"] = [this](const QJsonObject& args) { return handleGetMediaStatus(args); };
    commandHandlers_["rescan_media_sources"] = [this](const QJsonObject& args) { return handleRescanMediaSources(args); };

    commandHandlers_["regenerate_waveform_cache"] = [this](const QJsonObject& args) -> QJsonObject {
        QString path = args["path"].toString();
        if (!path.isEmpty()) {
            bool ok = WaveformCache::generate(path);
            return ok
                ? successResponse(QJsonObject{{"path", path}, {"regenerated", true}})
                : errorResponse(CommandError::kGenerateFailed, "Failed to regenerate VKD for: " + path);
        }

        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project open");

        ProjectData* project = projectManager_->currentProject();
        QString projectDir = QFileInfo(project->projectPath).absolutePath();
        QString AudioSourcesDir = QDir(projectDir).filePath(QStringLiteral("AudioSources"));
        auto future = WaveformCache::rebuildAllAsync(project, AudioSourcesDir);
        future.waitForFinished();
        int rebuilt = future.result();

        return successResponse(QJsonObject{
            {"rebuilt", rebuilt},
            {"message", QStringLiteral("Rebuilt %1 VKD files").arg(rebuilt)}
        });
    };


    commandHandlers_["get_pack_export_settings"] = [this](const QJsonObject&) -> QJsonObject {
        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        ProjectData* project = projectManager_->currentProject();
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        auto effective = [](const QString& v, const QString& def) {
            return v.isEmpty() ? def : v;
        };

        QJsonObject result{
            {"pack_build_output_dir", effective(project->packBuildOutputDir,
                                                 PathUtils::buildPacksDirName())},
            {"pack_build_output_root", PathUtils::packBuildOutputRoot(
                 project->projectPath, project->packBuildOutputDir)},
            {"pack_file_extension", bridge::packArtifactExtension()},
            {"auto_clean_redundant_exports", project->buildAutoCleanRedundantExports},
            {"project_data_export", project->buildExportProjectData},
            {"pack_metadata_export", project->buildExportPackMetadata},
            {"waveform_export", QJsonObject{
                {"enabled", project->buildExportWaveforms},
                {"path", project->buildWaveformOutputDir},
                {"root", PathUtils::waveformBuildOutputRoot(
                     project->projectPath, project->buildWaveformOutputDir)}
            }}
        };
        return successResponse(result);
    };

    commandHandlers_["get_pack_export_selection"] = [this](const QJsonObject& args) -> QJsonObject {
        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        ProjectData* project = projectManager_->currentProject();
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        const PackExportSelection selection = projectManager_->packExportSelection().reconciled(*project);
        const QJsonArray selectedPlatformIds = QJsonArray::fromStringList(selection.selectedPlatformIds);
        std::map<harken::studio::types::ObjectId, std::vector<const ActionPackTargeting*>> targetingByAction;
        for (const auto& entry : selection.actionTargeting)
            targetingByAction[entry.stableId].push_back(&entry);
        for (auto& [stableId, entries] : targetingByAction) {
            Q_UNUSED(stableId);
            std::sort(entries.begin(), entries.end(),
                      [](const ActionPackTargeting* a, const ActionPackTargeting* b) {
                          if (a->language.has_value() != b->language.has_value())
                              return !a->language.has_value();
                          if (a->language.has_value())
                              return *a->language < *b->language;
                          return false;
                      });
        }
        QJsonArray actionTargeting;

        const auto appendActionTargeting = [&](const ProjectItem* action, bool includeDefault) {
            const QString id = action->guid().toString(QUuid::WithoutBraces).toLower();
            const auto found = targetingByAction.find(action->runtimeId());
            if (found == targetingByAction.end() || found->second.empty()) {
                if (includeDefault) {
                    actionTargeting.append(QJsonObject{
                        {QStringLiteral("id"), id},
                        {QStringLiteral("all_platforms"), true},
                        {QStringLiteral("platform_ids"), QJsonArray{}},
                        {QStringLiteral("explicit"), false}
                    });
                }
                return;
            }
            for (const ActionPackTargeting* entry : found->second) {
                QJsonObject row{
                    {QStringLiteral("id"), id},
                    {QStringLiteral("all_platforms"), entry->allPlatforms},
                    {QStringLiteral("platform_ids"), entry->allPlatforms
                        ? QJsonArray{} : QJsonArray::fromStringList(entry->platformIds)},
                    {QStringLiteral("explicit"), true}
                };
                if (entry->language.has_value())
                    row.insert(QStringLiteral("language"), *entry->language);
                actionTargeting.append(row);
            }
        };

        if (args.contains(QStringLiteral("ids"))) {
            const QJsonValue idsValue = args.value(QStringLiteral("ids"));
            if (!idsValue.isArray())
                return errorResponse(CommandError::kInvalidArguments, "'ids' must be an array of Action references");
            const std::set<harken::studio::types::ObjectId> validActionIds =
                ProjectPackExporter::CollectActionStableIds(*project);
            std::vector<const ProjectItem*> requestedActions;
            const QJsonArray idsArray = idsValue.toArray();
            requestedActions.reserve(static_cast<size_t>(idsArray.size()));
            for (const QJsonValue& ref : idsArray) {
                if (!ref.isString())
                    return errorResponse(CommandError::kInvalidArguments, "'ids' entries must be strings");
                const auto resolved = resolveObject(project, ref.toString());
                if (!resolved.item)
                    return errorResponse(resolved.code, resolved.message);
                if (resolved.item->type != ProjectItem::Type::Action
                    || !validActionIds.count(resolved.item->runtimeId()))
                    return errorResponse(CommandError::kInvalidArguments, "ids must reference Actions");
                requestedActions.push_back(resolved.item);
            }
            for (const ProjectItem* action : requestedActions)
                appendActionTargeting(action, true);
        } else if (!targetingByAction.empty()) {
            std::vector<ProjectItem*> actions;
            actions.reserve(targetingByAction.size());
            for (ProjectItem* action : project->registry().itemsOfType(ProjectItem::Type::Action)) {
                if (targetingByAction.contains(action->runtimeId()))
                    actions.push_back(action);
            }
            project->registry().sortInTreeOrder(actions);
            for (const ProjectItem* action : actions)
                appendActionTargeting(action, false);
        }

        return successResponse(QJsonObject{
            {QStringLiteral("current_platform_id"), selection.currentPlatformId},
            {QStringLiteral("selected_platform_ids"), selectedPlatformIds},
            {QStringLiteral("action_targeting"), actionTargeting}
        });
    };

    commandHandlers_["validate_pack_build_readiness"] = [this](const QJsonObject& args) -> QJsonObject {
        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");
        ProjectData* project = projectManager_->currentProject();
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        Q_UNUSED(args);
        const QString outputDir = PathUtils::packBuildOutputRoot(
            project->projectPath, project->packBuildOutputDir);
        const auto vr = ProjectPackExporter::ValidatePackBuildReadiness(
            *project, outputDir);

        QJsonObject result;
        result["valid"]        = vr.valid;
        result["error_count"]   = vr.errorCount;
        result["warning_count"] = vr.warningCount;
        QJsonArray issues;
        for (const auto& issue : vr.issues) {
            QJsonObject obj;
            obj["severity"] = (issue.severity == ProjectPackExporter::ValidationIssue::Error) ? "error"
                            : (issue.severity == ProjectPackExporter::ValidationIssue::Warning) ? "warning"
                            : "info";
            obj["message"] = issue.message;
            if (!issue.objectGuid.isNull())
                obj["target_id"] = issue.objectGuid.toString(QUuid::WithoutBraces);
            issues.append(obj);
        }
        result["issues"] = issues;
        return successResponse(result);
    };

}


QJsonObject IPCServer::handleExportPack(const QJsonObject& args)
{
    if (!projectManager_)
    {
        return errorResponse(CommandError::kNoProjectOpen,
                             "No project is currently open");
    }

    const auto project = projectManager_->currentProjectLease();
    if (!project) return errorResponse(CommandError::kNoProjectOpen, "Project closed during command");

    for (const auto& key : {QStringLiteral("all"), QStringLiteral("force"), QStringLiteral("clean_redundant")}) {
        if (args.contains(key) && !args.value(key).isBool())
            return errorResponse(CommandError::kInvalidArguments, QStringLiteral("%1 must be a boolean").arg(key));
    }
    for (const auto& key : {QStringLiteral("output_path"), QStringLiteral("action_name"), QStringLiteral("language")}) {
        if (args.contains(key) && !args.value(key).isString())
            return errorResponse(CommandError::kInvalidArguments, QStringLiteral("%1 must be a string").arg(key));
    }
    const bool exportAll = args.value(QStringLiteral("all")).toBool();
    const bool forceReexport = args.value(QStringLiteral("force")).toBool();

    QString outputPath = args["output_path"].toString().trimmed();
    if (outputPath.isEmpty())
        outputPath = PathUtils::packBuildOutputRoot(
            project->projectPath, project->packBuildOutputDir);
    else
        outputPath = PathUtils::toAbsolutePath(
            outputPath, QFileInfo(project->projectPath).absolutePath());
    const QFileInfo outputInfo(outputPath);
    if (PathUtils::isProtectedPackOutputPath(outputPath, project->projectPath))
        return errorResponse(CommandError::kInvalidArguments, PathUtils::packBuildOutputLocationError());
    if (outputInfo.isFile()
        || (!args["output_path"].toString().trimmed().isEmpty()
            && (outputInfo.fileName().endsWith(bridge::packArtifactExtension(), Qt::CaseInsensitive)
                || outputInfo.fileName().endsWith(QStringLiteral(".pack"), Qt::CaseInsensitive))))
    {
        return errorResponse(CommandError::kInvalidArguments,
                             "output_path must be an output directory; single pack files are not supported");
    }

    if (PackBuildRunner::instance().isRunning() || PackGenerationRecordStore::instance().isExporting())
    {
        return errorResponse(CommandError::kPackBuildInProgress,
                             "A pack build is already running. Poll get_pack_build_status.");
    }

    const QString actionName = args["action_name"].toString().trimmed();
    const auto cleanOverride = args.value(QStringLiteral("clean_redundant"));
    if (!actionName.isEmpty() && (exportAll || cleanOverride.toBool()))
        return errorResponse(CommandError::kInvalidArguments, "action_name cannot be combined with all=true or clean_redundant=true");
    harken::studio::types::ObjectId actionStableId = {};
    if (!actionName.isEmpty()) {
        const auto units = ProjectPackExporter::CollectActionPackUnits(*project);
        for (const auto& unit : units) {
            if (unit.name != actionName)
                continue;
            if (!harken::studio::types::IsNull(actionStableId)) {
                return errorResponse(CommandError::kInvalidArguments,
                                     "action_name is ambiguous; use a unique Action name: " + actionName);
            }
            actionStableId = unit.stableId;
        }
        if (harken::studio::types::IsNull(actionStableId)) {
            return errorResponse(CommandError::kInvalidArguments,
                                 "action_name does not identify an Action: " + actionName);
        }
    }

    if (args.contains("platform") || args.contains("platforms"))
        return errorResponse(CommandError::kInvalidPlatform, "Use platform_id or platform_ids with project platform UUIDs, or omit both for the export selection");
    if (args.contains("platform_id") && args.contains("platform_ids"))
        return errorResponse(CommandError::kInvalidArguments, "platform_id and platform_ids are mutually exclusive");
    QStringList requestedPlatforms;
    if (args.contains("platform_id")) {
        const auto value = args.value(QStringLiteral("platform_id"));
        if (!value.isString() || !ProjectPlatformSemantics::parseId(value.toString()))
            return errorResponse(CommandError::kInvalidPlatform, "platform_id must be a project platform UUID");
        requestedPlatforms.append(value.toString());
    } else if (args.contains("platform_ids")) {
        const auto value = args.value(QStringLiteral("platform_ids"));
        if (!value.isArray() || value.toArray().isEmpty())
            return errorResponse(CommandError::kInvalidPlatform, "platform_ids must be a nonempty array of project platform UUIDs");
        for (const auto& entry : value.toArray()) {
            if (!entry.isString() || !ProjectPlatformSemantics::parseId(entry.toString()))
                return errorResponse(CommandError::kInvalidPlatform, "platform_ids must contain only project platform UUIDs");
            const QString platform = entry.toString();
            if (requestedPlatforms.contains(platform))
                return errorResponse(CommandError::kInvalidPlatform, "platform_ids contains a duplicate platform: " + platform);
            requestedPlatforms.append(platform);
        }
    }
    const QString language = args.value(QStringLiteral("language")).toString();
    const auto exportSelection = projectManager_->packExportSelection();
    QString platformError;
    QStringList platforms;
    if (requestedPlatforms.isEmpty()) {
        platforms = ProjectPackExporter::resolveExportPlatforms(
            *project, {}, exportSelection, &platformError);
        if (platforms.isEmpty())
            return errorResponse(CommandError::kNoExportPlatforms, platformError);
    } else {
        for (const auto& platform : requestedPlatforms) {
            const auto resolved = ProjectPackExporter::resolveExportPlatforms(
                *project, platform, exportSelection, &platformError);
            if (resolved.isEmpty()) return errorResponse(CommandError::kInvalidPlatform, platformError);
            platforms.append(resolved);
        }
    }
    PropertyEditSession::finishAllActive(true);
    QString snapshotError;
    const auto snapshot = ProjectBuildSnapshot::capture(*project, &snapshotError);
    if (!snapshot) return errorResponse(CommandError::kInvalidProject, snapshotError);
    QString outputLockError;
    bool outputNotWritable = false;
    const auto outputLock = ProjectPackExporter::LockPackOutputRoot(outputPath, &outputLockError, &outputNotWritable);
    if (!outputLock && !outputNotWritable) return errorResponse(CommandError::kOutputBusy, outputLockError);
    ProjectPackBuildService::Request request;
    request.outputRoot = outputPath;
    request.platforms = platforms;
    request.outputLock = outputLock;
    request.artifactOrder = ProjectPackBuildService::ArtifactOrder::PlatformId;
    auto& options = request.options;
    options.snapshot = snapshot;
    options.selection = exportSelection;
    options.language = language;
    options.includeUnchecked = exportAll;
    options.forceReexport = forceReexport;
    options.cleanRedundantExports = actionName.isEmpty()
        && cleanOverride.toBool(snapshot->project.buildAutoCleanRedundantExports);
    if (!harken::studio::types::IsNull(actionStableId)) {
        options.updateSelectedOnly = true;
        options.onlyActionStableIds.insert(actionStableId);
    }
    const auto runId = PackBuildRunner::instance().start(std::move(request),
        PackBuildRunner::Origin::Command, *projectManager_, actionName);
    if (!runId)
        return errorResponse(CommandError::kPackBuildInProgress,
                             "A pack build is already running. Poll get_pack_build_status.");
    const QJsonObject runArgs{{"run_id", exactUint64Json(runId)}};
    return successResponse(QJsonObject{
        {"async", true},
        {"run_id", exactUint64Json(runId)},
        {"message", "Pack build started. Poll get_pack_build_status for progress."},
        {"operation", QJsonObject{
            {"status_command", "get_pack_build_status"}, {"status_args", runArgs},
            {"cancel_command", "cancel_pack_build"}, {"cancel_args", runArgs}}}
    });
}

static QJsonObject packRunStatus(const std::optional<PackBuildRunner::Run>& run)
{
    return {{"run_id", run ? exactUint64Json(run->id) : QJsonValue(QJsonValue::Null)},
            {"origin", !run ? "" : run->origin == PackBuildRunner::Origin::Editor ? "editor" : "command"},
            {"state", run ? run->state : QString()},
            {"in_progress", run && run->state == QStringLiteral("running")},
            {"progress", run ? run->progress : 0},
            {"message", run ? run->message : QString()},
            {"result", run ? run->result : QJsonObject{}}};
}

QJsonObject IPCServer::handleGetPackBuildStatus(const QJsonObject& args)
{
    uint64_t id = 0;
    if (args.contains("run_id") && !parseExactPositiveUint64(args.value("run_id"), id))
        return errorResponse(CommandError::kInvalidArguments, "run_id must be a positive exact uint64");
    const ProjectData* activeProject = projectManager_ ? projectManager_->currentProject() : nullptr;
    const auto run = PackBuildRunner::instance().find(id, activeProject);
    if (id && !run) return errorResponse(CommandError::kRunNotFound, "Pack build run not found");
    return successResponse(packRunStatus(run));
}

QJsonObject IPCServer::handleCancelPackBuild(const QJsonObject& args)
{
    uint64_t id = 0;
    if (!parseExactPositiveUint64(args.value("run_id"), id))
        return errorResponse(CommandError::kInvalidArguments, "run_id must be a positive exact uint64");
    const ProjectData* activeProject = projectManager_ ? projectManager_->currentProject() : nullptr;
    const auto run = PackBuildRunner::instance().cancel(id, activeProject);
    if (!run) return errorResponse(CommandError::kRunNotFound, "Pack build run not found");
    auto status = packRunStatus(run);
    status.insert("success", true);
    return successResponse(status);
}

QJsonObject IPCServer::handleGetPackInfo(const QJsonObject& args)
{
    const QString path = args.value("path").toString();
    if (path.isEmpty())
        return errorResponse(CommandError::kInvalidArguments, "Pack path is required");
    const QFileInfo info(path);
    if (!info.isFile())
        return errorResponse(CommandError::kPackNotFound, QString("Pack file '%1' not found").arg(path));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return errorResponse(CommandError::kPackReadFailed, file.errorString());
    const QByteArray bytes = file.readAll();
    if (file.error() != QFileDevice::NoError)
        return errorResponse(CommandError::kPackReadFailed, file.errorString());

    using namespace harken::studio::build;
    const auto* data = reinterpret_cast<const uint8_t*>(bytes.constData());
    PackFileHeader header;
    if (bytes.size() < kPackBytes<HkPackFileHeader> || !ReadPackFileHeader(data, &header))
        return errorResponse(CommandError::kInvalidPack, "Invalid pack header");
    PackCanonicalImage canonical;
    PackLogicImage logic;
    const bool isCanonical = header.packKind == HK_PACK_KIND_INIT
        || header.packKind == HK_PACK_KIND_CANONICAL_CONTENT;
    const auto parsed = isCanonical
        ? ParsePackCanonicalImage(data, bytes.size(), &canonical)
        : ParsePackV2Image(data, bytes.size(), &logic);
    if (parsed != kPackOk)
        return errorResponse(CommandError::kInvalidPack, QString("Pack validation failed: %1").arg(static_cast<int>(parsed)));

    QJsonArray sections;
    for (uint32_t index = 0; index < header.entryCount; ++index) {
        const auto entry = ReadPackDirectoryEntry(
            data + header.directoryOffset + static_cast<uint64_t>(index) * kPackBytes<HkPackDirectoryEntry>);
        sections.append(QJsonObject{
            {"kind", static_cast<qint64>(entry.kind)},
            {"vintage", static_cast<qint64>(entry.vintage)},
            {"runtime_object_id", objectIdString(entry.id)},
            {"offset", static_cast<qint64>(entry.offset)},
            {"size", static_cast<qint64>(entry.size)},
            {"checksum", QString::number(entry.payloadChecksum, 16)}});
    }
    QJsonObject result{
        {"path", info.absoluteFilePath()},
        {"size", bytes.size()},
        {"last_modified", info.lastModified().toString(Qt::ISODate)},
        {"magic", QString::fromLatin1(bytes.first(4))},
        {"version", static_cast<qint64>(header.formatVersion)},
        {"pack_kind", static_cast<qint64>(header.packKind)},
        {"section_count", static_cast<qint64>(header.entryCount)},
        {"directory_checksum", QString::number(header.directoryChecksum, 16)},
        {"is_init_pack", header.packKind == HK_PACK_KIND_INIT},
        {"media_count", static_cast<qint64>(isCanonical ? canonical.media.size() : logic.media.size())},
        {"sections", sections}};
    if (isCanonical)
        result.insert("runtime_pack_id", QString::number(canonical.packStableId, 16));
    return successResponse(result);
}


QJsonObject IPCServer::handleValidatePack(const QJsonObject& )
{
    auto* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is open");

    ProjectPackExporter exporter;
    auto validation = exporter.ValidateBeforeBuild(*project);

    QJsonObject result;
    result["valid"] = validation.valid;
    result["error_count"] = validation.errorCount;
    result["warning_count"] = validation.warningCount;

    QJsonArray issues;
    for (const auto& issue : validation.issues)
    {
        QJsonObject obj;
        obj["severity"] = (issue.severity == ProjectPackExporter::ValidationIssue::Error) ? "error"
                        : (issue.severity == ProjectPackExporter::ValidationIssue::Warning) ? "warning"
                        : "info";
        obj["message"] = issue.message;
        if (!issue.objectGuid.isNull())
            obj["target_id"] = issue.objectGuid.toString(QUuid::WithoutBraces);
        issues.append(obj);
    }
    result["issues"] = issues;

    return successResponse(result);
}


QJsonObject IPCServer::handleGetPackDependencies(const QJsonObject& )
{
    auto* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is open");

    ProjectPackExporter exporter;
    std::function<QJsonObject(const ProjectPackExporter::DependencyNode&)> nodeJson =
        [&](const ProjectPackExporter::DependencyNode& node) {
            QJsonObject obj = objectIdentity(project, project->registry().item(node.guid));
            if (!node.children.empty()) {
                QJsonArray children;
                for (const auto& child : node.children)
                    children.append(nodeJson(child));
                obj["children"] = children;
            }
            return obj;
        };
    QJsonArray tree;
    for (const auto& root : exporter.GetDependencyTree(*project))
        tree.append(nodeJson(root));

    QJsonObject result;
    result["dependencies"] = tree;
    result["root_count"] = tree.size();
    return successResponse(result);
}


QJsonObject IPCServer::handleGetUnusedAssets(const QJsonObject& args)
{
    auto* project = ProjectManager::instance().currentProject();
    if (!project)
        return errorResponse(CommandError::kNoProjectOpen, "No project is open");

    const ObjectRegistry& registry = project->registry();
    const auto media = AssetRegistry::instance().buildSnapshot(
        QFileInfo(project->projectPath).absolutePath(), project->platforms);
    QJsonArray unused;
    for (const auto& asset : media.assets) {
        if (registry.isMediaReferenced(asset.sourceID))
            continue;
        unused.append(QJsonObject{
            {QStringLiteral("source_id"), static_cast<qint64>(asset.sourceID)},
            {QStringLiteral("path"), asset.relativePath}
        });
    }

    const auto page = readPage(args, project);
    if (!page.errorCode.isEmpty())
        return errorResponse(page.errorCode, page.errorMessage);
    return successResponse(paginateItems(unused, page));
}

QJsonObject IPCServer::handleGetAssetInfo(const QJsonObject& args)
{
    uint32_t sourceID = static_cast<uint32_t>(args["source_id"].toInteger());

    if (sourceID == 0)
    {
        return errorResponse(CommandError::kInvalidArguments,
                             "source_id is required");
    }

    auto& registry = AssetRegistry::instance();
    const AssetInfo* asset = registry.getAsset(sourceID);
    if (!asset)
    {
        return errorResponse(CommandError::kObjectNotFound,
                             QString("Asset with source_id %1 not found (registry has %2 assets)")
                                 .arg(sourceID).arg(registry.count()));
    }

    return successResponse(QJsonObject{
        {"source_id", static_cast<qint64>(asset->sourceID)},
        {"relative_path", asset->relativePath},
        {"absolute_path", asset->absolutePath},
        {"is_orphaned", asset->isOrphaned},
        {"last_modified", static_cast<qint64>(asset->lastModified)},
        {"metadata", asset->metadata.toJson()}
    });
}


QJsonObject IPCServer::handleCleanupCache(const QJsonObject& args)
{
    int maxAgeDays = args["max_age_days"].toInt(90);
    qint64 maxSizeBytes = args["max_size_bytes"].toInteger(0);

    AssetGarbageCollector gc;
    gc.setProjectRoot(AssetRegistry::instance().projectRoot());
    CleanupResult result = gc.cleanupLRU(maxAgeDays, static_cast<uint64_t>(maxSizeBytes));

    return successResponse(QJsonObject{
        {"deleted_count", result.deletedCount},
        {"freed_bytes", static_cast<qint64>(result.freedBytes)},
        {"deleted_files", QJsonArray::fromStringList(result.deletedFiles)}
    });
}


QJsonObject IPCServer::handleListAssets(const QJsonObject& args)
{

    const auto assets = AssetRegistry::instance().getAllAssets();

    auto* project = ProjectManager::instance().currentProject();
    const auto page = readPage(args, project);
    if (!page.errorCode.isEmpty())
        return errorResponse(page.errorCode, page.errorMessage);
    return successResponse(paginateItems(assets, page, [](const AssetInfo* asset) {
        return QJsonObject{
            {"source_id", static_cast<qint64>(asset->sourceID)},
            {"relative_path", asset->relativePath},
            {"format", asset->metadata.originalFormat},
            {"duration_sec", asset->metadata.durationSec},
            {"sample_rate", static_cast<qint64>(asset->metadata.sampleRate)},
            {"channels", asset->metadata.channels},
            {"is_orphaned", asset->isOrphaned}
        };
    }));
}



QJsonObject IPCServer::handleGetMediaStatus(const QJsonObject& args)
{
    QJsonArray sourceIDsArr = args.value(QStringLiteral("source_ids")).toArray();
    if (sourceIDsArr.isEmpty()) {
        return errorResponse(CommandError::kInvalidArguments,
                             "source_ids array is required",
                             "Provide an array of source_id integers");
    }

    auto& pool = MediaPool::instance();
    const auto id = ProjectPlatformSemantics::parseId(args["platform_id"].toString());
    const auto* project = projectManager_ ? projectManager_->currentProject() : nullptr;
    if (args.contains("platform") || !id || !project
        || !ProjectPlatformSemantics::find(project->platforms, *id))
        return errorResponse(CommandError::kInvalidPlatform, "platform_id must identify a platform in the current project");
    const auto platform = *id;

    QJsonObject statusMap;
    for (const auto& val : sourceIDsArr) {
        uint32_t id = static_cast<uint32_t>(val.toInteger());
        MediaStatus status = pool.computeStatus(id, platform);
        statusMap[QString::number(id)] = mediaStatusToString(status);
    }

    PoolStats stats = pool.getStats(platform);

    return successResponse(QJsonObject{
        {"platform_id", ProjectPlatformSemantics::idString(platform)},
        {"statuses", statusMap},
        {"stats", stats.toJson()}
    });
}


QJsonObject IPCServer::handleRescanMediaSources(const QJsonObject& args)
{
    auto& pool = MediaPool::instance();
    const auto id = ProjectPlatformSemantics::parseId(args["platform_id"].toString());
    const auto* project = projectManager_ ? projectManager_->currentProject() : nullptr;
    if (args.contains("platform") || !id || !project
        || !ProjectPlatformSemantics::find(project->platforms, *id))
        return errorResponse(CommandError::kInvalidPlatform, "platform_id must identify a platform in the current project");
    const auto platform = *id;
    const int queued = pool.rescan(platform);

    return successResponse(QJsonObject{
        {"queued", queued},
        {"platform_id", ProjectPlatformSemantics::idString(platform)},
        {"message", QStringLiteral("Media source status rescan queued.")}
    });
}


}
