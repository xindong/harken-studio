#include "TimelineTimeBar.h"

#include "Core/Components/VSegment.h"
#include "Core/ProjectTypes.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeLayout.h"
#include "Widgets/Common/CountSpinBox.h"
#include "Widgets/Common/DecimalSpinBox.h"

#include <QComboBox>
#include <QDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QScreen>
#include <QSignalBlocker>
#include <QToolButton>

#include <algorithm>

namespace harken::studio {
namespace {

constexpr int kTempoDecimals = 3;
constexpr QLatin1StringView kNarrowestTempo("000");

int widthFor(const QWidget& widget, const QString& text, int padding)
{
    return widget.fontMetrics().horizontalAdvance(text)
        + 2 * (padding + ThemeManager::instance().metrics().borderWidth);
}

class TempoField final : public DecimalSpinBox
{
public:
    explicit TempoField(QWidget* parent) : DecimalSpinBox(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    QSize minimumSizeHint() const override
    {
        return {widthFor(*this, kNarrowestTempo, ThemeManager::instance().metrics().control.textPaddingX),
                DecimalSpinBox::minimumSizeHint().height()};
    }
};

class SignatureButton final : public QToolButton
{
public:
    explicit SignatureButton(QWidget* parent) : QToolButton(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        return {widthFor(*this, text(), ThemeManager::instance().metrics().control.textPaddingX),
                QToolButton::sizeHint().height()};
    }

    QSize minimumSizeHint() const override { return {widthFor(*this, text(), 0), sizeHint().height()}; }
};

class SignatureEditor final : public QDialog
{
public:
    explicit SignatureEditor(QWidget* parent) : QDialog(parent, Qt::Popup) {}

    void reject() override
    {
        findChild<CountSpinBox*>()->discardEdit();
        QDialog::reject();
    }

protected:
    void keyPressEvent(QKeyEvent* event) override
    {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) accept();
        else QDialog::keyPressEvent(event);
    }
};

}

QString timeBaseEffect(TimeBase base)
{
    return base == TimeBase::Musical
        ? TimelineTimeBar::tr("Clips and markers stay on their beat when the tempo changes. Clips keep their length.")
        : TimelineTimeBar::tr("Clips and markers stay at their time when the tempo changes.");
}

TimelineTimeBar::TimelineTimeBar(ThemeManager& theme, QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("timelineTimeBar"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Control, theme);
    tempo_ = new TempoField(this);
    tempo_->setObjectName(QStringLiteral("timelineTempo"));
    tempo_->setAccessibleName(tr("Tempo"));
    tempo_->setRange(TimeSettings::kMinTempo, TimeSettings::kMaxTempo);
    tempo_->setDecimals(kTempoDecimals);
    tempo_->setKeyboardTracking(false);
    signature_ = new SignatureButton(this);
    signature_->setObjectName(QStringLiteral("timelineTimeSignature"));
    signature_->setAccessibleName(tr("Time Signature"));
    signature_->setToolTip(signature_->accessibleName());
    signature_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(tempo_);
    layout->addWidget(signature_);

    editor_ = new SignatureEditor(this);
    editor_->setObjectName(QStringLiteral("timelineTimeSignatureEditor"));
    QtControlSkin::setSemanticProperty(editor_, "surfaceRole", QStringLiteral("popup"));
    numerator_ = new CountSpinBox(editor_);
    numerator_->setObjectName(QStringLiteral("timelineTimeSignatureNumerator"));
    numerator_->setAccessibleName(tr("Time Signature Numerator"));
    numerator_->setRange(1, TimeSettings::kMaxNumerator);
    denominator_ = new QComboBox(editor_);
    denominator_->setObjectName(QStringLiteral("timelineTimeSignatureDenominator"));
    denominator_->setAccessibleName(tr("Time Signature Denominator"));
    for (int value = 1; TimeSettings::isValidDenominator(value); value *= 2)
        denominator_->addItem(QString::number(value), value);
    auto* label = new QLabel(tr("Time Signature"), editor_);
    label->setProperty("textRole", QStringLiteral("formLabel"));
    label->setBuddy(numerator_);
    auto* form = new QHBoxLayout(editor_);
    ThemeLayout::margins(form, ThemeLayout::Space::Panel, theme);
    ThemeLayout::spacing(form, ThemeLayout::Space::Section, theme);
    form->addWidget(label);
    form->addWidget(numerator_);
    form->addWidget(new QLabel(QStringLiteral("/"), editor_));
    form->addWidget(denominator_);

    connect(tempo_, &QDoubleSpinBox::valueChanged, this, [this](double tempo) {
        if (auto settings = TimeSettings::fromTempo(tempo, settings_.numerator, settings_.denominator)) {
            settings->base = settings_.base;
            emit edited(*settings);
        }
    });
    connect(signature_, &QToolButton::clicked, this, &TimelineTimeBar::openEditor);
    connect(numerator_, &QSpinBox::valueChanged, this, [this](int numerator) {
        TimeSettings settings = settings_;
        settings.numerator = numerator;
        emit edited(settings);
    });
    connect(denominator_, &QComboBox::activated, this, [this](int index) {
        TimeSettings settings = settings_;
        settings.denominator = denominator_->itemData(index).toInt();
        emit edited(settings);
    });
}

void TimelineTimeBar::display(const ProjectItem& segment)
{
    settings_ = segment.comp<VSegment>()->time;
    const QSignalBlocker tempoBlocker(tempo_);
    tempo_->setValue(settings_.tempo());
    tempo_->setToolTip(tr("Tempo in quarter notes per minute\n%1").arg(timeBaseEffect(settings_.base)));
    signature_->setText(settings_.timeSignature());
    numerator_->setCount(static_cast<uint32_t>(settings_.numerator));
    denominator_->setCurrentIndex(denominator_->findData(settings_.denominator));
}

void TimelineTimeBar::openEditor()
{
    editor_->adjustSize();
    QPoint position = signature_->mapToGlobal(QPoint(0, signature_->height()));
    if (const auto* screen = QGuiApplication::screenAt(position)) {
        const QRect available = screen->availableGeometry();
        position.setX(std::clamp(position.x(), available.left(),
            std::max(available.left(), available.right() - editor_->width() + 1)));
        position.setY(std::clamp(position.y(), available.top(),
            std::max(available.top(), available.bottom() - editor_->height() + 1)));
    }
    editor_->move(position);
    editor_->show();
    numerator_->setFocus();
    numerator_->selectAll();
}

void TimelineTimeBar::closeEditor()
{
    editor_->reject();
}

}
