#pragma once

#include "TimelineParts.h"

#include <QWidget>

namespace harken::studio {

class TimelineArrivalPreview final : public QWidget
{
    Q_OBJECT

public:
    explicit TimelineArrivalPreview(QWidget* parent = nullptr);

    void present(std::vector<TimelineArrivingPart> parts, int top, int numberWidth, int detailLeft);
    const std::vector<TimelineArrivingPart>& parts() const { return parts_; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    int rowHeight() const;

    std::vector<TimelineArrivingPart> parts_;
    int numberWidth_ = 0;
    int detailLeft_ = 0;
};

}
