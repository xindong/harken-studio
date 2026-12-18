#pragma once

#include <QHash>
#include <QString>
#include <QUuid>

#include <vector>

namespace harken::studio {

struct ProjectItem;
struct ProjectData;
class ObjectRegistry;

enum class PlaybackReferenceError { MissingTarget, InvalidTargetType, InvalidOwnership, InvalidStructure };

const ProjectItem* findDirectPlaybackChild(const ProjectItem& owner, const QUuid& guid);
bool validateDirectPlaybackTarget(const ProjectItem& owner, const QUuid& guid,
                                 const ProjectItem* target, QString* error = nullptr,
                                 PlaybackReferenceError* code = nullptr);
bool validatePlaybackReferences(const ProjectData& project, QString* error = nullptr,
                                PlaybackReferenceError* code = nullptr);
bool validatePlaybackReferences(const ProjectItem& root, QString* error = nullptr);
bool validatePlaybackIndex(const std::vector<const ProjectItem*>& owners,
                           const ObjectRegistry& registry,
                           QString* error = nullptr,
                           PlaybackReferenceError* code = nullptr);

}
