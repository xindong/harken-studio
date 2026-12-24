#include "RouteCanvasWidget.h"

#include "BlueprintFeedback.h"
#include "NodeContentSource.h"
#include "RoutePainter.h"
#include "SignalPathPlayback.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/MediaPool.h"
#include "Core/AudioEngine.h"
#include "Core/FieldGroupProjectAdapter.h"
#include "Core/FontManager.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/LanguageContextService.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/ToastPresenter.h"
#include "Widgets/Shared/InlineRenameEdit.h"
#include "Widgets/Shared/RenameClickHandler.h"

#include <QGraphicsProxyWidget>
#include <QGraphicsScene>
#include <QMargins>
#include <QScrollBar>
#include <QSettings>

#include <algorithm>
#include <utility>

namespace harken::studio {
namespace {

constexpr qreal kRoomAround = 25000.0;

qreal uiScale()
{
    return ThemeManager::instance().snapshot()->uiScale;
}

QRectF toScene(const QRectF& area)
{
    return {area.topLeft() / uiScale(), area.size() / uiScale()};
}

QString settingsGroup(const ProjectData& project)
{
    return QStringLiteral("Blueprint/RouteMode/") + project.projectId;
}

bool onCanvas(const ProjectItem& item)
{
    const auto bucket = ItemTypeCatalog::bucketOf(item.type);
    return bucket == ItemTypeCatalog::Bucket::Layers || bucket == ItemTypeCatalog::Bucket::Busses;
}

void discard(QGraphicsObject* object)
{
    object->hide();
    object->deleteLater();
}

}

RouteCanvasWidget::RouteCanvasWidget(QWidget* parent)
    : BlueprintCanvasView(parent)
{
    setScene(new QGraphicsScene(this));
    setSceneRect(QRectF(-kRoomAround, -kRoomAround, 2 * kRoomAround, 2 * kRoomAround));
    setRenderHint(QPainter::Antialiasing);
    setResizeAnchor(QGraphicsView::NoAnchor);
    setAcceptDrops(true);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    setAttribute(Qt::WA_Hover);
    viewport()->setAttribute(Qt::WA_Hover);
    toast_ = new ToastPresenter(this);
    hint_ = new ConnectHint(viewport());

    new RenameClickHandler(this, viewport(), [this](const QPoint& position) -> RenameClickHandler::Target {
        if (interactionMode() != InteractionMode::Select || isEditing() || pulling() || itemAt(position)
            || selection_.objects.size() != 1 || !selection_.lines.empty()) return {};
        const auto spot = spotAt(position);
        if (!spot || spot->part != RoutePart::Body || !view_.selected[spot->entry]) return {};
        const QUuid object = view_.model.entries[spot->entry].guid;
        return {QVariantList{object, entryRect(spot->entry).topLeft()}, [this, object] { beginRename(object); }};
    });

    const auto refreshes = [this](Refresh level) { return [this, level] { schedule(level); }; };
    auto& manager = ProjectManager::instance();
    connect(&manager, &ProjectManager::projectOpened, this, &RouteCanvasWidget::openProject);
    connect(&manager, &ProjectManager::projectClosed, this, &RouteCanvasWidget::closeProject);
    connect(&manager, &ProjectManager::itemCreated, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::itemDeleted, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::itemMoved, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::itemRenamed, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::folderCreated, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::folderDeleted, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::folderMoved, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::folderRenamed, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::projectPlatformEdited, this, refreshes(Refresh::Model));
    connect(&manager, &ProjectManager::saveStateChanged, this, refreshes(Refresh::Marks));
    connect(&manager, &ProjectManager::itemPropertyPreviewed, this, &RouteCanvasWidget::refreshFields);
    const auto changed = [this](const QString& property) {
        static const QSet<QString> marksOnly{QStringLiteral("dirty"), QStringLiteral("volume"),
            QStringLiteral("pitch"), QStringLiteral("loopCount"), QStringLiteral("scheduleOffsetSec")};
        schedule(marksOnly.contains(property) ? Refresh::Marks : Refresh::Model);
    };
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
        [changed](ProjectItem*, const QString& property) { changed(property); });
    connect(&manager, &ProjectManager::busChanged, this,
        [changed](const QUuid&, const QString& property) { changed(property); });
    connect(&manager, &ProjectManager::activePropertyEditsFinishing, this, &RouteCanvasWidget::finishEditing);

    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged, this,
        refreshes(Refresh::Model));
    connect(&LanguageContextService::instance(), &LanguageContextService::languageChanged, this,
        refreshes(Refresh::Marks));
    connect(&AssetRegistry::instance(), &AssetRegistry::assetModified, this, refreshes(Refresh::Marks));
    connect(&MediaPool::instance(), &MediaPool::statusCacheRefreshed, this, refreshes(Refresh::Marks));
    connect(&MediaPool::instance(), &MediaPool::mediaStatusChanged, this, refreshes(Refresh::Marks));
    connect(&MediaPool::instance(), &MediaPool::waveformReady, this, refreshes(Refresh::Marks));
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, refreshes(Refresh::Marks));
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, this, refreshes(Refresh::Layout));
    connect(&FontManager::instance(), &FontManager::fontChanged, this, refreshes(Refresh::Layout));
    connect(&AudioEngine::instance(), &AudioEngine::playbackPathsChanged, this, [this] {
        if (pending_ != Refresh::None || !isVisible()) {
            schedule(Refresh::Marks);
            return;
        }
        refreshPlayback();
        viewport()->update();
    });

    connect(this, &BlueprintCanvasView::interactionModeChanged, this, [this] {
        press_.reset();
        cancelPull();
        finishEditing(true);
        updateHover();
    });
    connect(this, &BlueprintCanvasView::zoomChanged, this, [this] {
        placePanel();
        updateHover();
    });
    connect(this, &QGraphicsView::rubberBandChanged, this, [this](const QRect& band) {
        if (beforeBand_ && !band.isNull())
            selectBand(QRectF(layoutPoint(band.topLeft()), layoutPoint(band.bottomRight() + QPoint(1, 1))));
    });
    if (manager.currentProject()) openProject();
}

RouteCanvasWidget::~RouteCanvasWidget() = default;

void RouteCanvasWidget::openProject()
{
    closeProject();
    const auto* project = ProjectManager::instance().currentProject();
    QSettings settings;
    settings.beginGroup(settingsGroup(*project));
    const auto keys = [&](const char* name) { return settings.value(QLatin1String(name)).toStringList(); };
    const std::pair<const char*, RouteFold> folds[]{
        {"Closed", RouteFold::Closed}, {"Routed", RouteFold::Routed}, {"Open", RouteFold::Open}};
    for (const auto& [name, fold] : folds)
        for (const auto& key : keys(name)) folds_.layers.insert(key, fold);
    for (const auto& key : keys("ClosedBuses")) folds_.closedBuses.insert(key);
    for (const auto& key : keys("FieldsOpen")) openedBuses_.insert(key);
    setZoomFactor(1.0);
    horizontalScrollBar()->setValue(0);
    verticalScrollBar()->setValue(0);
    schedule(Refresh::Model);
}

void RouteCanvasWidget::closeProject()
{
    endDrop();
    selection_ = {};
    beforeBand_.reset();
    rangeStart_ = QUuid();
    folds_ = {};
    openedBuses_.clear();
    setModel({});
    pending_ = Refresh::None;
    relayout();
}

void RouteCanvasWidget::saveState() const
{
    QStringList folds[3];
    for (auto fold = folds_.layers.cbegin(); fold != folds_.layers.cend(); ++fold)
        folds[static_cast<int>(fold.value())].append(fold.key());
    QSettings settings;
    settings.beginGroup(settingsGroup(*ProjectManager::instance().currentProject()));
    settings.setValue(QStringLiteral("Closed"), folds[static_cast<int>(RouteFold::Closed)]);
    settings.setValue(QStringLiteral("Routed"), folds[static_cast<int>(RouteFold::Routed)]);
    settings.setValue(QStringLiteral("Open"), folds[static_cast<int>(RouteFold::Open)]);
    settings.setValue(QStringLiteral("ClosedBuses"), QStringList(folds_.closedBuses.values()));
    settings.setValue(QStringLiteral("FieldsOpen"), QStringList(openedBuses_.values()));
}

void RouteCanvasWidget::schedule(Refresh level)
{
    pending_ = std::max(pending_, level);
    if (std::exchange(scheduled_, true)) return;
    QMetaObject::invokeMethod(this, [this] {
        scheduled_ = false;
        if (isVisible() && !gesturing()) refresh();
    }, Qt::QueuedConnection);
}

void RouteCanvasWidget::refresh()
{
    switch (std::exchange(pending_, Refresh::None)) {
    case Refresh::Model:
        rebuildModel();
        [[fallthrough]];
    case Refresh::Layout:
        relayout();
        break;
    case Refresh::Marks:
        refreshMarks();
        break;
    case Refresh::None:
        break;
    }
}

void RouteCanvasWidget::rebuildModel()
{
    // Folders have no identity of their own that would outlast a session.
    QHash<const PhysicalFolder*, QString> before;
    for (const auto& entry : view_.model.entries)
        if (entry.isFolder()) before.insert(entry.folder, entry.key());
    const auto* project = ProjectManager::instance().currentProject();
    if (!project) return;
    setModel(buildRouteModel(*project, toFieldGroupScope(
        currentWorldPlatformScope(PlatformContextService::instance().context()))));
    for (const auto& entry : view_.model.entries) {
        const auto key = before.constFind(entry.folder);
        if (!entry.isFolder() || key == before.cend() || *key == entry.key()) continue;
        if (folds_.layers.contains(*key)) folds_.layers.insert(entry.key(), folds_.layers.take(*key));
    }

    const auto gone = [this](const QUuid& object) { return !view_.model.find(object); };
    std::erase_if(selection_.objects, gone);
    if (gone(selection_.lead))
        selection_.lead = selection_.objects.empty() ? QUuid() : selection_.objects.back();
    std::erase_if(selection_.lines, [this](const Line& line) {
        for (size_t route = 0; route < view_.model.routes.size(); ++route)
            if (lineOf(route) == line) return false;
        return true;
    });
}

void RouteCanvasWidget::setModel(RouteModel model)
{
    press_.reset();
    cancelPull();
    const bool auditionLocked = view_.auditionLocked;
    view_ = RouteView(std::move(model));
    view_.auditionLocked = auditionLocked;
    const auto& graph = view_.model.graph;
    QHash<QUuid, size_t> nodes;
    for (size_t node = 0; node < graph.nodes.size(); ++node) nodes.insert(graph.nodes[node].key.objectGuid, node);
    nodes_.clear();
    for (const auto& entry : view_.model.entries) {
        const auto node = nodes.constFind(entry.guid);
        nodes_.push_back(node == nodes.cend() ? std::nullopt : std::optional{*node});
    }
}

void RouteCanvasWidget::relayout()
{
    const auto& model = view_.model;
    view_.listing = listRoutes(model, folds_, soundsFiltered_);
    view_.editable.assign(model.entries.size(), false);
    view_.opened.assign(model.entries.size(), false);

    auto closed = std::exchange(busFields_, {});
    for (const size_t bus : view_.listing.buses) {
        const auto& entry = model.entries[bus];
        view_.editable[bus] = RouteFieldArea::hasFields(entry.guid, fields_);
        view_.opened[bus] = view_.editable[bus] && openedBuses_.contains(entry.key());
        if (!view_.opened[bus]) continue;
        const auto known = closed.extract(entry.guid);
        auto* fields = known ? known.mapped() : addFields(entry.guid, RouteFieldArea::Place::BusCard);
        const QSignalBlocker blocker(fields);
        fields->setShownFields(fields_);
        fields->refreshMetrics();
        busFields_.emplace(entry.guid, fields);
    }
    for (const auto& [object, fields] : closed) discard(fields);

    view_.layout = layoutRoutes(model, view_.listing,
        routeMetrics(ThemeManager::instance().metrics(), RouteFieldArea::panelWidth()), [this](size_t bus) {
            const auto fields = busFields_.find(view_.model.entries[bus].guid);
            return routeBusSize(view_, bus, fields == busFields_.end() ? QSizeF() : fields->second->size());
        });
    for (const auto& [object, fields] : busFields_) {
        const size_t bus = *model.find(object);
        const QRectF body = routeBusBody(view_, *view_.layout.bus(bus));
        fields->setPos(QPointF(body.left(), routeParts(view_, bus).title.bottom()) / uiScale());
    }
    syncPanel();
    if (panel_) {
        panel_->setShownFields(fields_);
        panel_->refreshMetrics();
    }
    setSceneRect(toScene(view_.layout.bounds).adjusted(-kRoomAround, -kRoomAround, kRoomAround, kRoomAround));
    refreshMarks();
}

void RouteCanvasWidget::relayoutAround(size_t entry)
{
    const auto position = [&] {
        const size_t shown = *view_.listing.shownAs[entry];
        const auto* bus = view_.layout.bus(shown);
        return bus ? bus->input : view_.layout.row(shown)->rect.topLeft();
    };
    const QPointF before = position();
    relayout();
    const QPoint moved = ((position() - before) * zoomFactor()).toPoint();
    horizontalScrollBar()->setValue(horizontalScrollBar()->value() + moved.x());
    verticalScrollBar()->setValue(verticalScrollBar()->value() + moved.y());
}

void RouteCanvasWidget::refreshMarks()
{
    refreshTitles();
    refreshPlayback();
    refreshSelection();
    for (auto* fields : openFields()) fields->refresh();
    placeName();
    updateHover();
}

void RouteCanvasWidget::refreshTitles()
{
    auto& manager = ProjectManager::instance();
    const auto& entries = view_.model.entries;
    view_.colors.assign(entries.size(), {});
    view_.modified.assign(entries.size(), false);
    const auto refreshTitle = [&](size_t index) {
        const auto& entry = entries[index];
        if (entry.isFolder()) {
            view_.modified[index] = manager.isFolderDirty(entry.folder);
        } else if (const auto* item = manager.findItemByGuid(entry.guid)) {
            view_.modified[index] = manager.isItemDirty(*item);
            view_.colors[index] = nodeMediaColor(*item);
        }
    };
    for (const auto& row : view_.layout.rows) refreshTitle(row.entry);
    for (const auto& bus : view_.layout.buses) refreshTitle(bus.entry);
    view_.audition = view_.model.find(auditionTarget_);
}

// A sound lights up where it plays, not in everything it is inside of.
void RouteCanvasWidget::refreshPlayback()
{
    const auto& model = view_.model;
    view_.playing.assign(model.entries.size(), false);
    view_.playingRoutes.assign(model.routes.size(), false);
    const auto* project = ProjectManager::instance().currentProject();
    if (!project || !model.graph.ok()) return;
    const auto activity = projectSignalPathActivity(*project, model.graph, AudioEngine::instance().playbackPaths());
    const auto plays = [&](size_t entry) {
        if (!nodes_[entry]) return false;
        const auto& pairs = activity.portPairs[*nodes_[entry]];
        return std::find(pairs.begin(), pairs.end(), true) != pairs.end();
    };
    for (size_t entry = 0; entry < model.entries.size(); ++entry) {
        const auto& children = model.entries[entry].children;
        const auto shown = view_.listing.shownAs[entry];
        if (shown && plays(entry)
            && (model.entries[entry].isBus() || std::none_of(children.begin(), children.end(), plays)))
            view_.playing[*shown] = true;
    }
    for (size_t route = 0; route < model.routes.size(); ++route)
        for (const size_t edge : model.routes[route].edges)
            if (activity.edges[edge]) view_.playingRoutes[route] = true;
}

void RouteCanvasWidget::refreshSelection()
{
    const auto& model = view_.model;
    view_.selected.assign(model.entries.size(), false);
    view_.selectedRoutes.assign(model.routes.size(), false);
    RouteSubjects subjects;
    for (const auto& object : selection_.objects) {
        const auto entry = model.find(object);
        if (!entry) continue;
        view_.selected[*entry] = true;
        subjects.selected.push_back(*entry);
    }
    for (size_t route = 0; route < model.routes.size() && !selection_.lines.empty(); ++route) {
        if (std::find(selection_.lines.begin(), selection_.lines.end(), lineOf(route)) == selection_.lines.end()) continue;
        view_.selectedRoutes[route] = true;
        subjects.routes.push_back(route);
    }
    std::vector<const ProjectItem*> references;
    for (const auto& reference : selection_.references)
        if (const auto* item = ProjectManager::instance().findItemByGuid(reference)) references.push_back(item);
    if (!references.empty())
        for (const auto& user : routeUsers(*ProjectManager::instance().currentProject(), references))
            if (const auto entry = model.find(user)) subjects.users.push_back(*entry);

    view_.relation.reset();
    if (!pulling() && !drop_ && !(subjects.selected.empty() && subjects.routes.empty() && references.empty()))
        view_.relation = relateRoutes(model, subjects);
    for (const auto& [object, fields] : busFields_)
        fields->setOpacity(view_.relation && !view_.relation->entries[*model.find(object)] ? kRouteDimmed : 1.0);
    viewport()->update();
}

void RouteCanvasWidget::refreshFields(const ProjectItem* item)
{
    for (auto* fields : openFields())
        if (item && fields->object() == item->guid()) fields->refresh();
}

void RouteCanvasWidget::reveal(const std::vector<QUuid>& objects)
{
    refresh();
    const auto folds = folds_;
    for (const auto& object : objects)
        if (const auto entry = view_.model.find(object)) revealRoute(view_.model, folds_, *entry, soundsFiltered_);
    if (folds_ == folds) return;
    saveState();
    relayout();
}

RouteFieldArea* RouteCanvasWidget::addFields(const QUuid& object, RouteFieldArea::Place place)
{
    auto* fields = new RouteFieldArea(object, place, fields_);
    scene()->addItem(fields);
    connect(fields, &RouteFieldArea::editBegan, this, [this, fields] {
        for (auto* other : openFields())
            if (other != fields) other->finishEditing(true);
    });
    connect(fields, &RouteFieldArea::sizeChanged, this, [this, fields] {
        if (fields == panel_) placePanel();
        else schedule(Refresh::Layout);
    });
    return fields;
}

std::vector<RouteFieldArea*> RouteCanvasWidget::openFields() const
{
    std::vector<RouteFieldArea*> result;
    if (panel_) result.push_back(panel_);
    for (const auto& [object, fields] : busFields_) result.push_back(fields);
    return result;
}

void RouteCanvasWidget::syncPanel()
{
    const auto entry = view_.model.find(selection_.lead);
    const bool shown = entry && !view_.model.entries[*entry].isBus() && view_.listing.shows(*entry);
    if (panel_ && (!shown || panel_->object() != selection_.lead)) discard(std::exchange(panel_, nullptr));
    if (shown && !panel_) panel_ = addFields(selection_.lead, RouteFieldArea::Place::Panel);
    placePanel();
}

// Level with its object, or higher up when it would not fit into the view.
void RouteCanvasWidget::placePanel()
{
    if (!panel_) return;
    const auto& metrics = ThemeManager::instance().metrics();
    const QRectF row = view_.layout.row(*view_.model.find(panel_->object()))->rect;
    const QSizeF size = panel_->size();
    const qreal bottom = layoutPoint(viewport()->rect().bottomLeft()).y() - metrics.spacingSmall;
    const QPointF position(row.left() - metrics.spacingLarge - RouteFieldArea::panelWidth(),
        std::max(row.bottom() - size.height(), std::min(row.top(), bottom - size.height())));
    panel_->setPos(position / uiScale());
    panel_->setVisible(!size.isEmpty());
}

void RouteCanvasWidget::placeName()
{
    view_.renaming.reset();
    if (!name_) return;
    const auto entry = view_.model.find(renamed_);
    if (!entry || !view_.listing.shows(*entry)) {
        static_cast<InlineRenameEdit*>(name_->widget())->finish(false);
        return;
    }
    view_.renaming = entry;
    const int margin = ThemeManager::instance().metrics().spacingXSmall;
    const QRectF area = routeParts(view_, *entry).name.adjusted(-margin, 0, margin, 0);
    const qreal height = name_->widget()->sizeHint().height();
    name_->setScale(1.0 / uiScale());
    name_->setPos(QPointF(area.left(), area.center().y() - height / 2) / uiScale());
    name_->resize(area.width(), height);
}

QPointF RouteCanvasWidget::layoutPoint(const QPoint& position) const
{
    return mapToScene(position) * uiScale();
}

QRect RouteCanvasWidget::viewportRect(const QRectF& area) const
{
    return mapFromScene(toScene(area)).boundingRect();
}

QRectF RouteCanvasWidget::entryRect(size_t entry) const
{
    const auto* bus = view_.layout.bus(entry);
    return bus ? routeBusBody(view_, *bus) : view_.layout.row(entry)->rect;
}

// The fields belong to their object.
std::optional<RouteSpot> RouteCanvasWidget::spotAt(const QPoint& position) const
{
    if (panel_ && panel_->isVisible() && panel_->sceneBoundingRect().contains(mapToScene(position)))
        return RouteSpot{*view_.model.find(panel_->object()), RoutePart::Body};
    return routeSpotAt(view_, layoutPoint(position));
}

std::vector<size_t> RouteCanvasWidget::linesAt(const QPoint& position) const
{
    const qreal reach = ThemeManager::instance().metrics().connection.hitWidth / 2.0;
    return routesAt(view_, layoutPoint(position), reach / std::min(1.0, zoomFactor()));
}

std::optional<SignalPathEndpoint> RouteCanvasWidget::endpoint(size_t entry) const
{
    return nodes_[entry] ? std::optional{SignalPathEndpoint{*nodes_[entry], 0}} : std::nullopt;
}

RouteCanvasWidget::Line RouteCanvasWidget::lineOf(size_t route) const
{
    const auto& [kind, source, target, edges] = view_.model.routes[route];
    return {view_.model.entries[source].guid, kind, view_.model.entries[target].guid};
}

bool RouteCanvasWidget::focusItem(ProjectItem* item)
{
    if (!item || !onCanvas(*item) || (soundsFiltered_ && item->type == ProjectItemType::Sound)) return false;
    reveal({item->guid()});
    const auto entry = view_.model.find(item->guid());
    if (!entry || !view_.listing.shows(*entry)) return false;
    setSelectedProjectItems({item});
    setZoomFactor(1.0);
    centerOnItem(*item);
    return true;
}

void RouteCanvasWidget::centerOnItem(const ProjectItem& item)
{
    refresh();
    const auto entry = view_.model.find(item.guid());
    if (!entry || !view_.listing.shownAs[*entry]) return;
    centerOn(toScene(entryRect(*view_.listing.shownAs[*entry])).center());
}

void RouteCanvasWidget::setNavigationViewportMargins(const QMargins& margins)
{
    toast_->setViewportMargins(margins);
}

ProjectItem* RouteCanvasWidget::leadItem() const
{
    return ProjectManager::instance().findItemByGuid(selection_.lead);
}

QList<ProjectItem*> RouteCanvasWidget::selectedProjectItems() const
{
    QList<ProjectItem*> items;
    for (const auto& object : selection_.objects)
        if (auto* item = ProjectManager::instance().findItemByGuid(object)) items.push_back(item);
    return items;
}

void RouteCanvasWidget::setSelectedProjectItems(const QList<ProjectItem*>& items)
{
    Selection selection;
    for (const auto* item : items)
        if (item) (onCanvas(*item) ? selection.objects : selection.references).push_back(item->guid());
    // What was added leads, as if it had been clicked here.
    const auto holds = [](const std::vector<QUuid>& objects, const QUuid& object) {
        return std::find(objects.begin(), objects.end(), object) != objects.end();
    };
    if (!selection.objects.empty()) {
        selection.lead = holds(selection.objects, selection_.lead) ? selection_.lead : selection.objects.back();
        for (const auto& object : selection.objects)
            if (!holds(selection_.objects, object)) selection.lead = object;
    }
    rangeStart_ = selection.lead;
    selection_ = std::move(selection);
    if (pending_ != Refresh::None || !isVisible()) {
        schedule(Refresh::Marks);
        return;
    }
    refreshSelection();
    syncPanel();
}

void RouteCanvasWidget::setAuditionTarget(const QUuid& guid, bool locked)
{
    auditionTarget_ = guid;
    view_.audition = view_.model.find(guid);
    view_.auditionLocked = locked;
    viewport()->update();
}

void RouteCanvasWidget::setNodeContentFields(NodeContentFields fields)
{
    if (fields_ == fields) return;
    finishEditing(false);
    fields_ = fields;
    schedule(Refresh::Layout);
}

void RouteCanvasWidget::setSoundsFiltered(bool filtered)
{
    if (soundsFiltered_ == filtered) return;
    finishEditing(true);
    soundsFiltered_ = filtered;
    schedule(Refresh::Layout);
    emit soundsFilteredChanged(filtered);
}

void RouteCanvasWidget::resetLayout()
{
    if (!ProjectManager::instance().currentProject()) return;
    finishEditing(true);
    folds_ = {};
    openedBuses_.clear();
    saveState();
    relayout();
    setZoomFactor(1.0);
    horizontalScrollBar()->setValue(0);
    verticalScrollBar()->setValue(0);
}

void RouteCanvasWidget::zoomToFit()
{
    refresh();
    const QRectF& bounds = view_.layout.bounds;
    // Together with the room for the fields, which starts at the origin.
    BlueprintCanvasView::zoomToFit(bounds.isEmpty() ? QRectF() : toScene(QRectF(QPointF(), bounds.bottomRight())));
}

bool RouteCanvasWidget::isEditing() const
{
    const auto fields = openFields();
    return name_ || std::any_of(fields.begin(), fields.end(), [](const auto* area) { return area->isEditing(); });
}

void RouteCanvasWidget::finishEditing(bool committed)
{
    if (name_) static_cast<InlineRenameEdit*>(name_->widget())->finish(committed);
    for (auto* fields : openFields()) fields->finishEditing(committed);
}

void RouteCanvasWidget::beginRename(const QUuid& object)
{
    refresh();
    const auto entry = view_.model.find(object);
    if (!entry || !view_.listing.shows(*entry)) return;
    finishEditing(true);
    if (name_) return; // the name being edited is not valid yet
    const auto& name = view_.model.entries[*entry].name;
    auto* editor = new InlineRenameEdit(name, InlineRenameEdit::projectItemHandler(object));
    editor->setObjectName(QStringLiteral("nodeTitleEditor"));
    editor->setProperty("fieldRole", QStringLiteral("inspectorValue"));
    editor->setFont(FontManager::instance().getFont(FontRole::Body, FontEmphasis::Strong));
    connect(editor, &InlineRenameEdit::finished, this, [this] {
        view_.renaming.reset();
        if (auto* finished = std::exchange(name_, nullptr).data()) discard(finished);
        viewport()->update();
    });
    renamed_ = object;
    name_ = scene()->addWidget(editor);
    name_->setZValue(2.0);
    placeName();
    name_->setFocus(Qt::MouseFocusReason);
    editor->begin(name);
    viewport()->update();
}

}
