#pragma once

#include <QObject>
#include <QTimer>

#include <cstdint>

namespace harken::studio {

class AuditionManager;
class TimelineEditorPanel;

// Keeps a timeline in step with the audition of the object it shows: the playhead follows the audition, and the audition
// moves to the cursor when the user puts it somewhere.
class TimelineAudition final : public QObject
{
    Q_OBJECT
public:
    TimelineAudition(TimelineEditorPanel& panel, AuditionManager& auditions);

    static int64_t sampleAt(int64_t coordinate);

private slots:
    void follow();

private:
    TimelineEditorPanel& panel_;
    AuditionManager& auditions_;
    QTimer timer_;
    uint32_t playing_ = 0;
    int64_t origin_ = 0;
    bool cursorPlaced_ = false;
};

}
