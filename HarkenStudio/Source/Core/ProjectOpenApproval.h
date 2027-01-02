#pragma once

#include "ProjectUpgradeManager.h"

namespace harken::studio {

class StartupLoadingWindow;

struct ProjectOpenDecision
{
    bool proceed = false;
    bool cancelled = false;
    ProjectIssue issue = ProjectIssue::None;
    ProjectUpgradeApprovalCallback upgradeApproval;
};

// An upgrade is confirmed inside the startup window; projects of the current generation need no window.
ProjectOpenDecision confirmProjectOpen(
    const ProjectUpgradeAnalysis& analysis,
    StartupLoadingWindow* window);

}
