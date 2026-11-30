#pragma once

#include "ProjectPlatform.h"

#include <QSet>
#include <QStringList>
#include <QVector>

#include <optional>

namespace harken::studio {

struct PlatformContext {
    ProjectPlatformId primary = ProjectPlatformId{};
};

inline QVector<ProjectPlatformId> occupiedTargetPlatforms(const QStringList& targetPlatforms)
{
    QVector<ProjectPlatformId> targets;
    QSet<ProjectPlatformId> seen;
    for (const QString& name : targetPlatforms) {
        const ProjectPlatformId platform = QUuid::fromString(name);
        if (platform == ProjectPlatformId{})
            continue;
        if (seen.contains(platform))
            continue;
        seen.insert(platform);
        targets.append(platform);
    }
    return targets;
}

inline bool selectedEqualsTargetPlatforms(const QVector<ProjectPlatformId>& selected,
                                          const QStringList& targetPlatforms)
{
    QSet<ProjectPlatformId> selectedSet;
    for (ProjectPlatformId platform : selected)
        selectedSet.insert(platform);

    QSet<ProjectPlatformId> targetSet;
    for (ProjectPlatformId platform : occupiedTargetPlatforms(targetPlatforms))
        targetSet.insert(platform);

    return selectedSet == targetSet;
}

inline bool selectedIsSubsetOfTargetPlatforms(const QVector<ProjectPlatformId>& selected,
                                              const QStringList& targetPlatforms)
{
    QSet<ProjectPlatformId> targetSet;
    for (ProjectPlatformId platform : occupiedTargetPlatforms(targetPlatforms))
        targetSet.insert(platform);

    for (ProjectPlatformId platform : selected) {
        if (!targetSet.contains(platform))
            return false;
    }
    return true;
}

inline bool operator==(const PlatformContext& lhs, const PlatformContext& rhs)
{
    return lhs.primary == rhs.primary;
}

inline bool operator!=(const PlatformContext& lhs, const PlatformContext& rhs)
{
    return !(lhs == rhs);
}

inline PlatformScope currentWorldPlatformScope(const PlatformContext& context)
{
    if (context.primary == ProjectPlatformId{})
        return std::nullopt;
    return context.primary;
}

inline PlatformContext resolvePlatformContext(const QString&     persistedPrimary,
                                              const QStringList& targetPlatforms)
{
    const QVector<ProjectPlatformId> targets = occupiedTargetPlatforms(targetPlatforms);
    if (targets.isEmpty())
        return {};
    const ProjectPlatformId persisted = QUuid::fromString(persistedPrimary);
    return {targets.contains(persisted) ? persisted : targets.front()};
}

}
