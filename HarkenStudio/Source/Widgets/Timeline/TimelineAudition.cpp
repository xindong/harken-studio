#include "TimelineAudition.h"

#include "Core/AudioEngine.h"
#include "Core/AuditionManager.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "TimelineEditorPanel.h"

#include <cmath>

namespace harken::studio {

TimelineAudition::TimelineAudition(TimelineEditorPanel& panel, AuditionManager& auditions)
    : QObject(&panel)
    , panel_(panel)
    , auditions_(auditions)
{
    timer_.setInterval(16);
    connect(&timer_, &QTimer::timeout, this, &TimelineAudition::follow);
    connect(&auditions_, &AuditionManager::auditionStarted, this, [this] {
        timer_.start();
        follow();
    });
    connect(&panel_, &TimelineEditorPanel::editCursorPlaced, this, [this] { cursorPlaced_ = true; });
    if (auditions_.hasActiveNonRawAudition()) timer_.start();
}

int64_t TimelineAudition::sampleAt(int64_t coordinate)
{
    return std::llround(static_cast<double>(coordinate) / TimelineCoordinates::kNanosecondsPerSecond
        * AudioEngine::instance().actualSampleRate());
}

void TimelineAudition::follow()
{
    if (!auditions_.hasActiveNonRawAudition())
        timer_.stop();
    const ProjectItem* item = panel_.boundItem();
    const uint32_t playing = item ? auditions_.auditionOf(*item) : 0;
    if (playing != playing_) {
        playing_ = playing;
        origin_ = playing ? panel_.bounds()->originShift : 0;
        cursorPlaced_ = false;
    }
    if (!playing) {
        panel_.setPlayhead(std::nullopt);
        return;
    }

    // The audition counts from where the Entry Point was when it started.
    const int64_t moved = panel_.originShiftSince(origin_);
    if (cursorPlaced_ && !panel_.isCursorDragActive()) {
        // The engine carries out one move at a time, so a second one has to wait.
        const auto cursor = panel_.cursorOnContent();
        cursorPlaced_ = cursor && auditions_.setPositionSamples(playing, sampleAt(*cursor + moved)).result
            == bridge::kEngineInUse;
    }
    const AuditionPosition position = auditions_.getPositionSamples(playing);
    panel_.setPlayhead(position.isMusic
        ? std::optional<int64_t>(std::llround(position.timeSeconds * TimelineCoordinates::kNanosecondsPerSecond) - moved)
        : std::nullopt);
}

}
