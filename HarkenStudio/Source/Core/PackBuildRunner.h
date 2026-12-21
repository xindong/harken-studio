#pragma once

#include "Tooling/Harkenizer/Core/ProjectPackBuildService.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class QThread;

namespace harken::studio {

struct ProjectData;
class ProjectManager;

class PackBuildRunner final : public QObject
{
public:
    enum class Origin { Editor, Command };
    struct Run {
        quint64 id = 0;
        Origin origin = Origin::Command;
        QString state;
        int progress = 0;
        QString message;
        QJsonObject result;
    };
    struct Feedback {
        std::function<void(const ProjectPackBuildService::PlatformResult&,
                           const QVector<PackGenerationRecord>&)> platform;
        std::function<void(const ProjectPackBuildService::Result&)> finished;
    };

    static PackBuildRunner& instance();
    bool isRunning() const { return thread_ != nullptr || current_.id != 0; }
    quint64 start(ProjectPackBuildService::Request request, Origin origin,
                  ProjectManager& manager, const QString& actionName = {}, Feedback feedback = {});
    std::optional<Run> find(quint64 id = 0, const ProjectData* project = nullptr) const;
    std::optional<Run> cancel(quint64 id, const ProjectData* project = nullptr);
    void cancelActive();
    void wait();

private:
    PackBuildRunner() = default;
    void watchProjectManager(ProjectManager& manager);
    void clearStaleHistory(const ProjectData* activeProject);
    bool matchesProject(const std::weak_ptr<ProjectData>& owner, const ProjectData* project) const;

    Run current_;
    Run last_;
    std::weak_ptr<ProjectData> currentProject_;
    std::weak_ptr<ProjectData> lastProject_;
    QPointer<ProjectManager> watchedManager_;
    QHash<QString, int> unitProgress_;
    int completedPlatforms_ = 0;
    int totalPlatforms_ = 0;
    QThread* thread_ = nullptr;
};

}
