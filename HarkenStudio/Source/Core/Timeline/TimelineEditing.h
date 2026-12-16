#pragma once

#include "TimelineSemantics.h"
#include "TimelineTypes.h"
#include "../ActionManager.h"

#include <optional>
#include <memory>
#include <vector>

namespace harken::studio {

class ProjectManager;
class TransactionalUndoCommand;

namespace TimelineEditing {

SegmentTimeSpec timeSpecForTrackParent(const ProjectItem* parent);
TimelineBounds* boundsOf(ProjectItem* item);
const TimelineBounds* boundsOf(const ProjectItem* item);
ProjectItem* boundsOwner(ProjectItem* item);
std::optional<TimelineSpan> contentSpan(const ProjectItem& owner);
void followContent(ProjectItem* track);
ActionResult moveOrigin(ProjectItem* owner, int64_t delta, const QObject* originator = nullptr);
ActionResult setExitFollows(ProjectItem* owner, bool follows, const QObject* originator = nullptr);
std::optional<ClipLedger> convertClipLedger(const ClipLedger& source,
                                            const SegmentTimeSpec& sourceTime,
                                            const SegmentTimeSpec& destinationTime,
                                            QString* error = nullptr);
TimelineValidation validateClipPlacement(ProjectManager* projectManager,
                                         ProjectItem* track,
                                         const ClipLedger& clips);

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
                         ProjectItem* segment,
                         const MarkerLedger& markers,
                         const QObject* originator = nullptr,
                         const QString& undoText = {});
ActionResult addMarker(ProjectManager* projectManager,
                    ProjectItem* segment,
                    Marker marker,
                    const QObject* originator = nullptr);
ActionResult updateMarker(ProjectManager* projectManager,
                       ProjectItem* segment,
                       const Marker& marker,
                       const QObject* originator = nullptr);
ActionResult removeMarker(ProjectManager* projectManager,
                       ProjectItem* segment,
                       const QUuid& markerGuid,
                       const QObject* originator = nullptr);
ActionResult replaceSegmentTime(ProjectManager* projectManager,
                              ProjectItem* segment,
                              const SegmentTimeSpec& segmentTime,
                              const QObject* originator = nullptr,
                              const QString& undoText = {});

}
}
