#pragma once

#include "TimelineLanes.h"

#include <QObject>
#include <QVariantAnimation>

#include <vector>

namespace harken::studio {

class TimelineLaneReorder final : public QObject
{
    Q_OBJECT

public:
    explicit TimelineLaneReorder(QObject* parent = nullptr);

    bool isActive() const { return from_ >= 0; }
    int lifted() const { return from_; }
    int offset(int position) const;
    void begin(std::vector<TimelineLaneSpan> siblings, int position);
    void moveTo(int top);
    void drop();
    void cancel();

signals:
    void moved();
    void dropped(int from, int to);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    double shift(int position) const;
    void retarget(int position);
    void reset();

    std::vector<TimelineLaneSpan> siblings_;
    std::vector<double> shiftFrom_;
    std::vector<double> shiftTo_;
    QVariantAnimation slide_;
    QVariantAnimation settle_;
    double top_ = 0.0;
    int from_ = -1;
    int to_ = -1;
};

}
