#include "Core/ThemeManager.h"

#include "SignalChainSource.h"

#include "BlueprintConnectCommand.h"
#include "BlueprintEdgeKind.h"
#include "Core/BusRouteGraph.h"
#include "Core/Components/VBus.h"
#include "Core/Components/VMixNode.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectTypes.h"
#include "Core/UndoCommands.h"
#include "NodeItem.h"

#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace harken::studio {

struct SignalChainSource::ViewCache {
    SignalChainView view;
};

namespace {

struct LayoutColumn {
    BlueprintNodeRole          role;
    int                        depth = 0;
    int                        branch = 0;
    std::vector<BlueprintNodeDesc> nodes;
};

inline bool layerOn(const std::array<bool, 3>& layers, NodeGraphLayer l)
{
    return layers[static_cast<size_t>(l)];
}

float contentHeight(const BlueprintNodeDesc& desc)
{
    return NodeItem::heightForContent(desc.content, false, desc.waveformMode, true)
        / ThemeManager::instance().snapshot()->uiScale;
}

float descHeight(const BlueprintNodeDesc& d)
{
    return d.height > 0.0f ? d.height : 60.0f;
}

ProjectItem* findNonBusItem(const QUuid& guid)
{
    if (guid.isNull()) return nullptr;
    auto* item = ProjectManager::instance().findItemByGuid(guid);
    return (item && item->type != ProjectItem::Type::Bus) ? item : nullptr;
}

BlueprintNodeDesc descFromSignalChainNode(const SignalChainNode& n,
                                          BlueprintNodeRole role)
{
    BlueprintNodeDesc d;
    d.kind            = BlueprintNodeKind::ProjectItem;
    d.id              = n.guid;
    d.title           = n.name;
    d.role            = role;
    d.itemType        = n.itemType;
    d.outputBusOverride = n.outputBusOverride;
    d.content.volume  = n.volume;
    d.content.pitch   = n.pitch;
    d.draggable       = false;
    if (role == BlueprintNodeRole::Source ||
        role == BlueprintNodeRole::Self) {
        if (!n.mediaPath.isEmpty()) {
            d.mediaPath    = n.mediaPath;
            d.waveformMode = true;
        }
    }
    d.height = contentHeight(d);
    return d;
}

BlueprintNodeDesc descFromBusChainNode(const BusChainNode& b)
{
    BlueprintNodeDesc d;
    d.kind     = BlueprintNodeKind::Bus;
    d.id       = b.busGuid;
    d.title    = b.name;
    d.itemType = ProjectItem::Type::Bus;
    d.role   = (b.type == QLatin1String("Receive")) ? BlueprintNodeRole::ReceiveBus
                                                    : BlueprintNodeRole::Bus;
    d.content.volume = b.volume;
    d.draggable  = false;
    d.height     = contentHeight(d);
    return d;
}

BlueprintNodeDesc descSendTarget(const SendViewInfo& send)
{
    BlueprintNodeDesc d;
    d.kind     = BlueprintNodeKind::Bus;
    d.id       = send.targetBusGuid;
    d.title    = send.targetBusName;
    d.itemType = ProjectItem::Type::Bus;
    d.role = BlueprintNodeRole::ReceiveBus;
    d.draggable = false;
    d.height    = contentHeight(d);
    return d;
}

std::vector<LayoutColumn>
composeColumns(const SignalChainView& view, const std::array<bool, 3>& layers)
{
    std::vector<LayoutColumn> cols;

    if (!view.children.empty() && layerOn(layers, NodeGraphLayer::Children)) {
        LayoutColumn col;
        col.role = BlueprintNodeRole::Source;
        col.depth = 0;
        for (const auto& child : view.children) {
            col.nodes.push_back(descFromSignalChainNode(child, BlueprintNodeRole::Source));
        }
        cols.push_back(std::move(col));
    }

    if (!view.self.guid.isNull()) {
        LayoutColumn col;
        col.role = BlueprintNodeRole::Self;
        col.depth = 1;
        col.nodes.push_back(descFromSignalChainNode(view.self, BlueprintNodeRole::Self));
        cols.push_back(std::move(col));
    }

    if (layerOn(layers, NodeGraphLayer::Parents)) {
        const int placementBranch = view.organizationChain.empty() ? 0 : -1;
        const int organizationBranch = view.placementChain.empty() ? 0 : 1;
        for (size_t index = 0; index < view.placementChain.size(); ++index) {
            const auto& parent = view.placementChain[index];
            LayoutColumn col; col.role = BlueprintNodeRole::Parent;
            col.depth = 2 + static_cast<int>(index);
            col.branch = placementBranch;
            col.nodes.push_back(descFromSignalChainNode(parent, BlueprintNodeRole::Parent));
            cols.push_back(std::move(col));
        }
        for (size_t index = 0; index < view.organizationChain.size(); ++index) {
            const auto& parent = view.organizationChain[index];
            LayoutColumn col; col.role = BlueprintNodeRole::Parent;
            col.depth = 2 + static_cast<int>(index);
            col.branch = organizationBranch;
            col.nodes.push_back(descFromSignalChainNode(parent, BlueprintNodeRole::Parent));
            cols.push_back(std::move(col));
        }
    }

    if (!view.busChain.empty() && layerOn(layers, NodeGraphLayer::Bus)) {
        const int busDepth = 2 + static_cast<int>(
            std::max(view.placementChain.size(), view.organizationChain.size()));
        for (size_t index = 0; index < view.busChain.size(); ++index) {
            const auto& bus = view.busChain[index];
            LayoutColumn col; col.role = BlueprintNodeRole::Bus;
            col.depth = busDepth + static_cast<int>(index);
            col.nodes.push_back(descFromBusChainNode(bus));
            cols.push_back(std::move(col));
        }
    }

    return cols;
}

void layoutColumns(std::vector<LayoutColumn>& cols)
{
    const float colStride = ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.minimumWidth +
                            ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.columnSpacing;
    for (auto& col : cols) {
        float totalHeight = 0.0f;
        for (auto const& d : col.nodes) totalHeight += descHeight(d);
        if (col.nodes.size() > 1) {
            totalHeight += static_cast<float>(col.nodes.size() - 1) *
                           ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing;
        }
        const float x = static_cast<float>(col.depth) * colStride;
        float y = -totalHeight / 2.0f + static_cast<float>(col.branch) * 180.0f;
        for (auto& desc : col.nodes) {
            desc.position    = QPointF(x, y);
            desc.hasPosition = true;
            y += descHeight(desc) + ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing;
        }
    }
}

// The canvas maps every emitted node by {kind, id}, so a bus may only appear
// as one card. usedBusIDs carries the bus IDs already materialized (the chain
// itself, then send targets); duplicates keep their edges but skip the card.
std::vector<BlueprintNodeDesc>
buildSendTargetNodes(const SignalChainView& view,
                     const std::array<bool, 3>& layers,
                     const std::vector<LayoutColumn>& cols,
                     QSet<QUuid>& usedBusGuids)
{
    std::vector<BlueprintNodeDesc> out;
    if (!layerOn(layers, NodeGraphLayer::Bus)) return out;

    std::vector<std::pair<QUuid, QPointF>> busPositions;
    for (auto const& col : cols) {
        if (col.role != BlueprintNodeRole::Bus) continue;
        for (auto const& d : col.nodes) {
            busPositions.emplace_back(d.id, d.position);
        }
    }

    auto findBusPos = [&](const QUuid& id, QPointF& out) -> bool {
        for (auto const& kv : busPositions) {
            if (kv.first == id) { out = kv.second; return true; }
        }
        return false;
    };

    for (auto const& busData : view.busChain) {
        if (busData.sends.empty()) continue;
        QPointF busPos;
        if (!findBusPos(busData.busGuid, busPos)) continue;

        int sendIndex = 0;
        for (auto const& send : busData.sends) {
            if (usedBusGuids.contains(send.targetBusGuid)) continue;
            usedBusGuids.insert(send.targetBusGuid);
            BlueprintNodeDesc d = descSendTarget(send);
            const float sendH = descHeight(d);
            const float sendX = busPos.x() +
                                ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.minimumWidth * 0.6f;
            const float sendY = busPos.y() - sendH -
                                ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing -
                                sendIndex * (sendH +
                                             ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing);
            d.position    = QPointF(sendX, sendY);
            d.hasPosition = true;
            out.push_back(d);
            ++sendIndex;
        }
    }
    return out;
}

bool busInChain(const SignalChainView& view, const QUuid& busGuid)
{
    for (auto const& b : view.busChain) {
        if (b.busGuid == busGuid) return true;
    }
    return false;
}

std::vector<BlueprintNodeDesc>
buildIncomingSendNodes(const SignalChainView& view,
                       const std::array<bool, 3>& layers,
                       const std::vector<LayoutColumn>& cols,
                       QSet<QUuid>& usedBusGuids)
{
    std::vector<BlueprintNodeDesc> out;
    if (!layerOn(layers, NodeGraphLayer::Bus)) return out;
    if (view.incomingSends.empty() || view.busChain.empty()) return out;

    const QUuid headGuid = view.busChain.front().busGuid;
    QPointF headPos;
    float headH = 60.0f;
    bool headFound = false;
    for (auto const& col : cols) {
        if (col.role != BlueprintNodeRole::Bus) continue;
        for (auto const& d : col.nodes) {
            if (d.id == headGuid) { headPos = d.position; headH = descHeight(d); headFound = true; break; }
        }
        if (headFound) break;
    }
    if (!headFound) return out;

    int inIndex = 0;
    for (auto const& in : view.incomingSends) {
        if (usedBusGuids.contains(in.sourceGuid)) continue;
        usedBusGuids.insert(in.sourceGuid);
        BlueprintNodeDesc d;
        d.kind      = BlueprintNodeKind::Bus;
        d.id        = in.sourceGuid;
        d.title     = in.fromName;
        d.itemType  = ProjectItem::Type::Bus;
        d.role      = BlueprintNodeRole::Bus;
        d.draggable = false;
        d.height    = contentHeight(d);
        const float inH = descHeight(d);
        const float inX = headPos.x() - ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.minimumWidth * 0.6f;
        const float inY = headPos.y() + headH +
                          ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing +
                          inIndex * (inH +
                                     ThemeManager::instance().unscaledSnapshot()->ui.metrics.node.rowSpacing);
        d.position    = QPointF(inX, inY);
        d.hasPosition = true;
        out.push_back(d);
        ++inIndex;
    }
    return out;
}

}

SignalChainSource::SignalChainSource(QObject* parent)
    : IBlueprintSource(parent)
    , viewCache_(new ViewCache)
{
    // The viewed item is held as a raw pointer; when it (or an ancestor) is
    // deleted, drop the view instead of rebuilding from a detached subtree.
    connect(&ProjectManager::instance(), &ProjectManager::itemDeleted,
            this, [this](ProjectItem* item) {
        if (currentItem_ == nullptr || item == nullptr) return;
        std::function<bool(ProjectItem*)> contains = [&](ProjectItem* n) -> bool {
            if (!n) return false;
            if (n == currentItem_) return true;
            for (auto const& c : n->children()) {
                if (contains(c.get())) return true;
            }
            return false;
        };
        if (contains(item)) clear();
    });
}

SignalChainSource::~SignalChainSource()
{
    delete viewCache_;
    viewCache_ = nullptr;
}

const SignalChainView& SignalChainSource::cachedView() const
{
    return viewCache_->view;
}

void SignalChainSource::loadItem(ProjectItem* item)
{
    currentItem_  = item;
    currentItemGuid_ = item ? item->guid() : QUuid();
    currentBusGuid_ = QUuid();
    placementContext_.reset();
    rebuildViewForCurrentTarget();
    emit sourceChanged();
}

void SignalChainSource::loadItem(ProjectItem* item,
                                 const PlacementContext& placement)
{
    currentItem_ = item;
    currentItemGuid_ = item ? item->guid() : QUuid();
    currentBusGuid_ = QUuid();
    placementContext_ = placement;
    rebuildViewForCurrentTarget();
    emit sourceChanged();
}

void SignalChainSource::loadBus(const QUuid& busGuid)
{
    currentItem_         = nullptr;
    currentItemGuid_     = QUuid();
    currentBusGuid_      = busGuid;
    placementContext_.reset();
    rebuildViewForCurrentTarget();
    emit sourceChanged();
}

void SignalChainSource::clear()
{
    currentItem_         = nullptr;
    currentItemGuid_     = QUuid();
    currentBusGuid_      = QUuid();
    placementContext_.reset();
    viewCache_->view = SignalChainView{};
    emit sourceChanged();
}

void SignalChainSource::rebuildViewForCurrentTarget()
{
    auto& pm = ProjectManager::instance();
    if (!currentItemGuid_.isNull()) {
        currentItem_ = pm.findItemByGuid(currentItemGuid_);
        if (!currentItem_) {
            viewCache_->view = SignalChainView{};
            return;
        }
        viewCache_->view = placementContext_.has_value()
            ? pm.buildSignalChainView(currentItem_, *placementContext_)
            : pm.buildSignalChainView(currentItem_);
        return;
    }
    if (!currentBusGuid_.isNull()) {
        viewCache_->view = pm.buildSignalChainViewForBus(currentBusGuid_);
        return;
    }
    viewCache_->view = SignalChainView{};
}

void SignalChainSource::refreshView()
{
    rebuildViewForCurrentTarget();
}

void SignalChainSource::setCachedView(const SignalChainView& view)
{
    viewCache_->view = view;
    emit sourceChanged();
}

void SignalChainSource::loadPersistedLayerVisibility()
{
    QSettings s;
    auto read = [&s](const char* key, const char* legacy) {
        if (s.contains(QLatin1String(key))) return s.value(QLatin1String(key)).toBool();
        return s.value(QLatin1String(legacy), true).toBool();
    };
    const bool children = read("Blueprint/LayerChildren", "NodeGraph/LayerChildren");
    const bool parents = read("Blueprint/LayerParents", "NodeGraph/LayerParents");
    const bool bus = read("Blueprint/LayerBus", "NodeGraph/LayerBus");
    setLayerVisible(NodeGraphLayer::Children, children);
    setLayerVisible(NodeGraphLayer::Parents, parents);
    setLayerVisible(NodeGraphLayer::Bus, bus);
}

void SignalChainSource::persistLayerVisibility() const
{
    QSettings s;
    s.setValue(QStringLiteral("Blueprint/LayerChildren"),
               isLayerVisible(NodeGraphLayer::Children));
    s.setValue(QStringLiteral("Blueprint/LayerParents"),
               isLayerVisible(NodeGraphLayer::Parents));
    s.setValue(QStringLiteral("Blueprint/LayerBus"),
               isLayerVisible(NodeGraphLayer::Bus));
}

void SignalChainSource::setLayerVisible(NodeGraphLayer layer, bool visible)
{
    const auto idx = static_cast<size_t>(layer);
    if (idx >= layerVisibility_.size()) return;
    if (layerVisibility_[idx] == visible) return;
    layerVisibility_[idx] = visible;
    persistLayerVisibility();
    emit sourceChanged();
}

bool SignalChainSource::isLayerVisible(NodeGraphLayer layer) const
{
    const auto idx = static_cast<size_t>(layer);
    if (idx >= layerVisibility_.size()) return true;
    return layerVisibility_[idx];
}

std::vector<BlueprintNodeDesc> SignalChainSource::buildNodes()
{
    return nodesFromView(viewCache_->view, layerVisibility_);
}

std::vector<BlueprintEdgeDesc> SignalChainSource::buildEdges()
{
    return edgesFromView(viewCache_->view, layerVisibility_);
}

std::vector<BlueprintNodeDesc>
SignalChainSource::nodesFromView(const SignalChainView& view,
                                 const std::array<bool, 3>& layers)
{
    auto cols = composeColumns(view, layers);
    layoutColumns(cols);

    std::vector<BlueprintNodeDesc> out;
    for (auto const& col : cols) {
        for (auto const& d : col.nodes) {
            out.push_back(d);
        }
    }
    QSet<QUuid> usedBusGuids;
    for (auto const& b : view.busChain) usedBusGuids.insert(b.busGuid);
    auto sendTargets = buildSendTargetNodes(view, layers, cols, usedBusGuids);
    for (auto const& d : sendTargets) out.push_back(d);
    auto incoming = buildIncomingSendNodes(view, layers, cols, usedBusGuids);
    for (auto const& d : incoming) out.push_back(d);
    return out;
}

std::vector<BlueprintEdgeDesc>
SignalChainSource::edgesFromView(const SignalChainView& view,
                                 const std::array<bool, 3>& layers)
{
    std::vector<BlueprintEdgeDesc> out;
    auto cols = composeColumns(view, layers);

    auto findItemNode = [&cols](const QUuid& itemGuid) -> const BlueprintNodeDesc* {
        if (itemGuid.isNull()) return nullptr;
        for (auto const& col : cols) {
            if (col.role == BlueprintNodeRole::Bus) continue;
            for (auto const& d : col.nodes) {
                if (d.kind == BlueprintNodeKind::ProjectItem &&
                    d.id == itemGuid)
                    return &d;
            }
        }
        return nullptr;
    };
    auto findBusNode = [&cols](const QUuid& busGuid) -> const BlueprintNodeDesc* {
        if (busGuid.isNull()) return nullptr;
        for (auto const& col : cols) {
            if (col.role != BlueprintNodeRole::Bus) continue;
            for (auto const& d : col.nodes)
                if (d.kind == BlueprintNodeKind::Bus && d.id == busGuid)
                    return &d;
        }
        return nullptr;
    };
    auto pushEdge = [&out](const BlueprintNodeDesc& from,
                           const BlueprintNodeDesc& to,
                           BlueprintEdgeKind kind,
                           BlueprintNodeRole styleRole,
                           const QString& label = QString()) {
        BlueprintEdgeDesc edge;
        edge.fromKind = from.kind;
        edge.fromId = from.id;
        edge.toKind = to.kind;
        edge.toId = to.id;
        edge.edgeKind = static_cast<uint8_t>(kind);
        edge.label = label;
        edge.styleRole = styleRole;
        out.push_back(std::move(edge));
    };

    const BlueprintNodeDesc* self = findItemNode(view.self.guid);
    if (self && layerOn(layers, NodeGraphLayer::Children)) {
        for (const auto& child : view.children) {
            if (const BlueprintNodeDesc* node = findItemNode(child.guid))
                pushEdge(*node, *self, BlueprintEdgeKind::Containment,
                         BlueprintNodeRole::Self);
        }
    }

    auto appendChain = [&](const std::vector<SignalChainNode>& chain,
                           BlueprintEdgeKind kind) {
        const BlueprintNodeDesc* previous = self;
        if (!previous || !layerOn(layers, NodeGraphLayer::Parents)) return;
        for (const SignalChainNode& entry : chain) {
            const BlueprintNodeDesc* current = findItemNode(entry.guid);
            if (!current) continue;
            pushEdge(*previous, *current, kind, BlueprintNodeRole::Parent);
            previous = current;
        }
    };
    appendChain(view.placementChain, BlueprintEdgeKind::Placement);
    appendChain(view.organizationChain, BlueprintEdgeKind::Organization);

    if (layerOn(layers, NodeGraphLayer::Bus) && !view.busChain.empty()) {
        const BlueprintNodeDesc* busSlotOwner =
            findItemNode(view.busSlotOwnerGuid);
        if (!busSlotOwner) {
            if (view.busSlotOwnerGuid.isNull()) {
                if (!view.organizationChain.empty())
                    busSlotOwner = findItemNode(view.organizationChain.back().guid);
                if (!busSlotOwner && !view.placementChain.empty())
                    busSlotOwner = findItemNode(view.placementChain.back().guid);
            }
            if (!busSlotOwner) busSlotOwner = self;
        }
        const BlueprintNodeDesc* firstBus = findBusNode(view.busChain.front().busGuid);
        if (busSlotOwner && firstBus) {
            QString via;
            for (const auto& source : view.slotSources) {
                if (source.slot == QLatin1String("outputBus")) {
                    via = source.via;
                    break;
                }
            }
            pushEdge(*busSlotOwner, *firstBus,
                     busSlotOwner->outputBusOverride
                         ? BlueprintEdgeKind::Override
                         : BlueprintEdgeKind::BusRoute,
                     firstBus->role, via);
        }
        for (size_t index = 0; index + 1 < view.busChain.size(); ++index) {
            const BlueprintNodeDesc* from = findBusNode(view.busChain[index].busGuid);
            const BlueprintNodeDesc* to = findBusNode(view.busChain[index + 1].busGuid);
            if (from && to)
                pushEdge(*from, *to, BlueprintEdgeKind::BusRoute, to->role);
        }
    }

    if (layerOn(layers, NodeGraphLayer::Bus)) {
        for (auto const& busData : view.busChain) {
            for (auto const& send : busData.sends) {
                BlueprintEdgeDesc e;
                e.fromKind   = BlueprintNodeKind::Bus;
                e.fromId     = busData.busGuid;
                e.toKind     = BlueprintNodeKind::Bus;
                e.toId       = send.targetBusGuid;
                e.edgeKind   = static_cast<uint8_t>(BlueprintEdgeKind::Send);
                e.sendType   = send.type;
                e.duckTarget = send.duckTarget;
                e.label      = sendTypeName(send.type);
                e.styleRole  = BlueprintNodeRole::ReceiveBus;
                out.push_back(e);
            }
        }

        if (!view.busChain.empty()) {
            const QUuid headGuid = view.busChain.front().busGuid;
            for (auto const& in : view.incomingSends) {
                if (busInChain(view, in.sourceGuid)) continue;
                BlueprintEdgeDesc e;
                e.fromKind  = BlueprintNodeKind::Bus;
                e.fromId    = in.sourceGuid;
                e.toKind    = BlueprintNodeKind::Bus;
                e.toId      = headGuid;
                e.edgeKind  = static_cast<uint8_t>(BlueprintEdgeKind::Send);
                e.sendType  = in.type;
                e.duckTarget = in.duckTarget;
                e.label     = sendTypeName(in.type);
                e.styleRole = BlueprintNodeRole::ReceiveBus;
                out.push_back(e);
            }
        }
    }

    return out;
}

bool SignalChainSource::onConnect(const QUuid& fromId, const QUuid& toId,
                                  const QString& edgeType,
                                  const QString& fromKind,
                                  const QString& toKind, SendType sendType, bool duckTarget)
{
    lastResult_ = doConnect(fromId, toId, edgeType, fromKind, toKind, sendType, duckTarget);
    if (lastResult_.success) {
        rebuildViewForCurrentTarget();
        emit sourceChanged();
    }
    return lastResult_.success;
}

bool SignalChainSource::onDisconnect(const QUuid& fromId, const QUuid& toId,
                                     const QString& edgeType,
                                     const QString& fromKind,
                                     const QString& toKind, SendType sendType, bool duckTarget)
{
    const bool ok = doDisconnect(fromId, toId, edgeType, fromKind, toKind, sendType, duckTarget);
    lastResult_ = {};
    lastResult_.success = ok;
    if (ok) {
        rebuildViewForCurrentTarget();
        emit sourceChanged();
    } else {
        lastResult_.error = QStringLiteral("no_matching_edge");
    }
    return ok;
}

BlueprintConnectResult
SignalChainSource::doConnect(const QUuid& fromId, const QUuid& toId,
                             const QString& edgeType,
                             const QString& fromKind,
                             const QString& toKind, SendType sendType, bool duckTarget)
{
    BlueprintConnectResult r;
    auto& pm = ProjectManager::instance();
    auto* project = pm.currentProject();
    if (!project) { r.error = QStringLiteral("no_project"); return r; }
    if (fromId == toId) { r.error = QStringLiteral("self_loop"); return r; }
    if (fromId.isNull() || toId.isNull()) { r.error = QStringLiteral("invalid_args"); return r; }

    ProjectItem* fromItem = nullptr;
    ProjectItem* fromBus  = nullptr;
    const QString fk = fromKind.toLower();
    if (fk == QStringLiteral("bus")) {
        fromBus = pm.findBusItem(fromId);
    } else if (fk == QStringLiteral("item")) {
        fromItem = findNonBusItem(fromId);
    } else {
        fromItem = findNonBusItem(fromId);
        if (!fromItem) fromBus = pm.findBusItem(fromId);
    }
    const bool fromIsBus = (fromItem == nullptr && fromBus != nullptr);
    if (!fromItem && !fromIsBus) { r.error = QStringLiteral("from_not_found"); return r; }

    ProjectItem* toItem = nullptr;
    ProjectItem* toBus  = nullptr;
    const QString tk = toKind.toLower();
    if (tk == QStringLiteral("bus")) {
        toBus = pm.findBusItem(toId);
    } else if (tk == QStringLiteral("item")) {
        toItem = findNonBusItem(toId);
    } else {
        toItem = findNonBusItem(toId);
        if (!toItem) toBus = pm.findBusItem(toId);
    }
    if (!toItem && !toBus) { r.error = QStringLiteral("to_not_found"); return r; }

    const QUuid fromGuid = fromIsBus ? fromBus->guid() : fromItem->guid();
    const QUuid toGuid   = toBus ? toBus->guid() : toItem->guid();

    QString eff = edgeType.isEmpty() ? QStringLiteral("normal") : edgeType.toLower();
    if (eff == QStringLiteral("normal") && toBus != nullptr) {
        eff = fromIsBus ? QStringLiteral("send") : QStringLiteral("bus_route");
    }

    auto& undoMgr = UndoRedoManager::instance();

    if (!project_schema::IsValidSendRoute(sendType, duckTarget)
        || (sendType == SendType::Sidechain && eff != QStringLiteral("send"))) {
        r.error = QStringLiteral("invalid_send_route");
        return r;
    }
    if (fromIsBus) {
        if (eff == QStringLiteral("send")) {
            if (!toBus) { r.error = QStringLiteral("send_target_not_bus"); return r; }
            if (pm.sendWouldCycle(fromGuid, toGuid)) {
                r.error = QStringLiteral("send_cycle");
                return r;
            }
            const auto routes = captureBusSendState(*fromBus);
            if (routes && findBusRoute(*routes, toGuid, sendType, duckTarget)) {
                r.error = QStringLiteral("duplicate");
                r.effectiveType = QStringLiteral("send");
                return r;
            }
            if (!pm.sendTargetSelectable(fromGuid, toGuid, sendType, duckTarget)) {
                r.error = QStringLiteral("send_rejected");
                return r;
            }
            undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Send)"));
            undoMgr.push(new BlueprintSendConnectCommand(fromGuid, toGuid, sendType, duckTarget));
            undoMgr.endMacro();
            r.success = true;
            r.effectiveType = QStringLiteral("send");
            return r;
        }
        if (eff == QStringLiteral("bus_route")) {
            if (!toBus) { r.error = QStringLiteral("invalid_bus_target"); return r; }
            if (!pm.validateMoveConstraints(fromBus, toBus, &r.feedback)) {
                r.error = QStringLiteral("invalid_bus_target");
                return r;
            }
            const QUuid oldParentGuid =
                fromBus->parent() ? fromBus->parent()->guid() : QUuid();
            QString oldParentName;
            if (!oldParentGuid.isNull() && oldParentGuid != toGuid) {
                if (auto* op = pm.findBusItem(oldParentGuid)) oldParentName = op->name();
            }
            undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Bus Route)"));
            const bool moved = pm.moveItem(fromBus, toBus);
            undoMgr.endMacro();
            if (!moved) {
                r.error = QStringLiteral("invalid_bus_target");
                r.operationFailed = true;
                return r;
            }
            if (!oldParentName.isEmpty())
                r.feedback = tr("Previous bus parent %1 was disconnected.").arg(oldParentName);
            r.success = true;
            r.effectiveType = QStringLiteral("bus_route");
            return r;
        }
        r.error = QStringLiteral("invalid_bus_target");
        return r;
    }

    if (eff == QStringLiteral("normal")) {
        if (!toItem) { r.error = QStringLiteral("containment_target_invalid"); return r; }
        if (fromItem->parent() == toItem) {
            r.error = QStringLiteral("duplicate");
            r.effectiveType = QStringLiteral("containment");
            return r;
        }
        if (!pm.validateMoveConstraints(fromItem, toItem, &r.feedback)) {
            r.error = QStringLiteral("containment_target_invalid");
            return r;
        }
        const bool fieldGroups = PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(fromItem->type);
        if (!fieldGroups)
            undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Containment)"));
        const bool moved = pm.moveItem(fromItem, toItem);
        if (moved && !fieldGroups) {
            undoMgr.push(new BlueprintConnectCommand(
                fromGuid, toGuid, BlueprintConnectCommand::Effective::Containment));
        }
        if (!fieldGroups) undoMgr.endMacro();
        if (!moved) {
            r.error = QStringLiteral("containment_target_invalid");
            r.operationFailed = true;
            return r;
        }
        r.success = true;
        r.effectiveType = QStringLiteral("containment");
        return r;
    }

    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(fromItem->type)
        && (eff == QStringLiteral("bus_route") || eff == QStringLiteral("override"))) {
        if (!toBus) { r.error = QStringLiteral("bus_route_target_not_bus"); return r; }
        auto* command = new BlueprintConnectCommand(
            fromGuid, toGuid, BlueprintConnectCommand::Effective::BusRoute);
        if (command->isObsolete()) {
            r.error = command->error();
            delete command;
            return r;
        }
        undoMgr.push(command);
        r.success = true;
        r.effectiveType = QStringLiteral("bus_route");
        return r;
    }

    if (eff == QStringLiteral("bus_route")) {
        if (!toBus) { r.error = QStringLiteral("bus_route_target_not_bus"); return r; }
        if (!pm.outputBusSelectable(fromGuid, toGuid)) {
            r.error = QStringLiteral("output_rejected");
            return r;
        }
        const bool hasParent =
            (fromItem->parent() != nullptr && !fromItem->parent()->guid().isNull());
        const auto* fromMc = fromItem->comp<VMixNode>();
        const QUuid curBusGuid = fromMc ? fromMc->outputBusGuid : QUuid();
        if (hasParent) {
            if (curBusGuid == toGuid && fromItem->isOutputBusOverride()) {
                r.error = QStringLiteral("duplicate");
                r.effectiveType = QStringLiteral("override");
                return r;
            }
            undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Override Auto-Upgrade)"));
            undoMgr.push(new BlueprintConnectCommand(
                fromGuid, toGuid, BlueprintConnectCommand::Effective::Override));
            undoMgr.endMacro();
            r.feedback = tr("Existing parent container: routing via output override.");
            r.success = true;
            r.effectiveType = QStringLiteral("override");
            return r;
        }
        if (curBusGuid == toGuid && !fromItem->isOutputBusOverride()) {
            r.error = QStringLiteral("duplicate");
            r.effectiveType = QStringLiteral("bus_route");
            return r;
        }
        undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Bus Route)"));
        undoMgr.push(new BlueprintConnectCommand(
            fromGuid, toGuid, BlueprintConnectCommand::Effective::BusRoute));
        undoMgr.endMacro();
        r.success = true;
        r.effectiveType = QStringLiteral("bus_route");
        return r;
    }

    if (eff == QStringLiteral("override")) {
        if (!toBus) { r.error = QStringLiteral("override_target_not_bus"); return r; }
        if (!pm.outputBusSelectable(fromGuid, toGuid)) {
            r.error = QStringLiteral("output_rejected");
            return r;
        }
        const auto* fromMc = fromItem->comp<VMixNode>();
        if ((fromMc ? fromMc->outputBusGuid : QUuid()) == toGuid && fromItem->isOutputBusOverride()) {
            r.error = QStringLiteral("duplicate");
            r.effectiveType = QStringLiteral("override");
            return r;
        }
        undoMgr.beginMacro(QStringLiteral("Blueprint Connect (Override)"));
        undoMgr.push(new BlueprintConnectCommand(
            fromGuid, toGuid, BlueprintConnectCommand::Effective::Override));
        undoMgr.endMacro();
        r.success = true;
        r.effectiveType = QStringLiteral("override");
        return r;
    }

    if (eff == QStringLiteral("send")) {
        r.error = QStringLiteral("send_from_not_bus");
        return r;
    }

    r.error = QStringLiteral("unknown_edge_type");
    return r;
}

bool SignalChainSource::doDisconnect(const QUuid& fromId, const QUuid& toId,
                                     const QString& edgeType,
                                     const QString& fromKind,
                                     const QString& toKind, SendType sendType, bool duckTarget)
{
    auto& pm = ProjectManager::instance();
    auto* project = pm.currentProject();
    if (!project) return false;
    if (fromId.isNull() || toId.isNull()) return false;

    ProjectItem* fromItem = nullptr;
    ProjectItem* fromBus  = nullptr;
    const QString fk = fromKind.toLower();
    if (fk == QStringLiteral("bus")) {
        fromBus = pm.findBusItem(fromId);
    } else if (fk == QStringLiteral("item")) {
        fromItem = findNonBusItem(fromId);
    } else {
        fromItem = findNonBusItem(fromId);
        if (!fromItem) fromBus = pm.findBusItem(fromId);
    }
    if (!fromItem && !fromBus) return false;

    ProjectItem* toBus = nullptr;
    if (toKind.toLower() != QStringLiteral("item")) {
        toBus = pm.findBusItem(toId);
    }
    ProjectItem* toItem = toBus ? nullptr : findNonBusItem(toId);
    const QUuid fromGuid = fromItem ? fromItem->guid() : fromBus->guid();
    const QUuid toGuid = toBus ? toBus->guid() : (toItem ? toItem->guid() : QUuid());

    QString kind = edgeType.toLower();
    auto& undoMgr = UndoRedoManager::instance();

    if (!project_schema::IsValidSendRoute(sendType, duckTarget)) return false;
    if (fromBus != nullptr && fromItem == nullptr) {
        if (kind.isEmpty() || kind == QStringLiteral("send")) {
            const auto routes = captureBusSendState(*fromBus);
            if (routes && !toGuid.isNull() && findBusRoute(*routes, toGuid, sendType, duckTarget)) {
                undoMgr.beginMacro(QStringLiteral("Blueprint Disconnect (Send)"));
                undoMgr.push(new BlueprintSendDisconnectCommand(fromGuid, toGuid, sendType, duckTarget));
                undoMgr.endMacro();
                return true;
            }
        }
        return false;
    }

    if (sendType == SendType::Sidechain) return false;
    if (PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(fromItem->type)) {
        if (kind.isEmpty()) {
            if (toBus) kind = QStringLiteral("bus_route");
            else if (fromItem->parent() && fromItem->parent()->guid() == toId)
                kind = QStringLiteral("containment");
        }
        if (kind == QStringLiteral("containment")) {
            if (ProjectItem* packRoot = findPackRoot(fromItem);
                packRoot && packRoot != fromItem)
                return pm.moveItem(fromItem, packRoot);
            return false;
        }
        if (kind != QStringLiteral("bus_route") && kind != QStringLiteral("override"))
            return false;
        auto* command = new BlueprintDisconnectCommand(
            fromGuid, toGuid, BlueprintDisconnectCommand::Kind::BusRoute);
        if (command->isObsolete()) {
            delete command;
            return false;
        }
        undoMgr.push(command);
        return true;
    }

    if (kind.isEmpty()) {
        const auto* fromMc = fromItem->comp<VMixNode>();
        if (toBus != nullptr && (fromMc ? fromMc->outputBusGuid : QUuid()) == toGuid) {
            kind = fromItem->isOutputBusOverride() ? QStringLiteral("override")
                                                   : QStringLiteral("bus_route");
        } else if (fromItem->parent() && fromItem->parent()->guid() == toId) {
            kind = QStringLiteral("containment");
        }
    }

    BlueprintDisconnectCommand::Kind k = BlueprintDisconnectCommand::Kind::Containment;
    if (kind == QStringLiteral("bus_route"))     k = BlueprintDisconnectCommand::Kind::BusRoute;
    else if (kind == QStringLiteral("override")) k = BlueprintDisconnectCommand::Kind::Override;
    else if (kind != QStringLiteral("containment")) return false;

    undoMgr.beginMacro(QStringLiteral("Blueprint Disconnect"));
    undoMgr.push(new BlueprintDisconnectCommand(fromGuid, toGuid, k));
    if (k == BlueprintDisconnectCommand::Kind::Containment) {
        if (ProjectItem* packRoot = findPackRoot(fromItem);
            packRoot != nullptr && packRoot != fromItem) {
            pm.moveItem(fromItem, packRoot);
        }
    }
    undoMgr.endMacro();
    return true;
}

bool SignalChainSource::onDelete(BlueprintNodeKind, const QUuid&)
{
    return false;
}

}
