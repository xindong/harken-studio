#include "Widgets/Inspector/Providers/SelectionSectionProvider.h"
#include "Widgets/Inspector/InspectorLayout.h"

#include "Core/Components/VSelection.h"
#include "Core/Components/VVariable.h"
#include "Core/GridSemantics.h"
#include "Core/VariableSemantics.h"
#include "Core/ContainerBehaviorSemantics.h"
#include "Core/ActionManager.h"
#include "Core/ContextInfo.h"
#include "Core/FontManager.h"
#include "Core/NumericFormat.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectTypes.h"
#include "Core/PlatformContextService.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/PreviewField.h"
#include "Widgets/GridEditor/MixingRowCanvas.h"
#include "Widgets/Inspector/InspectorPanel.h"
#include "Widgets/Shared/InspectorFormRow.h"
#include "Widgets/Shared/PlatformLocalMarker.h"
#include "Widgets/Shared/SchemaFieldPick.h"

#include <QComboBox>
#include <QCheckBox>
#include <QGridLayout>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace harken::studio {

namespace {

const PropertyDescriptor& selectionModeDescriptor()
{
    const auto* descriptor = pickSchemaField(VSelection::schema(), QLatin1String("mode"));
    Q_ASSERT(descriptor);
    return *descriptor;
}

QString itemName(const QUuid& guid)
{
    const auto* item = ProjectManager::instance().findItemByGuid(guid);
    return item ? item->name : QObject::tr("(missing)");
}

QString cellText(const QUuid& axis, const DiscreteGridCell& cell)
{
    const auto* item = ProjectManager::instance().findItemByGuid(axis);
    const auto* variable = item ? item->comp<VVariable>() : nullptr;
    const auto value = GridSemantics::discreteCellValue(cell, variable);
    if (!value) return QObject::tr("(missing)");
    return variable ? VariableSemantics::labelTextForValue(*value, variable->labels).value_or(QString::number(*value))
                    : QString::number(*value);
}

QString targetName(const SelectionMatchRow& row)
{
    return row.target.isNull() ? QObject::tr("None") : itemName(row.target);
}

QString repeatSuffix(const VSelection& selection, const SelectionEntry& occurrence)
{
    if (!ContainerBehaviorSemantics::visibilityFor(selection).repeat || occurrence.repeat == 1) return {};
    return QStringLiteral(" ×") + (occurrence.repeat == 0 ? kPositiveInfinityText : QString::number(occurrence.repeat));
}

std::vector<EnumOption> playTypeOptions(SelectionMode mode)
{
    if (mode != SelectionMode::Blend)
        return pickSchemaField(VSelection::schema(), QLatin1String("playType"))->options;
    return {{QObject::tr("Simultaneous"), static_cast<int>(BlendPlayType::Simultaneous)},
            {QObject::tr("By Region"), static_cast<int>(BlendPlayType::ByRegion)}};
}

QString playTypeToolTip(SelectionMode mode, int playType)
{
    if (mode != SelectionMode::Blend) return {};
    return playType == static_cast<int>(BlendPlayType::ByRegion)
        ? QObject::tr("A child plays only while the Variable is inside its region. It starts from its Entry Point when the Variable enters and stops when the Variable leaves.\nWith Variable Response set to Fixed, the region is checked once, when the Blend starts.")
        : QObject::tr("All children start together with the Blend and the Variable only changes their gain. A child is heard from partway through when the Variable enters its region.");
}

class SelectionsPreview final : public PreviewField
{
public:
    explicit SelectionsPreview(QWidget* parent)
        : PreviewField(parent)
    {
        setObjectName(QStringLiteral("prop_selections"));
        setProperty("flexibleRows", true);
        setCursor(Qt::PointingHandCursor);
        setToolTip(QObject::tr("Open Selection Editor"));
        ThemeManager::instance().bindMetrics(this, [this](const ThemeMetrics&) { refresh(); });
    }

    void bind(const ProjectItem* item)
    {
        item_ = item ? item->guid : QUuid{};
        refresh();
    }

    void refresh()
    {
        updateGeometry();
        update();
    }

    QSize sizeHint() const override
    {
        return {PreviewField::sizeHint().width(), rowCount() * pitch() + border()};
    }

    QSize minimumSizeHint() const override
    {
        return {PreviewField::minimumSizeHint().width(), sizeHint().height()};
    }

protected:
    void paintPreview(QPainter& painter, const QRectF&) override
    {
        const auto* selection = boundSelection();
        if (!selection) return;
        const auto& data = selection->selections;
        const auto scope = currentWorldPlatformScope(PlatformContextService::instance().context());
        const auto& table = data.table(selection->mode, scope);
        for (int row = 1; row < rowCount(); ++row)
            painter.fillRect(QRectF(0, row * pitch(), width(), border()),
                             ThemeManager::instance().colors().borderSecondary);
        switch (selection->mode) {
        case SelectionMode::Random: {
            std::vector<Cell> cells;
            for (const auto& occurrence : table.occurrenceRows())
                cells.push_back({itemName(occurrence.childGuid), repeatSuffix(*selection, occurrence),
                                 static_cast<double>(occurrence.weight)});
            paintCells(painter, band(0), cells);
            break;
        }
        case SelectionMode::Sequence: {
            std::vector<Cell> cells;
            const auto occurrences = table.occurrenceRows();
            for (size_t index = 0; index < occurrences.size(); ++index)
                cells.push_back({QStringLiteral("%1 %2").arg(index + 1).arg(itemName(occurrences[index].childGuid)),
                                 repeatSuffix(*selection, occurrences[index])});
            paintCells(painter, band(0), cells);
            break;
        }
        case SelectionMode::Match: {
            std::vector<Cell> cells;
            for (const auto& rule : table.matchRows) {
                QStringList conditions;
                for (const auto& axis : data.matchAxes)
                    if (const auto cell = rule.cells.find(axis); cell != rule.cells.end())
                        conditions.append(cellText(axis, cell->second));
                cells.push_back({QStringLiteral("%1 → %2").arg(
                    conditions.isEmpty() ? QStringLiteral("*") : conditions.join(QStringLiteral(", ")),
                    targetName(rule))});
            }
            paintCells(painter, band(0), cells);
            break;
        }
        case SelectionMode::Blend: {
            const auto mixing = data.mixing(scope);
            for (int row = 0; row < static_cast<int>(mixing.rows.size()); ++row) {
                painter.save();
                painter.setClipRect(QRectF(border(), row * pitch() + border(), width() - 2 * border(), pitch() - border()));
                MixingRowCanvas::paintPreview(painter, band(row), mixing.rows[static_cast<size_t>(row)]);
                painter.restore();
            }
            break;
        }
        }
    }

private:
    struct Cell
    {
        QString text;
        QString suffix;
        double weight = 1.0;
    };

    const VSelection* boundSelection() const
    {
        const auto* item = item_.isNull() ? nullptr : ProjectManager::instance().findItemByGuid(item_);
        return item ? item->comp<VSelection>() : nullptr;
    }

    int rowCount() const
    {
        const auto* selection = boundSelection();
        return selection && selection->mode == SelectionMode::Blend
            ? std::max(1, static_cast<int>(selection->selections.blendAxes.size())) : 1;
    }

    static int border() { return ThemeManager::instance().metrics().borderWidth; }
    static int pitch() { return QtControlSkin::current().fieldHeight() - border(); }

    QRectF band(int row) const
    {
        const qreal padding = ThemeManager::instance().metrics().spacingCompact;
        return QRectF(0, row * pitch(), width(), pitch() + border()).adjusted(padding, padding, -padding, -padding);
    }

    void paintCells(QPainter& painter, const QRectF& area, const std::vector<Cell>& cells) const
    {
        double total = 0.0;
        for (const auto& cell : cells) total += cell.weight;
        const auto& colors = ThemeManager::instance().colors();
        double left = area.left();
        for (size_t index = 0; index < cells.size(); ++index) {
            const double width = total > 0.0 ? area.width() * cells[index].weight / total : area.width() / cells.size();
            const QRectF cell(left, area.top(), width, area.height());
            left += width;
            if (width <= 0.0) continue;
            QColor fill = colors.categoricalColor(static_cast<int>(index));
            fill.setAlphaF(fill.alphaF() * 0.45);
            painter.fillRect(cell.adjusted(0.5, 0, -0.5, 0), fill);
            painter.setPen(colors.textPrimary);
            const auto metrics = painter.fontMetrics();
            const int available = static_cast<int>(cell.width() - 5);
            const QString name = metrics.elidedText(cells[index].text, Qt::ElideRight,
                available - metrics.horizontalAdvance(cells[index].suffix));
            painter.drawText(cell.adjusted(3, 0, -2, 0), Qt::AlignVCenter | Qt::AlignLeft, name.size() > 1
                ? name + cells[index].suffix : metrics.elidedText(cells[index].text, Qt::ElideRight, available));
        }
    }

    QUuid item_;
};

QString conditionText(const SelectionMatchRow& row, const SelectionData& data)
{
    QStringList parts{targetName(row)};
    for (const auto& axis : data.matchAxes) {
        const auto cell = row.cells.find(axis);
        if (cell == row.cells.end()) continue;
        parts.append(QStringLiteral("%1: %2").arg(itemName(axis), cellText(axis, cell->second)));
    }
    return parts.join(QStringLiteral(" · "));
}

std::vector<QStringList> selectionRows(const VSelection& selection, const std::vector<SelectionTable>& tables)
{
    const auto mode = selection.mode;
    const auto& data = selection.selections;
    std::vector<QStringList> rows;
    const QString absent = QStringLiteral("—");
    if (mode == SelectionMode::Sequence) {
        size_t count = 0;
        for (const auto& table : tables) count = std::max(count, table.occurrenceRows().size());
        for (size_t index = 0; index < count; ++index) {
            QStringList cells{QString::number(index + 1)};
            for (const auto& table : tables) {
                const auto occurrences = table.occurrenceRows();
                cells.append(index < occurrences.size() ? itemName(occurrences[index].childGuid)
                    + repeatSuffix(selection, occurrences[index]) : absent);
            }
            rows.push_back(cells);
        }
        return rows;
    }
    if (mode == SelectionMode::Match) {
        size_t count = 0;
        for (const auto& table : tables) count = std::max(count, table.matchRows.size());
        for (size_t index = 0; index < count; ++index) {
            QStringList cells{QString::number(index + 1)};
            for (const auto& table : tables)
                cells.append(index < table.matchRows.size() ? conditionText(table.matchRows[index], data) : absent);
            rows.push_back(cells);
        }
        return rows;
    }
    if (mode == SelectionMode::Blend) {
        std::vector<QUuid> children;
        for (const auto& table : tables)
            for (const auto& entry : table.entries)
                if (std::find(children.begin(), children.end(), entry.childGuid) == children.end())
                    children.push_back(entry.childGuid);
        for (const auto& child : children) {
            QStringList cells{itemName(child)};
            for (const auto& table : tables) {
                const auto* member = table.member(child);
                QStringList curves;
                for (const auto& axis : data.blendAxes)
                    for (const auto& curve : member ? member->curves : std::vector<SelectionCurve>{})
                        if (curve.rowGuid == axis.guid)
                            curves.append(QStringLiteral("%1 (%2)").arg(
                                axis.variable.isNull() ? QObject::tr("(none)") : itemName(axis.variable))
                                .arg(curve.points.size()));
                cells.append(member ? curves.join(QStringLiteral(", ")) : absent);
            }
            rows.push_back(cells);
        }
        return rows;
    }
    std::vector<SelectionEntry> occurrences;
    for (const auto& table : tables)
        for (const auto& row : table.occurrenceRows())
            if (std::none_of(occurrences.begin(), occurrences.end(), [&](const SelectionEntry& entry) {
                    return entry.stableOccurrenceOrdinal == row.stableOccurrenceOrdinal;
                }))
                occurrences.push_back(row);
    for (const auto& occurrence : occurrences) {
        QStringList cells{itemName(occurrence.childGuid)};
        for (const auto& table : tables) {
            const auto entries = table.occurrenceRows();
            const auto row = std::find_if(entries.begin(), entries.end(), [&](const SelectionEntry& entry) {
                return entry.stableOccurrenceOrdinal == occurrence.stableOccurrenceOrdinal;
            });
            cells.append(row == entries.end() ? absent : QString::number(row->weight) + repeatSuffix(selection, *row));
        }
        rows.push_back(cells);
    }
    return rows;
}

void showSelectionDifferences(const QUuid& owner, QGridLayout* layout, QWidget* popup,
                              const QList<PlatformMarkValue>& values)
{
    const auto* item = ProjectManager::instance().findItemByGuid(owner);
    const auto* selection = item ? item->comp<VSelection>() : nullptr;
    if (!selection) return;
    const auto& data = selection->selections;
    const auto& shared = data.modeTables(selection->mode).shared;
    std::vector<SelectionTable> tables;
    for (const auto& entry : values)
        tables.push_back(SelectionTable::fromJson(QJsonObject::fromVariantMap(entry.value.toMap()),
            shared.occurrenceOrdinalHighWater, shared.ruleOrdinalHighWater, data.matchAxes, data.blendAxes)
            .value_or(SelectionTable{}));
    const bool identical = std::all_of(tables.begin(), tables.end(),
        [&](const SelectionTable& table) { return table.toJson() == tables.front().toJson(); });
    const QString title = selection->mode == SelectionMode::Sequence ? QStringLiteral("#")
        : selection->mode == SelectionMode::Match ? QObject::tr("Rule") : QObject::tr("Child");
    showPlatformComparison(layout, popup, title, values,
                           identical ? std::vector<QStringList>{} : selectionRows(*selection, tables),
                           QObject::tr("All platforms use the same selection list"), Qt::AlignLeft);
}

class SelectionSectionWidget : public QWidget
{
public:
    explicit SelectionSectionWidget(QWidget* parent)
        : QWidget(parent)
    {
        const int occupiedSlots = inspectorFormSlotCount(parent);
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        ThemeManager::instance().bindMetrics(layout, [layout](const ThemeMetrics& metrics) {
            layout->setSpacing(metrics.inspector.rowSpacing);
        });

        mode_ = new QComboBox(this);
        mode_->setObjectName(QStringLiteral("prop_mode"));
        mode_->setProperty("inspectorField", QStringLiteral("mode"));
        const PropertyDescriptor& modeDescriptor = selectionModeDescriptor();
        mode_->setAccessibleName(modeDescriptor.label);
        for (const EnumOption& option : modeDescriptor.options)
            mode_->addItem(option.text, option.value);
        modeRow_ = makeInspectorFormRow(
            this, QStringLiteral("mode"), modeDescriptor.label, mode_,
            {}, occupiedSlots).row;
        layout->addWidget(modeRow_);

        playType_ = new QComboBox(this);
        playType_->setObjectName(QStringLiteral("prop_playType"));
        playType_->setProperty("inspectorField", QStringLiteral("playType"));
        const auto* playTypeDescriptor = pickSchemaField(
            VSelection::schema(), QLatin1String("playType"));
        Q_ASSERT(playTypeDescriptor);
        playType_->setAccessibleName(playTypeDescriptor->label);
        playTypeRow_ = makeInspectorFormRow(
            this, playTypeDescriptor->field, playTypeDescriptor->label,
            playType_, {}, occupiedSlots).row;
        layout->addWidget(playTypeRow_);

        selections_ = new SelectionsPreview(this);
        selectionsMark_ = new PlatformLocalMarker(this);
        selectionsMark_->setValuesView([this](QGridLayout* grid, QWidget* popup, const QList<PlatformMarkValue>& values) {
            showSelectionDifferences(boundItem_ ? boundItem_->guid : QUuid{}, grid, popup, values);
        });
        selectionsRow_ = makeInspectorFormRow(
            this, QStringLiteral("selections"), tr("Selections"),
            attachPlatformMarker(selections_, selectionsMark_, this), {}, occupiedSlots).row;
        layout->addWidget(selectionsRow_);
        connect(selections_, &PreviewField::clicked, this, [this] {
            for (QWidget* current = parentWidget(); current; current = current->parentWidget())
                if (auto* panel = qobject_cast<InspectorPanel*>(current)) {
                    panel->requestEditorLaunch(QStringLiteral("selections"));
                    return;
                }
        });

        variableResponse_ = new QComboBox(this);
        variableResponse_->setObjectName(QStringLiteral("prop_variableResponse"));
        variableResponse_->setProperty("inspectorField", QStringLiteral("variableResponse"));
        const auto* responseDescriptor = pickSchemaField(
            VSelection::schema(), QLatin1String("variableResponse"));
        Q_ASSERT(responseDescriptor);
        variableResponse_->setAccessibleName(responseDescriptor->label);
        for (const EnumOption& option : responseDescriptor->options)
            variableResponse_->addItem(option.text, option.value);
        variableResponseRow_ = makeInspectorFormRow(
            this, responseDescriptor->field, responseDescriptor->label,
            variableResponse_, {}, occupiedSlots).row;
        layout->addWidget(variableResponseRow_);

        behavior_ = new QWidget(this);
        behavior_->setObjectName(QStringLiteral("selectionBehaviorPage"));
        behavior_->setProperty("inspectorField", QStringLiteral("behavior"));
        auto* behaviorLayout = new QVBoxLayout(behavior_);
        behaviorLayout->setContentsMargins(0, 0, 0, 0);
        ThemeManager::instance().bindMetrics(behaviorLayout, [behaviorLayout](const ThemeMetrics& metrics) {
            behaviorLayout->setSpacing(metrics.inspector.rowSpacing);
        });

        discipline_ = new QComboBox(behavior_);
        discipline_->setObjectName(QStringLiteral("selectionBehaviorDiscipline"));
        discipline_->addItem(tr("Draw"), static_cast<int>(RandomDiscipline::Draw));
        discipline_->addItem(tr("Shuffle"), static_cast<int>(RandomDiscipline::Shuffle));
        disciplineRow_ = makeInspectorFormRow(
            behavior_, QStringLiteral("discipline"), tr("Discipline"),
            discipline_, {}, occupiedSlots).row;
        behaviorLayout->addWidget(disciplineRow_);

        avoidRepeat_ = new QSpinBox(behavior_);
        avoidRepeat_->setKeyboardTracking(false);
        avoidRepeat_->setObjectName(QStringLiteral("selectionBehaviorAvoidRepeat"));
        avoidRepeat_->setButtonSymbols(QAbstractSpinBox::NoButtons);
        avoidRepeat_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

        QtControlSkin::setSemanticProperty(avoidRepeat_, "fieldRole",
                                           QStringLiteral("inspectorValue"));
        avoidRepeatRow_ = makeInspectorFormRow(
            behavior_, QStringLiteral("avoidRepeat"), tr("Min Repeat Gap"),
            avoidRepeat_, {}, occupiedSlots).row;

        memoryScope_ = new QComboBox(behavior_);
        memoryScope_->setObjectName(QStringLiteral("selectionBehaviorMemoryScope"));
        memoryScope_->addItem(tr("Per Emitter"), static_cast<int>(SelectionMemoryScope::PerEmitter));
        memoryScope_->addItem(tr("Global"), static_cast<int>(SelectionMemoryScope::Global));
        memoryScopeRow_ = makeInspectorFormRow(
            behavior_, QStringLiteral("memoryScope"), tr("Memory Scope"),
            memoryScope_, {}, occupiedSlots).row;

        resumeFromLast_ = new QCheckBox(behavior_);
        resumeFromLast_->setObjectName(QStringLiteral("selectionBehaviorResume"));
        QtControlSkin::setSemanticProperty(resumeFromLast_, "fieldRole",
                                           QStringLiteral("inspector"));
        resumeFromLastRow_ = makeInspectorFormRow(
            behavior_, QStringLiteral("resumeFromLast"),
            tr("Resume From Last"), resumeFromLast_, Qt::AlignLeft,
            occupiedSlots).row;
        behaviorLayout->addWidget(avoidRepeatRow_);
        behaviorLayout->addWidget(memoryScopeRow_);
        behaviorLayout->addWidget(resumeFromLastRow_);
        layout->addWidget(behavior_);

        connect(mode_, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { commitMode(); });
        connect(playType_, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { commitPlayType(); });
        connect(variableResponse_, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { commitVariableResponse(); });
        connect(discipline_, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { commitBehavior(); });
        connect(avoidRepeat_, qOverload<int>(&QSpinBox::valueChanged),
                this, [this] { commitBehavior(true); });
        connect(memoryScope_, qOverload<int>(&QComboBox::currentIndexChanged),
                this, [this] { commitBehavior(); });
        connect(resumeFromLast_, &QCheckBox::toggled, this, [this] { commitBehavior(); });
        connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
                this, [this](const PlatformContext&) { refreshBehavior(); selections_->refresh(); });
        connect(&ProjectManager::instance(), &ProjectManager::itemRenamed,
                selections_, [this] { selections_->refresh(); });

        placeholder_ = new QLabel(
            QObject::tr("Selection behavior is unavailable for this mode."), this);
        placeholder_->setObjectName(QStringLiteral("selectionSectionPlaceholder"));
        placeholder_->setProperty("textRole", QStringLiteral("muted"));
        placeholder_->setWordWrap(true);
        reserveInspectorContentSlots(placeholder_, InspectorContentInset::Page);
        layout->addWidget(placeholder_);

        connect(&ProjectManager::instance(), &ProjectManager::itemPropertyChanged, this,
                 [this](ProjectItem* item, const QString& property, const QObject*) {
            if (!boundItem_)
                return;
            selections_->refresh();
            if (item == boundItem_
                && (property == QStringLiteral("mode")
                    || property == QStringLiteral("playType")
                    || property == QStringLiteral("variableResponse")
                    || property == QStringLiteral("behavior")
                    || property == QStringLiteral("selections")
                    || property == QStringLiteral("childOrder"))) {
                if (property == QStringLiteral("behavior") || property == QStringLiteral("selections"))
                    refreshBehavior();
                else
                    refresh();
                reapplyPanelSearch();
            }
        }, Qt::QueuedConnection);
        connect(&ProjectManager::instance(), &ProjectManager::itemDeleted, this,
                [this](ProjectItem* item) {
            if (item == boundItem_)
                setBoundItem(nullptr);
        });
        connect(&ProjectManager::instance(), &ProjectManager::projectClosed, this,
                [this] { setBoundItem(nullptr); });
    }

    void setBoundItem(ProjectItem* item)
    {
        ensurePanelConnections();
        boundItem_ = item;
        const PropertyDescriptor& descriptor = selectionModeDescriptor();
        const QUuid guid = item ? item->guid : QUuid();
        const auto type = item ? item->type : ProjectItem::Type::Container;
        const QString name = item ? item->name : QString();
        ContextInfo::tag(
            modeRow_, ContextTopic::forField(
                descriptor.ownerComponent, descriptor.field, descriptor.label,
                guid, type, name));
        const auto tagBehavior = [&](QWidget* row, const QString& field, const QString& label) {
            ContextInfo::tag(row, ContextTopic::forField(
                ComponentType::Selection, field, label, guid, type, name));
        };
        tagBehavior(selectionsRow_, QStringLiteral("selections"), QStringLiteral("Selections"));
        tagBehavior(variableResponseRow_, QStringLiteral("variableResponse"), QStringLiteral("Variable Response"));
        tagBehavior(playTypeRow_, QStringLiteral("playType"), QStringLiteral("Play Type"));
        tagBehavior(disciplineRow_, QStringLiteral("discipline"), QStringLiteral("Discipline"));
        tagBehavior(avoidRepeatRow_, QStringLiteral("avoidRepeat"), QStringLiteral("Min Repeat Gap"));
        tagBehavior(memoryScopeRow_, QStringLiteral("memoryScope"), QStringLiteral("Memory Scope"));
        tagBehavior(resumeFromLastRow_, QStringLiteral("resumeFromLast"), QStringLiteral("Resume From Last"));
        selections_->bind(item);
        PlatformLocalAddress address;
        address.kind = PlatformLocalAddress::Kind::Selections;
        address.field = QStringLiteral("selections");
        selectionsMark_->bind(item, item ? std::optional(address) : std::nullopt);
        refresh();
    }

private:
    void ensurePanelConnections()
    {
        if (searchConnected_)
            return;
        for (QWidget* current = parentWidget(); current;
             current = current->parentWidget()) {
            if (auto* panel = qobject_cast<InspectorPanel*>(current)) {
                connect(panel, &InspectorPanel::searchFilterChanged, this,
                        [this](const QString& text) {
                    if (text.isEmpty())
                        refresh();
                });
                searchConnected_ = true;
                return;
            }
        }
    }

    void reapplyPanelSearch()
    {
        for (QWidget* current = parentWidget(); current;
             current = current->parentWidget()) {
            if (auto* panel = qobject_cast<InspectorPanel*>(current)) {
                panel->reapplySearchFilter();
                return;
            }
        }
    }

    void commitMode()
    {
        if (!boundItem_)
            return;
        const ActionResult result = ActionManager::instance().execute(
            QStringLiteral("set_item_property"),
            {{QStringLiteral("authoring_handle"),
              static_cast<qint64>(boundItem_->objectID)},
             {QStringLiteral("property"), QStringLiteral("mode")},
             {QStringLiteral("value"), mode_->currentData().toInt()}},
            ActionSource::GUI, mode_);
        if (!result.success) {
            refresh();
            return;
        }
        for (QWidget* current = parentWidget(); current;
             current = current->parentWidget()) {
            if (auto* panel = qobject_cast<InspectorPanel*>(current)) {
                panel->requestEditorLaunch(QStringLiteral("selections"));
                emit panel->propertyChanged();
                return;
            }
        }
    }

    void commitPlayType()
    {
        if (!boundItem_) return;
        const ActionResult result = ActionManager::instance().execute(
            QStringLiteral("set_item_property"),
            {{QStringLiteral("authoring_handle"), static_cast<qint64>(boundItem_->objectID)},
             {QStringLiteral("property"), QStringLiteral("playType")},
             {QStringLiteral("value"), playType_->currentData().toInt()}},
            ActionSource::GUI, playType_);
        if (!result.success) refresh();
    }

    void commitVariableResponse()
    {
        if (!boundItem_) return;
        const ActionResult result = ActionManager::instance().execute(
            QStringLiteral("set_item_property"),
            {{QStringLiteral("authoring_handle"), static_cast<qint64>(boundItem_->objectID)},
             {QStringLiteral("property"), QStringLiteral("variableResponse")},
             {QStringLiteral("value"), variableResponse_->currentData().toInt()}},
            ActionSource::GUI, variableResponse_);
        if (!result.success) refresh();
    }

    void commitBehavior(bool editAvoidRepeat = false)
    {
        if (refreshingBehavior_ || !boundItem_) return;
        const auto* current = boundItem_->comp<VSelection>();
        if (!current) return;
        SelectionBehaviorDef behavior = current->behavior;
        behavior.discipline = static_cast<RandomDiscipline>(discipline_->currentData().toInt());
        if (editAvoidRepeat) behavior.avoidRepeat = avoidRepeat_->value();
        behavior.memoryScope = static_cast<SelectionMemoryScope>(memoryScope_->currentData().toInt());
        behavior.resumeFromLast = resumeFromLast_->isChecked();
        const ActionResult result = ActionManager::instance().execute(
            QStringLiteral("set_item_property"),
            {{QStringLiteral("authoring_handle"), static_cast<qint64>(boundItem_->objectID)},
             {QStringLiteral("property"), QStringLiteral("behavior")},
             {QStringLiteral("value"), ContainerBehaviorSemantics::toJson(behavior)}},
            ActionSource::GUI, this);
        if (!result.success) refresh();
    }

    void refreshBehavior()
    {
        const auto* selection = boundItem_ ? boundItem_->comp<VSelection>() : nullptr;
        if (!selection) return;
        refreshingBehavior_ = true;
        const auto visibility = ContainerBehaviorSemantics::visibilityFor(*selection);
        disciplineRow_->setVisible(visibility.discipline);
        avoidRepeatRow_->setVisible(visibility.avoidRepeat);
        memoryScopeRow_->setVisible(visibility.memoryScope);
        resumeFromLastRow_->setVisible(visibility.resumeFromLast);
        discipline_->setCurrentIndex(discipline_->findData(static_cast<int>(selection->behavior.discipline)));
        const auto scope = currentWorldPlatformScope(PlatformContextService::instance().context());
        QList<uint32_t> occurrenceOrdinals;
        for (const auto& occurrence : selection->selections.table(selection->mode, scope).occurrenceRows())
            occurrenceOrdinals.push_back(occurrence.stableOccurrenceOrdinal);
        avoidRepeat_->setRange(0, ContainerBehaviorSemantics::maxAvoidRepeat(*selection, occurrenceOrdinals, scope));
        avoidRepeat_->setValue(ContainerBehaviorSemantics::effectiveAvoidRepeat(*selection, scope));
        memoryScope_->setCurrentIndex(memoryScope_->findData(static_cast<int>(selection->behavior.memoryScope)));
        resumeFromLast_->setChecked(selection->behavior.resumeFromLast);
        refreshingBehavior_ = false;
    }

    void refresh()
    {
        const auto* selection = boundItem_ ? boundItem_->comp<VSelection>() : nullptr;
        mode_->setEnabled(selection != nullptr);
        selectionsRow_->setVisible(selection != nullptr);
        selectionsMark_->refresh();
        if (selection) {
            QSignalBlocker blocker(mode_);
            mode_->setCurrentIndex(mode_->findData(
                static_cast<int>(selection->mode)));
        }
        const bool variableDriven = selection
            && (selection->mode == SelectionMode::Match || selection->mode == SelectionMode::Blend);
        variableResponseRow_->setVisible(variableDriven);
        variableResponse_->setEnabled(variableDriven);
        if (selection) {
            QSignalBlocker blocker(variableResponse_);
            variableResponse_->setCurrentIndex(variableResponse_->findData(
                static_cast<int>(selection->variableResponse())));
        }
        const bool behavior = selection && !variableDriven;
        playTypeRow_->setVisible(selection && ContainerBehaviorSemantics::visibilityFor(*selection).playType);
        if (selection) {
            QSignalBlocker blocker(playType_);
            playType_->clear();
            for (const EnumOption& option : playTypeOptions(selection->mode)) {
                playType_->addItem(option.text, option.value);
                playType_->setItemData(playType_->count() - 1,
                    playTypeToolTip(selection->mode, option.value.toInt()), Qt::ToolTipRole);
            }
            playType_->setCurrentIndex(playType_->findData(selection->getField(QStringLiteral("playType"))));
            playType_->setToolTip(playType_->currentData(Qt::ToolTipRole).toString());
        }
        behavior_->setVisible(behavior);
        placeholder_->setVisible(!selection);
        if (behavior) refreshBehavior();
    }

    ProjectItem* boundItem_ = nullptr;
    QWidget* modeRow_ = nullptr;
    QComboBox* mode_ = nullptr;
    QWidget* selectionsRow_ = nullptr;
    SelectionsPreview* selections_ = nullptr;
    PlatformLocalMarker* selectionsMark_ = nullptr;
    QWidget* playTypeRow_ = nullptr;
    QComboBox* playType_ = nullptr;
    QWidget* variableResponseRow_ = nullptr;
    QComboBox* variableResponse_ = nullptr;
    QWidget* behavior_ = nullptr;
    QWidget* disciplineRow_ = nullptr;
    QComboBox* discipline_ = nullptr;
    QWidget* avoidRepeatRow_ = nullptr;
    QSpinBox* avoidRepeat_ = nullptr;
    QWidget* memoryScopeRow_ = nullptr;
    QComboBox* memoryScope_ = nullptr;
    QWidget* resumeFromLastRow_ = nullptr;
    QCheckBox* resumeFromLast_ = nullptr;
    bool refreshingBehavior_ = false;
    bool searchConnected_ = false;
    QLabel* placeholder_ = nullptr;
};

}

QWidget* SelectionSectionProvider::build(QWidget* parent)
{
    auto* section = new QWidget(parent);
    auto* content = new QVBoxLayout(section);
    content->setContentsMargins(0, 0, 0, 0);
    ThemeManager::instance().bindMetrics(content, [content](const ThemeMetrics& metrics) {
        content->setSpacing(metrics.inspector.rowSpacing);
    });
    auto* widget = new SelectionSectionWidget(section);
    widget->setObjectName(QStringLiteral("selectionSectionContent"));
    content->addWidget(widget);
    return section;
}

void SelectionSectionProvider::bind(QWidget* widget, ProjectItem* item)
{
    if (!widget)
        return;
    if (auto* content = widget->findChild<QWidget*>(
            QStringLiteral("selectionSectionContent")))
        static_cast<SelectionSectionWidget*>(content)->setBoundItem(item);
}

void registerSelectionSectionProvider()
{
    InspectorCustomizationRegistry::instance().registerSectionProvider(
        ProjectItem::Type::Container, QStringLiteral("selection"),
        std::make_unique<SelectionSectionProvider>());
}

}
