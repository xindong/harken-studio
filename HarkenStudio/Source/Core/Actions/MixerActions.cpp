
#include "../CommandSchemas.h"
#include "../IPC/DesktopCommandSchemas.h"
#include "../ActionManager.h"
#include "../ObjectCommand.h"
#include "../AudioEngine.h"
#include "../BusRouteGraph.h"
#include "../PlayablePropertyAuthoringV1.h"
#include "../ProjectManager.h"
#include "../NameValidator.h"
#include "../UndoCommands.h"
#include "../Components/VAudio.h"
#include "../Components/VMixNode.h"
#include "../Components/VBus.h"
#include "MixerActions.h"
#include "../CommandErrors.h"

#include <QJsonArray>
#include <QSet>
#include <cmath>
#include <functional>
#include <optional>

namespace harken::studio {

namespace {

std::optional<float> readSendLevel(const QJsonObject& args)
{
    const auto value = args.value("level");
    if (value.isUndefined()) return 1.0f;
    if (!value.isDouble() || value.toDouble() < 0.0) return std::nullopt;
    const auto level = static_cast<float>(value.toDouble());
    if (!std::isfinite(level)) return std::nullopt;
    return level;
}

ActionResult resolveBus(const QJsonValue& reference, ProjectItem*& item)
{
    const auto resolved = resolveObject(ProjectManager::instance().currentProject(), reference.toString());
    if (!resolved.item)
        return {false, {}, resolved.code, resolved.message};
    if (!resolved.item->comp<VBus>())
        return {false, {}, CommandError::kInvalidArguments, QStringLiteral("Object is not a Bus")};
    item = resolved.item;
    return {true, {}};
}

void restoreSendState(const BusSendState& state)
{
    auto& manager = ProjectManager::instance();
    auto* item = manager.findItemByGuid(state.bus);
    if (!item || !restoreBusSendState(*item, state)) return;
    ProjectManager::syncPlayablePropertyToRuntime(item, static_cast<uint8_t>(
        harkenplayableproperties::PlayablePropertyIdV1::Sends));
    manager.notifyBusChanged(item->guid(), QStringLiteral("send"));
}

}

QString unsupportedBusPropertiesKey(const QJsonObject& args)
{
    static const QSet<QString> supported{
        QStringLiteral("bus_id"), QStringLiteral("preview"), QStringLiteral("volume"),
        QStringLiteral("pitch"), QStringLiteral("pan"),
        QStringLiteral("mute"), QStringLiteral("solo"),
        QStringLiteral("outputBusVolume")};
    for (auto it = args.constBegin(); it != args.constEnd(); ++it)
        if (!supported.contains(it.key())) return it.key();
    return {};
}

ActionResult applyBusPropertiesArgs(const QJsonObject& args, const QObject* originator)
{
    auto& pm = ProjectManager::instance();
    if (!pm.currentProject())
        return {false, {}, CommandError::kNoProjectOpen, "No project open"};
    const QString unsupportedKey = unsupportedBusPropertiesKey(args);
    if (!unsupportedKey.isEmpty())
        return {false, {}, CommandError::kPropertyNotSupported,
                QString("Bus property '%1' is not supported by set_bus_properties")
                    .arg(unsupportedKey)};

    const auto resolved = resolveObject(pm.currentProject(), args.value("bus_id").toString());
    if (!resolved.item)
        return {false, {}, resolved.code, resolved.message};
    auto* busItem = resolved.item;
    auto* bus = busItem->comp<VBus>();
    auto* mix = busItem->comp<VMixNode>();
    if (!bus || !mix)
        return {false, {}, CommandError::kInvalidArguments, "bus_id must identify a Bus"};

    const bool hasVolume = args.contains("volume");
    const bool hasPitch  = args.contains("pitch");
    const bool hasPan    = args.contains("pan");
    const bool hasMute   = args.contains("mute");
    const bool hasSolo   = args.contains("solo");
    const bool hasObv    = args.contains("outputBusVolume");
    if (!hasVolume && !hasPitch && !hasPan
        && !hasMute && !hasSolo && !hasObv)
        return {false, {}, CommandError::kInvalidArguments,
                "At least one of volume/pitch/pan/mute/solo/outputBusVolume is required"};

    for (const auto* name : {"volume", "pitch", "pan", "outputBusVolume"}) {
        const auto value = args.value(QLatin1String(name));
        if (!value.isUndefined() && (!value.isDouble()
            || !std::isfinite(static_cast<float>(value.toDouble()))))
            return {false, {}, CommandError::kInvalidArguments, QString("%1 must be a finite number").arg(QLatin1String(name))};
    }
    for (const auto* name : {"mute", "solo"}) {
        const auto value = args.value(QLatin1String(name));
        if (!value.isUndefined() && !value.isBool())
            return {false, {}, CommandError::kInvalidArguments, QString("%1 must be a boolean").arg(QLatin1String(name))};
    }

    const float oldPan = bus->pan;
    const auto locator = PlayablePropertyAuthoringV1::definitionLocator(*busItem);
    auto snapshot = [&](const QString& propertyName)
        -> std::optional<PlayablePropertyStateV1> {
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
        if (!locator || !field) return std::nullopt;
        return PlayablePropertyAuthoringV1::readProperty(
            *busItem, *locator, field->id, std::nullopt);
    };
    const auto oldVolume = hasVolume ? snapshot(QStringLiteral("volume")) : std::nullopt;
    const auto oldPitch = hasPitch ? snapshot(QStringLiteral("pitch")) : std::nullopt;
    const auto oldObv = hasObv
        ? snapshot(QStringLiteral("outputBusVolume")) : std::nullopt;
    if ((hasVolume && !oldVolume) || (hasPitch && !oldPitch) || (hasObv && !oldObv))
        return {false, {}, CommandError::kInvalidState, "Cannot capture the bus properties before editing"};
    const bool oldMute = pm.auditionOverlay().isMuted(busItem->runtimeId());
    const bool oldSolo = pm.auditionOverlay().isSoloed(busItem->runtimeId());

    const float newVolume = hasVolume ? static_cast<float>(args["volume"].toDouble()) : 0.0f;
    const float newPitch = hasPitch ? static_cast<float>(args["pitch"].toDouble()) : 0.0f;
    const float newPan = hasPan ? static_cast<float>(args["pan"].toDouble()) : oldPan;
    const float newObv = hasObv ? static_cast<float>(args["outputBusVolume"].toDouble()) : 0.0f;

    ActionResult r;
    r.success = true;
    r.data = objectIdentity(pm.currentProject(), busItem);
    r.data.insert(QStringLiteral("message"), QStringLiteral("Properties updated"));

    const bool newMute = hasMute ? args["mute"].toBool() : oldMute;
    const bool newSolo = hasSolo ? args["solo"].toBool() : oldSolo;
    int changedCount = (hasVolume ? 1 : 0) + (hasPitch ? 1 : 0)
        + (hasPan ? 1 : 0) + (hasObv ? 1 : 0)
        + (hasMute ? 1 : 0) + (hasSolo ? 1 : 0);
    QString propKey;
    if (changedCount == 1) {
        if (hasVolume) propKey = "volume";
        else if (hasPitch) propKey = "pitch";
        else if (hasPan) propKey = "pan";
        else if (hasObv) propKey = "outputBusVolume";
        else if (hasMute) propKey = "mute";
        else if (hasSolo) propKey = "solo";
    }

    const QUuid busGuid = busItem->guid();
    auto restorePlayable = [busGuid](const QString& propertyName,
                                     const std::optional<PlayablePropertyStateV1>& state) {
        ProjectItem* item = ProjectManager::instance().findItemByGuid(busGuid);
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(propertyName);
        const auto locator = item
            ? PlayablePropertyAuthoringV1::definitionLocator(*item) : std::nullopt;
        if (!item || !field || !locator || !state) return false;
        return PlayablePropertyAuthoringV1::restoreProperty(
            *item, *locator, field->id, *state, std::nullopt);
    };

    auto undoFn = [busGuid,
                   hasVolume, hasPitch, hasPan, hasObv, hasMute, hasSolo,
                   oldVolume, oldPitch, oldPan, oldObv, oldMute, oldSolo,
                   restorePlayable]() {
        auto& pmm = ProjectManager::instance();
        auto live = [&](const QString& propertyName) {
            if (ProjectItem* item = pmm.findItemByGuid(busGuid)) {
                pmm.pushBusPropertyLive(item, propertyName);
                pmm.notifyBusChanged(item->guid(), propertyName);
            }
        };
        if (hasVolume) {
            if (!restorePlayable(QStringLiteral("volume"), oldVolume))
                pmm.setBusVolumeInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("volume"));
        }
        if (hasPitch) {
            if (!restorePlayable(QStringLiteral("pitch"), oldPitch))
                pmm.setBusPitchInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("pitch"));
        }
        if (hasPan) pmm.setBusPanInternal(busGuid, oldPan);
        if (hasObv) {
            if (!restorePlayable(QStringLiteral("outputBusVolume"), oldObv))
                pmm.setBusOutputBusVolumeInternal(busGuid, 0.0f);
            else
                live(QStringLiteral("outputBusVolume"));
        }
        if (hasMute) pmm.setBusMuteInternal(busGuid, oldMute);
        if (hasSolo) pmm.setBusSoloInternal(busGuid, oldSolo);
    };
    auto redoFn = [busGuid,
                   hasVolume, hasPitch, hasPan, hasObv, hasMute, hasSolo,
                   newVolume, newPitch, newPan, newObv, newMute, newSolo]() {
        auto& pmm = ProjectManager::instance();
        if (hasVolume) pmm.setBusVolumeInternal(busGuid, newVolume);
        if (hasPitch) pmm.setBusPitchInternal(busGuid, newPitch);
        if (hasPan) pmm.setBusPanInternal(busGuid, newPan);
        if (hasObv) pmm.setBusOutputBusVolumeInternal(busGuid, newObv);
        if (hasMute) pmm.setBusMuteInternal(busGuid, newMute);
        if (hasSolo) pmm.setBusSoloInternal(busGuid, newSolo);
    };

    const bool applied = (!hasVolume || pm.setBusVolumeInternal(busGuid, newVolume, originator))
        && (!hasPitch || pm.setBusPitchInternal(busGuid, newPitch, originator))
        && (!hasPan || pm.setBusPanInternal(busGuid, newPan, originator))
        && (!hasMute || pm.setBusMuteInternal(busGuid, newMute, originator))
        && (!hasSolo || pm.setBusSoloInternal(busGuid, newSolo, originator))
        && (!hasObv || pm.setBusOutputBusVolumeInternal(busGuid, newObv, originator));
    if (!applied) {
        undoFn();
        if (hasMute) pm.setBusMuteInternal(busGuid, oldMute, originator);
        if (hasSolo) pm.setBusSoloInternal(busGuid, oldSolo, originator);
        return {false, {}, CommandError::kSetPropertyFailed, "Bus property update failed; previous values were restored"};
    }
    if (changedCount == 0) return r;

    r.undoFn = std::move(undoFn);
    r.redoFn = std::move(redoFn);
    r.undoText = changedCount == 1
        ? QObject::tr("Set Bus %1").arg(propKey)
        : QObject::tr("Set Bus Properties");
    r.authoringWriteSet = QSet<QUuid>{busGuid};
    return r;
}

void registerMixerActions(ActionManager& mgr,
                          AudioEngine* engine,
                          ProjectManager* projectManager,
                          MainWindow* mainWindow)
{

    {
        ActionDef def;
        def.id = "set_bus_mute";
        def.displayName = "Set Bus Mute";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* busItem = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), busItem);
            if (!busResolved.success) return busResolved;
            if (!args["mute"].isBool())
                return {false, {}, CommandError::kInvalidArguments, "mute is required and must be a boolean"};
            bool mute = args["mute"].toBool();
            const QUuid busGuid = busItem->guid();

            if (!ProjectManager::instance().setBusMuteInternal(busGuid, mute))
                return {false, {}, CommandError::kSetPropertyFailed, "Failed to write bus mute"};

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(ProjectManager::instance().currentProject(), busItem);
            data.insert(QStringLiteral("mute"), mute);
            data.insert(QStringLiteral("success"), true);
            r.data = data;
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_solo";
        def.displayName = "Set Bus Solo";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* busItem = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), busItem);
            if (!busResolved.success) return busResolved;
            if (!args["solo"].isBool())
                return {false, {}, CommandError::kInvalidArguments, "solo is required and must be a boolean"};
            bool solo = args["solo"].toBool();
            const QUuid busGuid = busItem->guid();

            if (!ProjectManager::instance().setBusSoloInternal(busGuid, solo))
                return {false, {}, CommandError::kSetPropertyFailed, "Failed to write bus solo"};

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(ProjectManager::instance().currentProject(), busItem);
            data.insert(QStringLiteral("solo"), solo);
            data.insert(QStringLiteral("success"), true);
            r.data = data;
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "create_bus";
        def.displayName = "Create Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};

            QString name = args["name"].toString("New Bus");
            const auto requested = readCreateGuid(pm.currentProject(), args.value(QStringLiteral("id")));
            if (!requested.code.isEmpty())
                return {false, {}, requested.code, requested.message};
            ProjectItem* parent = nullptr;
            if (args.contains(QStringLiteral("parent_id"))) {
                const auto parentResult = resolveBus(args.value(QStringLiteral("parent_id")), parent);
                if (!parentResult.success)
                    return parentResult;
            } else {
                parent = pm.getMasterBusItem();
            }
            if (!parent)
                return {false, {}, CommandError::kCreateFailed, "Parent bus was not found"};

            NameValidator::Result vr;
            if (!NameValidator::validateItemName(name, ProjectItem::Type::Bus, &vr))
                return {false, {}, CommandError::kInvalidName, NameValidator::resultMessage(vr)};

            ProjectItem* busItem = pm.createItem(parent, name, ProjectItem::Type::Bus, {}, {}, nullptr,
                                                 VariableKind::Smooth, requested.present ? requested.guid : QUuid{});
            if (!busItem)
                return {false, {}, CommandError::kCreateFailed,
                        QString("Failed to create bus '%1'").arg(name)};

            QJsonObject data = objectIdentity(pm.currentProject(), busItem);
            data.insert(QStringLiteral("success"), true);
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "delete_bus";
        def.displayName = "Delete Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};

            ProjectItem* busItem = nullptr;
            const auto resolved = resolveBus(args.value(QStringLiteral("bus_id")), busItem);
            if (!resolved.success)
                return resolved;
            QJsonObject data = objectIdentity(pm.currentProject(), busItem);
            data.insert(QStringLiteral("message"), QStringLiteral("Bus deleted"));
            if (!pm.deleteItem(busItem))
                return {false, {}, CommandError::kDeleteFailed, "Failed to delete bus"};
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "move_bus";
        def.displayName = "Move Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};

            ProjectItem* busItem = nullptr;
            const auto resolved = resolveBus(args.value(QStringLiteral("bus_id")), busItem);
            if (!resolved.success)
                return resolved;
            ProjectItem* newParent = nullptr;
            const auto parentResult = resolveBus(args.value(QStringLiteral("parent_id")), newParent);
            if (!parentResult.success)
                return parentResult;

            if (!pm.moveItem(busItem, newParent))
                return {false, {}, CommandError::kMoveFailed, "Failed to move bus"};

            QJsonObject data = objectIdentity(pm.currentProject(), busItem);
            data.insert(QStringLiteral("parent"), objectIdentity(pm.currentProject(), newParent));
            return {true, data};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "rename_bus";
        def.displayName = "Rename Bus";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};

            QString newName = args["new_name"].toString();
            ProjectItem* busItem = nullptr;
            const auto resolved = resolveBus(args.value(QStringLiteral("bus_id")), busItem);
            if (!resolved.success)
                return resolved;

            NameValidator::Result vr;
            if (!NameValidator::validateItemName(newName, ProjectItem::Type::Bus, &vr))
                return {false, {}, CommandError::kInvalidName, NameValidator::resultMessage(vr)};

            const QString oldName = busItem->name();
            if (!pm.renameItem(busItem, newName))
                return {false, {}, CommandError::kRenameFailed,
                        QString("Failed to rename bus '%1' to '%2'").arg(oldName, newName)};

            QJsonObject data = objectIdentity(pm.currentProject(), busItem);
            data.insert(QStringLiteral("old_name"), oldName);
            return {true, data};
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_send";
        def.displayName = "Set Send";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveObject(
                ProjectManager::instance().currentProject(), args.value(QStringLiteral("id")).toString());
            if (!selected.item) return {false, {}, selected.code, selected.message};
            const QString srcBusName = selected.item->name();
            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, CommandError::kInvalidArguments, QString("Send source '%1' has no MixNode").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, CommandError::kFieldGroupCommandRequired,
                        "Use field group commands to edit Send"};

            ProjectItem* targetBusItem = nullptr;
            const auto targetResolved = resolveBus(args.value(QStringLiteral("bus_id")), targetBusItem);
            if (!targetResolved.success)
                return targetResolved;
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, CommandError::kInvalidArguments, "Invalid send type or duckTarget"};
            auto& pm = ProjectManager::instance();
            if (srcBusItem->guid() == targetBusItem->guid())
                return {false, {}, CommandError::kInvalidArguments, "id and bus_id cannot be the same bus"};

            const auto level = readSendLevel(args);
            if (!level)
                return {false, {}, CommandError::kInvalidArguments, "level must be a finite, non-negative linear gain"};
            const auto before = captureBusSendState(*srcBusItem);
            if (!before)
                return {false, {}, CommandError::kInvalidSendState, "Unable to read Send configuration"};

            if (!pm.upsertSendInternal(srcBusItem->guid(), targetBusItem->guid(), *level, type, duckTarget))
                return {false, {}, CommandError::kSendRejected,
                        QString("Send %1 -> %2 rejected: invalid volume, target, output conflict, or routing cycle")
                            .arg(srcBusName, targetBusItem->name())};

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(pm.currentProject(), srcBusItem);
            data.insert(QStringLiteral("target"), objectIdentity(pm.currentProject(), targetBusItem));
            data.insert(QStringLiteral("type"), sendTypeName(type));
            data.insert(QStringLiteral("duckTarget"), duckTarget);
            data.insert(QStringLiteral("level"), *level);
            r.data = data;
            r.undoFn = [state = *before]() { restoreSendState(state); };
            r.redoFn = [state = *captureBusSendState(*srcBusItem)]() { restoreSendState(state); };
            r.undoText = QObject::tr("Add Send");
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "remove_send";
        def.displayName = "Remove Send";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveObject(
                ProjectManager::instance().currentProject(), args.value(QStringLiteral("id")).toString());
            if (!selected.item) return {false, {}, selected.code, selected.message};
            const QString srcBusName = selected.item->name();
            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, CommandError::kInvalidArguments, QString("Send source '%1' has no MixNode").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, CommandError::kFieldGroupCommandRequired,
                        "Use field group commands to edit Send"};

            ProjectItem* targetBusItem = nullptr;
            const auto targetResolved = resolveBus(args.value(QStringLiteral("bus_id")), targetBusItem);
            if (!targetResolved.success)
                return targetResolved;
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, CommandError::kInvalidArguments, "Invalid send type or duckTarget"};

            auto& pm = ProjectManager::instance();
            const QUuid targetBusGuid = targetBusItem->guid();
            const auto before = captureBusSendState(*srcBusItem);
            if (!before)
                return {false, {}, CommandError::kInvalidSendState, "Unable to read Send configuration"};
            if (!findBusRoute(*before, targetBusGuid, type, duckTarget))
                return {false, {}, CommandError::kSendNotFound,
                        QString("Send %1 -> %2 not found").arg(srcBusName, targetBusItem->name())};
            if (!pm.removeSendInternal(srcBusItem->guid(), targetBusGuid, type, duckTarget))
                return {false, {}, CommandError::kSendRejected, "Unable to remove Send"};

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(pm.currentProject(), srcBusItem);
            data.insert(QStringLiteral("target"), objectIdentity(pm.currentProject(), targetBusItem));
            data.insert(QStringLiteral("type"), sendTypeName(type));
            data.insert(QStringLiteral("duckTarget"), duckTarget);
            data.insert(QStringLiteral("removed"), true);
            r.data = data;
            r.undoFn = [state = *before]() { restoreSendState(state); };
            r.redoFn = [state = *captureBusSendState(*srcBusItem)]() { restoreSendState(state); };
            r.undoText = QObject::tr("Remove Send");
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_send_level";
        def.displayName = "Set Send Level";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            const auto selected = resolveObject(
                ProjectManager::instance().currentProject(), args.value(QStringLiteral("id")).toString());
            if (!selected.item) return {false, {}, selected.code, selected.message};
            const QString srcBusName = selected.item->name();
            auto* srcBusItem = selected.item;
            if (!srcBusItem->comp<VMixNode>())
                return {false, {}, CommandError::kInvalidArguments, QString("Send source '%1' has no MixNode").arg(srcBusName)};
            if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(srcBusItem->type))
                return {false, {}, CommandError::kFieldGroupCommandRequired,
                        "Use field group commands to edit Send"};

            ProjectItem* targetBusItem = nullptr;
            const auto targetResolved = resolveBus(args.value(QStringLiteral("bus_id")), targetBusItem);
            if (!targetResolved.success)
                return targetResolved;
            SendType type;
            bool duckTarget;
            if (!readSendRoute(args, type, duckTarget))
                return {false, {}, CommandError::kInvalidArguments, "Invalid send type or duckTarget"};
            const auto level = readSendLevel(args);
            if (!level)
                return {false, {}, CommandError::kInvalidArguments, "level must be a finite, non-negative linear gain"};

            auto& pm = ProjectManager::instance();
            const QUuid targetBusGuid = targetBusItem->guid();
            const auto state = captureBusSendState(*srcBusItem);
            const auto route = state
                ? findBusRoute(*state, targetBusGuid, type, duckTarget) : std::nullopt;
            if (!route)
                return {false, {}, CommandError::kSendNotFound,
                        QString("Send %1 -> %2 not found").arg(srcBusName, targetBusItem->name())};
            const float oldLevel = VMixNode::dbToLinear(route->sendLevelDb);

            const QUuid srcBusGuid = srcBusItem->guid();
            if (!pm.upsertSendInternal(srcBusGuid, targetBusGuid, *level, type, duckTarget))
                return {false, {}, CommandError::kSendRejected, "Unable to update Send"};

            UndoRedoManager::instance().push(
                new BusPropertyChangeCommand(srcBusGuid,
                    QString("sendLevel_%1_%2_%3").arg(targetBusGuid.toString(QUuid::WithoutBraces))
                        .arg(sendTypeName(type)).arg(duckTarget),
                    static_cast<double>(oldLevel), static_cast<double>(*level),
                    [targetBusGuid, type, duckTarget](const QUuid& bGuid, const QVariant& val) {
                        float lvl = val.toFloat();
                        ProjectManager::instance().upsertSendInternal(bGuid, targetBusGuid, lvl, type, duckTarget);
                    },
                    QObject::tr("Set Send Level")));

            ActionResult r;
            r.success = true;
            QJsonObject data = objectIdentity(pm.currentProject(), srcBusItem);
            data.insert(QStringLiteral("target"), objectIdentity(pm.currentProject(), targetBusItem));
            data.insert(QStringLiteral("type"), sendTypeName(type));
            data.insert(QStringLiteral("duckTarget"), duckTarget);
            data.insert(QStringLiteral("level"), *level);
            r.data = data;
            r.authoringWriteSet = QSet<QUuid>{srcBusItem->guid()};
            return r;
        };
        mgr.registerAction(def);
    }


    {
        ActionDef def;
        def.id = "set_bus_properties";
        def.displayName = "Set Bus Properties";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            return applyBusPropertiesArgs(args, ActionManager::instance().executeOriginator());
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_pitch";
        def.displayName = "Set Bus Pitch";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            const QJsonValue centsValue = args.value("cents");
            const float cents = static_cast<float>(centsValue.toDouble());
            if (!centsValue.isDouble() || !std::isfinite(cents))
                return {false, {}, CommandError::kInvalidArguments,
                        "cents is required and must be a finite number"};
            ProjectItem* busItem = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), busItem);
            if (!busResolved.success) return busResolved;
            QJsonObject busArgs;
            busArgs.insert("bus_id", busItem->guid().toString(QUuid::WithoutBraces));
            busArgs.insert("pitch", cents);
            ActionResult r = applyBusPropertiesArgs(
                busArgs, ActionManager::instance().executeOriginator());
            if (r.success) {
                QJsonObject data = objectIdentity(pm.currentProject(), busItem);
                data.insert(QStringLiteral("cents"), cents);
                r.data = data;
            }
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_bus_volume_db";
        def.displayName = "Set Bus Volume (dB)";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            auto& pm = ProjectManager::instance();
            if (!pm.currentProject())
                return {false, {}, CommandError::kNoProjectOpen, "No project open"};
            ProjectItem* busItem = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), busItem);
            if (!busResolved.success) return busResolved;
            const auto dbValue = args.value("db");
            const float db = static_cast<float>(dbValue.toDouble());
            if (!dbValue.isDouble() || !std::isfinite(db))
                return {false, {}, CommandError::kInvalidArguments, "db is required and must be a finite number"};
            ActionResult r = applyBusPropertiesArgs(
                {{"bus_id", busItem->guid().toString(QUuid::WithoutBraces)}, {"volume", db}},
                ActionManager::instance().executeOriginator());
            if (!r.success) return r;
            QJsonObject data = objectIdentity(pm.currentProject(), busItem);
            data.insert(QStringLiteral("bus_volume_db"), busItem->comp<VMixNode>()->volume);
            r.data = data;
            return r;
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_send_filter";
        def.displayName = "Set Send Filter";
        def.category = "mixer";
        def.paramSchema = QJsonObject{{"id", "string"}, {"slot", "int"}, {"lpf_hz", "float"}, {"hpf_hz", "float"}};
        def.undoable = false;
        def.handler = [](const QJsonObject& args) -> ActionResult {
            ProjectItem* busItem = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), busItem);
            if (!busResolved.success) return busResolved;
            if (!args.contains("slot"))
                return {false, {}, CommandError::kInvalidArguments, "slot (0-3) is required"};

            const int32_t slot = args.value("slot").toInt(-1);
            if (slot < 0 || slot > 3)
                return {false, {}, CommandError::kInvalidArguments, "slot must be 0-3"};

            for (const auto& field : {"lpf_hz", "hpf_hz"}) {
                const QJsonValue value = args.value(QLatin1String(field));
                if (!value.isUndefined() && (!value.isDouble()
                    || !std::isfinite(value.toDouble()) || value.toDouble() <= 0.0))
                    return {false, {}, CommandError::kInvalidArguments,
                        QString("%1 must be a positive finite number").arg(QLatin1String(field))};
            }
            return {false, {}, CommandError::kPropertyNotSupported,
                    QString("Send Filter on Bus '%1' (%2), slot %3 is not supported")
                        .arg(busItem->name(),
                             busItem->guid().toString(QUuid::WithoutBraces))
                        .arg(slot)};
        };
        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "select_bus";
        def.requiresDesktop = true;
        def.displayName = "Select Bus";
        def.category = "mixer";
        def.paramSchema = desktopCommandInputSchema(def.id);
        def.undoable = false;

        mgr.registerAction(def);
    }

    {
        ActionDef def;
        def.id = "set_output_bus_gain";
        def.displayName = "Set Output Bus Gain";
        def.category = "mixer";
        def.paramSchema = commandInputSchema(def.id);
        def.undoable = true;
        def.handler = [projectManager](const QJsonObject& args) -> ActionResult {
            for (auto it = args.begin(); it != args.end(); ++it)
                if (it.key() != QLatin1String("id") && it.key() != QLatin1String("db"))
                    return {false, {}, CommandError::kInvalidArguments, QString("Unknown parameter: %1").arg(it.key())};
            if (!projectManager || !projectManager->isProjectOpen())
                return {false, {}, CommandError::kNoProjectOpen, "No project is currently open"};

            const auto volumeValue = args.value("db");
            const float volume = static_cast<float>(volumeValue.toDouble());
            if (!volumeValue.isDouble() || !std::isfinite(volume))
                return {false, {}, CommandError::kInvalidArguments, "db is required and must be a finite number"};

            ProjectData* project = projectManager->currentProject();
            ProjectItem* item = nullptr;
            const auto busResolved = resolveBus(args.value(QStringLiteral("id")), item);
            if (!busResolved.success) return busResolved;
            auto* mcomp = item->comp<VMixNode>();
            if (!mcomp)
                return {false, {}, CommandError::kNoAudioComponent, "Item has no VMixNode"};

            ActionResult r = applyBusPropertiesArgs(
                {{"bus_id", item->guid().toString(QUuid::WithoutBraces)}, {"outputBusVolume", volume}},
                ActionManager::instance().executeOriginator());
            if (!r.success) return r;

            QJsonObject result = objectIdentity(project, item);
            result["db"] = mcomp->outputBusVolume;
            r.data = result;
            return r;
        };
        mgr.registerAction(def);
    }
}


}
