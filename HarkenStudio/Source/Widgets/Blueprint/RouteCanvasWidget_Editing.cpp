#include "RouteCanvasWidget.h"

#include "BlueprintFeedback.h"
#include "BlueprintImportUtils.h"
#include "BlueprintMenus.h"
#include "BlueprintPainting.h"
#include "ConnectionPath.h"
#include "NodeContentSource.h"
#include "RoutePainter.h"
#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/AssetPipeline/AudioImportTarget.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ItemTypeIcons.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"
#include "Core/ToolTip.h"
#include "Widgets/Common/ToastPresenter.h"
#include "Widgets/LogPanel/LogPanel.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDrag>
#include <QFontMetricsF>
#include <QGraphicsProxyWidget>
#include <QGraphicsScene>
#include <QHelpEvent>
#include <QMimeData>
#include <QPainter>
#include <QScrollBar>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <utility>

namespace harken::studio {
namespace {

const QString kLayers = QString::fromLatin1(ItemTypeCatalog::kLayersFolderName);

bool contains(const std::vector<QUuid>& objects, const QUuid& object)
{
    return std::find(objects.begin(), objects.end(), object) != objects.end();
}

QString lineToolTip(const RouteModel& model, std::vector<size_t> routes)
{
    constexpr qsizetype kNamed = 5;
    std::sort(routes.begin(), routes.end(),
              [&](size_t a, size_t b) { return model.routes[a].source < model.routes[b].source; });
    std::vector<std::pair<const Route*, QStringList>> lines;
    for (const size_t index : routes) {
        const auto& route = model.routes[index];
        auto line = std::find_if(lines.begin(), lines.end(), [&](const auto& known) {
            return known.first->kind == route.kind && known.first->target == route.target;
        });
        if (line == lines.end()) line = lines.insert(line, {&route, {}});
        line->second.append(model.entries[route.source].name);
    }
    QStringList text;
    for (const auto& [route, sources] : lines) {
        const QString kind = route->kind == RouteKind::Output ? QObject::tr("Output")
            : route->kind == RouteKind::Send ? QObject::tr("Send") : QObject::tr("Sidechain");
        QString from = sources.first(std::min(kNamed, sources.size())).join(QStringLiteral(", "));
        if (sources.size() > kNamed) from = QObject::tr("%1 and %2 more").arg(from).arg(sources.size() - kNamed);
        text.append(QStringLiteral("%1: %2 \u2192 %3").arg(kind, from, model.entries[route->target].name));
    }
    return text.join(QLatin1Char('\n'));
}

}

bool RouteCanvasWidget::viewportEvent(QEvent* event)
{
    switch (event->type()) {
    case QEvent::Leave:
        if (gesturing()) break;
        pointer_.reset();
        updateHover();
        break;
    case QEvent::ToolTip: {
        const auto* help = static_cast<QHelpEvent*>(event);
        if (!gesturing() && itemAt(help->pos())) break; // the fields have their own
        QRect area;
        const QString text = gesturing() ? QString() : toolTipAt(help->pos(), area);
        if (text.isEmpty()) ToolTip::hideText();
        else ToolTip::showText(help->globalPos(), Qt::convertFromPlainText(text), viewport(), area);
        event->accept();
        return true;
    }
    default:
        break;
    }
    return BlueprintCanvasView::viewportEvent(event);
}

void RouteCanvasWidget::showEvent(QShowEvent* event)
{
    BlueprintCanvasView::showEvent(event);
    refresh();
}

void RouteCanvasWidget::hideEvent(QHideEvent* event)
{
    press_.reset();
    pointer_.reset();
    cancelPull();
    endDrop();
    finishEditing(true);
    BlueprintCanvasView::hideEvent(event);
}

void RouteCanvasWidget::resizeEvent(QResizeEvent* event)
{
    BlueprintCanvasView::resizeEvent(event);
    placePanel();
}

void RouteCanvasWidget::scrollContentsBy(int dx, int dy)
{
    BlueprintCanvasView::scrollContentsBy(dx, dy);
    placePanel();
    updateHover();
}

void RouteCanvasWidget::drawBackground(QPainter* painter, const QRectF& rect)
{
    BlueprintCanvasView::drawBackground(painter, rect);
    const qreal scale = ThemeManager::instance().snapshot()->uiScale;
    painter->save();
    painter->scale(1.0 / scale, 1.0 / scale);
    paintRoutes(*painter, view_, QRectF(rect.topLeft() * scale, rect.size() * scale), zoomFactor());
    painter->restore();
}

void RouteCanvasWidget::drawForeground(QPainter* painter, const QRectF& rect)
{
    BlueprintCanvasView::drawForeground(painter, rect);
    if (!pulling() || !pointer_) return;
    const auto portOf = [this](const RouteSpot& port) {
        const auto* bus = view_.layout.bus(port.entry);
        return !bus ? view_.layout.row(port.entry)->port : port.part == RoutePart::Input ? bus->input : bus->output;
    };
    const qreal scale = ThemeManager::instance().snapshot()->uiScale;
    const QPointF end = view_.target && view_.target->part != RoutePart::Body
        ? portOf(*view_.target) : layoutPoint(*pointer_);
    QPen pen(ConnectionPath::defaultColor(), Blueprint::lineWidth(
        ThemeManager::instance().metrics(), zoomFactor(), false, false));
    if (addsSend_) pen.setDashPattern({6, 3});
    painter->save();
    painter->scale(1.0 / scale, 1.0 / scale);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    for (const auto& port : view_.pulled)
        painter->drawPath(Blueprint::pulledLine(portOf(port), end, QPointF(pullsFromInput() ? -1 : 1, 0)));
    painter->restore();
}

void RouteCanvasWidget::updateHover()
{
    auto hovered = pointer_ && !pulling() && !drop_ ? spotAt(*pointer_) : std::nullopt;
    if (hovered && interactionMode() == InteractionMode::Pan && hovered->part != RoutePart::Audition) hovered.reset();
    if (view_.hovered == hovered) return;
    view_.hovered = hovered;
    viewport()->update();
}

QString RouteCanvasWidget::toolTipAt(const QPoint& position, QRect& area) const
{
    const auto spot = spotAt(position);
    if (!spot) {
        area = QRect(position, QSize(1, 1));
        return lineToolTip(view_.model, linesAt(position));
    }
    const auto& entry = view_.model.entries[spot->entry];
    const auto parts = routeParts(view_, spot->entry);
    const auto at = [&](const QRectF& rect) { area = viewportRect(rect); };
    switch (spot->part) {
    case RoutePart::Arrow: {
        at(parts.arrow);
        const auto next = nextRouteFold(view_.model, spot->entry, view_.layout.row(spot->entry)->fold, soundsFiltered_);
        return (next == RouteFold::Closed ? tr("Click to collapse")
            : next == RouteFold::Routed ? tr("Click to show the objects with their own routing")
                                        : tr("Click to expand"))
            + QLatin1Char('\n') + tr("Hold Ctrl to apply recursively to everything inside");
    }
    case RoutePart::Audition:
        at(parts.audition);
        return view_.auditionLocked ? tr("Unlock current audition target") : tr("Lock current audition target");
    case RoutePart::Fields:
        at(parts.fields);
        return view_.opened[spot->entry] ? tr("Hide fields") : tr("Show fields");
    case RoutePart::Input:
        area = QRect(position, QSize(1, 1));
        return portToolTip(true, entry.children.empty() ? std::nullopt : std::optional{
            view_.listing.shows(entry.children.front()) ? Qt::Checked : Qt::Unchecked});
    case RoutePart::Output:
        area = QRect(position, QSize(1, 1));
        return portToolTip(false);
    case RoutePart::Body:
        break;
    }
    constexpr double kLegible = 0.5;
    at(parts.name);
    const bool whole = QFontMetricsF(routeTitleFont(view_, spot->entry))
        .horizontalAdvance(routeTitle(view_, spot->entry)) <= parts.name.width();
    return whole && zoomFactor() >= kLegible ? QString() : entry.name;
}

ContextTopic RouteCanvasWidget::contextTopicAt(const QPoint& position) const
{
    const QPoint point = viewport()->mapFrom(this, position);
    auto& manager = ProjectManager::instance();
    for (const auto* fields : openFields()) {
        if (!fields->isVisible() || !fields->sceneBoundingRect().contains(mapToScene(point))) continue;
        if (const auto field = fields->fieldAt(mapToScene(point)))
            return nodeContentTopic(*field, manager.findItemByGuid(fields->object()));
    }
    if (const auto spot = spotAt(point)) {
        const auto& entry = view_.model.entries[spot->entry];
        return entry.isFolder() ? ContextTopic::forFolder(entry.name, kLayers + QLatin1Char('/') + entry.folderPath)
                                : ContextTopic::forObject(entry.guid, entry.type, entry.name);
    }
    if (const auto lines = linesAt(point); !lines.empty()) {
        const auto& route = view_.model.routes[lines.front()];
        return nodeContentTopic(route.kind == RouteKind::Output ? NodeContentField::OutputVolume
            : NodeContentField::SendVolume, manager.findItemByGuid(view_.model.entries[route.source].guid));
    }
    return ContextTopic::forPanel(QStringLiteral("Blueprint"));
}

void RouteCanvasWidget::mousePressEvent(QMouseEvent* event)
{
    pointer_ = event->pos();
    if (pulling()) {
        if (event->button() == Qt::RightButton) cancelPull();
        event->accept();
        return;
    }
    refresh();
    const bool onFields = itemAt(event->pos());
    const auto spot = onFields ? std::nullopt : spotAt(event->pos());
    if (event->button() != Qt::LeftButton || onFields || (interactionMode() == InteractionMode::Pan
            && !(spot && spot->part == RoutePart::Audition))) {
        BlueprintCanvasView::mousePressEvent(event);
        return;
    }

    event->accept();
    finishEditing(true);
    scene()->setFocusItem(nullptr);
    if (spot && spot->part == RoutePart::Arrow) {
        toggleFold(spot->entry, event->modifiers().testFlag(Qt::ControlModifier));
        return;
    }
    const bool adds = event->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier);
    if (spot && !view_.model.entries[spot->entry].isFolder()) {
        const bool pressed = spot->part == RoutePart::Body;
        const bool narrows = pressed && !adds && view_.selected[spot->entry];
        if (pressed && !narrows) clickObject(view_.model.entries[spot->entry].guid, event->modifiers());
        press_ = Press{*spot, event->pos(), narrows};
        return;
    }
    if (const auto lines = spot ? std::vector<size_t>{} : linesAt(event->pos()); !lines.empty()) {
        clickLines(lines, event->modifiers());
        return;
    }
    if (!adds) select({});
    beforeBand_ = selection_;
    BlueprintCanvasView::mousePressEvent(event);
}

void RouteCanvasWidget::mouseMoveEvent(QMouseEvent* event)
{
    pointer_ = event->pos();
    if (!event->buttons().testFlag(Qt::LeftButton) && (press_ || pulling())) { // released somewhere else
        press_.reset();
        cancelPull();
        schedule(Refresh::None);
    }
    if (pulling()) {
        if (addsSend_ != event->modifiers().testFlag(Qt::AltModifier)) {
            addsSend_ = !addsSend_;
            landing_.reset();
        }
        updateLanding();
        event->accept();
        return;
    }
    if (press_) {
        event->accept();
        const auto [spot, position, narrows] = *press_;
        if ((event->pos() - position).manhattanLength() < QApplication::startDragDistance()) return;
        if (spot.part == RoutePart::Input || spot.part == RoutePart::Output) {
            press_.reset();
            beginPull(spot, event->modifiers().testFlag(Qt::AltModifier));
        } else if (spot.part == RoutePart::Body && view_.selected[spot.entry]) {
            press_.reset();
            dragSelection();
        }
        return;
    }
    updateHover();
    BlueprintCanvasView::mouseMoveEvent(event);
}

void RouteCanvasWidget::mouseReleaseEvent(QMouseEvent* event)
{
    pointer_ = event->pos();
    if (event->button() != Qt::LeftButton || !(press_ || pulling())) {
        BlueprintCanvasView::mouseReleaseEvent(event);
        if (event->button() != Qt::LeftButton || !beforeBand_) return;
        const auto before = *std::exchange(beforeBand_, std::nullopt);
        syncPanel();
        if (before.objects != selection_.objects) publishSelection();
        return;
    }
    event->accept();
    if (pulling()) {
        finishPull();
        return;
    }
    const auto press = *std::exchange(press_, std::nullopt);
    schedule(Refresh::None);
    if (spotAt(event->pos()) != press.spot
        || (event->pos() - press.position).manhattanLength() >= QApplication::startDragDistance()) return;
    const size_t pressed = press.spot.entry;
    const auto& entry = view_.model.entries[pressed];
    const bool recursive = event->modifiers().testFlag(Qt::ControlModifier);
    switch (press.spot.part) {
    case RoutePart::Audition: emit auditionTargetLockRequested(entry.guid); break;
    case RoutePart::Fields: toggleFields(pressed); break;
    case RoutePart::Input:
        if (entry.children.empty()) clickObject(entry.guid, event->modifiers());
        else toggleBus(pressed, recursive);
        break;
    case RoutePart::Output: clickObject(entry.guid, event->modifiers()); break;
    default:
        if (press.narrows) clickObject(entry.guid, {});
        break;
    }
}

void RouteCanvasWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    const bool left = event->button() == Qt::LeftButton;
    const auto point = mapToScene(event->pos());
    if (left && interactionMode() == InteractionMode::Select) {
        for (auto* fields : openFields()) {
            if (!fields->isVisible() || !fields->sceneBoundingRect().contains(point)
                || !fields->beginValueEditingAt(point)) continue;
            event->accept();
            return;
        }
    }
    const bool onFields = itemAt(event->pos());
    const auto spot = onFields ? std::nullopt : spotAt(event->pos());
    if (left && interactionMode() == InteractionMode::Pan && !(spot && spot->part == RoutePart::Audition)) {
        event->accept();
        return;
    }
    if (!left || onFields) {
        BlueprintCanvasView::mouseDoubleClickEvent(event);
        return;
    }
    if (!spot || spot->part != RoutePart::Body || view_.model.entries[spot->entry].isFolder()) {
        mousePressEvent(event);
        return;
    }
    const QUuid object = view_.model.entries[spot->entry].guid;
    clickObject(object, {});
    emit nodeDoubleClicked(object);
    event->accept();
}

void RouteCanvasWidget::keyPressEvent(QKeyEvent* event)
{
    const bool deletes = event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace;
    if (pulling() && event->key() == Qt::Key_Escape) {
        cancelPull();
    } else if (pulling() && event->key() == Qt::Key_Alt) {
        addsSend_ = true;
        landing_.reset();
        updateLanding();
    } else if (isEditing() && event->key() == Qt::Key_Escape) {
        finishEditing(false);
    } else if (!gesturing() && !isEditing() && event->key() == Qt::Key_F2 && selection_.objects.size() == 1) {
        beginRename(selection_.objects.front());
    } else if (!gesturing() && !isEditing() && deletes && !selection_.lines.empty()) {
        deleteSelectedLines();
    } else {
        BlueprintCanvasView::keyPressEvent(event);
        return;
    }
    event->accept();
}

void RouteCanvasWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (!pulling() || event->key() != Qt::Key_Alt) {
        BlueprintCanvasView::keyReleaseEvent(event);
        return;
    }
    addsSend_ = false;
    landing_.reset();
    updateLanding();
    event->accept();
}

void RouteCanvasWidget::select(Selection selection)
{
    const bool changed = selection.objects != selection_.objects || selection.references != selection_.references;
    selection_ = std::move(selection);
    refreshSelection();
    syncPanel();
    if (changed) publishSelection();
}

void RouteCanvasWidget::publishSelection()
{
    if (selection_.lead.isNull()) emit selectionCleared();
    else emit nodeSelected(selection_.lead);
}

void RouteCanvasWidget::clickObject(const QUuid& object, Qt::KeyboardModifiers modifiers)
{
    Selection next;
    if (modifiers.testFlag(Qt::ControlModifier)) next = selection_;
    next.references.clear();
    next.lead = object;
    if (modifiers.testFlag(Qt::ShiftModifier) && !rangeStart_.isNull()) {
        for (const auto& inRange : range(rangeStart_, object))
            if (!contains(next.objects, inRange)) next.objects.push_back(inRange);
    } else {
        rangeStart_ = object;
        if (std::erase(next.objects, object)) next.lead = next.objects.empty() ? QUuid() : next.objects.back();
        else next.objects.push_back(object);
    }
    const bool again = next.objects == selection_.objects;
    select(std::move(next));
    if (again) publishSelection();
}

void RouteCanvasWidget::clickLines(const std::vector<size_t>& routes, Qt::KeyboardModifiers modifiers)
{
    Selection next;
    if (modifiers & (Qt::ControlModifier | Qt::ShiftModifier)) next = selection_;
    next.references.clear();
    const bool removes = modifiers.testFlag(Qt::ControlModifier)
        && std::all_of(routes.begin(), routes.end(), [this](size_t route) { return view_.selectedRoutes[route]; });
    for (const size_t route : routes) {
        std::erase(next.lines, lineOf(route));
        if (!removes) next.lines.push_back(lineOf(route));
    }
    select(std::move(next));
}

// Lines only when the band meets nothing else.
void RouteCanvasWidget::selectBand(const QRectF& band)
{
    Selection next = *beforeBand_;
    const auto add = [&](size_t entry) {
        const auto& object = view_.model.entries[entry].guid;
        if (!contains(next.objects, object)) next.objects.push_back(object);
        next.lead = object;
    };
    bool meets = false;
    for (const auto& row : view_.layout.rows) {
        if (view_.model.entries[row.entry].isFolder() || !row.rect.intersects(band)) continue;
        add(row.entry);
        meets = true;
    }
    for (const auto& bus : view_.layout.buses) {
        if (!bus.rect.intersects(band)) continue;
        add(bus.entry);
        meets = true;
    }
    if (!meets) {
        for (const size_t route : routesIn(view_, band)) {
            std::erase(next.lines, lineOf(route));
            next.lines.push_back(lineOf(route));
        }
    }
    if (next == selection_) return;
    selection_ = std::move(next);
    refreshSelection();
}

std::vector<QUuid> RouteCanvasWidget::range(const QUuid& from, const QUuid& to) const
{
    std::vector<QUuid> shown;
    for (const auto& row : view_.layout.rows)
        if (!view_.model.entries[row.entry].isFolder()) shown.push_back(view_.model.entries[row.entry].guid);
    for (const auto& bus : view_.layout.buses) shown.push_back(view_.model.entries[bus.entry].guid);
    auto first = std::find(shown.begin(), shown.end(), from);
    auto last = std::find(shown.begin(), shown.end(), to);
    if (first == shown.end()) return {to};
    if (last < first) std::swap(first, last);
    return {first, last + 1};
}

std::vector<size_t> RouteCanvasWidget::selectedEdges(bool deletableOnly) const
{
    std::vector<size_t> edges;
    for (size_t route = 0; route < view_.model.routes.size(); ++route) {
        if (!view_.selectedRoutes[route]) continue;
        for (const size_t edge : view_.model.routes[route].edges)
            if (!deletableOnly || signalPathEdgeDeletable(view_.model.graph, edge)) edges.push_back(edge);
    }
    return edges;
}

void RouteCanvasWidget::deleteSelectedLines()
{
    const auto edges = selectedEdges(true);
    auto plan = prepareSignalPathDisconnect(view_.model.graph, edges);
    if (edges.empty()) toast_->showMessage(tr("Master Output connections cannot be deleted"));
    else if (!plan.ok()) toast_->showMessage(plan.error);
    else if (applySignalPathConnect(std::move(plan))) schedule(Refresh::Model);
    else LogPanel::logError(LogCategory::GUI, tr("The connections changed and could not be deleted"));
}

void RouteCanvasWidget::toggleFold(size_t entry, bool recursive)
{
    const auto& entries = view_.model.entries;
    const auto fold = nextRouteFold(view_.model, entry, view_.layout.row(entry)->fold, soundsFiltered_);
    for (size_t toggled = 0; toggled < entries.size(); ++toggled) {
        const bool together = view_.selected[entry] && view_.selected[toggled] && view_.layout.row(toggled);
        if (toggled != entry && !together) continue;
        for (size_t inside = toggled; inside < (recursive ? entries[toggled].end : toggled + 1); ++inside)
            if (!entries[inside].children.empty()) folds_.layers.insert(entries[inside].key(), fold);
    }
    saveState();
    relayoutAround(entry);
}

void RouteCanvasWidget::toggleBus(size_t entry, bool recursive)
{
    const auto& entries = view_.model.entries;
    const bool closes = view_.listing.shows(entries[entry].children.front());
    for (size_t bus = entry; bus < (recursive ? entries[entry].end : entry + 1); ++bus) {
        if (entries[bus].children.empty()) continue;
        if (closes) folds_.closedBuses.insert(entries[bus].key());
        else folds_.closedBuses.remove(entries[bus].key());
    }
    saveState();
    relayoutAround(entry);
}

void RouteCanvasWidget::toggleFields(size_t entry)
{
    const QString key = view_.model.entries[entry].key();
    if (!openedBuses_.remove(key)) openedBuses_.insert(key);
    saveState();
    relayoutAround(entry);
}

void RouteCanvasWidget::populateContextMenu(QMenu& menu, QContextMenuEvent* event)
{
    const auto created = [this](ProjectItem* item) { showCreated(item); };
    refresh();
    if (const auto spot = spotAt(event->pos())) {
        const QUuid object = view_.model.entries[spot->entry].guid;
        if (auto* item = ProjectManager::instance().findItemByGuid(object))
            Blueprint::populateObjectMenu(menu, *item, created, [this, object] { beginRename(object); });
        return;
    }
    if (const auto lines = linesAt(event->pos()); !lines.empty()) {
        if (std::any_of(lines.begin(), lines.end(), [this](size_t route) { return !view_.selectedRoutes[route]; }))
            clickLines(lines, {});
        Blueprint::populateLineMenu(menu, view_.model.graph, selectedEdges(true),
                                    [this] { schedule(Refresh::Model); });
        return;
    }
    Blueprint::populateCreationMenu(menu, created);
}

void RouteCanvasWidget::showCreated(ProjectItem* item)
{
    const QUuid object = item->guid();
    if (item->type == ProjectItemType::Sound) setSoundsFiltered(false);
    schedule(Refresh::Model);
    reveal({object});
    clickObject(object, {});
    QTimer::singleShot(0, this, [this, object] {
        if (selection_.objects != std::vector{object}) return;
        setFocus(Qt::OtherFocusReason);
        beginRename(object);
        const int margin = ThemeManager::instance().metrics().spacingSmall;
        if (name_) ensureVisible(name_, margin, margin);
    });
}

void RouteCanvasWidget::beginPull(const RouteSpot& port, bool addsSend)
{
    addsSend_ = addsSend;
    view_.pulled = {port};
    if (port.part == RoutePart::Output && view_.selected[port.entry]) {
        view_.pulled.clear();
        for (size_t entry = 0; entry < view_.model.entries.size(); ++entry)
            if (view_.selected[entry] && view_.listing.shows(entry) && entry != view_.model.master)
                view_.pulled.push_back({entry, RoutePart::Output});
    }
    view_.hovered.reset();
    ToolTip::hideText();
    refreshSelection();
    updateLanding();
}

void RouteCanvasWidget::finishPull()
{
    updateLanding();
    auto landing = *std::move(landing_);
    cancelPull();
    if (!landing.entry) return;
    if (!landing.plan.ok()) toast_->showMessage(landing.plan.error);
    else if (applySignalPathConnect(std::move(landing.plan))) schedule(Refresh::Model);
    else LogPanel::logError(LogCategory::GUI, tr("The objects changed and could not be connected"));
}

void RouteCanvasWidget::cancelPull()
{
    if (!pulling()) return;
    view_.pulled.clear();
    endLanding();
    refreshSelection();
}

RouteCanvasWidget::Landing RouteCanvasWidget::pullOnto(std::optional<size_t> entry) const
{
    const bool reverse = pullsFromInput();
    Landing landing;
    if (entry && std::any_of(view_.pulled.begin(), view_.pulled.end(),
                             [&](const RouteSpot& port) { return port.entry == entry; }))
        entry.reset();
    landing.entry = entry;
    if (!entry) {
        landing.fits = true;
        landing.result = addsSend_ ? (reverse ? tr("Receive from") : tr("Send to"))
                                   : (reverse ? tr("Input from") : tr("Output to"));
        return landing;
    }
    const auto& target = view_.model.entries[*entry];
    const auto end = endpoint(*entry);
    std::vector<SignalPathEndpoint> ports;
    for (const auto& port : view_.pulled)
        if (const auto from = endpoint(port.entry)) ports.push_back(*from);
    if (target.isFolder() || (!reverse && !target.isBus())) landing.plan.error = tr("Lines can only lead to a Bus");
    else if (!end || ports.size() != view_.pulled.size()) landing.plan.error = tr("The signal path is unavailable");
    else if (!reverse) landing.plan = prepareSignalPathConnect(view_.model.graph, ports, *end, addsSend_);
    else landing.plan = prepareSignalPathConnect(view_.model.graph, SignalPathConnectRequest{ports.front(), *end,
        SignalPathConnectGesture::Input, SignalPathConnectTarget::Body, addsSend_});
    landing.fits = landing.plan.ok();
    if (landing.fits) landing.result = connectResultText(landing.plan, reverse, addsSend_);
    landing.mark = RouteSpot{*entry, target.isBus() && !reverse ? RoutePart::Input
        : reverse && landing.fits ? RoutePart::Output : RoutePart::Body};
    return landing;
}

void RouteCanvasWidget::dragSelection()
{
    // An object takes along everything inside it.
    const auto& entries = view_.model.entries;
    QList<QUuid> objects;
    for (size_t entry = 0; entry < entries.size(); ++entry) {
        if (!view_.selected[entry] || !view_.listing.shows(entry)) continue;
        auto above = entries[entry].parent;
        while (above && !view_.selected[*above]) above = entries[*above].parent;
        if (!above) objects.push_back(entries[entry].guid);
    }
    const auto* first = ProjectManager::instance().findItemByGuid(objects.value(0));
    if (!first) return;
    auto* mime = new QMimeData;
    ProjectItemMime::writeGuids(mime, objects);
    QDrag drag(this);
    drag.setMimeData(mime);
    drag.setPixmap(iconForItem(*first).pixmap(ThemeManager::instance().metrics().iconExtent));
    drag.exec(Qt::CopyAction | Qt::MoveAction, Qt::MoveAction);
}

void RouteCanvasWidget::dragEnterEvent(QDragEnterEvent* event)
{
    event->ignore();
    Drop drop;
    const auto* mime = event->mimeData();
    if (ProjectItemMime::hasGuids(mime)) drop.objects = ProjectItemMime::readGuids(mime);
    else drop.files = AudioImportGate::extractAudioFiles(mime);
    const auto action = drop.files.isEmpty() ? Qt::MoveAction : Qt::CopyAction;
    if ((drop.objects.isEmpty() && drop.files.isEmpty()) || !event->possibleActions().testFlag(action)) return;
    finishEditing(true);
    refresh();
    drop_ = std::move(drop);
    updateHover();
    refreshSelection();
    event->setDropAction(action);
    event->accept();
}

void RouteCanvasWidget::dragMoveEvent(QDragMoveEvent* event)
{
    event->ignore();
    if (!drop_) return;
    pointer_ = event->position().toPoint();
    updateLanding();
    if (!landing_->fits) return;
    event->setDropAction(drop_->files.isEmpty() ? Qt::MoveAction : Qt::CopyAction);
    event->accept();
}

void RouteCanvasWidget::dragLeaveEvent(QDragLeaveEvent* event)
{
    endDrop();
    event->accept();
}

void RouteCanvasWidget::dropEvent(QDropEvent* event)
{
    event->ignore();
    if (!drop_) return;
    pointer_ = event->position().toPoint();
    updateLanding();
    const auto drop = *drop_;
    auto landing = *std::move(landing_);
    const QUuid target = landing.entry ? view_.model.entries[*landing.entry].guid : QUuid();
    endDrop();
    if (!landing.fits) return;

    std::vector<QUuid> placed;
    if (!drop.files.isEmpty()) {
        const auto imported = Blueprint::importAudioFiles(drop.files, target);
        if (!imported) return;
        for (const auto* item : *imported) placed.push_back(item->guid());
    } else {
        QList<ProjectItem*> items;
        for (const auto& object : drop.objects)
            if (auto* item = ProjectManager::instance().findItemByGuid(object)) items.push_back(item);
        if (!(landing.folder ? ProjectManager::instance().moveEntriesToFolder(items, {}, kLayers, *landing.folder)
                             : applySignalPathConnect(std::move(landing.plan)))) {
            LogPanel::logError(LogCategory::GUI, tr("The objects changed and could not be moved"));
            return;
        }
        placed.assign(drop.objects.begin(), drop.objects.end());
    }
    event->setDropAction(drop.files.isEmpty() ? Qt::MoveAction : Qt::CopyAction);
    event->accept();
    schedule(Refresh::Model);
    reveal(placed);
    if (drop.files.isEmpty() || placed.empty()) return;
    select({placed, {}, {}, placed.back()});
}

RouteCanvasWidget::Landing RouteCanvasWidget::dropOnto(std::optional<size_t> entry) const
{
    Landing landing;
    landing.entry = entry;
    const auto* target = entry ? &view_.model.entries[*entry] : nullptr;
    if (target && drop_->objects.contains(target->guid)) return landing;
    if (entry) landing.mark = RouteSpot{*entry, RoutePart::Body};
    auto& manager = ProjectManager::instance();
    auto* item = target ? manager.findItemByGuid(target->guid) : nullptr;
    if (!drop_->files.isEmpty()) {
        landing.fits = (!target || item) && resolveAudioImportTarget(item).ok();
        return landing;
    }
    if (item) {
        std::vector<SignalPathEndpoint> sources;
        for (const auto& object : drop_->objects) {
            const auto dragged = view_.model.find(object);
            if (!dragged || !endpoint(*dragged)) return landing;
            sources.push_back(*endpoint(*dragged));
        }
        if (!endpoint(*entry)) return landing;
        landing.plan = prepareSignalPathNodeDrop(view_.model.graph, sources, *endpoint(*entry));
        landing.fits = landing.plan.ok();
        if (landing.fits) landing.result = connectResultText(landing.plan, false, false);
        return landing;
    }
    landing.folder = target ? target->folderPath : QString();
    const auto allowed = ProjectManager::allowedTopLevelTypesForBucket(kLayers);
    for (const auto& object : drop_->objects) {
        const auto* moved = manager.findItemByGuid(object);
        if (!moved || std::find(allowed.begin(), allowed.end(), moved->type) == allowed.end()) {
            landing.fits = false;
            return landing;
        }
        landing.fits |= moved->parent() || manager.currentProject()->itemFolderPath(moved) != *landing.folder;
    }
    if (landing.fits) landing.result = tr("Move to %1").arg(target ? target->name : kLayers);
    return landing;
}

void RouteCanvasWidget::endDrop()
{
    if (!drop_) return;
    drop_.reset();
    endLanding();
    refreshSelection();
}

void RouteCanvasWidget::updateLanding()
{
    const auto spot = pointer_ ? spotAt(*pointer_) : std::nullopt;
    const auto entry = spot ? std::optional{spot->entry} : std::nullopt;
    if (!landing_ || aimed_ != entry) {
        aimed_ = entry;
        landing_ = pulling() ? pullOnto(entry) : dropOnto(entry);
        view_.target = landing_->mark;
        view_.targetFits = landing_->fits;
        hint_->setMessage(landing_->result);
        if (pulling()) viewport()->setCursor(landing_->fits ? Qt::CrossCursor : Qt::ForbiddenCursor);
        viewport()->update();
    }
    if (pointer_) hint_->follow(*pointer_);
    if (pulling()) viewport()->update();
    if (edgePush().isNull()) edgeTimer_.stop();
    else if (!edgeTimer_.isActive()) edgeTimer_.start(20, this);
}

void RouteCanvasWidget::endLanding()
{
    landing_.reset();
    aimed_.reset();
    view_.target.reset();
    hint_->dismiss();
    edgeTimer_.stop();
    unsetCursor();
    viewport()->unsetCursor();
    viewport()->update();
    updateHover();
    schedule(Refresh::None);
}

// How far to scroll towards what lies beyond the edge that the pointer is at.
QPoint RouteCanvasWidget::edgePush() const
{
    const int reach = ThemeManager::instance().metrics().spacingXLarge;
    const QRect shown = viewport()->rect();
    const QRect whole = viewportRect(view_.layout.bounds).marginsAdded(QMargins(reach, reach, reach, reach));
    const auto push = [reach](int at, int extent, bool before, bool after) {
        const int by = at < reach ? at - reach : at > extent - reach ? at - extent + reach : 0;
        return (by < 0 ? before : after) ? std::clamp(by, -reach, reach) / 2 : 0;
    };
    const QPoint at = pointer_.value_or(shown.center());
    return {push(at.x(), shown.width(), whole.left() < shown.left(), whole.right() > shown.right()),
            push(at.y(), shown.height(), whole.top() < shown.top(), whole.bottom() > shown.bottom())};
}

void RouteCanvasWidget::timerEvent(QTimerEvent* event)
{
    if (event->timerId() != edgeTimer_.timerId()) {
        BlueprintCanvasView::timerEvent(event);
        return;
    }
    const QPoint by = edgePush();
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() + by.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() + by.y());
    updateLanding();
}

}
