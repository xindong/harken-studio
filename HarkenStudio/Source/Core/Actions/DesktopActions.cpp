#include "../DesktopCommandRegistration.h"
#include "../IPC/IPCServerInternal.h"
#include "../BuiltinLayouts.h"
#include "../CurveSelection.h"
#include "../ObjectCommand.h"
#include "../../MainWindow.h"
#include "../../Widgets/Blueprint/BlueprintCanvasWidget.h"
#include "../../Widgets/ProjectExplorer/ProjectExplorer.h"
#include "../CommandErrors.h"

#include <QApplication>
#include <QJsonArray>
#include <QMetaObject>
#include <QThread>

namespace harken::studio {

static BlueprintCanvasWidget* findBlueprintCanvas()
{
    for (QWidget* tlw : QApplication::topLevelWidgets()) {
        if (auto* mw = qobject_cast<MainWindow*>(tlw)) {
            return mw->blueprintCanvas();
        }
    }
    return nullptr;
}



static ActionResult mainWindowNotAvailable()
{
    return {false, {}, CommandError::kMainWindowNotAvailable, "MainWindow is not available"};
}

static bool readBlueprintSendRoute(const QJsonObject& args, SendType& type, bool& duckTarget)
{
    QJsonObject route = args;
    route.insert(QStringLiteral("type"), args.value(QStringLiteral("send_type")));
    route.insert(QStringLiteral("duckTarget"), args.value(QStringLiteral("duck_target")));
    return readSendRoute(route, type, duckTarget);
}

void registerDesktopEditorCommands(const DesktopEditorCommandContext& context)
{
    EditorCommandContext sharedContext{
        context.engine, context.project, context.dispatcher, context.audition};
    if (context.explorer)
        sharedContext.selectFolder = [explorer = QPointer<ProjectExplorer>(context.explorer)](PhysicalFolder* folder) {
            return explorer && explorer->selectFolder(folder);
        };
    registerEditorCommands(sharedContext);
    auto& manager = ActionManager::instance();
    manager.setDesktopAvailable(true);
    const QPointer<MainWindow> mainWindow(context.window);
    auto* projectManager = context.project;
    const QPointer<ProjectExplorer> projectExplorer(context.explorer);
    const QPointer<BlueprintCanvasWidget> blueprintCanvas(context.blueprint);


    auto selectHandler = [projectManager, projectExplorer](const QJsonObject& args) -> ActionResult {
        if (!projectManager)
            return {false, {}, CommandError::kProjectManagerNotAvailable, "ProjectManager is not available"};
        if (!projectManager->isProjectOpen())
            return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};
        if (!projectExplorer)
            return {false, {}, CommandError::kProjectExplorerNotAvailable, "Explorer is not available"};

        QString path = args["path"].toString().trimmed();
        if (path.isEmpty())
            return {false, {}, CommandError::kInvalidArguments, "path is required"};

        ProjectData* project = projectManager->currentProject();
        if (!project)
            return {false, {}, CommandError::kNoProjectOpen, "Project closed during command"};

        const auto resolved = resolveObject(project, path);
        ProjectItem* item = resolved.item;
        if (!item)
            return {false, {}, resolved.code, resolved.message};

        Q_ASSERT(QThread::currentThread() == projectExplorer->thread());

        if (!projectExplorer->selectProjectItem(item))
        {
            return {false, {}, CommandError::kItemNotVisible,
                    QString("Item '%1' exists but is not visible in Explorer").arg(path)};
        }

        ActionResult r;
        r.success = true;
        r.data = QJsonObject{
            {"path", path},
            {"name", item->name()},
            {"type", itemTypeToString(item->type)},
            {"selected", true}
        };
        return r;
    };

    manager.setActionHandler("connect_nodes", [blueprintCanvas](const QJsonObject& args) -> ActionResult {
            auto* bp = findBlueprintCanvas();
            if (!bp) {
                if (!blueprintCanvas)
                    return {false, {}, CommandError::kBlueprintCanvasNotAvailable, "Blueprint is not available"};
                return {false, {}, CommandError::kBlueprintConnectFailed, "Blueprint canvas is not active"};
            }
            auto* project = ProjectManager::instance().currentProject();
            if (!project)
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            const auto fromResolved = resolveObject(project, args.value(QStringLiteral("output_node")).toString());
            if (!fromResolved.item)
                return {false, {}, fromResolved.code, fromResolved.message};
            const auto toResolved = resolveObject(project, args.value(QStringLiteral("input_node")).toString());
            if (!toResolved.item)
                return {false, {}, toResolved.code, toResolved.message};

            const QString outputKind = fromResolved.item->type == ProjectItem::Type::Bus
                ? QStringLiteral("bus") : QStringLiteral("item");
            const QString inputKind = toResolved.item->type == ProjectItem::Type::Bus
                ? QStringLiteral("bus") : QStringLiteral("item");
            QString edgeType = args.value("edge_type").toString();
            SendType sendType;
            bool duckTarget;
            if (!readBlueprintSendRoute(args, sendType, duckTarget))
                return {false, {}, CommandError::kInvalidArguments, "Invalid send_type or duck_target"};
            auto r = bp->connectNodes(fromResolved.item->guid(), toResolved.item->guid(),
                                      edgeType, outputKind, inputKind, sendType, duckTarget);
            if (!r.success)
                return {false, {}, CommandError::kBlueprintConnectFailed, r.error};
            return {true, QJsonObject{
                {"success", true},
                {"output_node", fromResolved.item->guid().toString(QUuid::WithoutBraces).toLower()},
                {"input_node", toResolved.item->guid().toString(QUuid::WithoutBraces).toLower()},
                {"effective_type", r.effectiveType}
            }};
        });

    manager.setActionHandler("disconnect_nodes", [blueprintCanvas](const QJsonObject& args) -> ActionResult {
            auto* bp = findBlueprintCanvas();
            if (!bp) {
                if (!blueprintCanvas)
                    return {false, {}, CommandError::kBlueprintCanvasNotAvailable, "Blueprint is not available"};
                return {false, {}, CommandError::kBlueprintDisconnectFailed, "Blueprint canvas is not active"};
            }
            auto* project = ProjectManager::instance().currentProject();
            if (!project)
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            const auto fromResolved = resolveObject(project, args.value(QStringLiteral("output_node")).toString());
            if (!fromResolved.item)
                return {false, {}, fromResolved.code, fromResolved.message};
            const auto toResolved = resolveObject(project, args.value(QStringLiteral("input_node")).toString());
            if (!toResolved.item)
                return {false, {}, toResolved.code, toResolved.message};

            const QString outputKind = fromResolved.item->type == ProjectItem::Type::Bus
                ? QStringLiteral("bus") : QStringLiteral("item");
            const QString inputKind = toResolved.item->type == ProjectItem::Type::Bus
                ? QStringLiteral("bus") : QStringLiteral("item");
            QString edgeType = args.value("edge_type").toString();
            SendType sendType;
            bool duckTarget;
            if (!readBlueprintSendRoute(args, sendType, duckTarget))
                return {false, {}, CommandError::kInvalidArguments, "Invalid send_type or duck_target"};
            if (!bp->disconnectNodes(fromResolved.item->guid(), toResolved.item->guid(),
                                     edgeType, outputKind, inputKind, sendType, duckTarget)) {
                return {false, {}, CommandError::kBlueprintDisconnectFailed,
                        QString("No Blueprint edge for %1 -> %2")
                            .arg(fromResolved.item->name(), toResolved.item->name())};
            }
            return {true, QJsonObject{
                {"success", true},
                {"output_node", fromResolved.item->guid().toString(QUuid::WithoutBraces).toLower()},
                {"input_node", toResolved.item->guid().toString(QUuid::WithoutBraces).toLower()}
            }};
        });

    manager.setActionHandler("set_node_override", [](const QJsonObject& args) -> ActionResult {
            if (!args.contains("override"))
                return {false, {}, CommandError::kInvalidArguments, "override (bool) is required"};
            const bool ov = args["override"].toBool();

            auto* bp = findBlueprintCanvas();
            if (!bp)
                return {false, {}, CommandError::kBlueprintNotAvailable, "Blueprint not available"};
            auto* project = ProjectManager::instance().currentProject();
            const auto resolved = resolveObject(project, args.value(QStringLiteral("id")).toString());
            if (!resolved.item)
                return {false, {}, resolved.code, resolved.message};
            if (!bp->setNodeOverride(resolved.item->guid(), ov))
                return {false, {}, CommandError::kBlueprintSetOverrideFailed,
                        QString("setNodeOverride failed for node %1").arg(resolved.item->name())};
            QJsonObject data = objectIdentity(project, resolved.item);
            data.insert(QStringLiteral("success"), true);
            data.insert(QStringLiteral("override"), ov);
            return {true, data};
        });

    manager.setActionHandler("set_canvas_flow", [](const QJsonObject& args) -> ActionResult {
            const QString d = args.value(QStringLiteral("direction")).toString().toUpper();
            CanvasFlowDirection dir;
            if      (d == QLatin1String("LR")) dir = CanvasFlowDirection::LR;
            else if (d == QLatin1String("RL")) dir = CanvasFlowDirection::RL;
            else if (d == QLatin1String("TB")) dir = CanvasFlowDirection::TB;
            else if (d == QLatin1String("BT")) dir = CanvasFlowDirection::BT;
            else {
                return {false, {}, CommandError::kInvalidArguments,
                        "direction must be one of LR/RL/TB/BT"};
            }
            auto* bp = findBlueprintCanvas();
            if (!bp)
                return {false, {}, CommandError::kBlueprintNotAvailable,
                        "Blueprint canvas is not available"};
            bp->setFlowDirection(dir);
            return {true, QJsonObject{
                {"success", true},
                {"direction", d},
            }};
        });

    manager.setActionHandler("get_canvas_flow", [](const QJsonObject& ) -> ActionResult {
            auto* bp = findBlueprintCanvas();
            if (!bp)
                return {false, {}, CommandError::kBlueprintNotAvailable,
                        "Blueprint canvas is not available"};
            const char* dStr = "LR";
            switch (bp->flowDirection()) {
            case CanvasFlowDirection::LR: dStr = "LR"; break;
            case CanvasFlowDirection::RL: dStr = "RL"; break;
            case CanvasFlowDirection::TB: dStr = "TB"; break;
            case CanvasFlowDirection::BT: dStr = "BT"; break;
            }
            return {true, QJsonObject{
                {"success",   true},
                {"direction", QString::fromLatin1(dStr)},
            }};
        });

    manager.setActionHandler("select_bus", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            auto& pm = ProjectManager::instance();
            auto* project = pm.currentProject();
            const auto resolved = resolveObject(project, args.value(QStringLiteral("bus_id")).toString());
            if (!resolved.item)
                return {false, {}, resolved.code, resolved.message};
            if (!resolved.item->comp<VBus>())
                return {false, {}, CommandError::kInvalidArguments, "bus_id must identify a Bus"};
            mainWindow->selectBus(resolved.item->guid(), true);
            QJsonObject data = objectIdentity(project, resolved.item);
            data.insert(QStringLiteral("selected"), true);
            return {true, data};
        });

    manager.setActionHandler("select_project_item", selectHandler);

    manager.setActionHandler("select_item", selectHandler);

    manager.setActionHandler("open_remote_connect", [mainWindow](const QJsonObject&) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            mainWindow->showRemoteConnect();
            return {true, QJsonObject{{"opened", true}}};
        });

    manager.setActionHandler("switch_layout", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString layoutName = args["layout"].toString();
            if (layoutName.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "Layout name is required"};
            const auto* builtin = harken::studio::BuiltinLayouts::findByToken(layoutName);
            if (!builtin)
                return {false, {}, CommandError::kInvalidLayout, QString("Unknown layout: %1").arg(layoutName)};
            bool success = mainWindow->switchToView(builtin->id);
            if (success)
                return {true, QJsonObject{{"layout", builtin->id}, {"switched", true}}};
            return {false, {}, CommandError::kSwitchLayoutFailed,
                    QString("Failed to switch to layout: %1").arg(layoutName)};
        });

    manager.setActionHandler("reset_layout", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString target = args["layout"].toString();
            const auto resolved = harken::studio::BuiltinLayouts::resolveResetTarget(
                target, mainWindow->currentView());
            if (resolved.kind == harken::studio::BuiltinLayouts::ResetTargetKind::Invalid)
                return {false, {}, CommandError::kInvalidLayout,
                        QString("Unknown layout: %1").arg(resolved.canonical)};
            if (resolved.kind == harken::studio::BuiltinLayouts::ResetTargetKind::Builtin
                && resolved.canonical != mainWindow->currentView())
                mainWindow->switchToView(resolved.canonical);
            if (!mainWindow->resetCurrentLayout())
                return {false, {}, CommandError::kResetFailed,
                        QString("Failed to reset layout: %1").arg(resolved.canonical)};
            return {true, QJsonObject{{"layout", resolved.canonical}, {"reset", true}}};
        });

    manager.setActionHandler("toggle_panel", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString panelName = args["name"].toString().trimmed();
            if (panelName.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "name is required (panel objectName)"};
            QVariantMap current;
            for (const QVariantMap& summary : mainWindow->workspaceWindowSummaries()) {
                if (workspaceWindowSelectorMatches(
                        panelName,
                        summary.value(QStringLiteral("typeId")).toString(),
                        summary.value(QStringLiteral("name")).toString(),
                        summary.value(QStringLiteral("title")).toString(),
                        summary.value(QStringLiteral("instanceId")).toInt())) {
                    if (!current.isEmpty())
                        return {false, {}, CommandError::kAmbiguousPanel, "Several panels match. Use a unique name from list_panels."};
                    current = summary;
                }
            }
            if (current.isEmpty())
                return {false, {}, CommandError::kPanelNotFound, QString("Panel '%1' not found").arg(panelName)};
            bool newState;
            if (args.contains("visible"))
                newState = args["visible"].toBool();
            else
                newState = !current.value(QStringLiteral("visible")).toBool();

            QVariantMap updated;
            if (!mainWindow->setWorkspaceWindowVisible(panelName, newState, &updated))
                return {false, {}, CommandError::kPanelToggleFailed,
                        QString("Failed to set panel '%1' visible=%2").arg(panelName).arg(newState)};
            return {true, QJsonObject::fromVariantMap(updated)};
        });

    manager.setActionHandler("open_curve_editor", [mainWindow](const QJsonObject& args) -> ActionResult {
            AttenuationDimension dimension = AttenuationDimension::Volume;
            const QJsonValue dimensionValue = args.value("dimension");
            if (!dimensionValue.isUndefined()) {
                const QString dimensionName = dimensionValue.toString().trimmed();
                if (!dimensionValue.isString()
                    || (!dimensionName.isEmpty()
                        && !attenuationDimensionFromName(dimensionName, &dimension))) {
                    return {false, {}, CommandError::kDimensionRequired,
                            "A valid curve dimension is required."};
                }
            }

            if (!mainWindow) return mainWindowNotAvailable();

            auto* project = ProjectManager::instance().currentProject();
            if (!project)
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};
            const auto resolved = resolveObject(project, args.value("id").toString());
            if (!resolved.item)
                return {false, {}, resolved.code, resolved.message};
            if (resolved.item->type != ProjectItem::Type::Attenuation)
                return {false, {}, CommandError::kInvalidArguments, "id must reference an Attenuation"};
            const auto* item = resolved.item;
            const CurveSelection selection = CurveSelection::attenuation(
                item->guid(), item->name(), dimension);
            if (!mainWindow->openCurveEditor(selection))
                return {false, {}, CommandError::kOpenEditorFailed, "Failed to open the curve editor"};
            QJsonObject data = objectIdentity(project, item);
            data.insert("opened", true);
            data.insert("dimension", QLatin1String(attenuationDimensionName(dimension)));
            return {true, data};
        });

    manager.setActionHandler("save_named_layout", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString name = args["name"].toString().trimmed();
            if (name.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "name is required"};
            QString filePath;
            if (!mainWindow->saveNamedLayout(name, &filePath))
                return {false, {}, CommandError::kFileWriteError, "Cannot write layout file"};
            return {true, QJsonObject{{"name", name}, {"path", filePath}}};
        });

    manager.setActionHandler("load_named_layout", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString name = args["name"].toString().trimmed();
            if (name.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "name is required"};
            if (!mainWindow->loadNamedLayout(name))
                return {false, {}, CommandError::kLayoutNotFound, QString("Named layout '%1' not found").arg(name)};
            return {true, QJsonObject{{"name", name}, {"loaded", true}}};
        });

    manager.setActionHandler("delete_named_layout", [mainWindow](const QJsonObject& args) -> ActionResult {
            if (!mainWindow) return mainWindowNotAvailable();
            const QString name = args["name"].toString().trimmed();
            if (name.isEmpty())
                return {false, {}, CommandError::kInvalidArguments, "name is required"};
            if (!mainWindow->deleteNamedLayout(name))
                return {false, {}, CommandError::kLayoutNotFound, QString("Named layout '%1' not found").arg(name)};
            return {true, QJsonObject{{"name", name}, {"deleted", true}}};
        });
}

}
