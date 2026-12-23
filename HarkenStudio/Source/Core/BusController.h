
#pragma once

#include "../MainWindow.h"

#include <QObject>
#include <QString>
#include <QUuid>

namespace harken::studio {

class BusController : public QObject
{
    Q_OBJECT

public:
    explicit BusController(MainWindow* host);

    struct Views
    {
        BlueprintCanvasWidget* blueprintCanvas = nullptr;
        ads::CDockWidget* blueprintDock = nullptr;
    };
    void setViews(const Views& v);

    void selectBus(const QUuid& busGuid);
    void loadBusSignalChain(const QUuid& busGuid);
    void focusBusInBlueprint(const QUuid& busGuid);
    void handleBusParameterChanged(const QUuid& busGuid, const QString& parameterName,
                                   const QObject* origin = nullptr);
    void scheduleBusRefresh();
    void clearSelection();

    bool isSelectionSyncing() const { return selectionSyncGuard_; }

private:
    MainWindow* host_ = nullptr;

    BlueprintCanvasWidget* blueprintCanvas_ = nullptr;
    ads::CDockWidget* blueprintDock_ = nullptr;

    QUuid selectedBusGuid_;
    bool selectionSyncGuard_ = false;
    bool busRefreshPending_ = false;
};

}
