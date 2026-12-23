
#include "BusController.h"

#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "AudioEngine.h"
#include "Components/VBus.h"
#include "Components/VMixNode.h"

#include "../Widgets/Blueprint/BlueprintCanvasWidget.h"
#include "../Widgets/Inspector/InspectorPanel.h"

#include <DockWidget.h>

#include <cmath>
#include <algorithm>

namespace harken::studio {

BusController::BusController(MainWindow* host)
    : QObject(host)
    , host_(host)
{
}

void BusController::setViews(const Views& v)
{
    blueprintCanvas_     = v.blueprintCanvas;
    blueprintDock_ = v.blueprintDock;
}

void BusController::clearSelection()
{
    selectedBusGuid_ = QUuid();
}


void BusController::scheduleBusRefresh()
{
    if (busRefreshPending_) return;
    busRefreshPending_ = true;
    QMetaObject::invokeMethod(this, [this]() {
        if (!selectedBusGuid_.isNull()) {
            auto& pm = ProjectManager::instance();
            const bool exists = pm.findVBus(selectedBusGuid_) != nullptr;
            if (!exists) {
                selectedBusGuid_ = QUuid();
            }
        }
        busRefreshPending_ = false;
    }, Qt::QueuedConnection);
}

void BusController::handleBusParameterChanged(const QUuid& busGuid, const QString& parameterName,
                                              const QObject* origin)
{
    auto& pm = ProjectManager::instance();
    const auto* busItem = pm.findBusItem(busGuid);
    const auto* bc = busItem ? busItem->comp<VBus>() : nullptr;
    if (bc == nullptr) return;

    if (parameterName == "pan") {
        AudioEngine::instance().setBusPanById(pm.busRuntimeHandleForGuid(busGuid), bc->pan);
    }

    if (selectedBusGuid_ == busGuid) {
        if (auto* ip = host_->activeInspectorPanel()) {
            if (!(origin && ip->ownsEditorOrigin(origin))) {
                ip->showBusInspector(busGuid);
                ip->refreshBusInspector();
            }
        }
    }

}

void BusController::loadBusSignalChain(const QUuid& busGuid)
{
    if (!blueprintCanvas_) return;

    auto& pm = ProjectManager::instance();
    auto* busItem = pm.findBusItem(busGuid);
    if (busItem == nullptr) return;

    blueprintCanvas_->focusItem(busItem);
}

void BusController::focusBusInBlueprint(const QUuid& busGuid)
{
    if (!blueprintCanvas_) return;
    if (host_ && blueprintDock_)
        host_->revealDock(blueprintDock_);
    blueprintCanvas_->focusItem(ProjectManager::instance().findBusItem(busGuid));
}

void BusController::selectBus(const QUuid& busGuid)
{
    if (selectionSyncGuard_) return;

    auto& pm = ProjectManager::instance();
    const auto* bc = pm.findVBus(busGuid);
    if (!bc) {
        selectedBusGuid_ = QUuid();
        if (auto* ip = host_->activeInspectorPanel()) ip->showBusInspector(QUuid());
        return;
    }

    selectedBusGuid_ = busGuid;
    selectionSyncGuard_ = true;

    if (auto* ip = host_->activeInspectorPanel())
        ip->showBusInspector(busGuid);

    selectionSyncGuard_ = false;
}

}
