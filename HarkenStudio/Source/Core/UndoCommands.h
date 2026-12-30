
#pragma once

#include "Core/UndoHistory.h"
#include "HarkenMath.h"
#include <QJsonObject>
#include <QVariant>
#include <QString>
#include <QPointF>
#include <QSet>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "ProjectTypes.h"
#include "BusRouteGraph.h"
#include "Components/VBus.h"

namespace harken::studio {

class ProjectManager;
struct FieldGroupDefinitionSnapshot;

bool commitFieldGroupSnapshots(ProjectManager& manager, const QString& text,
    QVector<FieldGroupDefinitionSnapshot> before, QVector<FieldGroupDefinitionSnapshot> after,
    const QObject* originator);

class TransactionalUndoCommand : public UndoCommand
{
public:
    explicit TransactionalUndoCommand(const QString& text, UndoCommand* parent = nullptr,
                                      bool applied = true)
        : UndoCommand(text, parent), applied_(applied) {}

    bool tryReplay(bool redo);
    void undo() final { tryReplay(false); }
    void redo() final { tryReplay(true); }

protected:
    virtual bool apply(bool redo) = 0;

private:
    bool applied_ = true;
};

class UndoRedoManager : public QObject
{
    Q_OBJECT

public:
    static UndoRedoManager& instance();
    
    UndoStack* undoStack() { return &undoStack_; }
    
    void push(UndoCommand* command);
    void setSettlement(std::function<void()> settle, std::function<void()> replayed)
    {
        settle_ = std::move(settle);
        replayed_ = std::move(replayed);
    }
    
    void settle();
    void beginMacro(const QString& text);
    void endMacro();
    void cancelMacro();
    void clear();
    void clearHistory();
    
    bool canUndo() const;
    bool canRedo() const;
    bool undo();
    bool redo();
    bool isClean() const;
    void setClean() { undoStack_.setClean(); }

signals:
    void canUndoChanged(bool canUndo);
    void canRedoChanged(bool canRedo);
    void cleanChanged(bool clean);
    void indexChanged(int idx);

private:
    UndoRedoManager();
    ~UndoRedoManager() override = default;

    bool replay(bool redo);
    void commit(const std::function<void()>& operation, const UndoWriteSet& writes, bool forceIndexChanged = false);
    void refreshReplayAvailability();
    void refreshCleanState();
    
    UndoStack undoStack_;
    std::function<void()> settle_;
    std::function<void()> replayed_;
    bool settling_ = false;
    bool clean_ = true;
    int macroDepth_ = 0;
    int commitDepth_ = 0;
    bool indexChangePending_ = false;
};

class PropertyChangeCommand : public UndoCommand
{
public:
    PropertyChangeCommand(
        QObject* target,
        const char* propertyName,
        const QVariant& oldValue,
        const QVariant& newValue,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );
    
    void undo() override;
    void redo() override;
    
    int id() const override { return 1001; }
    bool mergeWith(const UndoCommand* other) override;

private:
    QObject* target_;
    QByteArray propertyName_;
    QVariant oldValue_;
    QVariant newValue_;
};

class ProjectItemCommand : public UndoCommand
{
public:
    enum Operation { Add, Remove, Rename, Move };
    
    ProjectItemCommand(
        Operation op,
        const QString& itemId,
        const QString& parentId,
        const QVariant& itemData,
        const QVariant& previousData,
        std::function<void(Operation, const QString&, const QString&, const QVariant&)> executeFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );
    
    void undo() override;
    void redo() override;

private:
    Operation op_;
    QString itemId_;
    QString parentId_;
    QVariant itemData_;
    QVariant previousData_;
    std::function<void(Operation, const QString&, const QString&, const QVariant&)> executeFn_;
};

class Scene3DCommand : public UndoCommand
{
public:
    enum ObjectType { Emitter, Listener, Obstruction };
    
    Scene3DCommand(
        ObjectType objectType,
        int objectId,
        const harken::studio::Vec3& oldPosition,
        const harken::studio::Vec3& newPosition,
        std::function<void(ObjectType, int, const harken::studio::Vec3&)> applyFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );
    
    void undo() override;
    void redo() override;
    
    int id() const override { return 1005; }
    bool mergeWith(const UndoCommand* other) override;

private:
    ObjectType objectType_;
    int objectId_;
    harken::studio::Vec3 oldPosition_;
    harken::studio::Vec3 newPosition_;
    std::function<void(ObjectType, int, const harken::studio::Vec3&)> applyFn_;
};

class DeleteProjectItemCommand : public UndoCommand
{
public:
    DeleteProjectItemCommand(
        ProjectItem* item,
        UndoCommand* parent = nullptr
    );

    void undo() override;
    void redo() override;

private:
    bool isPackValid() const;

    QString itemName_;
    ProjectItem::Type itemType_;
    uint32_t sourceID_;

    std::shared_ptr<ProjectItem> parentRef_;
    ProjectItem* parent_;
    QString packGuid_;
    int originalIndex_;

    bool      isTopLevelBinding_ = false;
    RootBindingSlot rootSlot_;

    std::shared_ptr<ProjectItem> savedItem_;

    DeletedSubtreeRefLog refLog_;

    bool firstRedo_ = true;
};


class CreateProjectItemCommand : public UndoCommand
{
public:
    CreateProjectItemCommand(
        ProjectItem* parent,
        std::shared_ptr<ProjectItem> newItem,
        UndoCommand* undoParent = nullptr
    );

    void undo() override;
    void redo() override;

private:
    ProjectItem* parent_;
    std::shared_ptr<ProjectItem> item_;
    DeletedSubtreeRefLog refLog_;
    bool      isTopLevelBinding_ = false;
    RootBindingSlot rootSlot_;
    bool firstRedo_ = true;
};

class RenameProjectItemCommand : public TransactionalUndoCommand
{
public:
    RenameProjectItemCommand(
        ProjectItem* item,
        const QString& oldName,
        const QString& newName,
        UndoCommand* undoParent = nullptr
    );

private:
    bool apply(bool redo) override;
    ProjectItem* item_;
    QString oldName_;
    QString newName_;
};

class SetItemColorCommand : public UndoCommand
{
public:
    SetItemColorCommand(
        ProjectItem* item,
        uint32_t oldColor,
        uint32_t newColor,
        UndoCommand* undoParent = nullptr
    );

    void undo() override;
    void redo() override;
    UndoWriteSet writeSet() const override { return item_ ? UndoWriteSet{{item_->guid()}} : UndoWriteSet{}; }

private:
    ProjectItem* item_;
    uint32_t oldColor_;
    uint32_t newColor_;
    bool firstRedo_ = true;
};


class MoveItemCommand : public TransactionalUndoCommand
{
public:
    MoveItemCommand(
        ProjectItem* item,
        ProjectItem* newParent,
        UndoCommand* parent = nullptr
    );

    MoveItemCommand(
        ProjectItem* item,
        const QString& bucketRootFolder,
        UndoCommand* parent = nullptr
    );

private:
    bool apply(bool redo) override;
    bool undoHierarchy();
    bool redoHierarchy();
    bool doMove(
        ProjectItem* item,
        ProjectItem* targetParent,
        int targetIndex = -1,
        const std::optional<SelectionEntry>& restoredDestination = std::nullopt,
        std::optional<SelectionEntry>* removedSource = nullptr,
        std::optional<SelectionEntry>* installedDestination = nullptr,
        std::vector<SelectionEntry>* removedSources = nullptr,
        bool restoreEmptySourceOccurrences = false,
        DeletedSubtreeRefLog* outLog = nullptr,
        bool createDefaultClip = true);
    void captureSelections();
    void applySelections(ProjectItem* parent, const std::optional<SelectionData>& value);
    void finishSelectionMove();

    std::shared_ptr<ProjectItem> itemRef_;
    ProjectItem* item_;

    ProjectItem* oldParent_;
    ProjectItem* newParent_;
    int originalIndex_;

    QString oldParentGuid_;
    QString newParentGuid_;

    std::vector<BusSendState> sendsBeforeMove_;
    std::vector<BusSendState> sendsAfterMove_;

    bool wasTopLevelBinding_ = false;
    RootBindingSlot savedBindingSlot_;

    QString bucketRootFolder_;
    ParentRef savedParentRef_;
    bool createdBinding_ = false;

    std::optional<DefinitionFieldGroups> oldFieldGroups_;
    std::optional<DefinitionFieldGroups> rootFieldGroups_;
    QString fieldGroupConversionError_;
    bool blocked_ = false;
    std::optional<SelectionData> oldParentSelections_;
    std::optional<SelectionData> newParentSelections_;
    std::optional<SelectionData> movedOldParentSelections_;
    std::optional<SelectionData> movedNewParentSelections_;
    bool capturedMovedSelections_ = false;

    std::optional<SelectionEntry> oldOccurrence_;
    std::optional<SelectionEntry> newOccurrence_;
    std::vector<SelectionEntry> oldOccurrences_;
    bool capturedOldOccurrences_ = false;
    DeletedSubtreeRefLog playbackRefLog_;
    DeletedSubtreeRefLog redoPlaybackRefLog_;

    bool firstRedo_ = true;
};

bool pushMoveCommands(std::vector<std::unique_ptr<TransactionalUndoCommand>> commands,
                      const QString& text);
std::unique_ptr<TransactionalUndoCommand> makeMoveCommand(
    std::vector<std::unique_ptr<TransactionalUndoCommand>> commands, const QString& text);

class CreateParentContainerCommand : public TransactionalUndoCommand
{
public:
    CreateParentContainerCommand(const QList<ProjectItem*>& items,
                                 ProjectItem::Type type, const QString& name,
                                 const QUuid& guid = {});
    ProjectItem* container() const { return container_; }

private:
    bool apply(bool redo) override;
    QList<ProjectItem*> items_;
    ProjectItem::Type type_;
    QString name_;
    QUuid guid_;
    ProjectItem* parent_ = nullptr;
    ProjectItem* container_ = nullptr;
    std::unique_ptr<UndoCommand> creation_;
    std::unique_ptr<TransactionalUndoCommand> moves_;
};

class PastePropertiesCommand : public UndoCommand
{
public:
    PastePropertiesCommand(const std::vector<ProjectItem*>& targets,
                           const ProjectItem* source,
                           UndoCommand* undoParent = nullptr);

    void undo() override;
    void redo() override;

    int appliedCount() const { return static_cast<int>(snaps_.size()); }
    UndoWriteSet writeSet() const override;

private:
    struct Snap { ProjectItem* item = nullptr; QJsonObject before; QJsonObject after; };
    std::vector<Snap> snaps_;
};

class ContainerPropertyChangeCommand : public UndoCommand
{
public:
    ContainerPropertyChangeCommand(
        ProjectItem* item,
        const QString& propertyName,
        const QVariant& oldValue,
        const QVariant& newValue,
        std::function<void(ProjectItem*, const QVariant&)> applyFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );
    
    void undo() override;
    void redo() override;
    
    int id() const override { return 1010; }
    UndoWriteSet writeSet() const override { return item_ ? UndoWriteSet{{item_->guid()}} : UndoWriteSet{}; }
    bool mergeWith(const UndoCommand* other) override;

private:
    ProjectItem* item_;
    QString propertyName_;
    QVariant oldValue_;
    QVariant newValue_;
    std::function<void(ProjectItem*, const QVariant&)> applyFn_;
    bool firstRedo_ = true;
};


class BusPropertyChangeCommand : public UndoCommand
{
public:
    BusPropertyChangeCommand(
        const QUuid& busGuid,
        const QString& propertyName,
        const QVariant& oldValue,
        const QVariant& newValue,
        std::function<void(const QUuid&, const QVariant&)> applyFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );
    
    void undo() override;
    void redo() override;
    
    int id() const override { return 1011; }
    UndoWriteSet writeSet() const override { return {{busGuid_}}; }
    bool mergeWith(const UndoCommand* other) override;

private:
    QUuid busGuid_;
    QString propertyName_;
    QVariant oldValue_;
    QVariant newValue_;
    std::function<void(const QUuid&, const QVariant&)> applyFn_;
    bool firstRedo_ = true;
};

class BusSendCommand : public UndoCommand
{
public:
    BusSendCommand(
        const QUuid& busGuid,
        const QUuid& targetBusGuid,
        float sendLevel,
        bool isAdd,
        std::function<void(const QUuid&, const QUuid&, float)> addFn,
        std::function<void(const QUuid&, const QUuid&)> removeFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );

    void undo() override;
    void redo() override;

    int id() const override { return 1012; }
    UndoWriteSet writeSet() const override { return {{busGuid_}}; }

private:
    QUuid busGuid_;
    QUuid targetBusGuid_;
    float sendLevel_;
    bool isAdd_;
    std::function<void(const QUuid&, const QUuid&, float)> addFn_;
    std::function<void(const QUuid&, const QUuid&)> removeFn_;
    bool firstRedo_ = true;
};

class SequenceReorderCommand : public UndoCommand
{
public:
    SequenceReorderCommand(
        ProjectItem* item,
        const std::vector<std::shared_ptr<ProjectItem>>& oldOrder,
        const std::vector<std::shared_ptr<ProjectItem>>& newOrder,
        UndoCommand* parent = nullptr
    );

    void undo() override;
    void redo() override;

    int id() const override { return 1013; }

private:
    void applyOrder(const std::vector<std::shared_ptr<ProjectItem>>& order);

    ProjectItem* item_;
    std::vector<std::shared_ptr<ProjectItem>> oldOrder_;
    std::vector<std::shared_ptr<ProjectItem>> newOrder_;
    bool firstRedo_ = true;
};

class SpatialPropertyChangeCommand : public UndoCommand
{
public:
    SpatialPropertyChangeCommand(
        ProjectItem* item,
        const QString& propertyName,
        const QVariant& oldValue,
        const QVariant& newValue,
        std::function<void(ProjectItem*, const QVariant&)> applyFn,
        const QString& text = QString(),
        UndoCommand* parent = nullptr
    );

    void undo() override;
    void redo() override;
    int id() const override { return 1050; }
    UndoWriteSet writeSet() const override { return item_ ? UndoWriteSet{{item_->guid()}} : UndoWriteSet{}; }
    bool mergeWith(const UndoCommand* other) override;

private:
    ProjectItem* item_;
    QString propertyName_;
    QVariant oldValue_;
    QVariant newValue_;
    std::function<void(ProjectItem*, const QVariant&)> applyFn_;
    bool firstRedo_ = true;
};


class AutoComplexUndo
{
public:
    explicit AutoComplexUndo(const QString& name)
        : name_(name) {}

    ~AutoComplexUndo()
    {
        if (state_ == State::Open)
            close();
    }

    AutoComplexUndo(const AutoComplexUndo&) = delete;
    AutoComplexUndo& operator=(const AutoComplexUndo&) = delete;

    bool open()
    {
        if (state_ != State::Initial)
            return false;
        UndoRedoManager::instance().beginMacro(name_);
        state_ = State::Open;
        return true;
    }

    bool close(const QString& overrideName = {})
    {
        if (state_ != State::Open)
            return false;
        Q_UNUSED(overrideName)
        UndoRedoManager::instance().endMacro();
        state_ = State::Closed;
        return true;
    }

    bool cancel()
    {
        if (state_ != State::Open)
            return false;
        UndoRedoManager::instance().endMacro();
        if (UndoRedoManager::instance().canUndo())
            UndoRedoManager::instance().undo();
        state_ = State::Cancelled;
        return true;
    }

    bool isOpen() const { return state_ == State::Open; }

private:
    enum class State { Initial, Open, Closed, Cancelled };
    QString name_;
    State state_ = State::Initial;
};


class RuntimeActionCommand : public UndoCommand
{
public:
    RuntimeActionCommand(const QString& text,
                         std::function<void()> undoFn,
                         std::function<void()> redoFn,
                         int mergeId = 0,
                         UndoCommand* parent = nullptr,
                         std::function<bool()> canReplay = {},
                         QSet<QUuid> authoringWriteSet = {},
                         bool projectMetadataWrite = false)
        : UndoCommand(text, parent)
        , undoFn_(std::move(undoFn))
        , redoFn_(std::move(redoFn))
        , mergeId_(mergeId)
        , canReplay_(std::move(canReplay))
        , authoringWriteSet_(std::move(authoringWriteSet))
        , projectMetadataWrite_(projectMetadataWrite) {}

    bool canReplay() const { return !canReplay_ || canReplay_(); }
    const QSet<QUuid>* authoringWriteSet() const {
        return projectMetadataWrite_ ? nullptr : &authoringWriteSet_;
    }
    UndoWriteSet writeSet() const override
    {
        UndoWriteSet writes = UndoCommand::writeSet();
        writes.objects |= authoringWriteSet_;
        writes.project = writes.project || projectMetadataWrite_;
        return writes;
    }

    void undo() override { undoFn_(); }
    void redo() override {
        if (firstRedo_) { firstRedo_ = false; return; }
        redoFn_();
    }
    int id() const override { return mergeId_; }
    bool mergeWith(const UndoCommand* other) override {
        auto* o = dynamic_cast<const RuntimeActionCommand*>(other);
        if (!o || o->mergeId_ != mergeId_ || mergeId_ == 0) return false;
        redoFn_ = o->redoFn_;
        authoringWriteSet_ |= o->authoringWriteSet_;
        projectMetadataWrite_ = projectMetadataWrite_ || o->projectMetadataWrite_;
        setText(o->text());
        return true;
    }

private:
    std::function<void()> undoFn_;
    std::function<void()> redoFn_;
    int mergeId_ = 0;
    bool firstRedo_ = true;
    std::function<bool()> canReplay_;
    QSet<QUuid> authoringWriteSet_;
    bool projectMetadataWrite_ = false;
};

}
