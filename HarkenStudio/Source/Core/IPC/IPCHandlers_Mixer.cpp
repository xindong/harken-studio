#include "IPCServerInternal.h"
#include "../ObjectCommand.h"
#include "../RuntimeU64Json.h"
#include "../CommandErrors.h"

namespace harken::studio {


void IPCServer::registerMixerHandlers()
{
    commandHandlers_["get_mixer_levels"] = [this](const QJsonObject& args) { return handleGetMixerLevels(args); };

    commandHandlers_["get_bus_pitch"] = [this](const QJsonObject& args) {
        auto& pm = ProjectManager::instance();
        if (!pm.isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project open");
        const auto resolved = resolveObject(pm.currentProject(), args.value(QStringLiteral("id")).toString());
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        const auto* item = resolved.item;
        const auto* mix = item->comp<VMixNode>();
        if (!item->comp<VBus>() || !mix)
            return errorResponse(CommandError::kInvalidArguments, "Object is not a Bus");
        QJsonObject data = objectIdentity(pm.currentProject(), item);
        data.insert(QStringLiteral("cents"), mix->pitch);
        return successResponse(data);
    };

    commandHandlers_["get_bus_volume_db"] = [this](const QJsonObject& args) {
        auto& pm = ProjectManager::instance();
        if (!pm.isProjectOpen()) return errorResponse(CommandError::kNoProjectOpen, "No project open");
        const auto resolved = resolveObject(pm.currentProject(), args.value(QStringLiteral("id")).toString());
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        const auto* item = resolved.item;
        const auto* mix = item->comp<VMixNode>();
        if (!item->comp<VBus>() || !mix)
            return errorResponse(CommandError::kInvalidArguments, "Object is not a Bus");
        QJsonObject data = objectIdentity(pm.currentProject(), item);
        data.insert(QStringLiteral("bus_volume_db"), mix->volume);
        return successResponse(data);
    };

    commandHandlers_["get_send_filter"] = [this](const QJsonObject& args) {
        auto& pm = ProjectManager::instance();
        if (!pm.isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project open");
        if (!args.contains("slot"))
            return errorResponse(CommandError::kInvalidArguments, "slot (0-3) is required");

        const int32_t slot = args.value("slot").toInt(-1);
        if (slot < 0 || slot > 3)
            return errorResponse(CommandError::kInvalidArguments, "slot must be 0-3");

        const auto resolved = resolveObject(pm.currentProject(), args.value(QStringLiteral("id")).toString());
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        const auto* item = resolved.item;
        if (item->type != ProjectItem::Type::Bus)
            return errorResponse(CommandError::kInvalidArguments, "Object is not a Bus");
        return errorResponse(CommandError::kPropertyNotSupported,
            QString("Send Filter on Bus '%1' (%2), slot %3 is not supported")
                .arg(item->name(), item->guid().toString(QUuid::WithoutBraces))
                .arg(slot));
    };


    commandHandlers_["get_output_bus_gain"] = [this](const QJsonObject& args) {
        for (auto it = args.begin(); it != args.end(); ++it)
            if (it.key() != QLatin1String("id"))
                return errorResponse(CommandError::kInvalidArguments, QString("Unknown parameter: %1").arg(it.key()));
        if (!projectManager_ || !projectManager_->isProjectOpen())
            return errorResponse(CommandError::kNoProjectOpen, "No project is currently open");

        ProjectData* project = projectManager_->currentProject();
        const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
        if (!resolved.item)
            return errorResponse(resolved.code, resolved.message);
        const auto* item = resolved.item;
        if (item->type != ProjectItem::Type::Bus)
            return errorResponse(CommandError::kInvalidArguments, "Object is not a Bus");

        const auto* mcomp = item->comp<VMixNode>();
        if (!mcomp)
            return errorResponse(CommandError::kNoAudioComponent, "Item has no VMixNode");

        QJsonObject result = objectIdentity(project, item);
        result["db"] = mcomp->outputBusVolume;
        return successResponse(result);
    };

    commandHandlers_["get_bus_properties"] = [](const QJsonObject& args) {
        QJsonObject result;
        auto& pm = ProjectManager::instance();
        if (!pm.isProjectOpen()) {
            result["status"] = "error";
            result["result"] = QJsonObject{{"code", CommandError::kNoProjectOpen}, {"message", "No project open"}};
            return result;
        }

        const auto resolved = resolveObject(pm.currentProject(), args.value(QStringLiteral("bus_id")).toString());
        ProjectItem* item = resolved.item;
        if (!item || !item->comp<VBus>()) {
            result["status"] = "error";
            result["result"] = QJsonObject{
                {"code", item ? CommandError::kInvalidArguments : resolved.code},
                {"message", item ? QStringLiteral("bus_id must identify a Bus") : resolved.message}};
            return result;
        }
        const auto* bc   = item ? item->comp<VBus>() : nullptr;
        const auto* mix  = item ? item->comp<VMixNode>() : nullptr;
        if (bc && mix) {
            QJsonObject props = objectIdentity(pm.currentProject(), item);
            QJsonArray inputs;
            for (const auto& input : pm.collectMainInputs(item->guid())) {
                const ProjectItem* src = pm.findItemByGuid(input.sourceGuid);
                QJsonObject row = src ? objectIdentity(pm.currentProject(), src)
                    : QJsonObject{{"name", input.sourceName}};
                row.insert(QStringLiteral("level_db"), input.levelDb);
                inputs.append(row);
            }
            props["inputs"] = inputs;
            QJsonArray receives;
            for (const auto& incoming : pm.collectIncomingSends(item->guid())) {
                const ProjectItem* src = pm.findItemByGuid(incoming.sourceGuid);
                QJsonObject row = src ? objectIdentity(pm.currentProject(), src)
                    : QJsonObject{{"name", incoming.fromName}};
                row.insert(QStringLiteral("level_db"), VMixNode::linearToDb(incoming.level));
                writeSendRoute(row, incoming.type, incoming.duckTarget);
                receives.append(row);
            }
            props["has_receives"] = !receives.isEmpty();
            props["receives"] = receives;
            props["volume"] = mix->volume;
            props["pan"] = bc->pan;
            props["mute"] = pm.auditionOverlay().isMuted(item->runtimeId());
            props["solo"] = pm.auditionOverlay().isSoloed(item->runtimeId());

            result["status"] = "ok";
            result["result"] = props;
            return result;
        }

        result["status"] = "error";
        result["result"] = QJsonObject{{"code", CommandError::kNoComponent}, {"message", "Bus has no mix node"}};
        return result;
    };

    commandHandlers_["list_buses"] = [](const QJsonObject& args) {
        QJsonObject result;
        auto& pm = ProjectManager::instance();
        if (!pm.isProjectOpen()) {
            result["status"] = "error";
            result["result"] = QJsonObject{{"code", CommandError::kNoProjectOpen}, {"message", "No project open"}};
            return result;
        }

        std::vector<const ProjectItem*> buses;
        for (const auto* item : pm.collectBusItems())
            if (item && item->comp<VBus>() && item->comp<VMixNode>()) buses.push_back(item);

        auto* project = pm.currentProject();
        const quint64 revision = project ? project->registry().revision() : 0;
        const auto page = readPage(args, revision);
        if (page.revisionChanged) {
            result["status"] = "error";
            result["result"] = QJsonObject{{"code", CommandError::kRevisionChanged}, {"message", "The project revision changed"}};
            return result;
        }
        result["status"] = "ok";
        result["result"] = paginateItems(buses, page, revision, [&pm](const ProjectItem* item) {
            QJsonObject busObj = objectIdentity(pm.currentProject(), item);
            busObj["has_receives"] = pm.busHasIncomingSends(item->guid());
            busObj["volume"] = item->comp<VMixNode>()->volume;
            busObj["mute"] = pm.auditionOverlay().isMuted(item->runtimeId());
            busObj["solo"] = pm.auditionOverlay().isSoloed(item->runtimeId());
            return busObj;
        });
        return result;
    };


    commandHandlers_["get_bus_hierarchy"] = [](const QJsonObject& args) {
        Q_UNUSED(args);
        QJsonObject result;
        auto* project = ProjectManager::instance().currentProject();
        if (!project) {
            result["status"] = "error";
            result["result"] = QJsonObject{{"code", CommandError::kNoProjectOpen}, {"message", "No project open"}};
            return result;
        }

        std::function<QJsonObject(ProjectItem*)> buildTree = [&](ProjectItem* item) -> QJsonObject {
            QJsonObject busObj;
            if (!item) return busObj;
            const auto* bc = item->comp<VBus>();
            const auto* mix = item->comp<VMixNode>();
            if (!bc || !mix) return busObj;
            busObj = objectIdentity(project, item);
            busObj["has_receives"] = ProjectManager::instance().busHasIncomingSends(item->guid());
            busObj["volume"] = mix->volume;
            busObj["pan"] = bc->pan;
            busObj["mute"] = ProjectManager::instance().auditionOverlay().isMuted(item->runtimeId());
            busObj["solo"] = ProjectManager::instance().auditionOverlay().isSoloed(item->runtimeId());
            busObj["color"] = static_cast<qint64>(item->color);

            QJsonArray children;
            for (const auto& child : item->children()) {
                if (!child) continue;
                if (child->type != ProjectItem::Type::Bus) continue;
                children.append(buildTree(child.get()));
            }
            busObj["children"] = children;
            return busObj;
        };

        QJsonObject tree = buildTree(ProjectManager::instance().getMasterBusItem());

        result["status"] = "ok";
        result["result"] = QJsonObject{{"hierarchy", tree}};
        return result;
    };


}


QJsonObject IPCServer::handleGetMixerLevels(const QJsonObject& args)
{
    Q_UNUSED(args);

    if (!engine_ || !engine_->isInitialized() || engine_->isSimulationMode())
        return errorResponse(CommandError::kNoEngine, "Engine not initialized");

    auto linearToDb = [](float linear) -> double {
        if (linear <= 0.0f) return -96.0;
        double db = 20.0 * std::log10(static_cast<double>(linear));
        return (std::max)(db, -96.0);
    };

    QJsonArray buses;
    const auto busItems = projectManager_ ? projectManager_->collectBusItems()
                                          : std::vector<ProjectItem*>{};
    if (busItems.empty() || !busItems.front())
        return errorResponse("UNAVAILABLE", "Mixer levels unavailable");
    const auto* master = busItems.front();

    float peakL = 0.0f, peakR = 0.0f;
    const auto masterStatus = engine_->getBusMeterPeakById(
        master->runtimeId(), peakL, peakR);
    if (masterStatus != bridge::IpcQueryStatus::Ok)
        return errorResponse("UNAVAILABLE", "Mixer levels unavailable");
    const double masterDb = linearToDb((std::max)(peakL, peakR));
    buses.append(QJsonObject{{"name", master->name()}, {"level_db", masterDb},
                             {"peak_l", linearToDb(peakL)}, {"peak_r", linearToDb(peakR)}});

    for (size_t i = 1; i < busItems.size(); ++i) {
        auto* item = busItems[i];
        if (!item) continue;
        float bPeakL = 0.0f, bPeakR = 0.0f;
        if (engine_->getBusMeterPeakById(item->runtimeId(),
                                         bPeakL, bPeakR)
            != bridge::IpcQueryStatus::Ok)
            continue;
        const double bDb = linearToDb((std::max)(bPeakL, bPeakR));
        buses.append(QJsonObject{{"name", item->name()}, {"level_db", bDb},
                                 {"peak_l", linearToDb(bPeakL)}, {"peak_r", linearToDb(bPeakR)}});
    }

    QJsonObject result;
    result["buses"] = buses;
    return successResponse(result);
}

}
