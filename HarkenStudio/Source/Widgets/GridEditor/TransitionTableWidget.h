#pragma once

#include "Core/ExternalEditorSelection.h"
#include "Core/TransitionSemantics.h"

#include <QTimer>
#include <QUuid>
#include <QWidget>

#include <optional>
#include <vector>

class QKeyEvent;
class QToolButton;

namespace harken::studio {

struct ProjectItem;
class TableWidget;
class TransitionRuleRow;

class TransitionTableWidget final : public QWidget
{
    Q_OBJECT

public:
    explicit TransitionTableWidget(QWidget* parent = nullptr);

    void setBoundItem(const ProjectItem* item);

signals:
    void externalEditorRequested(const ExternalEditorSelection& selection);

protected:
    void keyPressEvent(QKeyEvent* event) override;

private:
    ProjectItem* container() const;
    const TransitionTableDef* rules() const;
    void refresh();
    void refreshColumnWidths();
    void refreshFooter();
    TransitionRuleRow* createRow(int index);
    void selectRow(int index);
    int rowOf(const TransitionEndpoints& endpoints) const;
    void revealSelection();
    void addRule();
    void removeSelected();

    QUuid containerGuid_;
    std::optional<TransitionEndpoints> selected_;
    std::vector<TransitionRuleRow*> rows_;
    TableWidget* table_ = nullptr;
    QToolButton* addButton_ = nullptr;
    QToolButton* removeButton_ = nullptr;
    QTimer refreshTimer_;
};

}
