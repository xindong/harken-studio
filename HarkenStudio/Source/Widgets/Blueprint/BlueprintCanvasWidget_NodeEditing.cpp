#include "BlueprintCanvasWidget.h"
#include "SignalPathGainEditing.h"

#include "Core/PlatformContextService.h"
#include "Core/PlatformLocalState.h"
#include "Core/PropertyEditSession.h"
#include "Core/ProjectManager.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "NodeContentEditor.h"
#include "NodeContentEditorPool.h"
#include "ConnectionPath.h"
#include "Core/ThemeManager.h"
#include "Core/FontManager.h"

#include <QApplication>
#include <QCursor>
#include <QGraphicsScene>
#include <QGraphicsProxyWidget>
#include <QScrollBar>
#include <QTimer>
#include "Core/ToolTip.h"

namespace harken::studio {

void BlueprintCanvasWidget::initializeNodeEditors_()
{
    contentRenderer_ = std::make_unique<NodeContentRenderer>();
    contentEditorPool_ = std::make_unique<NodeContentEditorPool>();
    connect(qApp, &QApplication::focusChanged, this, [this] { scheduleContentRetirement_(); });
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] { scheduleContentRetirement_(); });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { scheduleContentRetirement_(); });
    connect(scene_, &QGraphicsScene::focusItemChanged, this, [this] { scheduleContentRetirement_(); });
    connect(this, &BlueprintCanvasView::zoomChanged, this, [this] {
        updateDetailLevel_();
        scheduleContentRetirement_();
    });
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged,
        this, &BlueprintCanvasWidget::scheduleContentPresentationRefresh_);
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged,
        this, &BlueprintCanvasWidget::scheduleContentAppearanceRefresh_);
    connect(&FontManager::instance(), &FontManager::fontChanged,
        this, &BlueprintCanvasWidget::scheduleContentPresentationRefresh_);
}

void BlueprintCanvasWidget::updateDetailLevel_()
{
    const auto scale = zoomFactor();
    const auto next = scale < 0.4 ? BlueprintDetailLevel::Overview : BlueprintDetailLevel::Full;
    if (next == detailLevel_) return;
    detailLevel_ = next;
    ToolTip::hideText();
    applyDetailLevel_();
}

void BlueprintCanvasWidget::applyDetailLevel_()
{
    for (const auto& [key, node] : nodeMap_) node->setDetailLevel(detailLevel_);
    for (auto* node : gainNodes_)
        if (node) node->setDetailLevel(detailLevel_);
    for (auto* edge : edges_)
        if (edge) edge->setDetailLevel(detailLevel_);
    for (auto* edge : gainOutputEdges_)
        if (edge) edge->setDetailLevel(detailLevel_);
    viewport()->update();
}

void BlueprintCanvasWidget::scheduleContentPresentationRefresh_()
{
    contentStructureRefreshNeeded_ = true;
    scheduleContentAppearanceRefresh_();
}

void BlueprintCanvasWidget::scheduleContentAppearanceRefresh_()
{
    if (!contentRenderer_ || contentPresentationRefreshScheduled_) return;
    contentPresentationRefreshScheduled_ = true;
    QTimer::singleShot(0, this, [this] {
        contentPresentationRefreshScheduled_ = false;
        if (contentStructureRefreshNeeded_) {
            contentStructureRefreshNeeded_ = false;
            refreshContentPresentations_();
        } else {
            contentRenderer_->clearDrawings();
            for (const auto& [key, node] : nodeMap_)
                node->refreshContentAppearance();
            for (auto* node : gainNodes_)
                if (node) node->refreshContentAppearance();
            viewport()->update();
        }
    });
}

void BlueprintCanvasWidget::refreshContentPresentations_()
{
    updateDetailLevel_();
    contentRenderer_->clear();
    NodeContentFields shownFields;
    for (const auto& [key, node] : nodeMap_)
        shownFields |= node->contentInfo().fields() & nodeContentFields_;
    nodeContentLabelWidth_ = NodeContentEditor::labelWidth(shownFields);
    for (const auto& [key, node] : nodeMap_) {
        if (auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget()))
            editor->setLabelWidth(nodeContentLabelWidth_);
        node->refreshContentPresentation();
    }
    for (auto* node : gainNodes_) {
        if (!node) continue;
        if (auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget()))
            editor->setLabelWidth(NodeContentEditor::labelWidth(node->contentFields()));
        node->refreshContentPresentation();
    }
    for (auto* edge : edges_)
        edge->refreshMetrics();
    for (auto* edge : gainOutputEdges_)
        if (edge) edge->refreshMetrics();
    if (tempPath_) updateConnectPreview_(connectPosition_);
    if (activeSource_ == pathSource_.get()) {
        for (size_t index = 0; index < pathNodeLayoutSizes_.size(); ++index) {
            const auto* node = signalPathNode(index);
            pathNodeLayoutSizes_[index] = node->sceneBodySize();
        }
    }
}

void BlueprintCanvasWidget::activateNodeEditorAt_(const QPoint& position)
{
    if (interactionMode() == InteractionMode::Pan || dragSourcePin_ || nodeDragOrigin_) return;
    auto* item = itemAt(position);
    while (item) {
        if (auto* node = dynamic_cast<NodeItem*>(item)) {
            if (node->effectiveDetailLevel() != BlueprintDetailLevel::Full) break;
            const auto editors = liveNodeEditors_;
            for (auto it = editors.cbegin(); it != editors.cend(); ++it)
                if (it.key() != node && it.value()) it.key()->releaseContentWidget();
            node->ensureContentWidget();
            break;
        }
        item = item->parentItem();
    }
}

void BlueprintCanvasWidget::scheduleContentRetirement_()
{
    if (contentRetirementScheduled_ || liveNodeEditors_.isEmpty()) return;
    contentRetirementScheduled_ = true;
    QTimer::singleShot(0, this, [this] {
        contentRetirementScheduled_ = false;
        auto* hovered = viewport()->underMouse() ? itemAt(viewport()->mapFromGlobal(QCursor::pos())) : nullptr;
        const auto editors = liveNodeEditors_;
        for (auto it = editors.cbegin(); it != editors.cend(); ++it) {
            if (!it.value()) continue;
            auto* node = it.key();
            if (node->detailLevel() != BlueprintDetailLevel::Full
                || (node != hovered && (!hovered || !node->isAncestorOf(hovered))))
                node->releaseContentWidget();
        }
    });
}

void BlueprintCanvasWidget::trackNodeEditor_(NodeItem* node, NodeContentEditor* editor)
{
    liveNodeEditors_.insert(node, editor);
    connect(editor, &QObject::destroyed, this, [this, node] { liveNodeEditors_.remove(node); });
    connect(editor, &NodeContentEditor::editingClosed, this, &BlueprintCanvasWidget::scheduleContentRetirement_);
    connect(editor, &NodeContentEditor::editEnded, this, &BlueprintCanvasWidget::scheduleContentRetirement_);
}

void BlueprintCanvasWidget::recycleNodeEditor_(NodeItem* node, QGraphicsProxyWidget* proxy)
{
    auto* editor = static_cast<NodeContentEditor*>(proxy->widget());
    liveNodeEditors_.remove(node);
    disconnect(editor, nullptr, this, nullptr);
    contentEditorPool_->release(proxy);
}

void BlueprintCanvasWidget::installNodeEditor_(NodeItem* node, const BlueprintNodeDesc& desc)
{
    const auto definition = pathSource_->graph().nodes[*desc.occurrenceIndex].key.objectGuid;
    contentEditorPool_->prepare(node->contentInfo(), node->contentFields(), nodeContentLabelWidth_, false);
    node->setContentFactory([this, node, definition]() {
        auto* proxy = contentEditorPool_->acquire(node->contentInfo(), node->contentFields(),
            nodeContentLabelWidth_, false, definition.toString(QUuid::WithoutBraces));
        auto* editor = static_cast<NodeContentEditor*>(proxy->widget());
        tagContentEditor_(editor, ProjectManager::instance().findItemByGuid(definition));
        const auto begin = [this, editor, node, definition](NodeContentField field) {
            for (const auto& [key, candidate] : nodeMap_)
                if (auto* content = qobject_cast<NodeContentEditor*>(candidate->contentWidget()))
                    content->finishEditing(true, content == editor ? std::make_optional(field) : std::nullopt);
            for (auto* candidate : gainNodes_)
                if (candidate)
                    if (auto* content = qobject_cast<NodeContentEditor*>(candidate->contentWidget()))
                        content->finishEditing(true);
            if (nodeEditSession_) nodeEditSession_->cancel();
            nodeEditSession_.reset();
            gainEditSession_.reset();
            auto* item = ProjectManager::instance().findItemByGuid(definition);
            if (!item) return;
            const auto& info = node->contentInfo();
            QVariant value;
            switch (field) {
            case NodeContentField::Volume: value = info.volume.value_or(0.0f); break;
            case NodeContentField::Pitch: value = info.pitch.value_or(0.0f); break;
            case NodeContentField::OffsetOfStart: value = info.offsetOfStart.value_or(0.0); break;
            case NodeContentField::Loop: value = info.loopCount.value_or(1); break;
            default: return;
            }
            const auto property = nodeContentProperty(field).field;
            nodeEditSession_ = std::make_unique<PropertyEditSession>(item, property, value, this,
                PlatformLocalState::editScope(*ProjectManager::instance().currentProject(), *item,
                    {PlatformLocalAddress::Kind::Property, property}, PlatformContextService::instance().context()));
        };
        const auto preview = [this](NodeContentField, const QVariant& value) {
            if (nodeEditSession_ && nodeEditSession_->isActive())
                nodeEditSession_->preview(value);
        };
        const auto finish = [this, definition](NodeContentField field, bool committed) {
            if (auto session = std::move(nodeEditSession_)) {
                if (committed) session->commit();
                else session->cancel();
            }
            queuePathContentRefresh_(ProjectManager::instance().findItemByGuid(definition),
                nodeContentProperty(field).field);
        };
        connect(editor, &NodeContentEditor::editBegan, this, begin);
        connect(editor, &NodeContentEditor::editPreviewed, this, preview);
        connect(editor, &NodeContentEditor::editEnded, this, finish);
        connect(editor, &NodeContentEditor::editingClosed, this, [this]() {
            if (!pathRefreshPending_) return;
            queuePathRefresh_(pathContentOnlyRefresh_);
        });
        connect(editor, &NodeContentEditor::valueCommitted, this,
            [begin, preview, finish](NodeContentField field, const QVariant& value) {
                begin(field);
                preview(field, value);
                finish(field, true);
            });
        trackNodeEditor_(node, editor);
        return proxy;
    }, [this, node](QGraphicsProxyWidget* proxy) {
        recycleNodeEditor_(node, proxy);
    }, [this, node]() {
        return contentRenderer_->presentation(node->contentInfo(), node->contentFields(),
            nodeContentLabelWidth_, false);
    });
}

void BlueprintCanvasWidget::installGainEditor_(NodeItem* node)
{
    contentEditorPool_->prepare(node->contentInfo(), node->contentFields(),
        NodeContentEditor::labelWidth(node->contentFields()), true);
    node->setContentFactory([this, node]() {
        const auto found = std::find(gainNodes_.begin(), gainNodes_.end(), node);
        const auto edgeIndex = static_cast<size_t>(found - gainNodes_.begin());
        const auto fields = node->contentInfo().fields();
        auto* proxy = contentEditorPool_->acquire(node->contentInfo(), fields,
            NodeContentEditor::labelWidth(fields), true, {});
        auto* editor = static_cast<NodeContentEditor*>(proxy->widget());
        tagContentEditor_(editor, routeGainTopicItem_(edgeIndex));
        const auto begin = [this, editor](NodeContentField field) {
            for (const auto& [key, candidate] : nodeMap_)
                if (auto* content = qobject_cast<NodeContentEditor*>(candidate->contentWidget()))
                    content->finishEditing(true);
            for (auto* candidate : gainNodes_)
                if (candidate)
                    if (auto* content = qobject_cast<NodeContentEditor*>(candidate->contentWidget()))
                        content->finishEditing(true, content == editor ? std::make_optional(field) : std::nullopt);
            nodeEditSession_.reset();
            gainEditSession_.reset();
        };
        const auto start = [this, begin, node](NodeContentField field) {
            begin(field);
            const auto found = std::find(gainNodes_.begin(), gainNodes_.end(), node);
            if (found == gainNodes_.end()) return;
            const auto edgeIndex = static_cast<size_t>(found - gainNodes_.begin());
            gainEditSession_ = std::make_unique<SignalPathGainEditSession>(pathSource_->graph(), edgeIndex, this);
        };
        const auto preview = [this](NodeContentField, const QVariant& value) {
            if (gainEditSession_ && gainEditSession_->isActive()) gainEditSession_->preview(value.toDouble());
        };
        const auto finish = [this](NodeContentField, bool committed) {
            if (auto session = std::move(gainEditSession_)) {
                if (committed) session->commit();
                else session->cancel();
            }
            pathRefreshPending_ = false;
            schedulePathRefresh_();
        };
        connect(editor, &NodeContentEditor::editBegan, this, start);
        connect(editor, &NodeContentEditor::editPreviewed, this, preview);
        connect(editor, &NodeContentEditor::editEnded, this, finish);
        connect(editor, &NodeContentEditor::valueCommitted, this,
            [start, preview, finish](NodeContentField field, const QVariant& value) {
                start(field);
                preview(field, value);
                finish(field, true);
            });
        connect(editor, &NodeContentEditor::editingClosed, this, [this]() {
            if (!pathRefreshPending_) return;
            queuePathRefresh_(pathContentOnlyRefresh_);
        });
        trackNodeEditor_(node, editor);
        return proxy;
    }, [this, node](QGraphicsProxyWidget* proxy) {
        recycleNodeEditor_(node, proxy);
    }, [this, node]() {
        return contentRenderer_->presentation(node->contentInfo(), node->contentFields(),
            std::nullopt, true);
    });
}

void BlueprintCanvasWidget::refreshNodeContent_(ProjectItem* item, const QString& propertyName)
{
    if (!item || activeSource_ != pathSource_.get()) return;
    if (propertyName == QLatin1String("outputBusVolume") || propertyName == QLatin1String("sends")) {
        refreshGainContent_(item);
        return;
    }
    for (const size_t index : pathSource_->refreshNodeContents(*item, propertyName))
        if (auto* node = signalPathNode(index))
            node->setContentInfo(pathSource_->nodeContentInfo(index));
}

void BlueprintCanvasWidget::refreshOutputVolumePreview_(ProjectItem* item, const DefinitionFieldGroups& groups)
{
    refreshGainContent_(item, &groups);
}

void BlueprintCanvasWidget::refreshGainContent_(ProjectItem* previewItem,
                                               const DefinitionFieldGroups* previewGroups)
{
    const auto* project = ProjectManager::instance().currentProject();
    if (!project || activeSource_ != pathSource_.get()) return;
    const auto& graph = pathSource_->graph();
    std::optional<FieldGroupEffectiveSnapshot> snapshot;
    for (size_t index = 0; index < gainNodes_.size(); ++index) {
        if (!gainNodes_[index]) continue;
        if (index >= graph.edges.size()) break;
        const auto& edge = graph.edges[index];
        if (previewItem && edge.routingSource && edge.routingSource->objectGuid != previewItem->guid()) continue;
        if (!snapshot)
            snapshot = buildFieldGroupEffectiveSnapshot(*project, graph.platform,
                [&](const ProjectItem& item) {
                    return previewItem && previewGroups && item.guid() == previewItem->guid()
                        ? previewGroups : &item.fieldGroups;
                });
        const auto value = signalPathGainValue(*snapshot, graph, index, previewItem && previewGroups);
        if (!value) continue;
        auto info = gainNodes_[index]->contentInfo();
        if (edge.kind == SignalPathEdgeKind::Send) info.sendVolume = *value;
        else info.outputVolume = *value;
        gainNodes_[index]->setContentInfo(info);
    }
}

bool BlueprintCanvasWidget::nodeFieldEditing_() const
{
    for (const auto& [key, node] : nodeMap_) {
        if (node->isTitleEditing()) return true;
        if (const auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget());
            editor && editor->isEditing()) return true;
    }
    for (const auto* node : gainNodes_)
        if (node)
            if (const auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget());
                editor && editor->isEditing()) return true;
    return false;
}

void BlueprintCanvasWidget::finishNodeEdits_(bool committed)
{
    for (const auto& [key, node] : nodeMap_) {
        node->finishTitleEditing(committed);
        if (auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget()))
            editor->finishEditing(committed);
    }
    for (auto* node : gainNodes_)
        if (node)
            if (auto* editor = qobject_cast<NodeContentEditor*>(node->contentWidget()))
                editor->finishEditing(committed);
    if (auto session = std::move(nodeEditSession_)) {
        if (committed) session->commit();
        else session->cancel();
    }
    if (auto session = std::move(gainEditSession_)) {
        if (committed) session->commit();
        else session->cancel();
    }
    if (pathRefreshPending_) {
        queuePathRefresh_(pathContentOnlyRefresh_);
    }
    if (chainRefreshPending_) scheduleChainRefresh_();
}

}
