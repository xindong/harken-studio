#include "RouteFieldArea.h"

#include "BlueprintPainting.h"
#include "NodeContentEditor.h"
#include "NodeContentSource.h"
#include "Core/AssetPipeline/WaveformCache.h"
#include "Core/AssetPipeline/WaveformDetail.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/PropertyEditSession.h"
#include "Core/ThemeManager.h"

#include <QGraphicsProxyWidget>
#include <QGraphicsSceneMouseEvent>
#include <QPainter>

#include <bit>
#include <cmath>

namespace harken::studio {
namespace {

constexpr NodeContentFields kObjectFields = NodeContentField::Volume | NodeContentField::Pitch
    | NodeContentField::OffsetOfStart | NodeContentField::Loop;
constexpr float kLinkOpacity = 0.6f;

const ThemeMetrics& metrics()
{
    return ThemeManager::instance().metrics();
}

qreal panelWidth()
{
    const auto& metrics = studio::metrics();
    return NodeContentEditor::labelWidth(kObjectFields) + metrics.layout.sectionGap * 2
        + metrics.node.sliderWidth + metrics.node.valueWidth + metrics.node.bodyPadding * 2;
}

qreal linkLength()
{
    return metrics().spacingLarge;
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
    createEditor();
    refreshMetrics();
    refresh();
    connect(&WaveformDetail::instance(), &WaveformDetail::ready, this, [this](const QString& path) {
        if (peaks_ && peaks_->path == path)
            update();
    });
}

RouteFieldArea::~RouteFieldArea() = default;

void RouteFieldArea::createEditor()
{
    if (proxy_) {
        finishEditing(true);
        proxy_->hide();
        proxy_->deleteLater();
    }
    editor_ = new NodeContentEditor(info_, shown_, 0);
    tagNodeContentEditor(*editor_, ProjectManager::instance().findItemByGuid(object_));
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
    connect(editor_, &NodeContentEditor::contentSizeChanged, this, &RouteFieldArea::updateSize);
}

QSizeF RouteFieldArea::panelRoom()
{
    const auto& node = metrics().node;
    const int rows = std::popcount(static_cast<unsigned>(kObjectFields.toInt()));
    return {panelWidth() + linkLength(),
        rows * node.rowHeight + node.waveformSpacing + node.expandedWaveformHeight + node.bodyPadding * 2};
}

bool RouteFieldArea::hasFields(const QUuid& object, NodeContentFields shown)
{
    return bool(contentOf(object).fields() & shown) || !waveformOf(object, shown).path.isEmpty();
}

void RouteFieldArea::setObjectRect(const QRectF& rect)
{
    prepareGeometryChange();
    objectHeight_ = rect.height();
    setPos(rect.topLeft() / ThemeManager::instance().snapshot()->uiScale);
    updateSize();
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
    if (info.fields() != info_.fields()) { // the editor only has the fields it was made for
        info_ = info;
        createEditor();
        refreshMetrics();
    } else if (info != info_) {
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
    const bool resized = size_ != size;
    if (resized) prepareGeometryChange();
    size_ = size;
    setVisible(!size.isEmpty());
    proxy_->setVisible(fields);
    proxy_->setPos(body().topLeft() + QPointF(padding, padding));
    if (resized) emit sizeChanged();
}

QRectF RouteFieldArea::body() const
{
    if (place_ == Place::BusCard) return {QPointF(), size_};
    return {QPointF(-linkLength() - size_.width(), std::floor((objectHeight_ - size_.height()) / 2)), size_};
}

QRectF RouteFieldArea::waveformRect() const
{
    if (waveform_->path.isEmpty()) return {};
    const auto& node = metrics().node;
    QRectF rect = body().adjusted(node.bodyPadding, 0, -node.bodyPadding, -node.bodyPadding);
    rect.setTop(rect.bottom() - node.expandedWaveformHeight);
    return rect;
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
    if (place_ == Place::BusCard) return body();
    const qreal margin = Blueprint::shadowMargin(metrics());
    return body().adjusted(-margin, -margin, linkLength(), margin);
}

void RouteFieldArea::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*)
{
    const auto theme = ThemeManager::instance().snapshot();
    if (place_ == Place::Panel) {
        const QRectF body = this->body();
        const qreal line = theme->ui.metrics.borderWidth;
        const QColor border = theme->domains.blueprint.nodeBorder;
        QColor link = border;
        link.setAlphaF(border.alphaF() * kLinkOpacity);
        Blueprint::paintNodeShadow(*painter, *theme, body);
        painter->setBrush(theme->domains.nodeGraphNode.bodyNormal);
        painter->setPen(QPen(border, line, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter->drawRect(body);
        painter->setPen(Qt::NoPen);
        painter->setBrush(link);
        painter->drawPolygon(QPolygonF{body.topRight() + QPointF(line / 2, 0), {-line / 2, 0},
            {-line / 2, objectHeight_}, body.bottomRight() + QPointF(line / 2, 0)});
    }
    if (const auto waveform = waveformRect(); !waveform.isEmpty())
        Blueprint::paintWaveform(*painter, *theme, waveform, peaks_.get(), waveform_->view);
}

void RouteFieldArea::mousePressEvent(QGraphicsSceneMouseEvent* event)
{
    event->accept(); // whatever is behind the fields stays as it is
}

}
