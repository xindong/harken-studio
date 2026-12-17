
#include "BlueprintConnectCommand.h"

#include "../../Core/Components/VAudio.h"
#include "../../Core/Components/VMixNode.h"
#include "../../Core/Components/VBus.h"
#include "../../Core/ObjectRegistry.h"
#include "../../Core/PlayablePropertyAuthoringV1.h"
#include "../../Core/ProjectManager.h"
#include "../../Core/ProjectTypes.h"

#include <QObject>
#include <QtEndian>

#include <algorithm>

namespace harken::studio {

namespace {

void emitChanged(ProjectItem* item, const QString& propName)
{
    if (!item) return;
    if (auto* project = ProjectManager::instance().currentProject())
        project->registry().touch(item->guid());
    emit ProjectManager::instance().itemPropertyChanged(item, propName);
}

harken::studio::project_schema::AuthoringGuid authoringGuid(const QUuid& guid)
{
    const auto bytes = guid.toRfc4122();
    return {qFromBigEndian<quint64>(bytes.constData()),
            qFromBigEndian<quint64>(bytes.constData() + 8)};
}

FieldGroupEditResult prepareRouteEdit(ProjectItem& item, const QUuid& targetBusGuid)
{
    FieldGroupEditRequest request;
    request.definition = item.guid();
    request.group = FieldGroupId::Output;
    request.scopes.shared = true;
    request.expectedBefore = item.fieldGroups;
    harken::studio::project_schema::AuthoringGuid target{};
    if (!targetBusGuid.isNull()) {
        const auto* bus = ProjectManager::instance().findBusItem(targetBusGuid);
        if (!bus) {
            FieldGroupEditResult result;
            result.diagnostics.push_back({FieldGroupEditDiagnosticCode::InvalidReference,
                                          QStringLiteral("Target Bus does not exist")});
            return result;
        }
        target = authoringGuid(bus->guid());
    }
    request.operation = SetFieldGroupField{
        harkenplayableproperties::PlayablePropertyIdV1::OutputBusRef, target};
    return prepareFieldGroupEdit(*ProjectManager::instance().currentProject(), request);
}

FieldGroupEditResult prepareSendEdit(ProjectItem& item, const QUuid& targetBusGuid, bool connect,
                                     SendType type, bool duckTarget)
{
    const auto* bus = ProjectManager::instance().findBusItem(targetBusGuid);
    if (!bus) {
        FieldGroupEditResult result;
        result.diagnostics.push_back({FieldGroupEditDiagnosticCode::InvalidReference,
                                      QStringLiteral("Target Bus does not exist")});
        return result;
    }
    const auto target = authoringGuid(bus->guid());
    const auto edit = [&](auto rows) {
        using Row = typename decltype(rows)::value_type;
        const auto existing = std::find_if(rows.begin(), rows.end(), [&](const Row& row) {
            if constexpr (requires { row.duckTarget; }) return row.targetBusID == target && row.duckTarget == duckTarget;
            else return row.targetBusID == target;
        });
        if (connect && existing == rows.end()) {
            Row row;
            row.id = authoringGuid(QUuid::createUuid());
            row.targetBusID = target;
            if constexpr (requires { row.duckTarget; }) row.duckTarget = duckTarget;
            rows.push_back(std::move(row));
        } else if (!connect && existing != rows.end()) {
            rows.erase(existing);
        }
        return rows;
    };
    FieldGroupEditRequest request;
    request.definition = item.guid();
    request.scopes.shared = true;
    request.expectedBefore = item.fieldGroups;
    if (type == SendType::Sidechain) {
        auto sidechains = item.fieldGroups.sidechain.shared.localHistory.value_or(SidechainFieldGroup{});
        sidechains.sidechains = edit(std::move(sidechains.sidechains));
        request.group = FieldGroupId::Sidechain;
        request.operation = ReplaceFieldGroupSidechains{std::move(sidechains)};
    } else {
        auto sends = item.fieldGroups.send.shared.localHistory.value_or(SendFieldGroup{});
        sends.sends = edit(std::move(sends.sends));
        request.group = FieldGroupId::Send;
        request.operation = ReplaceFieldGroupSends{std::move(sends)};
    }
    return prepareFieldGroupEdit(*ProjectManager::instance().currentProject(), request);
}

QString groupEditError(const FieldGroupEditResult& edit)
{
    if (edit.ok()) return edit.changed ? QString{} : QStringLiteral("duplicate");
    for (const auto& diagnostic : edit.diagnostics)
        if (diagnostic.code == FieldGroupEditDiagnosticCode::ReadOnly)
            return QStringLiteral("field_group_read_only");
    return QStringLiteral("output_rejected");
}

bool restoreGroupEdit(ProjectItem* item, const QUuid& definition,
                      const FieldGroupEditResult& edit, bool forward)
{
    if (!item || item->guid() != definition || !edit.ok() || !edit.before) return false;
    if (!ProjectManager::instance().restoreFieldGroupsInternal(
            item, forward ? *edit.after : *edit.before,
            forward ? edit.before : edit.after))
        return false;
    if (auto* project = ProjectManager::instance().currentProject())
        project->registry().touch(item->guid());
    return true;
}

bool restoreSendState(const std::optional<BusSendState>& state)
{
    if (!state) return false;
    auto& manager = ProjectManager::instance();
    auto* item = manager.findItemByGuid(state->bus);
    if (!item || !restoreBusSendState(*item, *state)) return false;
    item->markDirty();
    if (auto* project = manager.currentProject())
        project->registry().touch(item->guid());
    ProjectManager::syncPlayablePropertyToRuntime(item, static_cast<uint8_t>(
        harkenplayableproperties::PlayablePropertyIdV1::Sends));
    emit manager.busChanged(item->guid(), QStringLiteral("send"));
    return true;
}

}

BlueprintConnectCommand::BlueprintConnectCommand(const QUuid& fromItemGuid,
                                                 const QUuid& toGuid,
                                                 Effective effectiveType,
                                                 harken::studio::UndoCommand* parent)
    : harken::studio::UndoCommand(QObject::tr("Blueprint Connect"), parent)
    , fromItemGuid_(fromItemGuid)
    , toGuid_(toGuid)
    , effective_(effectiveType)
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (!item) return;

    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        groupDefinition_ = item->guid();
        groupEdit_ = effective_ == Effective::Containment
            ? FieldGroupEditResult{} : prepareRouteEdit(*item, toGuid_);
        if (!groupEdit_->ok() || !groupEdit_->changed) setObsolete(true);
        return;
    }

    const auto* mc = item->comp<VMixNode>();
    oldOutputBusGuid_ = mc ? mc->outputBusGuid : QUuid();
    const auto* ac = item->comp<VAudio>();
    oldOverrideBits_ = ac ? ac->overrideBits : 0;
    oldOutputBusOverride_ = item->outputBusOverride;
    oldParentRaw_    = item->parent();
}

void BlueprintConnectCommand::redo()
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (groupEdit_) {
        if (!restoreGroupEdit(item, groupDefinition_, *groupEdit_, true)) setObsolete(true);
        return;
    }
    if (!item) return;

    if (firstRedo_) {
        firstRedo_ = false;
    }

    switch (effective_) {
        case Effective::Containment:
            item->compOrCreate<VMixNode>()->outputBusGuid = QUuid();
            item->setOutputBusOverride(false);
            emitChanged(item, QStringLiteral("outputBus"));
            break;

        case Effective::BusRoute:
            item->compOrCreate<VMixNode>()->outputBusGuid = toGuid_;
            item->setOutputBusOverride(false);
            emitChanged(item, QStringLiteral("outputBus"));
            break;

        case Effective::Override:
            item->compOrCreate<VMixNode>()->outputBusGuid = toGuid_;
            item->setOutputBusOverride(true);
            emitChanged(item, QStringLiteral("outputBus"));
            break;
    }
}

void BlueprintConnectCommand::undo()
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (groupEdit_) {
        if (!restoreGroupEdit(item, groupDefinition_, *groupEdit_, false)) setObsolete(true);
        return;
    }
    if (!item) return;

    item->compOrCreate<VMixNode>()->outputBusGuid = oldOutputBusGuid_;
    if (auto* ac = item->comp<VAudio>()) ac->overrideBits = oldOverrideBits_;
    item->outputBusOverride = oldOutputBusOverride_;
    emitChanged(item, QStringLiteral("outputBus"));
}

QString BlueprintConnectCommand::error() const
{
    return groupEdit_ ? groupEditError(*groupEdit_) : QString{};
}

BlueprintDisconnectCommand::BlueprintDisconnectCommand(const QUuid& fromItemGuid,
                                                       const QUuid& toGuid,
                                                       Kind kind,
                                                       harken::studio::UndoCommand* parent)
    : harken::studio::UndoCommand(QObject::tr("Blueprint Disconnect"), parent)
    , fromItemGuid_(fromItemGuid)
    , toGuid_(toGuid)
    , kind_(kind)
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (!item) return;

    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        groupDefinition_ = item->guid();
        groupEdit_ = kind_ == Kind::Containment
            ? FieldGroupEditResult{} : prepareRouteEdit(*item, QUuid());
        if (groupEdit_->ok()) {
            const auto* bus = ProjectManager::instance().findBusItem(toGuid_);
            const auto& output = groupEdit_->before->output.shared.localHistory;
            if (!bus || !output || output->outputBusRef != authoringGuid(bus->guid())) {
                groupEdit_->after.reset();
                groupEdit_->diagnostics.push_back({FieldGroupEditDiagnosticCode::StaleState,
                    QStringLiteral("Output no longer targets this Bus")});
            }
        }
        if (!groupEdit_->ok() || !groupEdit_->changed) setObsolete(true);
        return;
    }

    oldParentRaw_    = item->parent();
    const auto* mc = item->comp<VMixNode>();
    oldOutputBusGuid_ = mc ? mc->outputBusGuid : QUuid();
    const auto* ac = item->comp<VAudio>();
    oldOverrideBits_ = ac ? ac->overrideBits : 0;
    oldOutputBusOverride_ = item->outputBusOverride;
}

void BlueprintDisconnectCommand::redo()
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (groupEdit_) {
        if (!restoreGroupEdit(item, groupDefinition_, *groupEdit_, true)) setObsolete(true);
        return;
    }
    if (!item) return;

    if (firstRedo_) {
        firstRedo_ = false;
    }

    switch (kind_) {
        case Kind::Containment:
            break;
        case Kind::BusRoute:
        case Kind::Override:
            item->compOrCreate<VMixNode>()->outputBusGuid = QUuid();
            item->setOutputBusOverride(false);
            emitChanged(item, QStringLiteral("outputBus"));
            break;
    }
}

void BlueprintDisconnectCommand::undo()
{
    auto* item = ProjectManager::instance().findItemByGuid(fromItemGuid_);
    if (groupEdit_) {
        if (!restoreGroupEdit(item, groupDefinition_, *groupEdit_, false)) setObsolete(true);
        return;
    }
    if (!item) return;

    item->compOrCreate<VMixNode>()->outputBusGuid = oldOutputBusGuid_;
    if (auto* ac = item->comp<VAudio>()) ac->overrideBits = oldOverrideBits_;
    item->outputBusOverride = oldOutputBusOverride_;
    emitChanged(item, QStringLiteral("outputBus"));
}

QString BlueprintDisconnectCommand::error() const
{
    return groupEdit_ ? groupEditError(*groupEdit_) : QString{};
}

BlueprintOverrideToggleCommand::BlueprintOverrideToggleCommand(const QUuid& itemGuid,
                                                               bool newOverride,
                                                               const QUuid& autoRouteToBusGuid,
                                                               harken::studio::UndoCommand* parent)
    : harken::studio::UndoCommand(QObject::tr("Blueprint Override Toggle"), parent)
    , itemGuid_(itemGuid)
    , newOverride_(newOverride)
    , autoRouteToBusGuid_(autoRouteToBusGuid)
{
    auto* item = ProjectManager::instance().findItemByGuid(itemGuid_);
    if (!item) return;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        setObsolete(true);
        return;
    }
    const auto* mc = item->comp<VMixNode>();
    oldOutputBusGuid_ = mc ? mc->outputBusGuid : QUuid();
    const auto* ac = item->comp<VAudio>();
    oldOverrideBits_ = ac ? ac->overrideBits : 0;
    oldOutputBusOverride_ = item->outputBusOverride;
}

void BlueprintOverrideToggleCommand::redo()
{
    auto* item = ProjectManager::instance().findItemByGuid(itemGuid_);
    if (!item) return;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        setObsolete(true);
        return;
    }

    if (firstRedo_) firstRedo_ = false;

    item->setOutputBusOverride(newOverride_);
    const auto* mc = item->comp<VMixNode>();
    if (newOverride_ && (!mc || mc->outputBusGuid.isNull()) && !autoRouteToBusGuid_.isNull()) {
        item->compOrCreate<VMixNode>()->outputBusGuid = autoRouteToBusGuid_;
    }
    emitChanged(item, QStringLiteral("outputBus"));
}

void BlueprintOverrideToggleCommand::undo()
{
    auto* item = ProjectManager::instance().findItemByGuid(itemGuid_);
    if (!item) return;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        setObsolete(true);
        return;
    }

    item->compOrCreate<VMixNode>()->outputBusGuid = oldOutputBusGuid_;
    if (auto* ac = item->comp<VAudio>()) ac->overrideBits = oldOverrideBits_;
    item->outputBusOverride = oldOutputBusOverride_;
    emitChanged(item, QStringLiteral("outputBus"));
}

BlueprintSendConnectCommand::BlueprintSendConnectCommand(const QUuid& fromBusGuid,
                                                         const QUuid& targetBusGuid,
                                                         SendType type, bool duckTarget,
                                                         harken::studio::UndoCommand* parent)
    : harken::studio::UndoCommand(QObject::tr("Blueprint Send Connect"), parent)
    , fromBusGuid_(fromBusGuid)
    , targetBusGuid_(targetBusGuid)
    , type_(type)
    , duckTarget_(duckTarget)
{
    auto* item = ProjectManager::instance().findItemByGuid(fromBusGuid_);
    if (item && PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        groupDefinition_ = item->guid();
        groupEdit_ = prepareSendEdit(*item, targetBusGuid_, true, type_, duckTarget_);
        if (!groupEdit_->ok() || !groupEdit_->changed) setObsolete(true);
        return;
    }
    if (item) before_ = captureBusSendState(*item);
    if (!before_) setObsolete(true);
}

void BlueprintSendConnectCommand::redo()
{
    if (groupEdit_) {
        if (!restoreGroupEdit(ProjectManager::instance().findItemByGuid(fromBusGuid_), groupDefinition_, *groupEdit_, true))
            setObsolete(true);
        return;
    }
    if (!firstRedo_) {
        if (!restoreSendState(after_)) setObsolete(true);
        return;
    }
    firstRedo_ = false;
    if (!before_ || !ProjectManager::instance().upsertSendInternal(
            fromBusGuid_, targetBusGuid_, 1.0f, type_, duckTarget_)) {
        setObsolete(true);
        return;
    }
    if (auto* item = ProjectManager::instance().findItemByGuid(fromBusGuid_)) {
        if (auto* project = ProjectManager::instance().currentProject())
            project->registry().touch(item->guid());
        after_ = captureBusSendState(*item);
    }
}

void BlueprintSendConnectCommand::undo()
{
    if (groupEdit_) {
        if (!restoreGroupEdit(ProjectManager::instance().findItemByGuid(fromBusGuid_), groupDefinition_, *groupEdit_, false))
            setObsolete(true);
        return;
    }
    if (!restoreSendState(before_)) setObsolete(true);
}

BlueprintSendDisconnectCommand::BlueprintSendDisconnectCommand(const QUuid& fromBusGuid,
                                                               const QUuid& targetBusGuid,
                                                               SendType type, bool duckTarget,
                                                               harken::studio::UndoCommand* parent)
    : harken::studio::UndoCommand(QObject::tr("Blueprint Send Disconnect"), parent)
    , fromBusGuid_(fromBusGuid)
    , targetBusGuid_(targetBusGuid)
    , type_(type)
    , duckTarget_(duckTarget)
{
    auto* item = ProjectManager::instance().findItemByGuid(fromBusGuid_);
    if (item && PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(item->type)) {
        groupDefinition_ = item->guid();
        groupEdit_ = prepareSendEdit(*item, targetBusGuid_, false, type_, duckTarget_);
        if (!groupEdit_->ok() || !groupEdit_->changed) setObsolete(true);
        return;
    }
    if (item) before_ = captureBusSendState(*item);
    if (!before_) setObsolete(true);
}

void BlueprintSendDisconnectCommand::redo()
{
    if (groupEdit_) {
        if (!restoreGroupEdit(ProjectManager::instance().findItemByGuid(fromBusGuid_), groupDefinition_, *groupEdit_, true))
            setObsolete(true);
        return;
    }
    if (!firstRedo_) {
        if (!restoreSendState(after_)) setObsolete(true);
        return;
    }
    firstRedo_ = false;
    if (!before_ || !ProjectManager::instance().removeSendInternal(
            fromBusGuid_, targetBusGuid_, type_, duckTarget_)) {
        setObsolete(true);
        return;
    }
    if (auto* item = ProjectManager::instance().findItemByGuid(fromBusGuid_)) {
        if (auto* project = ProjectManager::instance().currentProject())
            project->registry().touch(item->guid());
        after_ = captureBusSendState(*item);
    }
}

void BlueprintSendDisconnectCommand::undo()
{
    if (groupEdit_) {
        if (!restoreGroupEdit(ProjectManager::instance().findItemByGuid(fromBusGuid_), groupDefinition_, *groupEdit_, false))
            setObsolete(true);
        return;
    }
    if (!restoreSendState(before_)) setObsolete(true);
}

}
