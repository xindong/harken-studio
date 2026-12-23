
#pragma once

#include "AssetTypes.h"
#include "../ProjectTypes.h"
#include "../UndoCommands.h"

#include "Core/UndoHistory.h"
#include <QStringList>
#include <QList>
#include <QUuid>
#include <cstdint>
#include <memory>

namespace harken::studio {

struct ProjectFileBinding;
struct ImportResult;
struct ProjectItem;
class CreateProjectItemCommand;

class ImportAssetsCommand : public TransactionalUndoCommand
{
public:
    ImportAssetsCommand(const QStringList& externalPaths,
                        const ProjectFileBinding* targetBinding,
                        ProjectItem* targetParent = nullptr,
                        UndoCommand* parent = nullptr);

    // Root-level mode: each file becomes its own independent root Sound
    // (Layers bucket), with no target binding/parent at all.
    explicit ImportAssetsCommand(const QStringList& externalPaths,
                                 UndoCommand* parent = nullptr);

    ~ImportAssetsCommand() override;

    // Single construction+push chokepoint for every import entry (drag/drop,
    // menus, actions, IPC). Collects entries first and pushes only when at
    // least one file succeeded. Inspect successCount()/failCount()/importedIDs()
    // on the returned pointer immediately. A pushed command is owned by the
    // undo stack. A failed command is not pushed and is retained by this
    // module until process exit; do not delete it.
    static ImportAssetsCommand* pushImport(const QStringList& externalPaths,
                                           const ProjectFileBinding* targetBinding,
                                           ProjectItem* targetParent = nullptr,
                                           const QList<QUuid>& itemGuids = {});

    // Same chokepoint for root-level imports (no target binding/parent).
    static ImportAssetsCommand* pushImportAtRoot(const QStringList& externalPaths,
                                                const QUuid& outputBusGuid = {},
                                                const QList<QUuid>& itemGuids = {});
    static ImportAssetsCommand* pushImportResources(const QStringList& externalPaths,
                                                    const QString& resourceFolder = {},
                                                    const QMap<QString, QString>& replacements = {});

    QList<uint32_t> importedIDs() const;
    QList<QUuid> importedItemGuids() const;
    UndoWriteSet writeSet() const override;

    int successCount() const { return successCount_; }

    int failCount() const { return failCount_; }

    int duplicateCount() const { return duplicateCount_; }

private:
    struct ImportedEntry {
        uint32_t sourceID = 0;
        QString relativePath;
        QString itemName;
        QUuid itemGuid;
        std::shared_ptr<CreateProjectItemCommand> itemCreation;

        // Root-mode only: the command holds the root binding slot itself (the
        // slot's shared_ptr becomes the sole owner once undo() detaches the
        // binding, so the object would otherwise be destroyed before redo()
        // can restore it).
        RootBindingSlot rootSlot;
    };

    ProjectItem* resolveParentForRedo() const;
    bool apply(bool redo) override;
    void redoEntries();
    void undoEntries();
    void collectParentEntries();
    void collectRootEntries();
    void redoRootMode();
    void undoRootMode();

    QStringList externalPaths_;
    QList<QUuid> itemGuids_;
    const ProjectFileBinding* targetBinding_ = nullptr;
    QUuid targetParentGuid_;
    bool rootMode_ = false;
    QUuid rootOutputBusGuid_;
    QString resourceFolder_;
    bool resourcesOnly_ = false;
    QSet<QString> replacedPaths_;
    QList<std::shared_ptr<TransactionalUndoCommand>> fileChanges_;

    QList<ImportedEntry> entries_;
    int successCount_ = 0;
    int failCount_ = 0;
    int duplicateCount_ = 0;

    bool firstRedo_ = true;
};

class DeleteAssetsCommand : public UndoCommand
{
public:
    DeleteAssetsCommand(const QList<uint32_t>& sourceIDs,
                        UndoCommand* parent = nullptr);

    ~DeleteAssetsCommand() override;

    void undo() override;
    void redo() override;

private:
    QList<uint32_t> sourceIDs_;
};

}
