
#include "NodeItem.h"
#include "BlueprintCanvasWidget.h"
#include "BlueprintFeedback.h"
#include "BlueprintPainting.h"
#include "NodeContentEditor.h"
#include "ConnectionPath.h"
#include "Core/FontManager.h"
#include "Core/Components/VMixNode.h"
#include "Core/NumericFormat.h"
#include "Core/ThemeManager.h"
#include <QObject>
#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QStyleOptionGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsProxyWidget>
#include <QGraphicsSceneHoverEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <algorithm>
#include <bit>
#include <cmath>

namespace harken::studio {



namespace {

constexpr qreal maximumInverseZoom = 10.0;

const ThemeMetrics::Node& nodeMetrics()
{
    return ThemeManager::instance().metrics().node;
}

float nodeHeaderHeight()
{
    const auto& metrics = ThemeManager::instance().metrics();
    const QFontMetricsF font(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
    return std::max(nodeMetrics().headerHeight, float(font.height() + metrics.spacingSmall));
}

float nodePaintMargin()
{
    const auto& metrics = ThemeManager::instance().metrics();
    const qreal overviewBorderWidth = metrics.borderWidth * maximumInverseZoom;
    const qreal maximumBorderWidth = std::max(2.0 * overviewBorderWidth, qreal(metrics.accentBorderWidth));
    const qreal selectionMargin = maximumBorderWidth * 0.5 + maximumInverseZoom
        + Blueprint::selectionHalo(metrics, overviewBorderWidth);
    return std::max(Blueprint::shadowMargin(metrics), selectionMargin);
}

float subtitleRowHeight()
{
    return QFontMetricsF(FontManager::instance().getFont(FontRole::Caption)).height() + ThemeManager::instance().metrics().spacingXSmall;
}

class NodeContentProxy final : public QGraphicsProxyWidget
{
public:
    explicit NodeContentProxy(NodeItem* node) : QGraphicsProxyWidget(node), node_(node)
    {
        setFocusPolicy(Qt::StrongFocus);
    }

protected:
    void focusInEvent(QFocusEvent* event) override
    {
        QGraphicsProxyWidget::focusInEvent(event);
        if (auto* widget = node_->ensureContentWidget())
            widget->graphicsProxyWidget()->setFocus(event->reason());
    }

private:
    NodeItem* node_;
};

class NodeDropOverlay final : public QGraphicsRectItem
{
public:
    explicit NodeDropOverlay(NodeItem* node)
        : QGraphicsRectItem(node), node_(node)
    {
        setAcceptedMouseButtons(Qt::NoButton);
        setAcceptHoverEvents(false);
        setFlag(ItemIgnoresParentOpacity);
        setZValue(2.5);
        hide();
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) override
    {
        Blueprint::paintDropTarget(*painter, *ThemeManager::instance().snapshot(), rect(),
            node_->dropFeedback() == NodeItem::DropFeedback::Invalid);
    }

private:
    NodeItem* node_;
};

}

NodePin::NodePin(Type type, QGraphicsItem* parent)
    : QGraphicsItem(parent)
    , type_(type)
{
    setFlag(ItemSendsScenePositionChanges);
    setAcceptHoverEvents(true);
    setZValue(3.0);
    updateToolTip_();
    refreshMetrics();
}

NodePin::~NodePin()
{
    for (ConnectionPath* conn : connections_) {
        if (conn) conn->notifyPinDestroyed(this);
    }
    connections_.clear();
}

void NodePin::addConnection(ConnectionPath* conn)
{
    connections_.append(conn);
    update();
}

void NodePin::removeConnection(ConnectionPath* conn)
{
    connections_.removeAll(conn);
    update();
}

QPointF NodePin::scenePos() const
{
    return mapToScene(QPointF());
}

void NodePin::refreshMetrics()
{
    prepareGeometryChange();
    radius_ = nodeMetrics().pinRadius;
    hitRadius_ = nodeMetrics().pinHitRadius;
    update();
}

void NodePin::updateToolTip_()
{
    setToolTip(portToolTip(type_ == Input, chainToggleEnabled_ ? chainVisibility_ : std::nullopt));
}

void NodePin::setChainVisibility(std::optional<Qt::CheckState> state, bool toggleEnabled)
{
    if (chainVisibility_ == state && chainToggleEnabled_ == toggleEnabled) return;
    chainVisibility_ = state;
    chainToggleEnabled_ = toggleEnabled;
    updateToolTip_();
    update();
}

void NodePin::setConnectionDragging(bool dragging)
{
    if (connectionDragging_ == dragging) return;
    connectionDragging_ = dragging;
    update();
}

void NodePin::setConnectState(ConnectState state)
{
    if (connectState_ == state) return;
    connectState_ = state;
    setFlag(ItemIgnoresParentOpacity, state != ConnectState::None);
    update();
}

void NodePin::hoverEnterEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = true;
    update();
    QGraphicsItem::hoverEnterEvent(event);
}

void NodePin::hoverLeaveEvent(QGraphicsSceneHoverEvent* event)
{
    hovered_ = false;
    update();
    QGraphicsItem::hoverLeaveEvent(event);
}

QRectF NodePin::boundingRect() const
{
    const qreal radius = std::max(hitRadius_, radius_ * 2.5);
    return QRectF(-radius, -radius, radius * 2, radius * 2);
}

QPainterPath NodePin::shape() const
{
    QPainterPath p;
    p.addRect(QRectF(-hitRadius_, -hitRadius_, hitRadius_ * 2, hitRadius_ * 2));
    return p;
}

void NodePin::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    Q_UNUSED(option)
    Q_UNUSED(widget)

    Blueprint::PortLook look;
    look.radius = radius_;
    look.angle = type_ == Input ? 180.0 : 0.0;
    if (const auto* node = dynamic_cast<const NodeItem*>(parentItem())) {
        switch (node->canvasFlowDirection()) {
        case CanvasFlowDirection::LR: break;
        case CanvasFlowDirection::RL: look.angle += 180.0; break;
        case CanvasFlowDirection::TB: look.angle += 90.0; break;
        case CanvasFlowDirection::BT: look.angle -= 90.0; break;
        }
    }
    look.state = connectState_ == ConnectState::Ok ? Blueprint::PortState::Ok
        : connectState_ == ConnectState::Bad ? Blueprint::PortState::Bad : Blueprint::PortState::None;
    look.hovered = hovered_;
    if (connectState_ == ConnectState::Ok) {
        look.wire = ConnectionPath::defaultColor();
    } else if (!connections_.isEmpty()) {
        const ConnectionPath* wire = connections_.front();
        for (const auto* connection : connections_) {
            if (connection->isSelected()) {
                wire = connection;
                break;
            }
            if (connection->playbackActive()) wire = connection;
        }
        look.wire = wire->displayColor();
    }
    if (chainVisibility_ && (*chainVisibility_ != Qt::Checked || (hovered_ && chainToggleEnabled_))
        && !connectionDragging_ && connectState_ == ConnectState::None)
        look.chain = chainVisibility_;
    Blueprint::paintPort(*painter, *ThemeManager::instance().snapshot(), look);
}

QVariant NodePin::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemScenePositionHasChanged)
    {
        for (ConnectionPath* conn : connections_)
        {
            conn->updatePosition();
        }
    }
    return QGraphicsItem::itemChange(change, value);
}

float NodeItem::defaultWidth()
{
    return nodeMetrics().minimumWidth;
}

QSizeF NodeItem::sceneBodySize() const
{
    return QSizeF(width_, height_) * scale();
}

NodeItem::NodeItem(const QString& title, QGraphicsItem* parent)
    : QGraphicsItem(parent)
    , title_(title)
    , width_(defaultWidth())
    , paintMargin_(nodePaintMargin())
    , portShellThickness_(nodeMetrics().portShellThickness)
{
    setFlag(ItemIsMovable);
    setFlag(ItemIsSelectable);
    setFlag(ItemSendsGeometryChanges);
    setScale(1.0 / ThemeManager::instance().snapshot()->uiScale);
    dropOverlay_ = new NodeDropOverlay(this);
    updateContentHeight();
}

NodeItem::~NodeItem()
{
    retireContentProxy_();
    if (auto* editor = qobject_cast<InlineRenameEdit*>(titleEditor())) {
        editor->blockSignals(true);
        editor->finish(false);
    }
}

QRectF NodeItem::titleRect() const
{
    if (routeGainMode_ || (effectiveDetailLevel() == BlueprintDetailLevel::Overview && !titleEditing_)) return {};
    QFont font = FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong);
    font.setItalic(titleDirty_);
    const QFontMetricsF metrics(font);
    const auto content = titleContentRect();
    const auto text = metrics.elidedText(displayTitle(), Qt::ElideMiddle, content.width());
    return {content.left(), (content.height() - metrics.height()) * 0.5,
        metrics.horizontalAdvance(text), metrics.height()};
}

void NodeItem::setAuditionTarget(bool target, bool locked)
{
    if (auditionTarget_ == target && auditionTargetLocked_ == locked) return;
    auditionTarget_ = target;
    auditionTargetLocked_ = locked;
    if (titleEditing_) titleProxy_->setGeometry(titleEditorRect());
    update();
}

qreal NodeItem::overviewTitleScale(const QFont& font) const
{
    const auto& metrics = ThemeManager::instance().metrics();
    return std::min(2.0, (height_ - nodeMetrics().bodyPadding * 2.0)
        / std::max(qreal(metrics.iconExtent), QFontMetricsF(font).height()));
}

QRectF NodeItem::auditionIconRect() const
{
    if (!auditionTarget_ || routeGainMode_) return {};
    const bool overview = effectiveDetailLevel() == BlueprintDetailLevel::Overview;
    qreal extent = ThemeManager::instance().metrics().iconExtent;
    if (overview) {
        QFont font = FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong);
        font.setItalic(titleDirty_);
        extent *= overviewTitleScale(font);
    }
    const qreal rowHeight = overview ? height_ : nodeHeaderHeight();
    return {width_ - nodeMetrics().bodyPadding - extent, (rowHeight - extent) * 0.5, extent, extent};
}

QRectF NodeItem::titleContentRect() const
{
    const auto& metrics = ThemeManager::instance().metrics();
    const qreal x = nodeMetrics().bodyPadding + metrics.iconExtent + metrics.spacingSmall;
    const qreal right = width_ - nodeMetrics().bodyPadding
        - (auditionTarget_ ? metrics.iconExtent + metrics.spacingSmall : 0);
    return {x, 0.0, std::max(0.0, right - x), nodeHeaderHeight()};
}

QRectF NodeItem::titleEditorRect() const
{
    const qreal padding = ThemeManager::instance().metrics().spacingXSmall;
    return titleContentRect().adjusted(-padding, padding, padding, -padding);
}

QLineEdit* NodeItem::titleEditor() const
{
    return titleProxy_ ? qobject_cast<QLineEdit*>(titleProxy_->widget()) : nullptr;
}

void NodeItem::setTitleEditFinishedCallback(TitleEditFinishedCallback callback)
{
    titleEditFinishedCallback_ = std::move(callback);
}

void NodeItem::setTitleRenameHandler(InlineRenameEdit::RenameHandler handler)
{
    titleRenameHandler_ = std::move(handler);
}

void NodeItem::beginTitleEditing()
{
    if (routeGainMode_ || titleEditing_ || !titleRenameHandler_) return;
    if (!titleProxy_) {
        auto* editor = new InlineRenameEdit(title_, titleRenameHandler_);
        editor->setObjectName(QStringLiteral("nodeTitleEditor"));
        editor->setFont(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
        editor->setProperty("fieldRole", QStringLiteral("inspectorValue"));
        QObject::connect(editor, &InlineRenameEdit::finished, editor, [this, editor](bool committed) {
            titleEditing_ = false;
            titleProxy_->hide();
            refreshContentVisibility_();
            update();
            if (titleEditFinishedCallback_) titleEditFinishedCallback_(editor->text(), committed);
        });
        titleProxy_ = new QGraphicsProxyWidget(this);
        titleProxy_->setWidget(editor);
        titleProxy_->setZValue(2.0);
    }
    titleEditing_ = true;
    refreshContentVisibility_();
    titleProxy_->setGeometry(titleEditorRect());
    auto* editor = qobject_cast<InlineRenameEdit*>(titleEditor());
    titleProxy_->show();
    titleProxy_->setFocus(Qt::MouseFocusReason);
    editor->begin(title_);
    update();
}

void NodeItem::finishTitleEditing(bool committed)
{
    if (!titleEditing_) return;
    qobject_cast<InlineRenameEdit*>(titleEditor())->finish(committed);
}

void NodeItem::setRole(NodeRole r)
{
    if (role_ == r) return;
    role_ = r;
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::setDropFeedback(DropFeedback feedback)
{
    if (dropFeedback_ == feedback) return;
    dropFeedback_ = feedback;
    dropOverlay_->setVisible(feedback != DropFeedback::None);
    dropOverlay_->update();
}

void NodeItem::setRouteGainMode(bool enabled)
{
    if (routeGainMode_ == enabled) return;
    routeGainMode_ = enabled;
    if (auto* editor = qobject_cast<NodeContentEditor*>(contentWidget()))
        editor->setRouteGainMode(enabled);
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::addInputPin()
{
    if (inputs_.isEmpty()) prepareGeometryChange();
    NodePin* pin = new NodePin(NodePin::Input, this);
    inputs_.append(pin);
    updateContentHeight();
    repositionAllPins_();
}

void NodeItem::addOutputPin()
{
    if (outputs_.isEmpty()) prepareGeometryChange();
    NodePin* pin = new NodePin(NodePin::Output, this);
    outputs_.append(pin);
    updateContentHeight();
    repositionAllPins_();
}

QPointF NodeItem::pinCenter(NodePin::Type type, int index, int portPairCount,
                            const QSizeF& size, CanvasFlowDirection direction,
                            bool routeGainMode)
{
    const bool isInput = (type == NodePin::Input);
    const qreal rowY = routeGainMode ? size.height() * 0.5
        : (nodeHeaderHeight() * 0.5f) + index * nodeMetrics().pinSpacing;
    const qreal columnX = (size.width() - (portPairCount - 1) * nodeMetrics().pinSpacing) / 2.0
        + index * nodeMetrics().pinSpacing;
    switch (direction) {
    case CanvasFlowDirection::LR:
        return QPointF(isInput ? 0.0 : size.width(), rowY);
    case CanvasFlowDirection::RL:
        return QPointF(isInput ? size.width() : 0.0, rowY);
    case CanvasFlowDirection::TB:
        return QPointF(columnX, isInput ? 0.0 : size.height());
    case CanvasFlowDirection::BT:
        return QPointF(columnX, isInput ? size.height() : 0.0);
    }
    return {};
}

void NodeItem::repositionAllPins_()
{
    if (titleProxy_) titleProxy_->setGeometry(titleEditorRect());
    const int count = std::max(inputs_.size(), outputs_.size());
    const QRectF bounds = nodeRectWithShells();
    for (int index = 0; index < inputs_.size(); ++index)
        inputs_[index]->setPos(bounds.topLeft()
            + pinCenter(NodePin::Input, index, count, bounds.size(), flowDir_, routeGainMode_));
    for (int index = 0; index < outputs_.size(); ++index)
        outputs_[index]->setPos(bounds.topLeft()
            + pinCenter(NodePin::Output, index, count, bounds.size(), flowDir_, routeGainMode_));
}

void NodeItem::setCanvasFlowDirection(CanvasFlowDirection dir)
{
    if (flowDir_ == dir) return;
    prepareGeometryChange();
    flowDir_ = dir;
    updateContentHeight();
    repositionAllPins_();
    update();
}


void NodeItem::setDetailLevel(BlueprintDetailLevel level)
{
    detailLevel_ = level;
    if (level != BlueprintDetailLevel::Full) releaseContentWidget();
    refreshContentVisibility_();
    update();
}

BlueprintDetailLevel NodeItem::effectiveDetailLevel() const
{
    return titleEditing_ || editorProxy_ ? BlueprintDetailLevel::Full : detailLevel_;
}

void NodeItem::setContentInfo(const NodeContentInfo& info)
{
    if (contentInfo_ == info) return;
    contentInfo_ = info;
    if (auto* editor = qobject_cast<NodeContentEditor*>(contentWidget()))
        editor->setValues(info);
    else if (contentPresentationFactory_)
        contentPresentation_ = contentPresentationFactory_();
    updateContentHeight();
    repositionAllPins_();
    update();
}

QWidget* NodeItem::contentWidget() const
{
    return editorProxy_ ? editorProxy_->widget() : nullptr;
}

void NodeItem::setContentFactory(std::function<QGraphicsProxyWidget*()> acquire,
    std::function<void(QGraphicsProxyWidget*)> release,
    std::function<NodeContentPresentation()> presentation)
{
    contentFactory_ = std::move(acquire);
    contentRelease_ = std::move(release);
    contentPresentationFactory_ = std::move(presentation);
    if (!contentProxy_) contentProxy_ = new NodeContentProxy(this);
    refreshContentPresentation();
}

QWidget* NodeItem::ensureContentWidget()
{
    if (effectiveDetailLevel() != BlueprintDetailLevel::Full) return nullptr;
    if (!editorProxy_ && contentFactory_) {
        editorProxy_ = contentFactory_();
        editorProxy_->setParentItem(contentProxy_);
        editorProxy_->setPos(0, 0);
        QGraphicsWidget::setTabOrder(contentProxy_, editorProxy_);
        refreshContentVisibility_();
        if (auto* editor = qobject_cast<NodeContentEditor*>(contentWidget())) {
            editor->setRouteGainMode(routeGainMode_);
            contentSizeConnection_ = QObject::connect(editor, &NodeContentEditor::contentSizeChanged,
                contentProxy_, [this] {
                    updateContentHeight();
                    repositionAllPins_();
                    update();
                });
        }
        updateContentHeight();
        repositionAllPins_();
        update();
    }
    return contentWidget();
}

void NodeItem::refreshContentVisibility_()
{
    if (!contentProxy_) return;
    const bool visible = effectiveDetailLevel() == BlueprintDetailLevel::Full
        && contentProxy_->size().height() > 0;
    contentProxy_->setVisible(visible);
    contentProxy_->setFocusPolicy(visible && !editorProxy_ ? Qt::StrongFocus : Qt::NoFocus);
    if (editorProxy_) editorProxy_->setVisible(visible);
}

bool NodeItem::releaseContentWidget()
{
    auto* widget = contentWidget();
    if (!widget || !contentFactory_) return false;
    if (const auto* editor = qobject_cast<NodeContentEditor*>(widget); editor && editor->isEditing())
        return false;
    const auto owns = [widget](const QWidget* candidate) {
        return candidate && (candidate == widget || widget->isAncestorOf(candidate));
    };
    if (owns(QApplication::focusWidget()) || owns(QWidget::mouseGrabber())
        || owns(QApplication::activePopupWidget())) return false;
    if (scene()) {
        auto* focused = scene()->focusItem();
        if (focused && (focused == contentProxy_ || contentProxy_->isAncestorOf(focused))) return false;
        auto* grabber = scene()->mouseGrabberItem();
        if (grabber && (grabber == contentProxy_ || contentProxy_->isAncestorOf(grabber))) return false;
    }
    contentPresentation_ = contentPresentationFactory_();
    retireContentProxy_();
    updateContentHeight();
    repositionAllPins_();
    update();
    return true;
}

void NodeItem::retireContentProxy_()
{
    if (!editorProxy_) return;
    QObject::disconnect(contentSizeConnection_);
    contentSizeConnection_ = {};
    auto* proxy = editorProxy_;
    proxy->hide();
    editorProxy_ = nullptr;
    refreshContentVisibility_();
    proxy->setParentItem(nullptr);
    if (auto* currentScene = proxy->scene()) currentScene->removeItem(proxy);
    contentRelease_(proxy);
}

void NodeItem::refreshContentPresentation()
{
    prepareGeometryChange();
    setScale(1.0 / ThemeManager::instance().snapshot()->uiScale);
    paintMargin_ = nodePaintMargin();
    portShellThickness_ = nodeMetrics().portShellThickness;
    if (auto* editor = titleEditor())
        editor->setFont(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
    for (auto* pin : inputs_) pin->refreshMetrics();
    for (auto* pin : outputs_) pin->refreshMetrics();
    if (contentPresentationFactory_) contentPresentation_ = contentPresentationFactory_();
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::refreshContentAppearance()
{
    if (contentPresentationFactory_) contentPresentation_ = contentPresentationFactory_();
    update();
}

void NodeItem::setContentFields(NodeContentFields fields)
{
    if (contentFields_ == fields) return;
    contentFields_ = fields;
    if (auto* editor = qobject_cast<NodeContentEditor*>(contentWidget()))
        editor->setFields(fields);
    else if (contentPresentationFactory_)
        contentPresentation_ = contentPresentationFactory_();
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::setWaveformPeakData(std::shared_ptr<const WaveformPeakData> data, std::optional<SourceWaveformView> view)
{
    if (waveformPeakData_ == data && waveformView_ == view) return;
    waveformPeakData_ = std::move(data);
    waveformView_ = std::move(view);
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::updateContentHeight()
{
    if (routeGainMode_) {
        const auto* widget = contentWidget();
        const float contentWidth = widget ? widget->width() : contentPresentation_
            ? contentPresentation_->size.width() : defaultWidth() - 2 * nodeMetrics().bodyPadding;
        const float contentHeight = widget ? widget->height() : contentPresentation_
            ? contentPresentation_->size.height() : nodeMetrics().rowHeight;
        const float width = contentWidth + 2 * nodeMetrics().bodyPadding;
        const float height = std::max(nodeMetrics().routeMinimumHeight, contentHeight + 2 * nodeMetrics().routePadding);
        if (width_ != width || height_ != height) {
            prepareGeometryChange();
            width_ = width;
            height_ = height;
        }
        if (contentProxy_) {
            contentProxy_->setPos(nodeMetrics().bodyPadding, (height_ - contentHeight) * 0.5f);
            contentProxy_->resize(contentWidth, contentHeight);
        }
        refreshContentVisibility_();
        const qreal inset = nodeMetrics().bodyPadding / 2;
        dropOverlay_->setRect(QRectF(inset, inset, width_ - inset * 2, height_ - inset * 2));
        return;
    }
    const int count = std::max(inputs_.size(), outputs_.size());
    const bool vertical = flowDir_ == CanvasFlowDirection::TB || flowDir_ == CanvasFlowDirection::BT;
    float width = vertical ? std::max(defaultWidth(), 2 * nodeMetrics().pinColumnWidth + (count - 1) * nodeMetrics().pinSpacing) : defaultWidth();
    float height = heightForContent(contentInfo_, !subtitle_.isEmpty(),
                                  blueprintWaveformMode_ || (waveformPeakData_ && waveformPeakData_->isValid()),
                                  blueprintWaveformMode_, count, contentFields_);
    if (contentWidget() || contentPresentation_) {
        const QSize size = contentWidget() ? contentWidget()->size() : contentPresentation_->size;
        if (size.height() > 0)
            width = std::max(width, static_cast<float>(size.width()) + 2 * nodeMetrics().bodyPadding);
        const auto rows = std::popcount(static_cast<unsigned int>(
            (contentInfo_.fields() & contentFields_).toInt()));
        height += size.height() - rows * nodeMetrics().rowHeight;
        contentProxy_->setPos(nodeMetrics().bodyPadding, nodeHeaderHeight() + nodeMetrics().bodyPadding
            + (subtitle_.isEmpty() ? 0.0f : subtitleRowHeight()));
        contentProxy_->resize(size);
    }
    if (width_ != width || height_ != height) {
        prepareGeometryChange();
        width_ = width;
        height_ = height;
    }
    refreshContentVisibility_();
    const qreal inset = nodeMetrics().bodyPadding / 2;
    dropOverlay_->setRect(QRectF(inset, inset, width_ - inset * 2, height_ - inset * 2));
}

float NodeItem::heightForContent(const NodeContentInfo& info, bool hasSubtitle,
                                 bool hasWaveform, bool blueprintWaveformMode, int portPairCount,
                                 NodeContentFields fields)
{
    const float subtitleRow = hasSubtitle ? subtitleRowHeight() : 0.0f;
    const float portRows = std::max(0, portPairCount - 1) * nodeMetrics().pinSpacing;
    float body = nodeMetrics().bodyPadding + subtitleRow
        + std::popcount(static_cast<unsigned int>((info.fields() & fields).toInt())) * nodeMetrics().rowHeight;
    if (hasWaveform && fields.testFlag(NodeContentField::Waveform)) {
        const float waveRow = blueprintWaveformMode ? nodeMetrics().expandedWaveformHeight : nodeMetrics().waveformHeight;
        body += waveRow + nodeMetrics().waveformSpacing;
    }
    body += nodeMetrics().bodyPadding;
    return std::max(nodeHeaderHeight() + 2 * nodeMetrics().bodyPadding + subtitleRow, nodeHeaderHeight() + body) + portRows;
}

void NodeItem::setBlueprintWaveformMode(bool on)
{
    if (blueprintWaveformMode_ == on) return;
    blueprintWaveformMode_ = on;
    updateContentHeight();
    repositionAllPins_();
    update();
}

void NodeItem::setPositionChangedCallback(PositionChangedCallback callback)
{
    positionChangedCallback_ = std::move(callback);
}

void NodeItem::setDragCompleteCallback(DragCompleteCallback callback)
{
    dragCompleteCallback_ = std::move(callback);
}

void NodeItem::setSubtitle(const QString& s)
{
    if (subtitle_ == s) return;
    prepareGeometryChange();
    subtitle_ = s;
    updateContentHeight();
    repositionAllPins_();
    update();
}

QRectF NodeItem::boundingRect() const
{
    return QRectF(-paintMargin_, -paintMargin_, width_ + 2 * paintMargin_, height_ + 2 * paintMargin_)
        .united(nodeRectWithShells());
}

QPainterPath NodeItem::shape() const
{
    QPainterPath path;
    path.addRect(nodeRectWithShells());
    return path;
}

QRectF NodeItem::portShellRect(NodePin::Type type) const
{
    const bool input = type == NodePin::Input;
    if ((input ? inputs_ : outputs_).isEmpty()) return {};
    const qreal thickness = portShellThickness_;
    switch (flowDir_) {
    case CanvasFlowDirection::LR:
        return {input ? -thickness : width_, 0.0, thickness, height_};
    case CanvasFlowDirection::RL:
        return {input ? width_ : -thickness, 0.0, thickness, height_};
    case CanvasFlowDirection::TB:
        return {0.0, input ? -thickness : height_, width_, thickness};
    case CanvasFlowDirection::BT:
        return {0.0, input ? height_ : -thickness, width_, thickness};
    }
    return {};
}

QRectF NodeItem::nodeRectWithShells() const
{
    return QRectF(0.0, 0.0, width_, height_)
        .united(portShellRect(NodePin::Input))
        .united(portShellRect(NodePin::Output));
}

void NodeItem::paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget)
{
    const auto theme = ThemeManager::instance().snapshot();
    const auto& ngn = theme->domains.nodeGraphNode;
    const auto& metrics = theme->ui.metrics;
    const QRectF nodeRect(0, 0, width_, height_);
    const bool overview = effectiveDetailLevel() == BlueprintDetailLevel::Overview;
    const qreal scale = QStyleOptionGraphicsItem::levelOfDetailFromTransform(painter->worldTransform());
    const qreal inverseZoom = std::min(1.0 / scale, maximumInverseZoom);
    const qreal borderWidth = metrics.borderWidth * (overview ? std::max(1.0, inverseZoom) : 1.0);
    if (!overview && !routeGainMode_) Blueprint::paintNodeShadow(*painter, *theme, nodeRect);
    const QColor shellBackground = theme->domains.blueprint.nodeShellBackground;
    painter->fillRect(portShellRect(NodePin::Input), shellBackground);
    painter->fillRect(portShellRect(NodePin::Output), shellBackground);
    const auto paintBorders = [&] {
        const qreal strokeWidth = playbackActive_
            ? (overview ? borderWidth * 2.0 : metrics.accentBorderWidth) : borderWidth;
        const QColor strokeColor = playbackActive_ ? theme->ui.colors.play : theme->domains.blueprint.nodeBorder;
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(strokeColor, strokeWidth, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter->drawRect(nodeRect);
        if (isSelected()) {
            const qreal edge = borderWidth * 0.5;
            const qreal halo = Blueprint::selectionHalo(metrics, overview ? borderWidth : 0.0);
            QPainterPath connections;
            connections.setFillRule(Qt::WindingFill);
            if (auto* graphScene = scene()) {
                const QRectF sceneOutline = mapRectToScene(nodeRect.adjusted(-edge - halo, -edge - halo, edge + halo, edge + halo));
                for (const auto* item : graphScene->items()) {
                    const auto* connection = dynamic_cast<const ConnectionPath*>(item);
                    if (!connection || !connection->isVisible() || connection->effectiveOpacity() == 0.0
                        || !sceneOutline.intersects(connection->sceneBoundingRect()))
                        continue;
                    const QTransform toNode = connection->itemTransform(this);
                    const QTransform toPainter = toNode * painter->worldTransform();
                    connections.addPath(toNode.map(connection->strokeArea(toPainter)));
                }
            }
            Blueprint::paintSelectionRing(*painter, *theme, nodeRect, borderWidth, halo, connections);
        }
    };
    const QColor titleColor = titleColor_.isValid() ? titleColor_ : ngn.titleText;
    const QRectF auditionIcon = auditionIconRect();
    const auto paintAuditionIcon = [&] {
        if (auditionIcon.isEmpty()) return;
        const auto* canvas = widget ? qobject_cast<const BlueprintCanvasWidget*>(widget->parentWidget()) : nullptr;
        Blueprint::paintAuditionIcon(*painter, *theme, auditionIcon, auditionTargetLocked_,
            canvas && canvas->auditionMarkerPointer_
                && canvas->auditionMarkerNodeAt_(*canvas->auditionMarkerPointer_) == this);
    };
    if (overview) {
        painter->fillRect(nodeRect, ngn.headerBackground);
        paintBorders();
        const qreal padding = nodeMetrics().bodyPadding;
        QFont nameFont = FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong);
        nameFont.setItalic(titleDirty_);
        const qreal titleScale = overviewTitleScale(nameFont);
        nameFont.setPointSizeF(nameFont.pointSizeF() * titleScale);
        qreal textX = padding;
        if (!iconLogicalId_.isEmpty()) {
            const qreal side = metrics.iconExtent * titleScale;
            const QRectF iconRect(padding, (height_ - side) * 0.5, side, side);
            Blueprint::paintIcon(*painter, iconLogicalId_, iconRect, titleColor);
            textX += side + metrics.spacingSmall * titleScale;
        }
        const qreal textRight = auditionIcon.isEmpty() ? width_ - padding
            : auditionIcon.left() - metrics.spacingSmall * titleScale;
        const qreal textWidth = std::max(0.0, textRight - textX);
        const QString elidedName = QFontMetricsF(nameFont).elidedText(displayTitle(), Qt::ElideMiddle, textWidth);
        painter->setFont(nameFont);
        painter->setPen(titleColor);
        painter->drawText(QRectF(textX, 0.0, textWidth, height_), Qt::AlignVCenter | Qt::AlignLeft, elidedName);
        paintAuditionIcon();
        return;
    }

    if (routeGainMode_) {
        painter->fillRect(nodeRect, ngn.bodyNormal);
        paintBorders();
        paintContentBody(painter, nodeMetrics().routePadding - nodeMetrics().bodyPadding);
        return;
    }

    painter->fillRect(nodeRect, ngn.bodyNormal);
    painter->fillRect(QRectF(metrics.borderWidth, metrics.borderWidth, width_ - metrics.borderWidth * 2, nodeHeaderHeight()),
        ngn.headerBackground);
    paintBorders();

    const float headPad  = nodeMetrics().bodyPadding;
    const float iconSize = theme->ui.metrics.iconExtent;
    if (!iconLogicalId_.isEmpty()) {
        const int iconY = static_cast<int>((nodeHeaderHeight() - iconSize) * 0.5f);
        const QRect iconRect(static_cast<int>(headPad), iconY,
                             static_cast<int>(iconSize), static_cast<int>(iconSize));
        Blueprint::paintIcon(*painter, iconLogicalId_, iconRect, titleColor);
    }

    const auto titleContent = titleContentRect();
    painter->setPen(titleColor);
    QFont nameFont = FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong);
    nameFont.setItalic(titleDirty_);
    painter->setFont(nameFont);
    QFontMetricsF nameFm(nameFont);
    const QString elidedName = nameFm.elidedText(displayTitle(), Qt::ElideMiddle, titleContent.width());
    if (!titleEditing_)
        painter->drawText(titleContent, Qt::AlignVCenter | Qt::AlignLeft, elidedName);
    paintAuditionIcon();

    float bodyTop = nodeHeaderHeight();
    if (!subtitle_.isEmpty()) {
        const float padX = nodeMetrics().bodyPadding;
        QFont subFont = FontManager::instance().getFont(FontRole::Caption);
        painter->setFont(subFont);
        QFontMetricsF subFm(subFont);
        QString elided = subFm.elidedText(subtitle_, Qt::ElideMiddle, width_ - padX * 2);
        painter->setPen(theme->ui.colors.textSecondary);
        painter->drawText(QRectF(padX, bodyTop, width_ - padX * 2, subtitleRowHeight()),
                          Qt::AlignVCenter | Qt::AlignLeft, elided);
        bodyTop += subtitleRowHeight();
    }

    paintContentBody(painter, bodyTop);
}


std::optional<NodeContentField> NodeItem::contentFieldAt(const QPointF& localPos) const
{
    if (effectiveDetailLevel() != BlueprintDetailLevel::Full) return std::nullopt;
    if (contentWidget()) {
        auto* editor = qobject_cast<NodeContentEditor*>(contentWidget());
        if (!editor)
            return std::nullopt;
        return editor->fieldAt(editorProxy_->mapFromItem(this, localPos).toPoint());
    }
    if (contentPresentation_) {
        const auto point = contentProxy_->mapFromItem(this, localPos).toPoint();
        for (const auto& [field, rect] : contentPresentation_->fields)
            if (rect.contains(point)) return field;
        return std::nullopt;
    }

    float bodyTop = routeGainMode_ ? (nodeMetrics().routePadding - nodeMetrics().bodyPadding) : nodeHeaderHeight();
    if (!routeGainMode_ && !subtitle_.isEmpty())
        bodyTop += subtitleRowHeight();
    float y = bodyTop + nodeMetrics().bodyPadding;
    const auto fields = contentFields_ & contentInfo_.fields();
    const NodeContentField order[] = {
        NodeContentField::Volume,
        NodeContentField::Pitch,
        NodeContentField::OffsetOfStart,
        NodeContentField::Loop,
        NodeContentField::OutputVolume,
        NodeContentField::SendVolume,
    };
    for (const NodeContentField field : order) {
        if (!fields.testFlag(field))
            continue;
        if (localPos.y() >= y && localPos.y() < y + nodeMetrics().rowHeight)
            return field;
        y += nodeMetrics().rowHeight;
    }
    return std::nullopt;
}

void NodeItem::paintContentBody(QPainter* painter, float bodyTop) const
{
    const float padLeft = nodeMetrics().bodyPadding;
    const float padRight = nodeMetrics().bodyPadding;
    const float valueX = width_ - padRight;
    float y = bodyTop + nodeMetrics().bodyPadding;

    QFont labelFont = FontManager::instance().getFont(FontRole::Body);
    QFont valueFont = FontManager::instance().getFont(FontRole::Body);
    const auto theme = ThemeManager::instance().snapshot();
    const auto& ngnContent = theme->domains.nodeGraphNode;
    const QColor labelColor = ngnContent.contentLabel;
    const QColor valueColor = ngnContent.contentValue;

    auto drawParamRow = [&](const QString& label, const QString& value) {
        const qreal valueWidth = std::min(QFontMetricsF(valueFont).horizontalAdvance(value),
            static_cast<qreal>(width_ - padLeft - padRight));
        const qreal labelWidth = std::max(0.0, valueX - valueWidth - padLeft - theme->ui.metrics.spacingSmall);
        painter->setFont(labelFont);
        painter->setPen(labelColor);
        painter->drawText(QRectF(padLeft, y, labelWidth, nodeMetrics().rowHeight),
                          Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetricsF(labelFont).elidedText(label, Qt::ElideRight, labelWidth));

        painter->setFont(valueFont);
        painter->setPen(valueColor);
        painter->drawText(QRectF(valueX - valueWidth, y, valueWidth, nodeMetrics().rowHeight),
                          Qt::AlignRight | Qt::AlignVCenter,
                          QFontMetricsF(valueFont).elidedText(value, Qt::ElideRight, valueWidth));
        y += nodeMetrics().rowHeight;
    };

    const auto fields = contentFields_ & contentInfo_.fields();
    if (contentWidget()) {
        y += contentWidget()->height();
    } else if (contentPresentation_) {
        painter->save();
        painter->drawPicture(contentProxy_->pos(), contentPresentation_->drawing);
        painter->restore();
        y += contentPresentation_->size.height();
    } else {
        const auto decibels = [](float value) {
            return value <= -96.0f ? kNegativeInfinityText : formatDecimal(value, 1);
        };
        if (fields.testFlag(NodeContentField::Volume))
            drawParamRow(QObject::tr("Volume"), decibels(*contentInfo_.volume));
        if (fields.testFlag(NodeContentField::Pitch))
            drawParamRow(QObject::tr("Pitch"), formatDecimal(*contentInfo_.pitch, 0));
        if (fields.testFlag(NodeContentField::OffsetOfStart))
            drawParamRow(QObject::tr("Offset of Start"), formatDecimal(*contentInfo_.offsetOfStart, 3));
        if (fields.testFlag(NodeContentField::Loop)) {
            const auto count = *contentInfo_.loopCount;
            drawParamRow(QObject::tr("Loop"), count == 0 ? kPositiveInfinityText : QString::number(count));
        }
        if (fields.testFlag(NodeContentField::OutputVolume))
            drawParamRow(routeGainMode_ ? QObject::tr("Volume") : QObject::tr("Output Volume"),
                decibels(*contentInfo_.outputVolume));
        if (fields.testFlag(NodeContentField::SendVolume))
            drawParamRow(routeGainMode_ ? QObject::tr("Volume") : QObject::tr("Send Volume"),
                decibels(VMixNode::linearToDb(*contentInfo_.sendVolume)));
    }

    if (contentFields_.testFlag(NodeContentField::Waveform)
        && (blueprintWaveformMode_ || (waveformPeakData_ && waveformPeakData_->isValid()))) {
        y += nodeMetrics().waveformSpacing;
        const float waveH = blueprintWaveformMode_ ? nodeMetrics().expandedWaveformHeight : nodeMetrics().waveformHeight;
        QRectF waveRect(padLeft, y, width_ - padLeft - padRight, waveH);
        paintWaveform(painter, waveRect);
    }
}

void NodeItem::paintWaveform(QPainter* painter, const QRectF& rect) const
{
    Blueprint::paintWaveform(*painter, *ThemeManager::instance().snapshot(), rect, waveformPeakData_.get(),
        waveformView_, blueprintWaveformMode_ || isSelected() ? 1.0 : 140 / 255.0);
}

QVariant NodeItem::itemChange(GraphicsItemChange change, const QVariant& value)
{
    if (change == ItemPositionHasChanged && positionChangedCallback_) {
        positionChangedCallback_(value.toPointF());
    }
    return QGraphicsItem::itemChange(change, value);
}

void NodeItem::mousePressEvent(QGraphicsSceneMouseEvent* event)
{
    pressPos_ = pos();
    update();
    QGraphicsItem::mousePressEvent(event);
}

void NodeItem::mouseReleaseEvent(QGraphicsSceneMouseEvent* event)
{
    QGraphicsItem::mouseReleaseEvent(event);

    QPointF endPos = pos();
    if (pressPos_ != endPos && blueprintGridSnap_ && blueprintGridCell_ > 0.0) {
        const double cell = blueprintGridCell_;
        QPointF snapped(std::round(endPos.x() / cell) * cell,
                        std::round(endPos.y() / cell) * cell);
        if (snapped != endPos) {
            setPos(snapped);
            endPos = snapped;
        }
    }
    if (dragCompleteCallback_ && pressPos_ != endPos) {
        dragCompleteCallback_(pressPos_, endPos);
    }
}

}
