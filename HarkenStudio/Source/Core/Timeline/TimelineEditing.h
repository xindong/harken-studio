#pragma once

#include "TimelineSemantics.h"
#include "TimelineTypes.h"
#include "TimeSettings.h"
#include "../ActionManager.h"

#include <QMap>

#include <optional>
#include <memory>
#include <vector>

namespace harken::studio {

class ProjectManager;
class TransactionalUndoCommand;

struct TimelineState
{
    QMap<QUuid, ClipLedger> clips;
    TimelineBounds bounds;

    std::optional<TimelineSpan> content() const;
    bool settle();

    bool operator==(const TimelineState&) const = default;
};

namespace TimelineEditing {

SegmentTimeSpec timeSpecForTrackParent(const ProjectItem* parent);
ProjectItem* timelineOwner(ProjectItem* item);
TimelineBounds* boundsOf(ProjectItem* owner);
const TimelineBounds* boundsOf(const ProjectItem* owner);
TimelineState captureTimeline(ProjectItem& owner);
void applyTimeline(const QUuid& ownerGuid, const TimelineState& state,
                   const QObject* originator = nullptr);
TimelineBounds initialBounds(const SegmentTimeSpec& time);
int64_t initialClipLength(const ProjectItem& track, const ProjectItem& child, int64_t start = 0);

std::optional<ClipLedger> convertClipLedger(const ClipLedger& source,
                                            const SegmentTimeSpec& sourceTime,
                                            const SegmentTimeSpec& destinationTime,
                                            QString* error = nullptr);
TimelineValidation validateClipPlacement(ProjectManager* projectManager,
                                         ProjectItem* track,
                                         const ClipLedger& clips,
                                         ProjectItem* parentOverride = nullptr);

ActionResult replaceClips(ProjectManager* projectManager,
                          ProjectItem* track,
                          const ClipLedger& clips,
                          const QObject* originator = nullptr,
                          const QString& undoText = {});
ActionResult addClip(ProjectManager* projectManager,
                     ProjectItem* track,
                     Clip clip,
                     const QObject* originator = nullptr);
ActionResult removeClip(ProjectManager* projectManager,
                        ProjectItem* track,
                        const QUuid& clipGuid,
                        const QObject* originator = nullptr);
ActionResult moveClip(ProjectManager* projectManager,
                      ProjectItem* track,
                      const QUuid& clipGuid,
                      int64_t start,
                      const QObject* originator = nullptr);
ActionResult resizeClip(ProjectManager* projectManager,
                        ProjectItem* track,
                        const QUuid& clipGuid,
                        int64_t start,
                        int64_t duration,
                        const QObject* originator = nullptr);
struct ClipMove {
    QUuid sourceTrackGuid;
    QUuid destinationTrackGuid;
    QUuid clipGuid;
    int64_t start = 0;
};

std::unique_ptr<TransactionalUndoCommand> makeClipMoveCommand(
    ProjectManager* projectManager,
    const std::vector<ClipMove>& moves,
    QString* error = nullptr);

ActionResult replaceMarkers(ProjectManager* projectManager,
                         ProjectItem* owner,
                         const MarkerLedger& markers,
                         const QObject* originator = nullptr,
                         const QString& undoText = {});
ActionResult addMarker(ProjectManager* projectManager,
                    ProjectItem* owner,
                    Marker marker,
                    const QObject* originator = nullptr);
ActionResult updateMarker(ProjectManager* projectManager,
                       ProjectItem* owner,
                       const Marker& marker,
                       const QObject* originator = nullptr);
ActionResult removeMarker(ProjectManager* projectManager,
                       ProjectItem* owner,
                       const QUuid& markerGuid,
                       const QObject* originator = nullptr);
ActionResult setExitFollowsContent(ProjectManager* projectManager,
                                   ProjectItem* owner,
                                   bool follows,
                                   const QObject* originator = nullptr);

ActionResult setTimeInherited(ProjectManager* projectManager,
                              ProjectItem* item,
                              bool inherit,
                              const QObject* originator = nullptr);
ActionResult setTime(ProjectManager* projectManager,
                     ProjectItem* item,
                     const TimeSettings& settings,
                     const QObject* originator = nullptr);
void applyTime(const QUuid& guid, bool inherit, const std::optional<TimeSettings>& local,
               const QObject* originator = nullptr);

}
}
