#include "Widgets/Inspector/Providers/TimeSectionProvider.h"

#include "Core/ActionManager.h"
#include "Core/Components/VTime.h"
#include "Core/ContextInfo.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeLayout.h"
#include "Core/Timeline/TimeInheritance.h"
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Inspector/TimeFieldSchema.h"
#include "Widgets/Shared/InspectorFormRow.h"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace harken::studio {
namespace {

QString sourceToolTip(const ProjectItem& item)
{
    const ProjectItem* owner = &item;
    while (owner->comp<VTime>()->inherit) {
        const ProjectItem* parent = TimeInheritance::source(*owner);
        if (!parent) break;
        owner = parent;
    }
    if (TimeInheritance::source(*owner) || owner->comp<VTime>()->effective != TimeSettings{})
        return QObject::tr("From %1").arg(owner->name);
    return owner == &item ? QObject::tr("Default") : QObject::tr("Default, from %1").arg(owner->name);
}

class TimeSectionWidget final : public QWidget
{
public:
    explicit TimeSectionWidget(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("timeSectionContent"));
        setProperty("inspectorField", QStringLiteral("time"));
        const auto descriptor = timeInspectorDescriptor();
        const auto& tempo = descriptor.elementSchema[1];
        const auto& signature = descriptor.elementSchema[2];

        tempo_ = new DecimalSpinBox(this);
        tempo_->setObjectName(QStringLiteral("prop_tempo"));
        tempo_->setRange(tempo.min.toDouble(), tempo.max.toDouble());
        tempo_->setDecimals(tempo.decimals);
        tempo_->setAccessibleName(tempo.label);
        prepareSpinBox(tempo_);

        signature_ = new QWidget(this);
        signature_->setObjectName(QStringLiteral("prop_timeSignature"));
        numerator_ = new QSpinBox(signature_);
        numerator_->setObjectName(QStringLiteral("prop_timeSignatureNumerator"));
        numerator_->setRange(1, TimeSettings::kMaxNumerator);
        numerator_->setAccessibleName(tr("Time Signature Numerator"));
        prepareSpinBox(numerator_);
        slash_ = new QLabel(QStringLiteral("/"), signature_);
        slash_->setProperty("roValue", true);
        denominator_ = new QComboBox(signature_);
        denominator_->setObjectName(QStringLiteral("prop_timeSignatureDenominator"));
        denominator_->setAccessibleName(tr("Time Signature Denominator"));
        for (int value = 1; value <= TimeSettings::kMaxDenominator; value *= 2)
            denominator_->addItem(QString::number(value), value);
        auto* signatureLayout = new QHBoxLayout(signature_);
        signatureLayout->setContentsMargins(0, 0, 0, 0);
        ThemeLayout::spacing(signatureLayout, ThemeLayout::Space::Control);
        signatureLayout->addWidget(numerator_, 1);
        signatureLayout->addWidget(slash_);
        signatureLayout->addWidget(denominator_, 1);

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        ThemeManager::instance().bindMetrics(layout, [layout](const ThemeMetrics& metrics) {
            layout->setSpacing(metrics.inspector.rowSpacing);
        });
        const int slotCount = inspectorFormSlotCount(parent);
        tempoRow_ = makeInspectorFormRow(this, tempo.field, tempo.label, tempo_, {}, slotCount);
        signatureRow_ = makeInspectorFormRow(this, signature.field, signature.label, signature_, {}, slotCount);
        layout->addWidget(tempoRow_.row);
        layout->addWidget(signatureRow_.row);

        connect(tempo_, &QDoubleSpinBox::valueChanged, this, [this](double value) {
            commit({{QStringLiteral("tempo"), value}});
        });
        connect(numerator_, &QSpinBox::valueChanged, this, [this] { commitSignature(); });
        connect(denominator_, &QComboBox::currentIndexChanged, this, [this] { commitSignature(); });

        auto& manager = ProjectManager::instance();
        connect(&manager, &ProjectManager::itemPropertyChanged, this,
                [this](const ProjectItem*, const QString& property) {
            if (property == QLatin1String("time")) refresh();
        });
        connect(&manager, &ProjectManager::itemRenamed, this, [this] { refresh(); });
        connect(&manager, &ProjectManager::itemDeleted, this, [this](const ProjectItem* item) {
            if (item == item_) item_ = nullptr;
        });
        connect(&manager, &ProjectManager::projectClosed, this, [this] { item_ = nullptr; });
    }

    QWidget* buildHeader(QWidget* section)
    {
        auto* header = new QWidget(section);
        header->setObjectName(QStringLiteral("timeHeader"));
        auto* layout = new QHBoxLayout(header);
        layout->setContentsMargins(0, 0, 0, 0);
        inherit_ = new QCheckBox(tr("Inherit"), header);
        inherit_->setObjectName(QStringLiteral("inherit_Time"));
        layout->addWidget(inherit_);
        connect(inherit_, &QCheckBox::clicked, this, [this](bool inherit) {
            commit({{QStringLiteral("inherit"), inherit}});
        });
        section->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(section, &QWidget::customContextMenuRequested, this, [this, section](const QPoint& position) {
            showMenu(section->mapToGlobal(position));
        });
        return header;
    }

    void bind(ProjectItem* item)
    {
        item_ = item;
        const QUuid guid = item ? item->guid : QUuid();
        const auto type = item ? item->type : ProjectItem::Type::Segment;
        const QString name = item ? item->name : QString();
        for (const auto& [row, field] : {std::pair{&tempoRow_, "tempo"}, {&signatureRow_, "timeSignature"}})
            ContextInfo::tag(row->row, ContextTopic::forField(
                ComponentType::Time, QLatin1String(field), row->label->text(), guid, type, name));
        refresh();
    }

private:
    static void prepareSpinBox(QAbstractSpinBox* spin)
    {
        spin->setKeyboardTracking(false);
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        QtControlSkin::setSemanticProperty(spin, "fieldRole", QStringLiteral("inspectorValue"));
    }

    void commitSignature()
    {
        commit({{QStringLiteral("timeSignature"),
                 QStringLiteral("%1/%2").arg(numerator_->value()).arg(denominator_->currentData().toInt())}});
    }

    void commit(const QJsonObject& value)
    {
        if (!item_) return;
        ActionManager::instance().execute(QStringLiteral("set_item_property"),
            {{QStringLiteral("authoring_handle"), static_cast<qint64>(item_->objectID)},
             {QStringLiteral("property"), QStringLiteral("time")},
             {QStringLiteral("value"), value}},
            ActionSource::GUI, this);
        refresh();
    }

    void showMenu(const QPoint& position)
    {
        if (!item_) return;
        auto* menu = new QMenu(this);
        menu->setObjectName(QStringLiteral("timeMenu"));
        menu->setAttribute(Qt::WA_DeleteOnClose);
        auto* rebuild = menu->addAction(tr("Rebuild Local from Current Effective Values"));
        rebuild->setObjectName(QStringLiteral("rebuildLocal"));
        rebuild->setEnabled(TimeInheritance::source(*item_) != nullptr);
        connect(rebuild, &QAction::triggered, this, [this] {
            if (!item_) return;
            const auto& effective = item_->comp<VTime>()->effective;
            commit({{QStringLiteral("inherit"), false},
                    {QStringLiteral("tempo"), effective.tempo()},
                    {QStringLiteral("timeSignature"), effective.timeSignature()}});
        });
        menu->popup(position);
    }

    void refresh()
    {
        if (!item_ || !TimeInheritance::carriesTime(*item_)) return;
        const auto& time = *item_->comp<VTime>();
        const QSignalBlocker tempoBlocker(tempo_);
        const QSignalBlocker numeratorBlocker(numerator_);
        const QSignalBlocker denominatorBlocker(denominator_);
        tempo_->setValue(time.effective.tempo());
        numerator_->setValue(time.effective.numerator);
        denominator_->setCurrentIndex(denominator_->findData(time.effective.denominator));

        const QString source = sourceToolTip(*item_);
        const bool canInherit = TimeInheritance::source(*item_) != nullptr;
        inherit_->setEnabled(canInherit);
        inherit_->setChecked(time.inherit);
        inherit_->setToolTip(canInherit ? source
            : tr("There is no parent Container to inherit Time from"));
        for (const auto* row : {&tempoRow_, &signatureRow_}) row->label->setEnabled(!time.inherit);
        for (QWidget* field : {static_cast<QWidget*>(tempo_), static_cast<QWidget*>(numerator_),
                               static_cast<QWidget*>(slash_), static_cast<QWidget*>(denominator_)}) {
            QtControlSkin::setSemanticProperty(field->parentWidget(), "readOnlyNumbers", time.inherit);
            field->setEnabled(!time.inherit);
            field->setToolTip(source);
        }
        tempo_->setToolTip(source + QLatin1Char('\n') + tr("Quarter notes per minute"));
    }

    ProjectItem* item_ = nullptr;
    InspectorFormRow tempoRow_;
    InspectorFormRow signatureRow_;
    DecimalSpinBox* tempo_ = nullptr;
    QWidget* signature_ = nullptr;
    QSpinBox* numerator_ = nullptr;
    QLabel* slash_ = nullptr;
    QComboBox* denominator_ = nullptr;
    QCheckBox* inherit_ = nullptr;
};

}

QWidget* TimeSectionProvider::build(QWidget* parent)
{
    return new TimeSectionWidget(parent);
}

QWidget* TimeSectionProvider::buildHeader(QWidget* widget, QWidget* parent)
{
    return static_cast<TimeSectionWidget*>(widget)->buildHeader(parent);
}

void TimeSectionProvider::bind(QWidget* widget, ProjectItem* item)
{
    static_cast<TimeSectionWidget*>(widget)->bind(item);
}

bool TimeSectionProvider::refresh(QWidget*, ProjectItem*, const QString& field)
{
    return field == QLatin1String("time");
}

void registerTimeSectionProvider()
{
    for (const auto type : {ProjectItem::Type::Segment, ProjectItem::Type::Container})
        InspectorCustomizationRegistry::instance().registerSectionProvider(
            type, QStringLiteral("time"), std::make_unique<TimeSectionProvider>());
}

}
