#include "TimelineLaneReorder.h"

#include <QCoreApplication>
#include <QEasingCurve>
#include <QKeyEvent>

#include <algorithm>
#include <cmath>
#include <utility>

namespace harken::studio {
namespace {

constexpr int kSlideDurationMs = 140;
constexpr int kSettleDurationMs = 120;

}

TimelineLaneReorder::TimelineLaneReorder(QObject* parent)
    : QObject(parent)
{
    slide_.setDuration(kSlideDurationMs);
    slide_.setEasingCurve(QEasingCurve::OutCubic);
    slide_.setStartValue(0.0);
    slide_.setEndValue(1.0);
    settle_.setDuration(kSettleDurationMs);
    settle_.setEasingCurve(QEasingCurve::OutCubic);
    connect(&slide_, &QVariantAnimation::valueChanged, this, &TimelineLaneReorder::moved);
    connect(&settle_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        top_ = value.toDouble();
        emit moved();
    });
    connect(&settle_, &QVariantAnimation::finished, this, [this] {
        const int from = from_;
        const int to = to_;
        reset();
        if (from != to) emit dropped(from, to);
        emit moved();
    });
}

int TimelineLaneReorder::offset(int position) const
{
    if (!isActive()) return 0;
    return static_cast<int>(std::lround(position == from_ ? top_ - siblings_[from_].top : shift(position)));
}

double TimelineLaneReorder::shift(int position) const
{
    const double progress = slide_.state() == QAbstractAnimation::Running ? slide_.currentValue().toDouble() : 1.0;
    return shiftFrom_[position] + (shiftTo_[position] - shiftFrom_[position]) * progress;
}

void TimelineLaneReorder::begin(std::vector<TimelineLaneSpan> siblings, int position)
{
    cancel();
    siblings_ = std::move(siblings);
    shiftFrom_.assign(siblings_.size(), 0.0);
    shiftTo_ = shiftFrom_;
    from_ = to_ = position;
    top_ = siblings_[position].top;
    qApp->installEventFilter(this);
}

void TimelineLaneReorder::moveTo(int top)
{
    if (!isActive() || settle_.state() == QAbstractAnimation::Running) return;
    const int height = siblings_[from_].height;
    top_ = std::clamp(top, siblings_.front().top, siblings_.back().bottom() - height);
    int target = from_;
    for (int position = 0; position < from_ && target == from_; ++position)
        if (top_ <= siblings_[position].middle()) target = position;
    for (int position = static_cast<int>(siblings_.size()) - 1; position > from_ && target == from_; --position)
        if (top_ + height >= siblings_[position].middle()) target = position;
    if (target != to_) retarget(target);
    emit moved();
}

void TimelineLaneReorder::retarget(int position)
{
    for (int index = 0; index < static_cast<int>(siblings_.size()); ++index) shiftFrom_[index] = shift(index);
    to_ = position;
    const double height = siblings_[from_].height;
    for (int index = 0; index < static_cast<int>(siblings_.size()); ++index)
        shiftTo_[index] = index > from_ && index <= to_ ? -height : index < from_ && index >= to_ ? height : 0.0;
    slide_.stop();
    slide_.start();
}

void TimelineLaneReorder::drop()
{
    if (!isActive() || settle_.state() == QAbstractAnimation::Running) return;
    settle_.setStartValue(top_);
    settle_.setEndValue(double(to_ > from_ ? siblings_[to_].bottom() - siblings_[from_].height : siblings_[to_].top));
    settle_.start();
}

void TimelineLaneReorder::cancel()
{
    if (!isActive()) return;
    reset();
    emit moved();
}

void TimelineLaneReorder::reset()
{
    qApp->removeEventFilter(this);
    from_ = to_ = -1;
    slide_.stop();
    settle_.stop();
}

bool TimelineLaneReorder::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        cancel();
        return true;
    }
    if (event->type() == QEvent::WindowDeactivate) cancel();
    return QObject::eventFilter(watched, event);
}

}
