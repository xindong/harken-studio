#pragma once

#include "Core/TransitionSemantics.h"
#include "Widgets/TransitionFade/TransitionText.h"

#include <QUuid>
#include <QWidget>

#include <array>
#include <functional>
#include <optional>

class QCheckBox;
class QComboBox;
class QLabel;
class QMenu;
class QToolButton;

namespace harken::studio {

class ObjectRefWidget;
class TableCell;
class TableWidget;
class TransitionFadePreviewField;
struct ProjectItem;

enum class TransitionColumn : uint8_t
{
    Number = 0,
    Source,
    Target,
    ExitAt,
    EnterAt,
    PostExit,
    PreEntry,
    Fade,
    WhenLate,
    Count
};

class TransitionRuleRow final : public QWidget
{
    Q_OBJECT

public:
    using Edit = std::function<void(TransitionRuleDef&)>;

    TransitionRuleRow(TableWidget* table, int index);

    void setRule(const ProjectItem& container, const TransitionRuleDef& rule);
    void dismissPopups();
    const TransitionEndpoints& endpoints() const { return endpoints_; }
    int minimumColumnWidth(TransitionColumn column) const;

signals:
    void activated();
    void edited(const QString& undoText, const harken::studio::TransitionRuleRow::Edit& edit);
    void retargeted(const harken::studio::TransitionEndpoints& endpoints);
    void fadeEditorRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct EndpointControls
    {
        QToolButton* chevron = nullptr;
        ObjectRefWidget* reference = nullptr;
        QMenu* menu = nullptr;
    };

    TableCell* createCell(TransitionColumn column, const QString& topic);
    QLabel* createAbsent(TableCell* cell);
    void buildEndpoint(bool source);
    template <typename Value, size_t Size>
    QComboBox* buildChoice(TransitionColumn column, const QString& name, const QString& topic,
                           const std::array<Value, Size>& values,
                           std::function<void(TransitionRuleDef&, Value)> apply, const QString& undoText);
    QCheckBox* buildSwitch(TransitionColumn column, const QString& name, const QString& topic,
                           bool TransitionRuleDef::* field, const QString& label, const QString& undoText);
    void refreshEndpoint(bool source, bool fixed);
    template <typename Value>
    void refreshState(TransitionColumn column, QWidget* control, TransitionFieldId id,
                      const TransitionField<Value>& field, const QString& toolTip);
    template <typename Value>
    void refreshChoice(TransitionColumn column, QComboBox* combo, TransitionFieldId id,
                       const TransitionField<Value>& field, std::optional<Value> stored);
    void refreshSwitch(TransitionColumn column, QCheckBox* box, TransitionFieldId id,
                       const TransitionField<bool>& field);
    void openEndpointMenu(bool source, const QPoint& position);
    void retarget(bool source, const TransitionEndpoint& endpoint);
    TransitionEndpoints replaced(bool source, const TransitionEndpoint& endpoint) const;
    QString endpointError(bool source, const TransitionEndpoint& endpoint) const;
    ProjectItem* container() const;

    TableWidget* table_ = nullptr;
    QUuid containerGuid_;
    TransitionEndpoints endpoints_;
    std::array<QWidget*, static_cast<size_t>(TransitionColumn::Count)> cells_{};
    std::array<QLabel*, static_cast<size_t>(TransitionColumn::Count)> absent_{};
    EndpointControls source_;
    EndpointControls target_;
    QComboBox* exitAt_ = nullptr;
    QComboBox* enterAt_ = nullptr;
    QCheckBox* postExit_ = nullptr;
    QCheckBox* preEntry_ = nullptr;
    TransitionFadePreviewField* fade_ = nullptr;
    QComboBox* whenLate_ = nullptr;
};

}
