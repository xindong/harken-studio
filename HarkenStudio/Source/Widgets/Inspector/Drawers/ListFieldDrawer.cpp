
#include "ListFieldDrawer.h"
#include "Widgets/Inspector/InspectorLayout.h"

#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"
#include "Core/QtControlSkin.h"
#include "Widgets/Common/TableWidget.h"
#include "Widgets/Common/LayoutDebugTint.h"
#include "Widgets/Common/ListFooter.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Common/ParameterSlider.h"
#include "Widgets/Common/ParameterValueEditor.h"
#include "Widgets/Selector/ObjectRefWidget.h"
#include "Widgets/Selector/RefDomainAdapter.h"
#include "Widgets/Selector/SelectorWindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Common/NumericToolTip.h"
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionButton>
#include <QToolButton>
#include "Core/ToolTip.h"
#include <QVBoxLayout>
#include <QValidator>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace harken::studio {

namespace {

int floatReadOnlyWidth() { return ThemeManager::instance().metrics().parameter.valueMinimumWidth; }
int floatEditorWidth()
{
    const auto& metrics = ThemeManager::instance().metrics();
    return metrics.parameter.labelMinimumWidth + metrics.spacingSmall + floatReadOnlyWidth();
}

constexpr int kLeadColWeight = 220;
constexpr int kTailColWeight = 200;

class ListCheckBox final : public QCheckBox
{
public:
    explicit ListCheckBox(QWidget* parent) : QCheckBox(parent)
    {
        setAttribute(Qt::WA_LayoutUsesWidgetRect);
    }

    QSize sizeHint() const override
    {
        QStyleOptionButton option;
        initStyleOption(&option);
        return style()->subElementRect(QStyle::SE_CheckBoxIndicator, &option, this).size();
    }
};

class ListElementValidator : public QValidator
{
public:
    ListElementValidator(std::function<QString(const QString&)> validate, QObject* parent)
        : QValidator(parent), validate_(std::move(validate)) {}

    State validate(QString& input, int&) const override
    {
        return validate_(input).isEmpty() ? Acceptable : Intermediate;
    }

private:
    std::function<QString(const QString&)> validate_;
};

// Column tint by editor kind, mirroring the Steps palette: stretch column
// yellow (Flex), numeric columns cyan (ColDelay), choice columns indigo
// (ColType), anything else pink (ColToggle).
DebugTint::Role columnTintRole(const PropertyDescriptor& ed, bool stretch)
{
    if (stretch)
        return DebugTint::Role::Flex;
    switch (ed.type) {
        case PropType::Float:
        case PropType::Int:  return DebugTint::Role::ColDelay;
        case PropType::Enum:
        case PropType::Bool: return DebugTint::Role::ColType;
        default:             return DebugTint::Role::ColToggle;
    }
}

// A list that declares a FieldDomain is an anchored table: its integer column
// is an anchor over that domain, and the domain is a window rather than a
// fence. Authoring stays inside the window — the anchor editor is capped to it
// and a new row takes the lowest free anchor in it — while a row the window has
// moved off keeps its place in the value and simply stops being drawn, so
// widening the domain brings it back untouched.
class ListFieldWidget : public QWidget
{
public:
    ListFieldWidget(const PropertyDescriptor& d, QWidget* parent)
        : QWidget(parent), desc_(d)
    {
        hasRowOrder_ = !desc_.elementSchema.empty()
            && desc_.elementSchema.front().type == PropType::Int
            && desc_.elementSchema.front().flags.state;
        for (size_t ci = 0; ci < desc_.elementSchema.size(); ++ci)
            if (desc_.elementSchema[ci].type == PropType::Int
                && desc_.elementSchema[ci].field != QLatin1String("order"))
            {
                anchorCol_ = static_cast<int>(ci);
                break;
            }
        computeDefaultShares();

        auto* v = new QVBoxLayout(this);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);

        box_ = new TableWidget(desc_.listPresentation == ListPresentation::Display
            ? TableOptions::display(TableBodySizing::Content) : TableOptions{}, this);
        box_->setSelectionClearHandler([this] { selectRow(-1); });
        box_->setRowSelectionHandler([this](QWidget* row) {
            selectRow(row->property("rowIndex").toInt());
        });
        v->addWidget(box_);
        buildHeader();
        rows_ = box_->rowsWidget();
        if (hasRowOrder_ && !d.flags.readOnly)
            box_->setRowMoveHandler([this](int from, int to) {
                finishPreview();
                if (anchored() && anchorCol_ == 0 && hasRowOrder_) {
                    QList<int> positions;
                    QVariantList entries;
                    for (int i = 0; i < value_.size(); ++i)
                        if (inWindow(value_[i].toMap())) {
                            positions.append(i);
                            entries.append(value_[i]);
                        }
                    const int source = positions.indexOf(from);
                    const int target = positions.indexOf(to);
                    if (source < 0 || target < 0) return;
                    entries.move(source, target);
                    for (int i = 0; i < positions.size(); ++i) {
                        auto entry = entries[i].toMap();
                        if (anchored())
                            entry[anchorField()] = value_[positions[i]].toMap().value(anchorField());
                        value_[positions[i]] = entry;
                    }
                } else {
                    value_.move(from, to);
                }
                rebuildRows();
                const QPointer<ListFieldWidget> self(this);
                notify();
                if (self) self->selectRow(to);
            }, [this](int, int) {
                return canEdit();
            });

        if (!d.flags.readOnly) {
            footer_ = buildFooter();
        }

        qApp->installEventFilter(this);
    }

    ~ListFieldWidget() override
    {
        finishPreview();
        SelectorWindow::dismiss(this);
    }

    void setBoundItem(ProjectItem* item)
    {
        const QUuid guid = item ? item->guid() : QUuid();
        if (boundObjectGuid_ != guid) {
            boundObjectGuid_ = guid;
            cancelEdits();
        }
    }

    void setReadOnly(bool readOnly)
    {
        if (runtimeReadOnly_ == readOnly)
            return;
        runtimeReadOnly_ = readOnly;
        if (footer_)
            footer_->setVisible(!isReadOnly());
        cancelEdits();
    }

    bool isReadOnly() const
    {
        return desc_.flags.readOnly || runtimeReadOnly_;
    }

    bool canEdit() const
    {
        return isEnabled() && !isReadOnly() && (!editGuard_ || editGuard_());
    }

    void setEditGuard(std::function<bool()> guard)
    {
        editGuard_ = std::move(guard);
        cancelEdits(true);
    }

    void cancelEdits(bool preserveRows = false)
    {
        if (!preserveRows) box_->clearSelection();
        finishPreview();
        ++selectionGeneration_;
        SelectorWindow::dismiss(this);
        if (addMenu_) addMenu_->close();
        if (preserveRows)
            cancelRowEdits();
        else
            rebuildRows();
    }

    void setValue(const QVariant& v)
    {
        const bool orderedAnchors = hasRowOrder_ && anchorCol_ == 0;
        const QVariant selectedId = orderedAnchors && selected_ >= 0 && selected_ < value_.size()
            ? value_[selected_].toMap().value(QStringLiteral("id")) : QVariant();
        auto next = v.toList();
        if (hasRowOrder_ && anchorCol_ == 0)
            std::stable_sort(next.begin(), next.end(), [this](const auto& a, const auto& b) {
                return a.toMap().value(anchorField()).toInt() < b.toMap().value(anchorField()).toInt();
            });
        bool sameRows = value_.size() == next.size();
        for (int row = 0; sameRows && row < next.size(); ++row) {
            if (value_[row].toMap().value(QStringLiteral("id")) != next[row].toMap().value(QStringLiteral("id")))
                sameRows = false;
            for (const auto& field : desc_.elementSchema)
                if (field.type == PropType::ObjectRef
                    && value_[row].toMap().value(field.field) != next[row].toMap().value(field.field))
                    sameRows = false;
        }
        if (value_ != next) {
            cancelAnchorEdit();
            ++selectionGeneration_;
            SelectorWindow::dismiss(this);
            if (addMenu_) addMenu_->close();
        }
        value_ = next;
        if (desc_.flags.readOnly)
            setVisible(!value_.isEmpty());
        if (!sameRows || !refreshRows())
            rebuildRows();
        if (selectedId.isValid()) {
            int selectedRow = -1;
            for (int row = 0; row < value_.size(); ++row)
                if (value_[row].toMap().value(QStringLiteral("id")) == selectedId
                    && inWindow(value_[row].toMap())) {
                    selectedRow = row;
                    break;
                }
            selectRow(selectedRow);
        }
    }

    void setDomain(const FieldDomain& domain)
    {
        const bool sameWindow = domain_
            && qFuzzyCompare(domain_->min + 1.0, domain.min + 1.0)
            && qFuzzyCompare(domain_->max + 1.0, domain.max + 1.0);
        domain_ = domain;
        if (!sameWindow) {
            box_->clearSelection();
            rebuildRows();
        }
    }

    void setOnChange(std::function<void(const QVariant&)> cb) { onChange_ = std::move(cb); }

    void setPreviewCallbacks(std::function<void(const QVariant&)> preview, std::function<void()> finished)
    {
        onPreview_ = std::move(preview);
        onPreviewFinished_ = std::move(finished);
    }

    void setCellDecorator(std::function<QWidget*(QWidget*, const QVariantMap&, const QString&)> decorator)
    {
        cellDecorator_ = std::move(decorator);
        rebuildRows();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (anchorEdit_ && watched == anchorEdit_) {
            if (event->type() == QEvent::FocusOut
                && anchorEdit_->text() == static_cast<QLabel*>(anchorEdit_->parentWidget())->text()) {
                cancelAnchorEdit();
            } else if (event->type() == QEvent::KeyPress
                && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
                const QPointer<QWidget> number(anchorEdit_->parentWidget());
                cancelAnchorEdit();
                if (number) number->setFocus(Qt::OtherFocusReason);
                return true;
            }
        } else if (anchorEdit_ && watched == anchorEdit_->parentWidget()
                   && event->type() == QEvent::Resize) {
            anchorEdit_->setGeometry(anchorEdit_->parentWidget()->contentsRect());
        }
        if (event->type() == QEvent::MouseButtonDblClick
            && static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton
            && anchored() && anchorCol_ == 0 && hasRowOrder_ && canEdit()) {
            auto* number = qobject_cast<QLabel*>(watched);
            if (number && number->property("tableRowNumber").toBool()
                && std::find(rowWidgets_.begin(), rowWidgets_.end(), number->parentWidget())
                    != rowWidgets_.end()) {
                beginAnchorEdit(number);
                return true;
            }
        }
        if (event->type() == QEvent::MouseButtonPress && isEnabled()
            && watched->isWidgetType())
        {
            auto* w = static_cast<QWidget*>(watched);
            QWidget* rowHost = w;
            while (rowHost && rowHost->parentWidget() != rows_)
                rowHost = rowHost->parentWidget();
            if (rowHost && rowHost->property("rowIndex").isValid())
            {
                selectRow(rowHost->property("rowIndex").toInt());
            }
            else if (selected_ >= 0 && w != this && !isAncestorOf(w)
                     && w->window() == window())
            {
                selectRow(-1);
            }
        }
        return QWidget::eventFilter(watched, event);
    }

private:
    QWidget* buildHeader()
    {
        QList<TableColumn> columns;
        for (size_t i = 0; i < desc_.elementSchema.size(); ++i) {
            const auto& field = desc_.elementSchema[i];
            columns.append({field.field, field.label.isEmpty() ? field.field : field.label,
                            defaultShares_[i]});
        }
        box_->setColumns(desc_.field, columns);
        applyInspectorTableDescriptor(box_, desc_);
        for (size_t i = 0; i < desc_.elementSchema.size(); ++i)
            box_->headerCell(static_cast<int>(i))->setToolTip(desc_.elementSchema[i].toolTip);
        return box_->header();
    }

    void computeDefaultShares()
    {
        const int last = static_cast<int>(desc_.elementSchema.size()) - 1;
        defaultShares_.assign(desc_.elementSchema.size(), 0);
        int sum = 0;
        for (int ci = 0; ci <= last; ++ci)
        {
            if (hasRowOrder_ && ci == 0) continue;
            const auto& ed = desc_.elementSchema[ci];
            int weight = 0;
            if (ci == last)
                weight = kTailColWeight;
            else if (ci == (hasRowOrder_ ? 1 : 0))
                weight = kLeadColWeight;
            else if (ed.type == PropType::Float)
                weight = ((ed.flags.readOnly || desc_.flags.readOnly)
                              ? floatReadOnlyWidth() : floatEditorWidth())
                    + 2 * ThemeManager::instance().metrics().table.cellPaddingX;
            else if (ed.type == PropType::Enum || ed.type == PropType::ObjectRef || ed.type == PropType::String)
                weight = kTailColWeight;
            defaultShares_[ci] = weight;
            sum += weight;
        }
        for (int& s : defaultShares_)
            s = s * 1000 / sum;
    }

    QWidget* buildFooter()
    {
        auto* foot = box_->footer();
        DebugTint::tint(foot, DebugTint::Role::Foot);
        addBtn_ = foot->addButton();
        addBtn_->setObjectName(QStringLiteral("listAdd_") + desc_.field);
        removeBtn_ = foot->removeButton();
        removeBtn_->setObjectName(QStringLiteral("listRemoveSelected_") + desc_.field);

        QObject::connect(addBtn_, &QToolButton::clicked, this, [this]() { beginAddElement(); });
        QObject::connect(removeBtn_, &QToolButton::clicked, this, [this]() {
            if (!canEdit() || selected_ < 0 || selected_ >= value_.size()) return;
            box_->removeSelectedRow([this] {
                const auto previousSize = value_.size();
                value_.removeAt(selected_);
                rebuildRows();
                const QPointer<ListFieldWidget> self(this);
                notify();
                return self && self->value_.size() < previousSize;
            });
        });

        return foot;
    }

    void selectRow(int index)
    {
        if (selected_ == index)
            return;
        selected_ = index;
        for (QWidget* row : rowWidgets_)
        {
            row->setProperty("selected", row->property("rowIndex").toInt() == index);
            row->style()->unpolish(row);
            row->style()->polish(row);
        }
        if (removeBtn_)
            removeBtn_->setEnabled(canEdit() && index >= 0 && index < value_.size());
    }

    bool anchored() const { return domain_.has_value() && anchorCol_ >= 0; }

    QString anchorField() const { return desc_.elementSchema[anchorCol_].field; }

    QString anchorError(int row, const QString& text) const
    {
        bool ok = false;
        const int anchor = text.toInt(&ok);
        if (!ok || text != text.trimmed())
            return tr("Index must be an integer");
        const double low = std::max(0.0, std::ceil(domain_->min));
        const double high = std::min(16777216.0, std::floor(domain_->max));
        if (anchor < low || anchor > high)
            return tr("Index must be within the current range (%1 to %2)").arg(low).arg(high);
        for (int i = 0; i < value_.size(); ++i)
            if (i != row && value_[i].toMap().value(anchorField()).toInt() == anchor)
                return tr("Index %1 is already in use").arg(anchor);
        return {};
    }

    void cancelAnchorEdit()
    {
        if (!anchorEdit_) return;
        auto* edit = anchorEdit_.data();
        anchorEdit_.clear();
        const QSignalBlocker blocker(edit);
        edit->hide();
        edit->deleteLater();
        box_->setColumnMinimumWidth(0, 0);
    }

    void beginAnchorEdit(QLabel* number)
    {
        cancelAnchorEdit();
        const int row = number->parentWidget()->property("rowIndex").toInt();
        selectRow(row);
        auto* edit = new QLineEdit(number->text(), number);
        anchorEdit_ = edit;
        edit->setObjectName(QStringLiteral("listAnchorEditor"));
        edit->setAlignment(Qt::AlignCenter);
        edit->ensurePolished();
        const int digits = QString::number(static_cast<int>(
            std::clamp(std::floor(domain_->max), 0.0, 16777216.0))).size();
        ThemeManager::instance().bindMetrics(edit,
            [this, number, edit, digits](const ThemeMetrics&) {
                const auto margins = number->contentsMargins();
                box_->setColumnMinimumWidth(0, edit->minimumSizeHint().width()
                    + edit->fontMetrics().horizontalAdvance(QString(digits, QLatin1Char('8')))
                    + margins.left() + margins.right());
                box_->refreshLayout();
            });
        edit->setGeometry(number->contentsRect());
        edit->setValidator(new ListElementValidator([this, row](const QString& text) {
            return anchorError(row, text);
        }, edit));
        QObject::connect(edit, &QLineEdit::textChanged, this, [this, edit, row] {
            const QString error = anchorError(row, edit->text());
            edit->setToolTip(error);
            QtControlSkin::setSemanticProperty(edit, "inputInvalid", !error.isEmpty());
        });
        QObject::connect(edit, &QLineEdit::editingFinished, this,
            [this, edit, row, generation = rowGeneration_,
             id = value_[row].toMap().value(QStringLiteral("id"))] {
                if (anchorEdit_ != edit || generation != rowGeneration_ || !canEdit()
                    || row >= value_.size()
                    || value_[row].toMap().value(QStringLiteral("id")) != id
                    || !anchorError(row, edit->text()).isEmpty()) return;
                const int anchor = edit->text().toInt();
                const bool restoreFocus = edit->hasFocus();
                selectRow(row);
                cancelAnchorEdit();
                auto entry = value_[row].toMap();
                const bool changed = entry.value(anchorField()).toInt() != anchor;
                if (changed) {
                    entry[anchorField()] = anchor;
                    auto next = value_;
                    next[row] = entry;
                    setValue(next);
                }
                if (restoreFocus)
                    for (size_t i = 0; i < rowWidgets_.size(); ++i)
                        if (rowWidgets_[i]->property("selected").toBool()) {
                            rowEditors_[i][0].editor->setFocus(Qt::OtherFocusReason);
                            break;
                        }
                if (changed) notify();
            });
        edit->show();
        edit->setFocus(Qt::MouseFocusReason);
        edit->selectAll();
    }

    bool inWindow(const QVariantMap& elem) const
    {
        if (!anchored())
            return true;
        const double anchor = elem.value(anchorField()).toDouble();
        return anchor >= domain_->min && anchor <= domain_->max;
    }

    std::optional<int> freeAnchor() const
    {
        if (!anchored())
            return std::nullopt;
        QSet<int> used;
        for (const QVariant& e : value_)
            used.insert(e.toMap().value(anchorField()).toInt());
        const bool labelIndex = anchorCol_ == 0 && hasRowOrder_;
        const double low = labelIndex ? std::max(0.0, std::ceil(domain_->min)) : std::ceil(domain_->min);
        const double upper = labelIndex ? std::min(16777216.0, std::floor(domain_->max)) : std::floor(domain_->max);
        if (low > upper) return std::nullopt;
        const int high = static_cast<int>(upper);
        for (int anchor = static_cast<int>(low); anchor <= high; ++anchor)
            if (!used.contains(anchor))
                return anchor;
        return std::nullopt;
    }

    QVariantMap defaultElement() const
    {
        QVariantMap elem;
        for (const auto& ed : desc_.elementSchema)
            if (!ed.flags.state) elem[ed.field] = ed.def;
        if (const std::optional<int> anchor = freeAnchor())
            elem[anchorField()] = *anchor;
        if (hasRowOrder_ && anchorCol_ == 0)
            elem[QStringLiteral("id")] = QUuid::createUuid().toString(QUuid::WithoutBraces);
        return elem;
    }

    void beginAddElement()
    {
        if (!canEdit() || (anchored() && !freeAnchor())) return;
        if (desc_.listAddChoiceField.isEmpty()) {
            addElement(defaultElement());
            return;
        }
        const auto choice = std::find_if(desc_.elementSchema.begin(), desc_.elementSchema.end(),
            [this](const auto& field) { return field.field == desc_.listAddChoiceField; });
        if (choice == desc_.elementSchema.end() || choice->options.empty()) return;
        if (addMenu_) addMenu_->close();
        addMenu_ = new QMenu(this);
        addMenu_->setObjectName(QStringLiteral("listAddMenu_") + desc_.field);
        addMenu_->setAttribute(Qt::WA_DeleteOnClose);
        const uint64_t generation = ++selectionGeneration_;
        for (const auto& option : choice->options) {
            auto* action = addMenu_->addAction(option.addActionText.isEmpty() ? option.text : option.addActionText);
            action->setData(option.value);
            QObject::connect(action, &QAction::triggered, this,
                [this, generation, ownerAtOpen = boundObjectGuid_, field = choice->field, value = option.value] {
                    QMetaObject::invokeMethod(this, [this, generation, ownerAtOpen, field, value] {
                        if (generation != selectionGeneration_ || ownerAtOpen != boundObjectGuid_ || !canEdit()) return;
                        auto element = defaultElement();
                        element[field] = value;
                        addElement(element);
                    }, Qt::QueuedConnection);
                });
        }
        addMenu_->popup(addBtn_->mapToGlobal(QPoint(0, addBtn_->height())));
    }

    void addElement(const QVariantMap& initialElement)
    {
        if (!canEdit() || (anchored() && !freeAnchor()))
            return;
        const PropertyDescriptor* refEd = nullptr;
        for (const auto& ed : desc_.elementSchema)
            if (ed.type == PropType::ObjectRef && ed.refFilter != 0) { refEd = &ed; break; }

        if (!refEd)
        {
            value_.append(initialElement);
            if (anchored() && anchorCol_ == 0 && hasRowOrder_)
                std::stable_sort(value_.begin(), value_.end(), [this](const auto& a, const auto& b) {
                    return a.toMap().value(anchorField()).toInt() < b.toMap().value(anchorField()).toInt();
                });
            rebuildRows();
            notify();
            return;
        }

        QPointer<ListFieldWidget> self(this);
        SelectorRequest req;
        req.title = QObject::tr("Add %1").arg(desc_.label.isEmpty() ? desc_.field : desc_.label);
        req.filterType = static_cast<ProjectItem::Type>(refEd->refFilter);
        if (refEd->refSelectable || refEd->refSelectableForElement || desc_.validateElement)
            req.isSelectable = [self, pred = refEd->refSelectable, field = refEd->field,
                                initialElement](const RefId& ref) {
                if (!self || ref.domain != RefDomain::ProjectObject || ref.guid.isNull()) return false;
                const QString guidStr = ref.guid.toString(QUuid::WithoutBraces);
                return (!pred || (!self->boundObjectGuid_.isNull() && pred(self->boundObjectGuid_, ref.guid)))
                    && self->elementError(self->value_.size(), field, guidStr, initialElement).isEmpty();
            };
        const uint64_t generation = ++selectionGeneration_;
        req.onSelected = [self, generation, ownerAtOpen = boundObjectGuid_,
                          filter = req.filterType, predicate = req.isSelectable,
                          field = refEd->field, initialElement](const RefId& ref) {
            if (!self || self->boundObjectGuid_ != ownerAtOpen
                || self->selectionGeneration_ != generation || !self->canEdit())
                return;
            const auto& adapter = refDomainAdapter(RefDomain::ProjectObject);
            if (ref.isNull() || !adapter.exists(ref) || !adapter.matchesFilter(ref, {filter, {}})
                || (predicate && !predicate(ref)))
                return;
            const auto elem = self->editedElement(
                initialElement, field, ref.guid.toString(QUuid::WithoutBraces));
            self->value_.append(elem);
            self->rebuildRows();
            self->notify();
        };
        SelectorWindow::open(req, this, QRect(addBtn_->mapToGlobal(QPoint()), addBtn_->size()));
    }

    void notify()
    {
        if (!canEdit())
            return;
        const auto onChange = onChange_;
        if (onChange)
            onChange(QVariant(value_));
    }

    void applyElementChange(uint64_t generation, int row, const QString& field,
                            const QVariant& v)
    {
        if (generation != rowGeneration_ || !canEdit()
            || row < 0 || row >= value_.size()) return;
        const QString error = elementError(row, field, v);
        if (!error.isEmpty()) {
            refreshRows();
            ToolTip::showText(QCursor::pos(), error, this);
            return;
        }
        selectRow(row);
        value_[row] = editedElement(value_[row].toMap(), field, v);
        refreshRows();
        notify();
    }

    QVariantMap editedElement(QVariantMap element, const QString& field, const QVariant& value) const
    {
        if (desc_.editElement) return desc_.editElement(element, field, value);
        element[field] = value;
        return element;
    }

    QString elementError(int row, const QString& field, const QVariant& value,
                         const QVariantMap& initialElement = {}) const
    {
        if (row < 0 || row > value_.size()) return {};
        auto candidate = value_;
        auto element = row == candidate.size()
            ? (initialElement.isEmpty() ? defaultElement() : initialElement) : candidate[row].toMap();
        element = editedElement(std::move(element), field, value);
        for (const auto& descriptor : desc_.elementSchema)
            if (descriptor.type == PropType::ObjectRef && descriptor.refSelectableForElement) {
                const QVariant raw = element.value(descriptor.field);
                const QUuid targetGuid = raw.metaType().id() == QMetaType::QUuid
                    ? raw.toUuid() : QUuid::fromString(raw.toString());
                if (boundObjectGuid_.isNull()
                    || !descriptor.refSelectableForElement(boundObjectGuid_, element, targetGuid))
                    return QObject::tr("The selected target is not available for these row settings.");
            }
        if (row == candidate.size())
            candidate.append(element);
        else
            candidate[row] = element;
        return desc_.validateElement ? desc_.validateElement(candidate, row, field) : QString{};
    }

    void refreshEnumOptions(QComboBox* combo, int row, const QString& field)
    {
        const QSignalBlocker blocker(combo);
        auto* model = qobject_cast<QStandardItemModel*>(combo->model());
        if (!model) return;
        for (int index = 0; index < combo->count(); ++index) {
            const QString error = elementError(row, field, combo->itemData(index));
            auto* item = model->item(index);
            item->setEnabled(error.isEmpty());
            item->setSelectable(error.isEmpty());
            item->setToolTip(error);
        }
    }

    void refreshInputValidation(QLineEdit* edit, int row, const QString& field)
    {
        const QString error = elementError(row, field, edit->text());
        edit->setToolTip(error);
        QtControlSkin::setSemanticProperty(edit, "inputInvalid", !error.isEmpty());
    }

    void previewElementChange(uint64_t generation, int row, const QString& field, double value)
    {
        if (!onPreview_ || generation != rowGeneration_ || !canEdit()
            || row < 0 || row >= value_.size()) return;
        auto preview = value_;
        preview[row] = editedElement(preview[row].toMap(), field, value);
        previewActive_ = true;
        const auto callback = onPreview_;
        callback(preview);
    }

    void finishPreview()
    {
        if (!previewActive_) return;
        previewActive_ = false;
        const auto callback = onPreviewFinished_;
        if (callback) callback();
    }

    bool refreshRows()
    {
        std::vector<int> visibleRows;
        for (int i = 0; i < value_.size(); ++i)
            if (inWindow(value_[i].toMap()))
                visibleRows.push_back(i);
        if (visibleRows.size() != rowWidgets_.size())
            return false;
        for (size_t i = 0; i < visibleRows.size(); ++i)
            if (rowWidgets_[i]->property("rowIndex").toInt() != visibleRows[i])
                return false;

        for (size_t i = 0; i < visibleRows.size(); ++i)
        {
            const QVariantMap elem = value_[visibleRows[i]].toMap();
            for (size_t ci = 0; ci < desc_.elementSchema.size(); ++ci)
            {
                if (hasRowOrder_ && ci == 0) {
                    if (anchorCol_ == 0)
                        static_cast<QLabel*>(rowEditors_[i][ci].editor)->setText(elem.value(anchorField()).toString());
                    continue;
                }
                const auto& ed = desc_.elementSchema[ci];
                const QVariant v = elem.value(ed.field, ed.def);
                const auto& rowEditor = rowEditors_[i][ci];
                QWidget* editor = rowEditor.editor;
                if (ed.type == PropType::Bool && desc_.flags.readOnly
                    && v.isValid() != (qobject_cast<QCheckBox*>(editor) != nullptr)) return false;
                const QSignalBlocker blocker(editor);
                IFieldDrawer* drawer = ed.type != PropType::Float && ed.type != PropType::List
                    ? InspectorCustomizationRegistry::instance().fieldDrawer(ed.type) : nullptr;
                if (drawer)
                    drawer->bind(editor, v, nullptr);
                else if (auto* slider = qobject_cast<ParameterSlider*>(editor)) {
                    if (!qFuzzyCompare(slider->value() + 1.0, v.toDouble() + 1.0))
                        slider->setValue(v.toDouble());
                } else if (auto* doubleSpin = qobject_cast<QDoubleSpinBox*>(editor))
                    doubleSpin->setValue(v.toDouble());
                else if (auto* intSpin = qobject_cast<QSpinBox*>(editor))
                    intSpin->setValue(v.toInt());
                else if (auto* check = qobject_cast<QCheckBox*>(editor)) {
                    check->setChecked(v.toBool());
                    refreshBoolean(check, ed, visibleRows[i]);
                }
                else if (auto* combo = qobject_cast<QComboBox*>(editor)) {
                    combo->setCurrentIndex(combo->findData(v));
                    refreshEnumOptions(combo, visibleRows[i], ed.field);
                } else if (auto* edit = qobject_cast<QLineEdit*>(editor)) {
                    if (edit->text() != v.toString()
                        && !(edit->hasFocus() && edit->property("inputInvalid").toBool()))
                        edit->setText(v.toString());
                    if (desc_.validateElement)
                        refreshInputValidation(edit, visibleRows[i], ed.field);
                } else if (auto* label = qobject_cast<QLabel*>(editor))
                    label->setText(ed.type == PropType::Float
                        ? formatDecimal(v.toDouble(), ed.decimals)
                        : v.toString());
            }
        }
        if (addBtn_)
            addBtn_->setEnabled(canEdit() && (!anchored() || freeAnchor().has_value()));
        return true;
    }

    void cancelRowEdits()
    {
        cancelAnchorEdit();
        for (QWidget* row : rowWidgets_) {
            for (auto* reference : row->findChildren<ObjectRefWidget*>())
                reference->cancelPendingSelection();
            for (auto* editor : row->findChildren<ParameterValueEditor*>())
                editor->cancelPendingInput();
            for (auto* slider : row->findChildren<ParameterSlider*>())
                slider->cancelPendingInput();
        }
    }

    void rebuildRows()
    {
        finishPreview();
        ++rowGeneration_;
        cancelRowEdits();
        for (QWidget* row : rowWidgets_) {
            if (auto* focus = QApplication::focusWidget(); focus && row->isAncestorOf(focus))
                focus->clearFocus();
        }
        auto* rl = static_cast<QVBoxLayout*>(rows_->layout());
        while (QLayoutItem* it = rl->takeAt(0))
        {
            if (QWidget* w = it->widget())
            {
                w->hide();
                w->deleteLater();
            }
            delete it;
        }
        rowWidgets_.clear();
        rowEditors_.clear();
        selected_ = -1;
        if (removeBtn_)
            removeBtn_->setEnabled(false);
        if (addBtn_)
            addBtn_->setEnabled(canEdit() && (!anchored() || freeAnchor().has_value()));

        for (int i = 0; i < value_.size(); ++i)
        {
            const QVariantMap elem = value_[i].toMap();
            if (!inWindow(elem))
                continue;

            auto* row = new QWidget(rows_);
            row->setObjectName(QStringLiteral("listRow"));
            row->setAttribute(Qt::WA_StyledBackground, true);
            DebugTint::tint(row, DebugTint::Role::Row);
            row->setProperty("rowIndex", i);
            row->setProperty("selected", false);
            row->setProperty("lastRow", false);

            auto* h = new QHBoxLayout(row);
            h->setContentsMargins(0, 0, 0, 0);
            h->setSpacing(0);

            const int last = static_cast<int>(desc_.elementSchema.size()) - 1;
            const auto& shares = defaultShares_;
            QList<QWidget*> cells;
            std::vector<RowEditor> editors;
            for (int ci = 0; ci <= last; ++ci)
            {
                if (hasRowOrder_ && ci == 0) {
                    auto* number = box_->createRowNumber(row, i, anchorCol_ == 0
                        ? elem.value(anchorField()).toInt() : static_cast<int>(rowWidgets_.size()) + 1);
                    number->setEnabled(canEdit() || desc_.flags.readOnly);
                    if (desc_.flags.readOnly) {
                        number->setProperty("dragHandleRow", QVariant());
                        number->unsetCursor();
                        number->setFocusPolicy(Qt::NoFocus);
                        number->setToolTip(QString());
                    }
                    if (anchored() && anchorCol_ == 0 && canEdit())
                        number->setToolTip(tr("Double-click to edit index; drag to move row"));
                    h->addWidget(number);
                    cells.append(number);
                    editors.push_back({number, nullptr});
                    continue;
                }
                const auto& ed = desc_.elementSchema[ci];
                const bool stretch = ci == last;
                auto* cell = box_->createCell(row);
                const QVariant value = elem.value(ed.field, ed.def);
                QWidget* editor = buildElementEditor(ed, i, value, cell, stretch);
                editors.push_back({editor, cell});
                auto* slider = qobject_cast<ParameterSlider*>(editor);
                const auto decorate = [&](QWidget* control) {
                    return cellDecorator_ ? cellDecorator_(control, elem, ed.field) : control;
                };
                QWidget* placed = slider ? editor : decorate(editor);
                // A width-capped editor in the stretch column pins to the right
                // edge; expanding editors fill the cell instead.
                DebugTint::tintContainer(cell, columnTintRole(ed, stretch));
                if (ed.type == PropType::Bool)
                    cell->addWidget(placed, 0, Qt::AlignCenter);
                else if (stretch && placed->maximumWidth() < QWIDGETSIZE_MAX)
                    cell->addWidget(placed, 0, Qt::AlignRight);
                else
                    cell->addWidget(placed, 1);
                if (slider) {
                    auto* valueEditor = new ParameterValueEditor(
                        slider->binding(), &ThemeManager::instance(), cell);
                    valueEditor->setCompact(true);
                    valueEditor->setEnabled(slider->isEnabled());
                    cell->addWidget(decorate(valueEditor));
                }
                if (shares[ci] > 0)
                {
                    // Proportional cells must stay shrinkable below their
                    // content's minimum size hint, or one wide column inflates
                    // the row's minimum width and pushes the table past the
                    // panel edge.
                    cell->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
                }
                h->addWidget(cell);
                cells.append(cell);
            }

            box_->registerRow(row, cells);
            rl->addWidget(row);
            rowWidgets_.push_back(row);
            rowEditors_.push_back(std::move(editors));
        }

        if (!rowWidgets_.empty())
            rowWidgets_.back()->setProperty("lastRow", true);
    }

    void refreshBoolean(QCheckBox* check, const PropertyDescriptor& field, int row)
    {
        if (!desc_.validateElement || field.flags.readOnly || isReadOnly()) return;
        const auto error = elementError(row, field.field, !check->isChecked());
        check->setEnabled(error.isEmpty());
        check->setToolTip(error.isEmpty() ? field.toolTip : error);
    }

    QWidget* buildElementEditor(const PropertyDescriptor& edIn, int row, const QVariant& v,
                                QWidget* parent, bool stretch)
    {
        PropertyDescriptor ed = edIn;
        ed.flags.readOnly = ed.flags.readOnly || isReadOnly();
        const uint64_t generation = rowGeneration_;

        if (ed.type == PropType::Float) {
            auto* editor = buildFloatEditor(ed, row, v, parent, stretch, edIn.flags.readOnly || desc_.flags.readOnly);
            if (ed.flags.readOnly) editor->setEnabled(desc_.flags.readOnly || !runtimeReadOnly_);
            return editor;
        }

        if (ed.type != PropType::List)
        {
            if (IFieldDrawer* drawer = InspectorCustomizationRegistry::instance().fieldDrawer(ed.type))
            {
                QWidget* w = drawer->build(ed, parent);
                drawer->bind(w, v, nullptr);
                drawer->connectChanged(w, [this, generation, row, field = ed.field](const QVariant& nv) {
                    applyElementChange(generation, row, field, nv);
                });
                if (auto* orw = qobject_cast<ObjectRefWidget*>(w))
                {
                    orw->setCompact(true);
                    orw->setCompactPickable(true);
                    QPointer<ListFieldWidget> self(this);
                    orw->setEditGuard([self, generation] {
                        return self && self->rowGeneration_ == generation && self->canEdit();
                    });
                    if (ed.refSelectable || ed.refSelectableForElement || desc_.validateElement)
                        orw->setIsSelectable([self, pred = ed.refSelectable, row, field = ed.field](const RefId& ref) {
                            if (!self || ref.domain != RefDomain::ProjectObject || ref.guid.isNull()) return false;
                            const QString guidStr = ref.guid.toString(QUuid::WithoutBraces);
                            return (!pred || (!self->boundObjectGuid_.isNull() && pred(self->boundObjectGuid_, ref.guid)))
                                && self->elementError(row, field, guidStr).isEmpty();
                        });
                }
                return w;
            }
        }

        auto finalize = [&ed](QWidget* w) {
            if (ed.flags.readOnly) w->setEnabled(false);
            return w;
        };

        switch (ed.type)
        {
            case PropType::Int:
            {
                auto* spin = new QSpinBox(parent);
                if (anchored() && ed.field == anchorField())
                    spin->setRange(static_cast<int>(std::ceil(domain_->min)),
                                   static_cast<int>(std::floor(domain_->max)));
                else
                    spin->setRange(ed.min.isValid() ? ed.min.toInt() : std::numeric_limits<int>::lowest(),
                                   ed.max.isValid() ? ed.max.toInt() : std::numeric_limits<int>::max());
                new NumericToolTip(spin, ed.unit);
                spin->setValue(v.toInt());
                QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this,
                    [this, generation, row, field = ed.field](int nv) {
                        applyElementChange(generation, row, field, nv);
                    });
                return finalize(spin);
            }
            case PropType::Bool:
            {
                if (desc_.flags.readOnly && !v.isValid()) return new QLabel(parent);
                auto* check = new ListCheckBox(parent);
                check->setChecked(v.toBool());
                refreshBoolean(check, ed, row);
                QObject::connect(check, &QCheckBox::toggled, this,
                    [this, generation, row, field = ed.field](bool nv) {
                        applyElementChange(generation, row, field, nv);
                    });
                return finalize(check);
            }
            case PropType::Enum:
            {
                auto* combo = new QComboBox(parent);
                for (const auto& o : ed.options)
                    combo->addItem(o.text, o.value);
                {
                    QSignalBlocker block(combo);
                    const int idx = combo->findData(v);
                    if (idx >= 0) combo->setCurrentIndex(idx);
                }
                refreshEnumOptions(combo, row, ed.field);
                QObject::connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                    [this, generation, row, field = ed.field, combo](int idx) {
                        if (idx < 0 || !combo->isEnabled()) return;
                        applyElementChange(generation, row, field, combo->itemData(idx));
                    });
                return finalize(combo);
            }
            case PropType::String:
            {
                if (desc_.flags.readOnly) return new QLabel(v.toString(), parent);
                auto* edit = new QLineEdit(v.toString(), parent);
                if (desc_.validateElement) {
                    edit->setValidator(new ListElementValidator(
                        [this, row, field = ed.field](const QString& text) {
                            return elementError(row, field, text);
                        }, edit));
                    QObject::connect(edit, &QLineEdit::textChanged, this,
                        [this, row, field = ed.field, edit] {
                            refreshInputValidation(edit, row, field);
                        });
                    refreshInputValidation(edit, row, ed.field);
                }
                QObject::connect(edit, &QLineEdit::editingFinished, this,
                    [this, generation, row, field = ed.field, edit]() {
                        if (!edit->hasAcceptableInput()) return;
                        applyElementChange(generation, row, field, edit->text());
                    });
                return finalize(edit);
            }
            default:
            {
                auto* label = new QLabel(v.toString(), parent);
                label->setEnabled(desc_.flags.readOnly || !runtimeReadOnly_);
                return label;
            }
        }
    }

    QWidget* buildFloatEditor(const PropertyDescriptor& ed, int row, const QVariant& v,
                              QWidget* parent, bool stretch, bool staticReadOnly)
    {
        const uint64_t generation = rowGeneration_;
        if (staticReadOnly)
        {
            auto* label = new QLabel(formatDecimal(v.toDouble(), ed.decimals), parent);
            label->setToolTip(QStringLiteral("%1 %2").arg(label->text(), ed.unit.trimmed()).trimmed());
            label->setProperty("roValue", true);
            label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            return label;
        }

        const bool ranged = ed.min.isValid() && ed.max.isValid();
        if (!ranged)
        {
            auto* spin = new DecimalSpinBox(parent);
            spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
            spin->setRange(ed.min.isValid() ? ed.min.toDouble() : std::numeric_limits<double>::lowest(),
                           ed.max.isValid() ? ed.max.toDouble() : std::numeric_limits<double>::max());
            spin->setDecimals(ed.decimals);
            spin->setKeyboardTracking(false);
            new NumericToolTip(spin, ed.unit);
            spin->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            if (stretch) {
                ThemeManager::instance().bindMetrics(spin, [spin](const ThemeMetrics& metrics) {
                    spin->setMaximumWidth(metrics.parameter.valueMinimumWidth);
                });
                spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
            }
            QtControlSkin::setSemanticProperty(spin, "fieldRole",
                                              QStringLiteral("inspectorValue"));
            spin->setValue(v.toDouble());
            QObject::connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                [this, generation, row, field = ed.field](double nv) {
                    applyElementChange(generation, row, field, nv);
                });
            return spin;
        }

        auto* slider = new ParameterSlider(QString(), parent);
        slider->setPresenterOverride(ParameterPresenterId::HorizontalSlider);
        slider->setRange(ed.min.toDouble(), ed.max.toDouble(), ed.decimals);
        slider->binding()->setDefaultValue(ed.def.isValid() ? ed.def.toDouble() : 0.0);
        if (!ed.unit.isEmpty()) slider->setSuffix(ed.unit);
        slider->setValue(v.toDouble());

        QObject::connect(slider, &ParameterSlider::valueChanged, this,
            [this, generation, row, field = ed.field](double nv) {
                applyElementChange(generation, row, field, nv);
            });
        QObject::connect(slider, &ParameterSlider::interactivePreview, this,
            [this, generation, row, field = ed.field](double value) {
                previewElementChange(generation, row, field, value);
            });
        QObject::connect(slider, &ParameterSlider::interactiveEditEnd, this,
            [this, generation, row, field = ed.field](double, double end, bool committed) {
                if (generation != rowGeneration_) return;
                const auto self = QPointer<ListFieldWidget>(this);
                if (committed)
                    applyElementChange(generation, row, field, end);
                if (self && generation == self->rowGeneration_) self->finishPreview();
            });

        return slider;
    }

    PropertyDescriptor desc_;
    TableWidget* box_ = nullptr;
    QWidget* rows_ = nullptr;
    QWidget* footer_ = nullptr;
    QToolButton* addBtn_ = nullptr;
    QPointer<QMenu> addMenu_;
    QToolButton* removeBtn_ = nullptr;
    std::vector<QWidget*> rowWidgets_;
    struct RowEditor {
        QWidget* editor;
        TableCell* cell;
    };
    std::vector<std::vector<RowEditor>> rowEditors_;
    std::vector<int> defaultShares_;
    std::optional<FieldDomain> domain_;
    QPointer<QLineEdit> anchorEdit_;
    int anchorCol_ = -1;
    int selected_ = -1;
    bool hasRowOrder_ = false;
    QVariantList value_;
    QUuid boundObjectGuid_;
    uint64_t selectionGeneration_ = 0;
    uint64_t rowGeneration_ = 0;
    bool runtimeReadOnly_ = false;
    bool previewActive_ = false;
    std::function<bool()> editGuard_;
    std::function<void(const QVariant&)> onChange_;
    std::function<void(const QVariant&)> onPreview_;
    std::function<void()> onPreviewFinished_;
    std::function<QWidget*(QWidget*, const QVariantMap&, const QString&)> cellDecorator_;
};

}

QWidget* ListFieldDrawer::build(const PropertyDescriptor& d, QWidget* parent)
{
    auto* w = new ListFieldWidget(d, parent);
    w->setObjectName(QStringLiteral("prop_") + d.field);
    return w;
}

void ListFieldDrawer::bind(QWidget* widget, const QVariant& value, ProjectItem* item)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
    {
        w->setBoundItem(item);
        w->setValue(value);
    }
}

void ListFieldDrawer::connectChanged(QWidget* widget, std::function<void(const QVariant&)> onChange)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setOnChange(std::move(onChange));
}

void ListFieldDrawer::applyDomain(QWidget* widget, const FieldDomain& domain)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setDomain(domain);
}

void ListFieldDrawer::setWidgetReadOnly(QWidget* widget, bool readOnly)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setReadOnly(readOnly);
}

void ListFieldDrawer::setWidgetEditGuard(QWidget* widget, std::function<bool()> guard)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setEditGuard(std::move(guard));
}

void ListFieldDrawer::setWidgetPreviewCallbacks(QWidget* widget,
    std::function<void(const QVariant&)> preview, std::function<void()> finished)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setPreviewCallbacks(std::move(preview), std::move(finished));
}

void ListFieldDrawer::setWidgetCellDecorator(QWidget* widget,
    std::function<QWidget*(QWidget*, const QVariantMap&, const QString&)> decorator)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->setCellDecorator(std::move(decorator));
}

void ListFieldDrawer::cancelWidgetEdits(QWidget* widget, bool preserveRows)
{
    if (auto* w = dynamic_cast<ListFieldWidget*>(widget))
        w->cancelEdits(preserveRows);
}

}
