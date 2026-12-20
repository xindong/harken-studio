
#pragma once

#include <QGraphicsView>
#include <QHash>
#include <QMargins>
#include <QPointF>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include "NodeItem.h"
#include "BlueprintCanvasView.h"
#include "BlueprintEditTypes.h"
#include "Core/ContextInfo.h"
#include "IBlueprintSource.h"
#include "SignalChainSource.h"
#include "SignalPathSource.h"
#include "SignalPathScope.h"

class QGraphicsScene;
class QDragEnterEvent;
class QDragMoveEvent;
class QDragLeaveEvent;
class QDropEvent;
class QMimeData;
class QMouseEvent;
class QWidget;
class QPainter;
class QGraphicsPathItem;
class QLabel;
class QVariantAnimation;

namespace harken::studio {
class SignalPathGainEditSession;
class ToastPresenter;
struct SignalPathConnectPlan;

struct ProjectData;
struct ProjectItem;
class  NodeItem;
class  NodePin;
class  ConnectionPath;
class NodeContentEditor;
class NodeContentEditorPool;
class NodeContentRenderer;
class PropertyEditSession;

class BlueprintCanvasWidget : public BlueprintCanvasView, public IContextInfoSource
{
    Q_OBJECT
    friend class NodeItem;

public:
    explicit BlueprintCanvasWidget(QWidget* parent = nullptr);
    ~BlueprintCanvasWidget() override;

    ContextTopic contextTopicAt(const QPoint& pos) const override;

    void rebuildFromProject();

    void useSignalChain(ProjectItem* item);
    void useSignalChain(ProjectItem* item, const PlacementContext& placement);
    void useSignalPaths(const ProjectData& project, SignalPathGraph graph);
    bool focusItem(ProjectItem* item, const PlacementContext* placement = nullptr);
    bool pingProjectItem(ProjectItem* item);
    void setAuditionTarget(const QUuid& guid, bool locked);
    void setNavigationViewportMargins(const QMargins& margins);
    QList<ProjectItem*> selectedProjectItems() const;
    void setSelectedProjectItems(const QList<ProjectItem*>& items,
                                 const PlacementContext* placement = nullptr);
    std::optional<PlacementContext> selectedPlacementContext() const;
    IBlueprintSource::Scope currentScope() const;

    void useSignalChainForBus(const QUuid& busGuid);

    void clear();

    SignalChainSource* activeSignalChainSource() const;
    SignalPathSource* activeSignalPathSource() const;
    NodeItem* signalPathNode(size_t occurrenceIndex) const;
    std::optional<QPointF> nodePosition(const QUuid& objectGuid) const;
    ConnectionPath* signalPathEdge(size_t edgeIndex) const;
    NodeItem* signalPathGainNode(size_t edgeIndex) const;
    ConnectionPath* signalPathGainOutputEdge(size_t edgeIndex) const;


    using ConnectResult = BlueprintConnectResult;

    ConnectResult connectNodes(const QUuid& fromGuid, const QUuid& toGuid,
                               QString edgeType = QString(),
                               QString fromKind = QString(),
                               QString toKind = QString(),
                               SendType sendType = SendType::Send, bool duckTarget = false);
    ConnectResult connectSignalPathNodes(SignalPathEndpoint from, SignalPathEndpoint to,
                                         bool addSend = false);
    ConnectResult disconnectSignalPathEdges(const std::vector<size_t>& edgeIndices);
    bool disconnectNodes(const QUuid& fromGuid, const QUuid& toGuid,
                         QString edgeType = QString(),
                         QString fromKind = QString(),
                         QString toKind = QString(),
                         SendType sendType = SendType::Send, bool duckTarget = false);
    bool setNodeOverride(const QUuid& itemGuid, bool override);

    void                setFlowDirection(CanvasFlowDirection dir);
    CanvasFlowDirection flowDirection() const;

    void setGridSnapEnabled(bool enabled);
    bool gridSnapEnabled() const { return gridSnapEnabled_; }

    void setNodeContentFields(NodeContentFields fields);
    NodeContentFields nodeContentFields() const { return nodeContentFields_; }

    void setSoundsFiltered(bool filtered);
    bool soundsFiltered() const { return soundsFiltered_; }

    static bool supportsHierarchyCollapse(ProjectItemType type);
    void setHierarchyVisible(const QUuid& objectGuid, bool visible);
    Qt::CheckState hierarchyVisibility(const QUuid& objectGuid) const;
    bool hasCollapsedHierarchy() const;
    const QSet<QUuid>& hiddenHierarchyRoots() const { return hiddenHierarchyRoots_; }

    void setBusVisible(const QUuid& busGuid, bool visible);
    Qt::CheckState busVisibility(const QUuid& busGuid) const;
    bool hasCollapsedBuses() const;
    const QSet<QUuid>& hiddenBuses() const { return hiddenBuses_; }

    void setChainVisible(const QUuid& objectGuid, bool visible, bool recursive = true);
    Qt::CheckState chainVisibility(const QUuid& objectGuid) const;
    bool canCollapseChain(const QUuid& objectGuid) const;

    void resetNodeLayout();
    // Scales the view so all items fit the viewport.
    void zoomToFit();

signals:
    void auditionTargetLockRequested(const QUuid& target);
    void nodeSelected(const QUuid& anchorGuid);
    void nodeDoubleClicked(const QUuid& anchorGuid);
    void selectionCleared();
    void signalChainViewChanged();

    void flowDirectionChanged(CanvasFlowDirection dir);
    void gridSnapEnabledChanged(bool enabled);
    void nodeContentFieldsChanged(NodeContentFields fields);
    void viewportFilterChanged();
    void hierarchyCollapseChanged();
    void busCollapseChanged();

protected:
    bool viewportEvent(QEvent* event) override;
    void scrollContentsBy(int dx, int dy) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

    void drawForeground(QPainter* painter, const QRectF& rect) override;

    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

    void populateContextMenu(QMenu& menu, QContextMenuEvent* event) override;

private slots:
    void onProjectOpened(ProjectData* project);
    void onProjectClosed();
    void onItemCreated(ProjectItem* item);
    void onItemDeleted(ProjectItem* item);
    void onItemMoved(ProjectItem* item, ProjectItem* oldParent, ProjectItem* newParent);
    void onItemRenamed(ProjectItem* item, const QString& oldName);
    void onItemPropertyChanged(ProjectItem* item, const QString& propertyName);
    void onBusChanged(const QUuid& busGuid, const QString& propertyName);

    void onSceneSelectionChanged();

private:
    QGraphicsScene* scene_ = nullptr;
    ToastPresenter* toast_ = nullptr;

    std::unique_ptr<SignalChainSource> chainSource_;
    std::unique_ptr<SignalPathSource> pathSource_;
    IBlueprintSource*                  activeSource_ = nullptr;

    enum class NodeKind : uint8_t { ProjectItem, Bus };
    struct NodeKey {
        NodeKind kind;
        QUuid id;
        std::optional<size_t> occurrenceIndex{};
        bool operator==(NodeKey const& rhs) const {
            return kind == rhs.kind && id == rhs.id && occurrenceIndex == rhs.occurrenceIndex;
        }
    };
    struct NodeKeyHash {
        size_t operator()(NodeKey const& k) const noexcept;
    };
    struct PathEdgeKey {
        QUuid from;
        QUuid to;
        SignalPathEdgeKind kind;
        std::optional<QUuid> routingSource;
        SendType type = SendType::Send;
        bool duckTarget = false;
        bool operator==(const PathEdgeKey&) const = default;
    };

    std::unordered_map<NodeKey, NodeItem*, NodeKeyHash> nodeMap_;
    struct WaveformNode {
        NodeItem* item = nullptr;
        std::optional<SourceWaveformView> view;
    };
    QHash<QString, std::vector<WaveformNode>> waveformNodes_;
    std::vector<ConnectionPath*> edges_;
    std::vector<NodeItem*> gainNodes_;
    std::vector<ConnectionPath*> gainOutputEdges_;
    struct PathSceneState {
        QString projectId;
        SignalPathGraph graph;
    };
    std::optional<PathSceneState> pathSceneState_;
    bool projectView_ = true;
    std::vector<SignalPathNodeKey> selectedPathKeys_;
    std::vector<PathEdgeKey> selectedPathEdgeKeys_;
    std::optional<QSet<QUuid>> selectedObjectGuids_;
    QString pathProjectId_;
    std::vector<QString> pathPositionKeys_;
    std::vector<QPointF> pathDragStartPositions_;
    std::vector<QString> gainPositionKeys_;
    std::vector<QPointF> gainDragStartPositions_;
    bool pathRefreshPending_ = false;
    bool pathContentOnlyRefresh_ = false;
    bool pathRefreshScheduled_ = false;
    QSet<size_t> pathContentRefreshNodes_;
    std::vector<QSizeF> pathNodeLayoutSizes_;
    bool chainRefreshPending_ = false;
    bool chainRefreshScheduled_ = false;
    std::unique_ptr<PropertyEditSession> nodeEditSession_;
    std::unique_ptr<SignalPathGainEditSession> gainEditSession_;
    bool gridSnapEnabled_ = true;
    NodeContentFields nodeContentFields_ = kAllNodeContentFields;
    bool soundsFiltered_ = false;
    QSet<QUuid> hiddenHierarchyRoots_;
    QSet<QUuid> hiddenBuses_;
    struct CollapseReveal {
        QSet<QUuid> nodes;
        QSet<QUuid> sources;
        bool operator==(const CollapseReveal&) const = default;
    };
    std::map<QUuid, CollapseReveal> collapseReveals_;
    QHash<QUuid, Qt::CheckState> inputVisibility_;

    using LayoutPositions = std::vector<std::pair<QString, QVariant>>;
    void layoutPathNodes_();
    void applyLayoutPositions_(const LayoutPositions& positions);
    void commitLayoutPositions_(const LayoutPositions& positions, const QString& description);
    void scheduleChainRefresh_();
    void schedulePathRefresh_();
    void queuePathContentRefresh_(ProjectItem* item, const QString& propertyName);
    void queuePathRefresh_(bool contentOnly);
    void refreshPathContents_();
    void refreshProjectPaths_();
    void applyTreeVisibility_(bool publishSelection = true);
    enum class RevealScope { Node, Inputs, Upstream };
    void revealChain_(const ProjectItem& item, RevealScope scope);
    void refreshChainPins_();
    bool applyConnectPlan_(SignalPathConnectPlan plan);
    void applyProjectItemSelection_();
    void refreshPlaybackActivity_();
    void refreshNodeTitles_();
    void refreshNodeWaveforms_(uint32_t sourceID = 0);
    void refreshPathFocus_();
    void updateNodeGridSnap_();
    bool nodeFieldEditing_() const;
    BlueprintDetailLevel detailLevel_ = BlueprintDetailLevel::Full;
    void updateDetailLevel_();
    void applyDetailLevel_();
    std::unique_ptr<NodeContentRenderer> contentRenderer_;
    std::unique_ptr<NodeContentEditorPool> contentEditorPool_;
    QHash<NodeItem*, QPointer<NodeContentEditor>> liveNodeEditors_;
    int nodeContentLabelWidth_ = 0;
    bool contentRetirementScheduled_ = false;
    bool contentPresentationRefreshScheduled_ = false;
    bool contentStructureRefreshNeeded_ = false;
    void initializeNodeEditors_();
    void trackNodeEditor_(NodeItem* node, NodeContentEditor* editor);
    void recycleNodeEditor_(NodeItem* node, QGraphicsProxyWidget* proxy);
    void activateNodeEditorAt_(const QPoint& position);
    void scheduleContentRetirement_();
    void scheduleContentPresentationRefresh_();
    void scheduleContentAppearanceRefresh_();
    void refreshContentPresentations_();
    void installNodeEditor_(NodeItem* node, const BlueprintNodeDesc& desc);
    void installGainEditor_(NodeItem* node);
    ContextTopic contentFieldTopic_(NodeContentField field, ProjectItem* item) const;
    void tagContentEditor_(NodeContentEditor* editor, ProjectItem* item);
    ProjectItem* routeGainTopicItem_(size_t edgeIndex) const;
    void refreshNodeContent_(ProjectItem* item, const QString& propertyName);
    void refreshOutputVolumePreview_(ProjectItem* item, const DefinitionFieldGroups& groups);
    void refreshGainContent_(ProjectItem* previewItem = nullptr,
                             const DefinitionFieldGroups* previewGroups = nullptr);
    void finishNodeEdits_(bool committed);

    void materializeFromSource_();

    void populateNodeContextMenu_(QMenu& menu, NodeItem* node);
    PathEdgeKey signalPathEdgeKey_(size_t index) const;
    void setSignalPathEdgeSelected_(size_t index, bool selected);
    bool signalPathEdgeDeletable_(size_t index) const;
    std::vector<size_t> selectedSignalPathEdges_(bool deletableOnly) const;
    void populateCreationMenu_(QMenu& menu, const QPointF& position);
    void showCreatedItem_(ProjectItem* item, std::optional<QPointF> position);

    void paintLocationPing_(QPainter* painter);

    QVariantAnimation* locationPing_ = nullptr;
    QUuid locationPingObjectGuid_;
    QMargins navigationViewportMargins_;
    QUuid auditionTarget_;
    QUuid auditionMarkerPressed_;
    bool auditionTargetLocked_ = false;
    std::optional<QPoint> auditionMarkerPointer_;
    const NodeItem* auditionMarkerNodeAt_(const QPoint& pos) const;
    QRect auditionMarkerAt_(const QPoint& pos) const;
    void updateAuditionMarkerPointer_(std::optional<QPoint> position);

    NodeItem* hoverDropTarget_ = nullptr;
    bool externalDragActive_ = false;
    QStringList externalAudioFiles_;

    SignalPathConnectPlan prepareObjectDrop_(const QMimeData* mime, NodeItem* target) const;
    bool canImportAudioAt_(NodeItem* target) const;
    void clearExternalDrop_();

    QGraphicsPathItem* tempPath_        = nullptr;
    NodePin*           dragSourcePin_   = nullptr;
    NodePin*           connectHoverPin_ = nullptr;
    NodeItem*          connectHoverNode_ = nullptr;
    bool dragAddsSend_ = false;
    QPoint connectStartPosition_;
    QPoint connectPosition_;
    QLabel* connectHint_ = nullptr;
    QString connectHintText_;
    NodeItem* nodeDragOrigin_ = nullptr;
    QPoint nodeDragStart_;
    QUuid selectionClickObjectGuid_;
    QPoint selectionClickStart_;
    std::vector<SignalPathEndpoint> nodeDragSources_;

    bool evaluateConnect_(NodePin* source, NodePin* target, QString& reason, bool addSend = false) const;
    std::optional<SignalPathEndpoint> pathEndpoint_(NodeItem* node) const;
    std::optional<SignalPathEndpoint> pathEndpoint_(NodePin* pin) const;
    NodeItem* connectTargetAt_(const QPoint& position, NodePin*& pin, bool nodeDrop = false) const;
    SignalPathConnectPlan prepareConnect_(NodePin* source, NodeItem* target, NodePin* targetPin, bool addSend) const;
    QString connectPreviewText_(const NodeItem* target, const SignalPathConnectPlan& plan) const;
    void beginConnectionDrag_(const QPoint& position);
    void updateConnectPreview_(const QPoint& position);
    void positionConnectHint_();
    void updateNodeDropPreview_(const QPoint& position);
    void restoreNodeDragPositions_();
    void cancelConnection_();
    QString connectErrorText(const QString& code) const;
    void clearConnectTarget_();

    CanvasFlowDirection flowDir_         = CanvasFlowDirection::LR;
    void persistFlowDirection_() const;
    void loadPersistedFlowDirection_();

    void loadPersistedLayerVisibility_();

    void clearScene();
    static QPointF defaultLayoutPos(int index);
};

}
