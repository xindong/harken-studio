#include "TimelineTimeBar.h"

#include "Core/Components/VSegment.h"
#include "Core/ProjectTypes.h"
#include "Core/ThemeLayout.h"
#include "Widgets/Common/DecimalSpinBox.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>

namespace harken::studio {
namespace {

constexpr int kTempoDecimals = 3;

}

TimelineTimeBar::TimelineTimeBar(ThemeManager& theme, QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("timelineSegmentControls"));
    auto* layout = new QHBoxLayout(this);
    ThemeLayout::margins(layout, ThemeLayout::Space::None, ThemeLayout::Space::None,
                         ThemeLayout::Space::None, ThemeLayout::Space::Panel, theme);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section, theme);

    auto* tempoLabel = new QLabel(tr("Tempo"), this);
    tempo_ = new DecimalSpinBox(this);
    tempo_->setObjectName(QStringLiteral("timelineTempo"));
    tempo_->setAccessibleName(tr("Tempo"));
    tempo_->setRange(TimeSettings::kMinTempo, TimeSettings::kMaxTempo);
    tempo_->setDecimals(kTempoDecimals);
    tempo_->setKeyboardTracking(false);
    tempoLabel->setBuddy(tempo_);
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

    layout->addWidget(tempoLabel);
    layout->addWidget(tempo_);
    ThemeLayout::addSpacing(layout, ThemeLayout::Space::Section, theme);
    layout->addWidget(signatureLabel);
    layout->addWidget(numerator_);
    layout->addWidget(slash);
    layout->addWidget(denominator_);
    layout->addStretch(1);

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
    settings_ = segment.comp<VSegment>()->time;
    const QSignalBlocker tempoBlocker(tempo_);
    const QSignalBlocker numeratorBlocker(numerator_);
    tempo_->setValue(settings_.tempo());
    numerator_->setValue(settings_.numerator);
    denominator_->setCurrentIndex(denominator_->findData(settings_.denominator));
}

}
