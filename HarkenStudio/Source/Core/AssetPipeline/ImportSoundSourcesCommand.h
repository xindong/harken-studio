#pragma once

#include "AssetTypes.h"
#include "../Components/VSound.h"
#include "../UndoCommands.h"

#include <QList>
#include <QStringList>
#include "Core/UndoHistory.h"

#include <optional>

namespace harken::studio {

struct ProjectFileBinding;
struct ProjectItem;

class ImportSoundSourcesCommand : public TransactionalUndoCommand
{
public:
    ImportSoundSourcesCommand(const QStringList& externalPaths,
                              const ProjectFileBinding* targetBinding,
                              ProjectItem* targetSound,
                              QString language = {},
                              UndoCommand* parent = nullptr);

    static ImportSoundSourcesCommand* pushImport(const QStringList& externalPaths,
                                                  const ProjectFileBinding* targetBinding,
                                                  ProjectItem* targetSound,
                                                  const QString& language = {},
                                                  const QUuid& targetEntry = {});

    QList<uint32_t> importedIDs() const;
    int successCount() const { return successCount_; }
    int failCount() const { return failCount_; }
    int duplicateCount() const { return duplicateCount_; }
    UndoWriteSet writeSet() const override { return {{targetGuid_}}; }

private:
    struct ImportedEntry {
        SoundSourceDef source;
        uint32_t sourceID = 0;
    };

    ProjectItem* resolveTarget() const;
    void notifyChanged(ProjectItem* target) const;
    void collectEntries();
    void applyEntries(ProjectItem* target, VSound* sound);
    bool apply(bool redo) override;
    void redoEntries();
    void undoEntries();

    QStringList externalPaths_;
    const ProjectFileBinding* targetBinding_ = nullptr;
    QUuid targetGuid_;
    QString language_;
    QUuid targetEntry_;
    QList<std::shared_ptr<TransactionalUndoCommand>> fileChanges_;
    std::vector<ImportedEntry> entries_;
    bool localized_ = false;
    bool hadSourceSet_ = false;
    SoundSourceSet previousSources_;
    int successCount_ = 0;
    int failCount_ = 0;
    int duplicateCount_ = 0;
    bool firstRedo_ = true;
};

}
