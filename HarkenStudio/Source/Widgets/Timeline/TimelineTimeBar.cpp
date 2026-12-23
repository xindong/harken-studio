#include "TimelineTimeBar.h"

#include "Core/Components/VTime.h"
#include "Core/NumericFormat.h"
#include "Core/ProjectTypes.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeLayout.h"
#include "Core/Timeline/TimeInheritance.h"
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Common/ElidedLabel.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QSpinBox>

namespace harken::studio {
namespace {

constexpr int kTempoDecimals = 3;

const ProjectItem* timeSource(const ProjectItem& segment)
{
    const ProjectItem* source = nullptr;
    for (const ProjectItem* item = &segment; item && item->comp<VTime>()->inherit; item = source)
        source = TimeInheritance::source(*item);
    return source;
}

}

TimelineTimeBar::TimelineTimeBar(ThemeManager& theme, QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("timelineSegmentControls"));
    auto* layout = new QHBoxLayout(this);
    ThemeLayout::margins(layout, ThemeLayout::Space::None, ThemeLayout::Space::None,
                         ThemeLayout::Space::None, ThemeLayout::Space::Panel, theme);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section, theme);

    const auto valueLabel = [&](const QString& name) {
        auto* label = new QLabel(this);
        label->setObjectName(name);
        QtControlSkin::setSemanticProperty(label, "textRole", QStringLiteral("primary"));
        theme.bindMetrics(label, [label](const ThemeMetrics& metrics) {
            label->setMinimumHeight(metrics.layout.fieldHeight);
        });
        return label;
    };
    auto* tempoLabel = new QLabel(tr("Tempo"), this);
    tempo_ = new DecimalSpinBox(this);
    tempo_->setObjectName(QStringLiteral("timelineTempo"));
    tempo_->setAccessibleName(tr("Tempo"));
    tempo_->setRange(TimeSettings::kMinTempo, TimeSettings::kMaxTempo);
    tempo_->setDecimals(kTempoDecimals);
    tempo_->setKeyboardTracking(false);
    tempoLabel->setBuddy(tempo_);
    tempoValue_ = valueLabel(QStringLiteral("timelineTempoValue"));
    auto* signatureLabel = new QLabel(tr("Time Signature"), this);
    numerator_ = new QSpinBox(this);
    numerator_->setObjectName(QStringLiteral("timelineTimeSignatureNumerator"));
    numerator_->setAccessibleName(tr("Time Signature Numerator"));
    numerator_->setRange(1, TimeSettings::kMaxNumerator);
    numerator_->setKeyboardTracking(false);
    signatureLabel->setBuddy(numerator_);
    auto* slash = new QLabel(QStringLiteral("/"), this);
    denominator_ = new QComboBox(this);
    denominator_->setObjectName(QStringLiteral("timelineTimeSignatureDenominator"));
    denominator_->setAccessibleName(tr("Time Signature Denominator"));
    for (int value = 1; TimeSettings::isValidDenominator(value); value *= 2)
        denominator_->addItem(QString::number(value), value);
    signatureValue_ = valueLabel(QStringLiteral("timelineTimeSignatureValue"));
    source_ = new ElidedLabel(this);
    source_->setObjectName(QStringLiteral("timelineTimeSource"));
    QtControlSkin::setSemanticProperty(source_, "textRole", QStringLiteral("secondary"));

    layout->addWidget(tempoLabel);
    layout->addWidget(tempo_);
    layout->addWidget(tempoValue_);
    ThemeLayout::addSpacing(layout, ThemeLayout::Space::Section, theme);
    layout->addWidget(signatureLabel);
    layout->addWidget(numerator_);
    layout->addWidget(slash);
    layout->addWidget(denominator_);
    layout->addWidget(signatureValue_);
    ThemeLayout::addSpacing(layout, ThemeLayout::Space::Section, theme);
    layout->addWidget(source_, 1);
    editors_ = {tempo_, numerator_, slash, denominator_};

    connect(tempo_, &QDoubleSpinBox::valueChanged, this, [this](double tempo) {
        if (const auto settings = TimeSettings::fromTempo(tempo, settings_.numerator, settings_.denominator))
            emit edited(*settings);
    });
    connect(numerator_, &QSpinBox::valueChanged, this, [this](int numerator) {
        emit edited({settings_.microsecondsPerQuarter, numerator, settings_.denominator});
    });
    connect(denominator_, &QComboBox::activated, this, [this](int index) {
        emit edited({settings_.microsecondsPerQuarter, settings_.numerator, denominator_->itemData(index).toInt()});
    });
}

void TimelineTimeBar::display(const ProjectItem& segment)
{
    const auto& time = *segment.comp<VTime>();
    settings_ = time.effective;
    const QSignalBlocker tempoBlocker(tempo_);
    const QSignalBlocker numeratorBlocker(numerator_);
    tempo_->setValue(settings_.tempo());
    numerator_->setValue(settings_.numerator);
    denominator_->setCurrentIndex(denominator_->findData(settings_.denominator));
    tempoValue_->setText(formatDecimal(settings_.tempo(), kTempoDecimals));
    signatureValue_->setText(settings_.timeSignature());
    const ProjectItem* source = timeSource(segment);
    for (QWidget* editor : editors_) editor->setVisible(!source);
    for (QWidget* value : {static_cast<QWidget*>(tempoValue_), static_cast<QWidget*>(signatureValue_)})
        value->setVisible(source);
    source_->setText(source ? tr("Inherited from %1").arg(source->name()) : QString());
    setToolTip(source ? tr("Tempo and Time Signature come from the Container %1.\n"
                           "Turn off Inherit in the Time section of the Inspector to set them here.").arg(source->name())
                      : QString());
}

}
