#pragma once

#include "TransitionFadePath.h"
#include "TransitionRuleEditing.h"
#include "TransitionText.h"

#include <QTimer>
#include <QUuid>
#include <QWidget>

#include <array>
#include <optional>

class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QScrollBar;
class QToolButton;

namespace harken::studio {

class SegmentedControl;
class TransitionFadeTimeline;
class TransitionWhenLateDiagram;

class TransitionFadeEditor final : public QWidget
{
    Q_OBJECT

public:
    explicit TransitionFadeEditor(QWidget* parent = nullptr);

    void bindRule(const QUuid& containerGuid, const TransitionEndpoints& endpoints);
    void clear();
    bool hasRule() const;
    const TransitionEndpoints& endpoints() const { return endpoints_; }

signals:
    void ruleChanged();

private:
    struct FadeRow
    {
        QDoubleSpinBox* start = nullptr;
        QDoubleSpinBox* duration = nullptr;
        QLabel* reason = nullptr;
    };

    ProjectItem* container() const;
    const TransitionRuleDef* rule() const;
    QWidget* buildViewport();
    QWidget* buildFields();
    void buildFadeRow(QGridLayout* grid, int row, TransitionFadeSide side);
    void buildWhenLateRow(QGridLayout* grid, int row);
    QLabel* createReason(const QString& name);
    QDoubleSpinBox* createSpin(const QString& name, double minimum);
    void refresh();
    void followRule();
    void refreshFade(TransitionFadeSide side, const TransitionField<TransitionFadeDef>& field);
    void refreshWhenLate(const TransitionField<TransitionWhenLate>& field);
    void refreshScroll();
    void refreshTheme();
    void editFade(TransitionFadeSide side, const std::function<void(TransitionFadeDef&)>& edit);
    void editWhenLate(TransitionWhenLate value);

    QUuid containerGuid_;
    TransitionEndpoints endpoints_;
    std::optional<TransitionRuleDef> followed_;
    int followedIndex_ = -1;
    size_t ruleCount_ = 0;
    bool available_ = false;
    TransitionFadeTimeline* timeline_ = nullptr;
    QScrollBar* scroll_ = nullptr;
    QToolButton* zoomIn_ = nullptr;
    QToolButton* zoomOut_ = nullptr;
    std::array<FadeRow, 2> fades_;
    QWidget* whenLate_ = nullptr;
    SegmentedControl* whenLateChoice_ = nullptr;
    TransitionWhenLateDiagram* whenLateDiagram_ = nullptr;
    QLabel* whenLateReason_ = nullptr;
    QTimer refreshTimer_;
};

}
