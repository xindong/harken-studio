#include "Widgets/Inspector/Providers/TimeSectionProvider.h"

#include "Core/ActionManager.h"
#include "Core/Components/VSegment.h"
#include "Core/ContextInfo.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeLayout.h"
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Inspector/TimeFieldSchema.h"
#include "Widgets/Shared/InspectorFormRow.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace harken::studio {
namespace {

class TimeSectionWidget final : public QWidget
{
public:
    explicit TimeSectionWidget(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName(QStringLiteral("timeSectionContent"));
        setProperty("inspectorField", QStringLiteral("time"));
        const auto descriptor = timeInspectorDescriptor();
        const auto& tempo = descriptor.elementSchema[0];
        const auto& signature = descriptor.elementSchema[1];

        tempo_ = new DecimalSpinBox(this);
        tempo_->setObjectName(QStringLiteral("prop_tempo"));
        tempo_->setRange(tempo.min.toDouble(), tempo.max.toDouble());
        tempo_->setDecimals(tempo.decimals);
        tempo_->setAccessibleName(tempo.label);
        tempo_->setToolTip(tr("Quarter notes per minute"));
        prepareSpinBox(tempo_);

        signature_ = new QWidget(this);
        signature_->setObjectName(QStringLiteral("prop_timeSignature"));
        numerator_ = new QSpinBox(signature_);
        numerator_->setObjectName(QStringLiteral("prop_timeSignatureNumerator"));
        numerator_->setRange(1, TimeSettings::kMaxNumerator);
        numerator_->setAccessibleName(tr("Time Signature Numerator"));
        prepareSpinBox(numerator_);
        auto* slash = new QLabel(QStringLiteral("/"), signature_);
        slash->setProperty("roValue", true);
        denominator_ = new QComboBox(signature_);
        denominator_->setObjectName(QStringLiteral("prop_timeSignatureDenominator"));
        denominator_->setAccessibleName(tr("Time Signature Denominator"));
        for (int value = 1; value <= TimeSettings::kMaxDenominator; value *= 2)
            denominator_->addItem(QString::number(value), value);
        auto* signatureLayout = new QHBoxLayout(signature_);
        signatureLayout->setContentsMargins(0, 0, 0, 0);
        ThemeLayout::spacing(signatureLayout, ThemeLayout::Space::Control);
        signatureLayout->addWidget(numerator_, 1);
        signatureLayout->addWidget(slash);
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
                [this](const ProjectItem* item, const QString& property) {
            if (item == item_ && property == QLatin1String("time")) refresh();
        });
        connect(&manager, &ProjectManager::itemDeleted, this, [this](const ProjectItem* item) {
            if (item == item_) item_ = nullptr;
        });
        connect(&manager, &ProjectManager::projectClosed, this, [this] { item_ = nullptr; });
    }

    void bind(ProjectItem* item)
    {
        item_ = item;
        const QUuid guid = item ? item->guid() : QUuid();
        const auto type = item ? item->type : ProjectItem::Type::Segment;
        const QString name = item ? item->name() : QString();
        for (const auto& [row, field] : {std::pair{&tempoRow_, "tempo"}, {&signatureRow_, "timeSignature"}})
            ContextInfo::tag(row->row, ContextTopic::forField(
                ComponentType::Segment, QLatin1String(field), row->label->text(), guid, type, name));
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
            {{QStringLiteral("id"), item_->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("property"), QStringLiteral("time")},
             {QStringLiteral("value"), value}},
            ActionSource::GUI, this);
        refresh();
    }

    void refresh()
    {
        const auto* segment = item_ ? item_->comp<VSegment>() : nullptr;
        if (!segment) return;
        const QSignalBlocker tempoBlocker(tempo_);
        const QSignalBlocker numeratorBlocker(numerator_);
        const QSignalBlocker denominatorBlocker(denominator_);
        tempo_->setValue(segment->time.tempo());
        numerator_->setValue(segment->time.numerator);
        denominator_->setCurrentIndex(denominator_->findData(segment->time.denominator));
    }

    ProjectItem* item_ = nullptr;
    InspectorFormRow tempoRow_;
    InspectorFormRow signatureRow_;
    DecimalSpinBox* tempo_ = nullptr;
    QWidget* signature_ = nullptr;
    QSpinBox* numerator_ = nullptr;
    QComboBox* denominator_ = nullptr;
};

}

QWidget* TimeSectionProvider::build(QWidget* parent)
{
    return new TimeSectionWidget(parent);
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
    InspectorCustomizationRegistry::instance().registerSectionProvider(
        ProjectItem::Type::Segment, QStringLiteral("time"), std::make_unique<TimeSectionProvider>());
}

}
