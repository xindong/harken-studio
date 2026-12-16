#pragma once

#include "Core/SelectionData.h"

#include <QUuid>
#include <QWidget>

#include <cstdint>
#include <vector>

class QToolButton;

namespace harken::studio {

struct ProjectItem;
class TableWidget;

class SelectionListWidget : public QWidget
{
    Q_OBJECT

public:
    explicit SelectionListWidget(QWidget* parent = nullptr);

    void setBoundItem(ProjectItem* item);
    ProjectItem* boundItem() const { return boundItem_; }

signals:
    void auditionTargetRequested(const QUuid& target);
    void drillRequested(const QUuid& target);
    void navigateToItem(uint32_t objectID);
    void locateItem(uint32_t objectID);
    void sourceEditorRequested(const QUuid& soundGuid, const QUuid& entryId);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refreshColumns();
    void commitRepeat(uint32_t stableOccurrenceOrdinal, uint32_t value);
    QWidget* buildHeader();
    QWidget* buildFooter();
    QWidget* buildRow(int index, const SelectionEntry& occurrence, ProjectItem* child);
    void selectRow(int index);
    bool canSelectChild(uint32_t objectId) const;
    void showAddSelector();
    bool canAddChildren(const QList<uint32_t>& objectIds) const;
    bool addChildren(const QList<uint32_t>& objectIds);
    bool replaceOccurrence(uint32_t stableOccurrenceOrdinal, uint32_t objectId);
    void removeSelected();
    SelectionTable modeTable() const;
    bool canEditTable() const;
    PlatformScope displayedPlatform() const;
    bool commitOccurrences(const std::vector<SelectionEntry>& edited);
    void moveRow(int from, int to);
    void commitWeight(uint32_t stableOccurrenceOrdinal, int value);
    void refreshWeightValues();
    bool hasRowForChild(const QUuid& childGuid) const;
    ProjectItem* occurrenceTarget(const QUuid& childGuid) const;
    void rebuildRows();

    ProjectItem* boundItem_ = nullptr;
    TableWidget* box_ = nullptr;
    QWidget* rows_ = nullptr;
    QToolButton* addButton_ = nullptr;
    QToolButton* removeButton_ = nullptr;
    std::vector<QWidget*> rowWidgets_;
    int selected_ = -1;
    bool weightVisible_ = true;
    bool repeatVisible_ = false;
    bool refreshingWeights_ = false;
    bool selfWriting_ = false;
    quint64 generation_ = 0;
};

}
