#pragma once

#include "Launch/LaunchPreflight.h"
#include "Projects/ProjectStore.h"
#include "Versions/VersionScanner.h"

#include <QString>

#include <vector>

class QWidget;

namespace harken::hub {

struct ProjectOpenOutcome
{
    enum class Result
    {
        Started,
        Declined,
        Failed,
        Blocked,
    };

    Result result = Result::Failed;
    QString blockCode;
    QString error;
};

struct ProjectOpenTarget
{
    enum class Result
    {
        Ready,
        ChoiceRequired,
        Declined,
        Failed,
    };

    Result result = Result::Failed;
    ProjectRecord record;
    QString buildId;
    QString reason;
    QString error;
};

class ProjectOpenFlow
{
public:
    static bool ensureRegistered(ProjectStore* store, const QString& path,
                                 QString* canonicalPath, QString* error);
    static ProjectOpenTarget resolveTarget(
        const ProjectRecord& record,
        const std::vector<InstalledVersion>& versions,
        const QString& selectedBuildId = {});
    static ProjectOpenTarget chooseTarget(
        ProjectStore* store, const std::vector<InstalledVersion>& versions,
        QWidget* dialogParent, const ProjectOpenTarget& target);
    static ProjectOpenOutcome open(ProjectStore* store,
                                   const QString& canonicalPath,
                                   const std::vector<InstalledVersion>& versions,
                                   QWidget* dialogParent,
                                   const QString& selectedBuildId = {});
};

}
