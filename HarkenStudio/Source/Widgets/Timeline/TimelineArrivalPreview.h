#pragma once

#include "TimelineLanes.h"
#include "TimelineParts.h"

#include <QWidget>

namespace harken::studio {

class TimelineArrivalPreview final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineArrivalPreview(QWidget* parent = nullptr);

    void present(std::vector<TimelineArrivingPart> parts, const TimelineHeaderGrid& grid, int top, int laneLeft);
    const std::vector<TimelineArrivingPart>& parts() const { return parts_; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    std::vector<TimelineArrivingPart> parts_;
    std::vector<TimelineLaneSpan> spans_;
    TimelineHeaderGrid grid_;
    int laneLeft_ = 0;
};

}
