#include "RouteFieldArea.h"

#include "BlueprintPainting.h"
#include "NodeContentEditor.h"
#include "NodeContentSource.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/PropertyEditSession.h"
#include "Core/ThemeManager.h"

#include <QGraphicsProxyWidget>
#include <QGraphicsSceneMouseEvent>
#include <QPainter>

namespace harken::studio {
namespace {

constexpr NodeContentFields kObjectFields = NodeContentField::Volume | NodeContentField::Pitch
    | NodeContentField::OffsetOfStart | NodeContentField::Loop;

const ThemeMetrics& metrics()
{
    return ThemeManager::instance().metrics();
}

PlatformScope platformScope()
{
    return currentWorldPlatformScope(PlatformContextService::instance().context());
}

NodeContentInfo contentOf(const QUuid& object)
{
    auto* item = ProjectManager::instance().findItemByGuid(object);
    return item ? readNodeContent(*item, platformScope()) : NodeContentInfo{};
}

NodeWaveform waveformOf(const QUuid& object, NodeContentFields shown)
{
    const auto& manager = ProjectManager::instance();
    const auto* item = manager.findItemByGuid(object);
    return item && shown.testFlag(NodeContentField::Waveform)
        ? nodeWaveform(*manager.currentProject(), *item, platformScope().value_or(ProjectPlatformId{})) : NodeWaveform{};
}

}

RouteFieldArea::RouteFieldArea(const QUuid& object, Place place, NodeContentFields shown)
    : object_(object), place_(place), shown_(shown), info_(contentOf(object)),
      waveform_(std::make_unique<NodeWaveform>())
{
    const auto* item = ProjectManager::instance().findItemByGuid(object);
    editor_ = new NodeContentEditor(info_, shown, 0);
    editor_->setContext(object.toString(QUuid::WithoutBraces));
    tagNodeContentEditor(*editor_, item);
    proxy_ = new QGraphicsProxyWidget(this);
    proxy_->setWidget(editor_);
    connect(editor_, &NodeContentEditor::editBegan, this, &RouteFieldArea::beginEdit);
    connect(editor_, &NodeContentEditor::editPreviewed, this, [this](NodeContentField, const QVariant& value) {
        if (session_ && session_->isActive()) session_->preview(value);
    });
    connect(editor_, &NodeContentEditor::editEnded, this,
        [this](NodeContentField, bool committed) { finishEdit(committed); });
    connect(editor_, &NodeContentEditor::valueCommitted, this, [this](NodeContentField field, const QVariant& value) {
        beginEdit(field);
        if (session_) session_->preview(value);
        finishEdit(true);
    });
    connect(editor_, &NodeContentEditor::editingClosed, this, &RouteFieldArea::editingClosed);
    connect(editor_, &NodeContentEditor::contentSizeChanged, this, &RouteFieldArea::updateSize);
    refreshMetrics();
    refresh();
}

RouteFieldArea::~RouteFieldArea() = default;

qreal RouteFieldArea::panelWidth()
{
    const auto& metrics = studio::metrics();
    return NodeContentEditor::labelWidth(kObjectFields) + metrics.layout.sectionGap * 2
        + metrics.node.sliderWidth + metrics.node.valueWidth + metrics.node.bodyPadding * 2;
}

bool RouteFieldArea::hasFields(const QUuid& object, NodeContentFields shown)
{
    return bool(contentOf(object).fields() & shown) || !waveformOf(object, shown).path.isEmpty();
}

void RouteFieldArea::setShownFields(NodeContentFields fields)
{
    if (shown_ == fields) return;
    shown_ = fields;
    editor_->setFields(fields);
    refreshMetrics();
    refresh();
}

void RouteFieldArea::refresh()
{
    const auto info = contentOf(object_);
    if (info != info_) {
        info_ = info;
        editor_->setValues(info);
    }
    *waveform_ = waveformOf(object_, shown_);
    peaks_ = waveform_->path.isEmpty() ? nullptr : WaveformCache::loadShared(waveform_->path);
    updateSize();
    update();
}

void RouteFieldArea::refreshMetrics()
{
    const auto fields = place_ == Place::Panel ? kObjectFields : info_.fields() & shown_;
    editor_->setLabelWidth(NodeContentEditor::labelWidth(fields));
    setScale(1.0 / ThemeManager::instance().snapshot()->uiScale);
    updateSize();
}

void RouteFieldArea::updateSize()
{
    const auto& metrics = studio::metrics();
    const qreal padding = metrics.node.bodyPadding;
    const bool fields = bool(info_.fields() & shown_);
    QSizeF size;
    if (fields) size = editor_->size();
    if (!waveform_->path.isEmpty()) {
        if (fields) size.rheight() += metrics.node.waveformSpacing;
        size.setWidth(std::max<qreal>(size.width(), panelWidth() - padding * 2));
        size.rheight() += metrics.node.expandedWaveformHeight;
    }
    if (!size.isEmpty()) size += QSizeF(padding, padding) * 2;
    proxy_->setVisible(fields);
    proxy_->setPos(padding, padding);
    if (size_ == size) return;
    prepareGeometryChange();
    size_ = size;
    emit sizeChanged();
}

QRectF RouteFieldArea::waveformRect() const
{
    if (waveform_->path.isEmpty()) return {};
    const auto& node = metrics().node;
    return {node.bodyPadding, size_.height() - node.bodyPadding - node.expandedWaveformHeight,
            size_.width() - node.bodyPadding * 2, node.expandedWaveformHeight};
}

bool RouteFieldArea::isEditing() const
{
    return editor_->isEditing();
}

void RouteFieldArea::finishEditing(bool committed)
{
    editor_->finishEditing(committed);
    if (session_) finishEdit(committed);
}

bool RouteFieldArea::beginValueEditingAt(const QPointF& scenePosition)
{
    return editor_->beginValueEditingAt(proxy_->mapFromScene(scenePosition).toPoint());
}

std::optional<NodeContentField> RouteFieldArea::fieldAt(const QPointF& scenePosition) const
{
    return editor_->fieldAt(proxy_->mapFromScene(scenePosition).toPoint());
}

void RouteFieldArea::beginEdit(NodeContentField field)
{
    emit editBegan();
    editor_->finishEditing(true, field);
    if (session_) session_->cancel();
    session_.reset();
    if (auto* item = ProjectManager::instance().findItemByGuid(object_))
        session_ = beginNodeFieldEdit(*item, field, info_, this);
}

void RouteFieldArea::finishEdit(bool committed)
{
    if (auto session = std::move(session_)) {
        if (committed) session->commit();
        else session->cancel();
    }
    refresh();
}

QRectF RouteFieldArea::boundingRect() const
{
    const qreal margin = place_ == Place::Panel ? Blueprint::shadowMargin(metrics()) : 0;
    return QRectF(QPointF(), size_).adjusted(-margin, -margin, margin, margin);
}

void RouteFieldArea::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*)
{
    const auto theme = ThemeManager::instance().snapshot();
    if (place_ == Place::Panel) {
        const QRectF body(QPointF(), size_);
        Blueprint::paintNodeShadow(*painter, *theme, body);
        painter->setBrush(theme->domains.nodeGraphNode.bodyNormal);
        painter->setPen(QPen(theme->domains.blueprint.nodeBorder, theme->ui.metrics.borderWidth,
            Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter->drawRect(body);
    }
    if (const auto waveform = waveformRect(); !waveform.isEmpty())
        Blueprint::paintWaveform(*painter, *theme, waveform, peaks_.get(), waveform_->view);
}

void RouteFieldArea::mousePressEvent(QGraphicsSceneMouseEvent* event)
{
    event->accept(); // whatever is behind the fields stays as it is
}

}
