
#pragma once

#include "Core/UndoHistory.h"
#include <QString>

#include <cstdint>

#include "../../Core/ProjectTypes.h"
#include "../../Core/FieldGroupEditing.h"
#include "../../Core/BusRouteGraph.h"

namespace harken::studio {

class BlueprintConnectCommand : public harken::studio::UndoCommand
{
public:
    enum class Effective { Containment, BusRoute, Override };

    BlueprintConnectCommand(const QUuid& fromItemGuid,
                            const QUuid& toGuid,
                            Effective effectiveType,
                            harken::studio::UndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;
    harken::studio::UndoWriteSet writeSet() const override { return {{fromItemGuid_}}; }
    QString error() const;

private:
    QUuid groupDefinition_;
    std::optional<FieldGroupEditResult> groupEdit_;
    QUuid fromItemGuid_;
    QUuid toGuid_;
    Effective effective_ = Effective::Containment;

    ProjectItem* oldParentRaw_ = nullptr;
    QUuid     oldOutputBusGuid_;
    uint16_t  oldOverrideBits_ = 0;
    bool      oldOutputBusOverride_ = false;

    bool firstRedo_ = true;
};

class BlueprintDisconnectCommand : public harken::studio::UndoCommand
{
public:
    enum class Kind { Containment, BusRoute, Override };

    BlueprintDisconnectCommand(const QUuid& fromItemGuid,
                               const QUuid& toGuid,
                               Kind kind,
                               harken::studio::UndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;
    harken::studio::UndoWriteSet writeSet() const override { return {{fromItemGuid_}}; }
    QString error() const;

private:
    QUuid groupDefinition_;
    std::optional<FieldGroupEditResult> groupEdit_;
    QUuid fromItemGuid_;
    QUuid toGuid_;
    Kind  kind_ = Kind::Containment;

    ProjectItem* oldParentRaw_ = nullptr;
    QUuid     oldOutputBusGuid_;
    uint16_t  oldOverrideBits_ = 0;
    bool      oldOutputBusOverride_ = false;

    bool firstRedo_ = true;
};

class BlueprintOverrideToggleCommand : public harken::studio::UndoCommand
{
public:
    BlueprintOverrideToggleCommand(const QUuid& itemGuid,
                                   bool newOverride,
                                   const QUuid& autoRouteToBusGuid,
                                   harken::studio::UndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;
    harken::studio::UndoWriteSet writeSet() const override { return {{itemGuid_}}; }

private:
    QUuid itemGuid_;
    bool  newOverride_ = false;
    QUuid autoRouteToBusGuid_;

    QUuid    oldOutputBusGuid_;
    uint16_t oldOverrideBits_ = 0;
    bool     oldOutputBusOverride_ = false;

    bool firstRedo_ = true;
};

class BlueprintSendConnectCommand : public harken::studio::UndoCommand
{
public:
    BlueprintSendConnectCommand(const QUuid& fromBusGuid,
                                const QUuid& targetBusGuid,
                                SendType type = SendType::Send, bool duckTarget = false,
                                harken::studio::UndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;
    harken::studio::UndoWriteSet writeSet() const override { return {{fromBusGuid_}}; }

private:
    QUuid groupDefinition_;
    std::optional<FieldGroupEditResult> groupEdit_;
    QUuid fromBusGuid_;
    QUuid targetBusGuid_;
    SendType type_ = SendType::Send;
    bool duckTarget_ = false;
    std::optional<BusSendState> before_;
    std::optional<BusSendState> after_;

    bool firstRedo_ = true;
};

class BlueprintSendDisconnectCommand : public harken::studio::UndoCommand
{
public:
    BlueprintSendDisconnectCommand(const QUuid& fromBusGuid,
                                   const QUuid& targetBusGuid,
                                   SendType type = SendType::Send, bool duckTarget = false,
                                   harken::studio::UndoCommand* parent = nullptr);

    void undo() override;
    void redo() override;
    harken::studio::UndoWriteSet writeSet() const override { return {{fromBusGuid_}}; }

private:
    QUuid groupDefinition_;
    std::optional<FieldGroupEditResult> groupEdit_;
    QUuid fromBusGuid_;
    QUuid targetBusGuid_;

    SendType type_ = SendType::Send;
    bool duckTarget_ = false;
    std::optional<BusSendState> before_;
    std::optional<BusSendState> after_;

    bool firstRedo_ = true;
};

}
