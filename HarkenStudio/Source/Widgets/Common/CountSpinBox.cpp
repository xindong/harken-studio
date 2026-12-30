#include "CountSpinBox.h"

#include "Core/NumericFormat.h"
#include "Core/ThemeManager.h"

#include <QFocusEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>

#include <algorithm>
#include <limits>

namespace harken::studio {
namespace {

constexpr int kCursorWidth = 1;

}

CountSpinBox::CountSpinBox(QWidget* parent)
    : QSpinBox(parent)
{
    setRange(0, std::numeric_limits<int>::max());
    setKeyboardTracking(false);
    setButtonSymbols(QAbstractSpinBox::NoButtons);
    setAlignment(Qt::AlignCenter);
    setFocusPolicy(Qt::StrongFocus);
    setProperty("fieldRole", QStringLiteral("inspectorValue"));
    const auto stepper = [this](Qt::ArrowType arrow, int step, const QString& name) {
        auto* button = new QToolButton(this);
        button->setAutoRaise(true);
        button->setArrowType(arrow);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCursor(Qt::PointingHandCursor);
        button->setProperty("flatIconButton", true);
        button->setProperty("navigationRole", QStringLiteral("chevron"));
        button->setAccessibleName(name);
        button->installEventFilter(this);
        connect(button, &QToolButton::clicked, this, [this, step] { stepBy(step); });
        return button;
    };
    decrease_ = stepper(Qt::LeftArrow, -1, tr("Decrease value"));
    increase_ = stepper(Qt::RightArrow, 1, tr("Increase value"));
    increase_->setToolTip(increase_->accessibleName());
    connect(this, &QSpinBox::valueChanged, this, &CountSpinBox::refreshSteppers);
    connect(lineEdit(), &QLineEdit::textChanged, this, &CountSpinBox::refreshSteppers);
    lineEdit()->installEventFilter(this);
    ThemeManager::instance().bindMetrics(this, [this](const ThemeMetrics& metrics) {
        stepperExtent_ = metrics.iconExtent;
        refreshSteppers();
    });
    refreshSteppers();
}

void CountSpinBox::setCount(uint32_t count)
{
    const int next = static_cast<int>(std::min<uint32_t>(count, static_cast<uint32_t>(maximum())));
    if (value() == next) return;
    const QSignalBlocker blocker(this);
    setValue(next);
    refreshSteppers();
}

void CountSpinBox::discardEdit()
{
    setValue(value());
    refreshSteppers();
}

void CountSpinBox::stepBy(int steps)
{
    QString typed = text();
    int position = 0;
    const int current = validate(typed, position) == QValidator::Acceptable ? valueFromText(typed) : value();
    const int floor = steps < 0 && current > 1 ? 1 : minimum();
    setValue(static_cast<int>(std::clamp<qint64>(qint64(current) + steps, floor, maximum())));
    refreshSteppers();
}

QSize CountSpinBox::minimumSizeHint() const
{
    const int text = lineEdit()->fontMetrics().horizontalAdvance(QStringLiteral("0000"));
    return {text + 2 * stepperExtent_, QSpinBox::minimumSizeHint().height()};
}

bool CountSpinBox::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == lineEdit()) {
        if (event->type() == QEvent::FontChange) QTimer::singleShot(0, this, &CountSpinBox::refreshSteppers);
    } else if (event->type() == QEvent::Enter) setFocusPolicy(Qt::TabFocus);
    else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide) setFocusPolicy(Qt::StrongFocus);
    return QSpinBox::eventFilter(watched, event);
}

QString CountSpinBox::textFromValue(int value) const
{
    return value == 0 ? kPositiveInfinityText : QString::number(value);
}

int CountSpinBox::valueFromText(const QString& text) const
{
    return text.trimmed().toInt();
}

QValidator::State CountSpinBox::validate(QString& text, int&) const
{
    const QString typed = text.trimmed();
    if (typed.isEmpty()) return QValidator::Intermediate;
    if (minimum() == 0 && kPositiveInfinityText.startsWith(typed, Qt::CaseInsensitive))
        return typed.size() == kPositiveInfinityText.size() ? QValidator::Acceptable : QValidator::Intermediate;
    bool number = false;
    const int count = typed.toInt(&number);
    return number && count >= minimum() && count <= maximum() ? QValidator::Acceptable : QValidator::Invalid;
}

void CountSpinBox::focusInEvent(QFocusEvent* event)
{
    QSpinBox::focusInEvent(event);
    if (event->reason() == Qt::MouseFocusReason) QTimer::singleShot(0, this, &QAbstractSpinBox::selectAll);
}

void CountSpinBox::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && text() != textFromValue(value())) {
        discardEdit();
        selectAll();
        return;
    }
    QSpinBox::keyPressEvent(event);
}

void CountSpinBox::resizeEvent(QResizeEvent* event)
{
    QSpinBox::resizeEvent(event);
    refreshSteppers();
}

void CountSpinBox::refreshSteppers()
{
    const int textWidth = lineEdit()->fontMetrics().horizontalAdvance(text());
    const bool fits = textWidth + 2 * stepperExtent_ <= width();
    const int left = (width() - textWidth - kCursorWidth) / 2;
    const int top = (height() - stepperExtent_) / 2;
    decrease_->setGeometry(left - stepperExtent_, top, stepperExtent_, stepperExtent_);
    increase_->setGeometry(left + textWidth, top, stepperExtent_, stepperExtent_);
    decrease_->setVisible(fits);
    increase_->setVisible(fits);
    decrease_->setEnabled(value() > minimum());
    increase_->setEnabled(value() < maximum());
    decrease_->setToolTip(value() == 1 && minimum() == 0 ? kPositiveInfinityText : decrease_->accessibleName());
}

}
