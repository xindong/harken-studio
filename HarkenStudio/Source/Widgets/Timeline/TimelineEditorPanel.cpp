#include "TimelineEditorPanel.h"
#include "Core/ThemeLayout.h"
#include "TimelineCanvas.h"
#include "TimelineHeaderColumn.h"
#include "Widgets/Common/TableWidget.h"
#include "TimelineRuler.h"
#include "TimelineClipCanvas.h"
#include "TimelineArrivalPreview.h"
#include "TimelineParts.h"
#include "TimelineTimeBar.h"

#include "Core/ActionManager.h"
#include "Core/AuthoringPolicy.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/Components/VAudio.h"
#include "Core/Components/VMixNode.h"
#include "Core/BindingSemantics.h"
#include "Core/Components/VSegment.h"
#include "Core/Components/VSound.h"
#include "Core/Components/VTrack.h"
#include "Core/ContextInfo.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/LanguageContextService.h"
#include "Core/PartLayer.h"
#include "Core/NumericFormat.h"
#include "Core/DetachedItemBuilder.h"
#include "Core/ObjectRegistry.h"
#include "Core/PlatformContextService.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectTypes.h"
#include "Core/QtControlSkin.h"
#include "Core/SoundSourceEditing.h"
#include "Core/ThemeManager.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/FontManager.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "Core/Timeline/TimelineEditing.h"
#include "Core/Timeline/TimelineSemantics.h"
#include "Core/AssetPipeline/AudioImportGate.h"
#include "Core/AssetPipeline/ImportAssetsCommand.h"
#include "Core/UndoCommands.h"
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Common/FocusFilter.h"
#include "Widgets/Common/HighlightLineOverlay.h"
#include "Widgets/Shared/PartArrivalText.h"
#include "Widgets/Shared/ProjectItemMime.h"

#include <QEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QJsonArray>
#include <QKeyEvent>
#include <QFocusEvent>
#include <QDialog>
#include <QGuiApplication>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLayout>
#include <QLabel>
#include <QMenu>
#include <QMetaEnum>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QShortcut>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyle>
#include <QStackedWidget>
#include <QStringList>
#include <QTimer>
#include <QVariant>
#include <QToolButton>
#include "Core/ToolTip.h"
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace harken::studio {

namespace {

constexpr int kScrollSteps = 1000000;
constexpr double kMinimumViewNanoseconds = 1000.0;
constexpr double kEdgeRoomDivisor = 16.0;

void clearLayout(QLayout* layout)
{
    while (QLayoutItem* item = layout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
}

template <typename Visitor>
void visitTracks(const ProjectItem& owner, const Visitor& visit)
{
    if (owner.type == ProjectItem::Type::Track) visit(owner);
    else PartLayer::visitPartTracks(owner, visit);
}

int64_t clipEnd(const Clip& clip)
{
    return clip.start > std::numeric_limits<int64_t>::max() - clip.duration
        ? std::numeric_limits<int64_t>::max() : clip.start + clip.duration;
}

std::optional<int64_t> sourceSpan(const ProjectItem* item, QSet<QUuid>& visiting)
{
    if (!item || visiting.contains(item->guid()))
        return std::nullopt;
    using Property = harkenplayableproperties::PlayablePropertyIdV1;
    const auto changesSpan = [](const PlayablePropertyOccurrenceV1& properties) {
        return properties.presence.Has(Property::Pitch)
            || properties.presence.Has(Property::LoopCount);
    };
    if (item->type != ProjectItem::Type::Sound || !visiting.isEmpty()) {
        if (const auto* audio = item->comp<VAudio>(); audio && audio->loopCount != 1)
            return std::nullopt;
        if (const auto* mix = item->comp<VMixNode>(); mix &&
            (mix->pitch != 0.0f
             || mix->bindings.findFirst(BindingSemantics::pitchAddress(item->type))))
            return std::nullopt;
        if (std::any_of(item->platformOverrides.rows.begin(), item->platformOverrides.rows.end(),
                        [&changesSpan](const auto& row) { return changesSpan(row.properties); }))
            return std::nullopt;
        if (const auto* sound = item->comp<VSound>(); sound && sound->scheduleOffsetSec != 0.0)
            return std::nullopt;
    }
    if (item->type == ProjectItem::Type::Sound) {
        const auto seconds = SoundSourceEditing::activeTrimmedDuration(
            *item, PlatformContextService::instance().context().primary,
            SoundSourceEditing::previewLanguage(
                *item, LanguageContextService::instance().language()));
        if (!seconds) return std::nullopt;
        const CoordinateResult duration = TimelineCoordinates::fromSeconds(*seconds, {});
        return duration && duration.value > 0
            ? std::optional<int64_t>(duration.value) : std::nullopt;
    }
    visiting.insert(item->guid());
    int64_t end = 0;
    bool known = true;
    if (const auto* track = item->comp<VTrack>()) {
        for (const Clip& clip : track->clips.items) {
            const auto duration = sourceSpan(
                ProjectManager::instance().findItemByGuid(clip.targetGuid), visiting);
            const auto start = TimelineCoordinates::toNanoseconds(clip.start,
                TimelineEditing::timeSpecForTrackParent(item->parent()));
            if (!duration || !start || start.value > std::numeric_limits<int64_t>::max() - *duration) {
                known = false;
                break;
            }
            end = std::max(end, start.value + *duration);
        }
    } else if (const auto* segment = item->comp<VSegment>();
               segment) {
        PartLayer::visitPartTracks(*item, [&](const ProjectItem& track) {
            const auto duration = sourceSpan(&track, visiting);
            if (!duration) known = false;
            else end = std::max(end, *duration);
        });
    } else {
        known = false;
    }
    visiting.remove(item->guid());
    return known && end > 0 ? std::optional<int64_t>(end) : std::nullopt;
}

}

TimelineEditorPanel::TimelineEditorPanel(QWidget* parent,
                                         ThemeManager* themeManager)
    : QWidget(parent)
    , themeManager_(themeManager ? themeManager : &ThemeManager::instance())
{
    setObjectName(QStringLiteral("TimelineEditorPanel"));
    setFocusPolicy(Qt::StrongFocus);
    cursorEdgeScroll_ = new QTimer(this);
    cursorEdgeScroll_->setInterval(16);
    connect(cursorEdgeScroll_, &QTimer::timeout, this, &TimelineEditorPanel::scrollCursorDrag);
    markerEdgeScroll_ = new QTimer(this);
    markerEdgeScroll_->setInterval(16);
    connect(markerEdgeScroll_, &QTimer::timeout, this, &TimelineEditorPanel::scrollMarkerDrag);
    markerValue_ = new QLabel(this, Qt::ToolTip | Qt::WindowTransparentForInput);
    markerValue_->setObjectName(QStringLiteral("timelineMarkerValue"));
    markerValue_->setAttribute(Qt::WA_ShowWithoutActivating);
    QtControlSkin::setSemanticProperty(markerValue_, "surfaceRole", QStringLiteral("popup"));
    markerValue_->setFrameStyle(QFrame::Box | QFrame::Plain);
    ThemeLayout::margins(markerValue_, ThemeLayout::Space::Panel, ThemeLayout::Space::Control, ThemeLayout::Space::Panel, ThemeLayout::Space::Control, *themeManager_);
    markerValue_->hide();

    auto* root = new QVBoxLayout(this);
    const auto& metrics = themeManager_->metrics();
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    toolbar_ = new QWidget(this);
    toolbar_->setObjectName(QStringLiteral("timelineToolbar"));
    auto* tools = new QHBoxLayout(toolbar_);
    tools->setContentsMargins(0, 0, 0, 0);
    breadcrumbBar_ = new QWidget(toolbar_);
    breadcrumbBar_->setObjectName(QStringLiteral("timelineBreadcrumbs"));
    breadcrumbLayout_ = new QHBoxLayout(breadcrumbBar_);
    breadcrumbLayout_->setContentsMargins(0, 0, 0, 0);
    breadcrumbLayout_->setSpacing(metrics.layout.controlGap);
    tools->addWidget(breadcrumbBar_, 1);
    root->addWidget(toolbar_);

    stack_ = new QStackedWidget(this);
    root->addWidget(stack_, 1);
    stateLabel_ = new QLabel(stack_);
    stateLabel_->setObjectName(QStringLiteral("timelineState"));
    stateLabel_->setAlignment(Qt::AlignCenter);
    stateLabel_->setWordWrap(true);
    stack_->addWidget(stateLabel_);
    timelinePage_ = new QFrame(stack_);
    timelinePage_->setObjectName(QStringLiteral("timelineViewportPage"));
    timelinePage_->setFrameShape(QFrame::NoFrame);
    auto* timelineLayout = new QVBoxLayout(timelinePage_);
    timelineLayout->setContentsMargins(0, 0, 0, 0);
    timelineLayout->setSpacing(0);
    timeBar_ = new TimelineTimeBar(*themeManager_, this);
    root->insertWidget(root->indexOf(stack_), timeBar_);
    connect(timeBar_, &TimelineTimeBar::edited, this, [this](const TimeSettings& settings) {
        setTime(settings);
        refreshTimeBar();
    });
    ruler_ = new TimelineRuler(this, timelinePage_);
    ruler_->installEventFilter(this);
    timelineLayout->addWidget(ruler_);

    addTrackButton_ = new QToolButton(ruler_);
    addTrackButton_->setObjectName(QStringLiteral("timelineAddTrackButton"));
    addTrackButton_->setToolTip(tr("Add Track"));
    addTrackButton_->setAccessibleName(addTrackButton_->toolTip());
    addTrackButton_->setAutoRaise(true);
    addTrackButton_->setProperty("flatIconButton", true);
    addTrackButton_->setCursor(Qt::PointingHandCursor);
    connect(addTrackButton_, &QToolButton::clicked, this, [this] { addTrack(boundItem_); });

    scrollArea_ = new QScrollArea(timelinePage_);
    scrollArea_->setObjectName(QStringLiteral("timelineViewport"));
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    scrollArea_->viewport()->installEventFilter(this);
    laneHost_ = new QWidget(scrollArea_);
    laneHost_->setObjectName(QStringLiteral("timelineLaneHost"));
    auto* laneRow = new QHBoxLayout(laneHost_);
    laneRow->setContentsMargins(0, 0, 0, 0);
    laneRow->setSpacing(0);
    headerColumn_ = new TimelineHeaderColumn(this, laneHost_);
    canvas_ = new TimelineCanvas(this, laneHost_);
    for (const auto& [widget, topic] : std::initializer_list<std::pair<QWidget*, const char*>>{
             {timeBar_, "timeline.tempo"}, {ruler_, "timeline.ruler"},
             {headerColumn_, "timeline.parts"}, {canvas_, "timeline.clips"}})
        ContextInfo::tag(widget, ContextTopic::forPanel(QLatin1String(topic)));
    laneRow->addWidget(headerColumn_);
    laneRow->addWidget(canvas_, 1);
    laneLayout_ = headerColumn_->laneLayout();
    arrivalPreview_ = new TimelineArrivalPreview(laneHost_);
    scrollArea_->setWidget(laneHost_);
    auto* contentRow = new QHBoxLayout;
    contentRow->setContentsMargins(0, 0, 0, 0);
    contentRow->setSpacing(0);
    contentRow->addWidget(scrollArea_, 1);
    verticalTools_ = new QFrame(timelinePage_);
    verticalTools_->setObjectName(QStringLiteral("timelineVerticalTools"));
    verticalTools_->setFrameShape(QFrame::NoFrame);
    auto* verticalLayout = new QVBoxLayout(verticalTools_);
    verticalLayout->setContentsMargins(0, 0, 0, 0);
    verticalLayout->setSpacing(0);
    verticalZoomInButton_ = new QToolButton(verticalTools_);
    verticalZoomOutButton_ = new QToolButton(verticalTools_);
    verticalZoomInButton_->setObjectName(QStringLiteral("timelineVerticalZoomIn"));
    verticalZoomOutButton_->setObjectName(QStringLiteral("timelineVerticalZoomOut"));
    verticalZoomInButton_->setToolTip(tr("Zoom in vertically"));
    verticalZoomOutButton_->setToolTip(tr("Zoom out vertically"));
    for (auto* button : {verticalZoomInButton_, verticalZoomOutButton_}) {
        button->setAccessibleName(button->toolTip());
        button->setAutoRaise(true);
        button->setProperty("flatIconButton", true);
        button->setCursor(Qt::PointingHandCursor);
    }
    connect(verticalZoomInButton_, &QToolButton::clicked, this,
        [this] { zoomVertically(verticalScroll() + scrollArea_->viewport()->height() / 2, 1.25); });
    connect(verticalZoomOutButton_, &QToolButton::clicked, this,
        [this] { zoomVertically(verticalScroll() + scrollArea_->viewport()->height() / 2, 0.8); });
    verticalScrollBar_ = new QScrollBar(Qt::Vertical, verticalTools_);
    verticalScrollBar_->setObjectName(QStringLiteral("timelineVerticalScroll"));
    QtControlSkin::setSemanticProperty(verticalScrollBar_, "scrollRole", QStringLiteral("canvas"));
    connect(verticalScrollBar_, &QScrollBar::valueChanged, this, [this](int value) {
        setVerticalScroll(value);
    });
    verticalLayout->addWidget(verticalZoomInButton_);
    verticalLayout->addWidget(verticalScrollBar_, 1);
    verticalLayout->addWidget(verticalZoomOutButton_);
    contentRow->addWidget(verticalTools_);
    timelineLayout->addLayout(contentRow, 1);
    connect(scrollArea_->verticalScrollBar(), &QScrollBar::valueChanged,
        this, [this] { refreshVerticalRange(); refreshTimelinePaint(); });
    connect(scrollArea_->verticalScrollBar(), &QScrollBar::rangeChanged,
        this, [this] { refreshVerticalRange(); });

    scrollRow_ = new QGridLayout;
    scrollRow_->setContentsMargins(0, 0, 0, 0);
    scrollRow_->setSpacing(0);
    scrollRow_->setColumnStretch(1, 1);
    horizontalSpacer_ = new QWidget(timelinePage_);
    horizontalSpacer_->setObjectName(QStringLiteral("timelineScrollSpacer"));
    scrollRow_->addWidget(horizontalSpacer_, 0, 0, Qt::AlignLeft);
    auto* scrollControls = new QFrame(timelinePage_);
    scrollControls->setObjectName(QStringLiteral("timelineScrollControls"));
    scrollControls->setFrameShape(QFrame::NoFrame);
    auto* scrollControlsLayout = new QHBoxLayout(scrollControls);
    scrollControlsLayout->setContentsMargins(0, 0, 0, 0);
    scrollControlsLayout->setSpacing(0);
    scrollRow_->addWidget(scrollControls, 0, 1);
    const auto zoomButton = [this, scrollControls](const QString& name, const QString& text, double factor) {
        auto* button = new QToolButton(scrollControls);
        button->setObjectName(name);
        button->setToolTip(text);
        button->setAccessibleName(text);
        button->setAutoRaise(true);
        button->setProperty("flatIconButton", true);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QToolButton::clicked, this, [this, factor] {
            zoomAroundPixel(canvas_->width() / 2, factor);
        });
        return button;
    };
    zoomInButton_ = zoomButton(QStringLiteral("timelineZoomIn"), tr("Zoom in time"), 2.0);
    zoomOutButton_ = zoomButton(QStringLiteral("timelineZoomOut"), tr("Zoom out time"), 0.5);
    horizontalScrollBar_ = new QScrollBar(Qt::Horizontal, scrollControls);
    horizontalScrollBar_->setObjectName(QStringLiteral("timelineHorizontalScroll"));
    QtControlSkin::setSemanticProperty(horizontalScrollBar_, "scrollRole", QStringLiteral("canvas"));
    scrollControlsLayout->addWidget(zoomInButton_);
    scrollControlsLayout->addWidget(horizontalScrollBar_, 1);
    scrollControlsLayout->addWidget(zoomOutButton_);
    scrollCorner_ = new QFrame(timelinePage_);
    scrollCorner_->setObjectName(QStringLiteral("timelineScrollCorner"));
    scrollCorner_->setFrameShape(QFrame::NoFrame);
    scrollRow_->addWidget(scrollCorner_, 0, 2);
    timelineLayout->addLayout(scrollRow_);
    connect(horizontalScrollBar_, &QScrollBar::valueChanged, this, [this](int value) {
        setHorizontalRatio(horizontalScrollBar_->maximum() > 0
            ? double(value) / horizontalScrollBar_->maximum() : 0.0);
    });
    laneHeaderGapEdges_ = new QFrame(timelinePage_);
    laneHeaderGapEdges_->setObjectName(QStringLiteral("timelineHeaderGapEdges"));
    laneHeaderGapEdges_->setAttribute(Qt::WA_TransparentForMouseEvents);
    laneHeaderResizeBar_ = new QFrame(timelinePage_);
    laneHeaderResizeBar_->setObjectName(QStringLiteral("timelineHeaderResizeBar"));
    laneHeaderResizeBar_->setCursor(Qt::SplitHCursor);
    laneHeaderResizeBar_->setFocusPolicy(Qt::ClickFocus);
    laneHeaderResizeBar_->setAccessibleName(tr("Resize track headers"));
    laneHeaderRulerResizeBar_ = new QFrame(timelinePage_);
    laneHeaderRulerResizeBar_->setObjectName(QStringLiteral("timelineHeaderRulerResizeBar"));
    laneHeaderRulerResizeBar_->setCursor(Qt::SplitHCursor);
    laneHeaderRulerResizeBar_->setFocusPolicy(Qt::ClickFocus);
    laneHeaderRulerResizeBar_->setAccessibleName(tr("Resize track headers"));
    laneHeaderRulerResizeBar_->setMouseTracking(true);
    laneHeaderRulerResizeBar_->installEventFilter(this);
    laneHeaderResizeLine_ = new HighlightLineOverlay(timelinePage_, Qt::Vertical);
    stack_->addWidget(timelinePage_);

    connect(themeManager_, &ThemeManager::themeChanged, this, [this] {
        applyThemeMetrics();
    });
    connect(themeManager_, &ThemeManager::appearanceChanged, this, [this] {
        refreshThemeIcons();
        refreshTimelinePaint();
    });
    connect(&FontManager::instance(), &FontManager::fontChanged,
        this, &TimelineEditorPanel::applyThemeMetrics);
    refreshStatusBar();

    auto& manager = ProjectManager::instance();
    connect(&manager, &ProjectManager::itemPropertyChanged, this, [this] {
        followOrigin();
        invalidateModelCache();
    });
    connect(&manager, &ProjectManager::itemMoved, this,
        [this] { invalidateModelCache(); });
    connect(&manager, &ProjectManager::itemCreated, this, [this](ProjectItem*) {
        invalidateModelCache();
        if (suppressSelectionPush_)
            return;
        rebuild();
    });
    connect(&manager, &ProjectManager::itemMoved, this,
            [this](ProjectItem*, ProjectItem*, ProjectItem*) { rebuild(); }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemRenamed, this,
            [this](ProjectItem*, const QString&) { refreshLaneChrome(); });
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this] { refreshLaneChrome(); }, Qt::QueuedConnection);
    connect(&manager, &ProjectManager::itemDeleted, this, [this](ProjectItem* item) {
        invalidateModelCache();
        for (const ProjectItem* current = boundItem_; current; current = current->parent())
            if (current == item) {
                clearEditor();
                return;
            }
        rebuild();
    });
    connect(&manager, &ProjectManager::projectClosed, this, [this] {
        boundItem_ = nullptr;
        lanes_.clear();
        showState(ViewKind::Empty, {});
    });
    connect(&manager, &ProjectManager::projectOpened, this, [this](ProjectData*) {
        if (boundGuid_.isNull()) return;
        const auto state = pendingRestoreState_.isEmpty() ? snapshotState() : pendingRestoreState_;
        restoreState(state);
    });
    connect(&PlatformContextService::instance(), &PlatformContextService::contextChanged,
            this, [this] { refreshLaneChrome(); });
    connect(&manager, &ProjectManager::targetPlatformsChanged,
            this, [this] { refreshLaneChrome(); });
    connect(&LanguageContextService::instance(), &LanguageContextService::languageChanged,
            this, [this](const QString&) {
                refreshLaneChrome();
            }, Qt::QueuedConnection);
    auto& assets = AssetRegistry::instance();
    connect(&assets, &AssetRegistry::assetRegistered, this, [this] { refreshLaneChrome(); });
    connect(&assets, &AssetRegistry::assetModified, this, [this] {
        canvas_->invalidateWaveforms();
        refreshLaneChrome();
    });
    connect(&assets, &AssetRegistry::assetUnregistered, this, [this] {
        canvas_->invalidateWaveforms();
        refreshLaneChrome();
    });

    applyThemeMetrics();
    FocusFilter::installRecursively(this, this);
    showState(ViewKind::Empty, {});
}

TimelineEditorPanel::~TimelineEditorPanel()
{
    cancelMarkerInteraction();
    cursorHovered_ = false;
    ToolTip::hideText();
    finishLaneResize(false);
    if (cursorValueEditor_)
        cursorValueEditor_->reject();
    endCursorDrag();
}

bool TimelineEditorPanel::acceptsItem(const ProjectItem* item)
{
    return TimelineEditing::timelineOwner(const_cast<ProjectItem*>(item));
}

ProjectItem* TimelineEditorPanel::timelineOwner(ProjectItem* item)
{
    return TimelineEditing::timelineOwner(item);
}

const ThemeMetrics::Timeline& TimelineEditorPanel::timelineMetrics() const
{
    return themeManager_->metrics().timeline;
}

int TimelineEditorPanel::laneHeaderWidth() const
{
    if (viewKind_ == ViewKind::Track) {
        const QFontMetrics metrics(FontManager::instance().getFont(FontRole::Caption));
        return std::max(metrics.horizontalAdvance(QStringLiteral("-96.00")) + themeManager_->metrics().spacingSmall,
            themeManager_->metrics().iconExtent);
    }
    const int minimum = std::max(timelineMetrics().laneHeaderMinimumWidth, laneHeaderDividerWidth());
    const int desired = laneHeaderWidth_ > 0 ? qRound(laneHeaderWidth_ * themeManager_->snapshot()->uiScale)
                                             : timelineMetrics().laneHeaderWidth;
    const int available = scrollArea_ && scrollArea_->isVisible()
        ? scrollArea_->viewport()->width() : width();
    return std::clamp(desired, minimum, std::max(minimum, available / 2));
}

int TimelineEditorPanel::laneHeaderDividerWidth() const
{
    const auto& metrics = themeManager_->metrics();
    return viewKind_ == ViewKind::Segment ? metrics.control.splitterExtent + 2 * metrics.borderWidth : 0;
}

QRect TimelineEditorPanel::laneRect(int index) const
{
    if (viewKind_ == ViewKind::Track)
        return index == 0 ? canvas_->rect() : QRect();
    const QRect header = headerColumn_->laneRect(index);
    return QRect(0, header.top(), canvas_->width(), header.height());
}

int TimelineEditorPanel::laneHeight(int index) const
{
    const auto& metrics = themeManager_->metrics();
    const TimelineLane* row = lane(index);
    if (row && row->group) {
        const int captionHeight = QFontMetrics(FontManager::instance().getFont(FontRole::Caption)).height();
        const int height = std::max(metrics.table.rowHeight,
            QFontMetrics(FontManager::instance().getFont(FontRole::Body)).height()
                + (row->condition.isEmpty() ? 0 : captionHeight) + metrics.table.cellPaddingY * 2) + metrics.borderWidth;
        return row->collapsed ? height + std::clamp(row->parts * metrics.layout.controlGap,
            metrics.table.rowHeight, metrics.timeline.laneHeight) : height;
    }
    const int collapseHeight = std::max(metrics.table.rowHeight,
        headerColumn_->fontMetrics().height() + metrics.table.cellPaddingY * 2 + metrics.borderWidth);
    const int minimum = TimelineRenderer::clipTitleHeight(metrics)
        + metrics.timeline.clipBottomInset;
    const qreal scale = themeManager_->snapshot()->uiScale;
    const int height = int(std::lround(std::min(double(QWIDGETSIZE_MAX),
        laneHeights_.value(laneGuid(index), metrics.timeline.laneHeight / scale)
            * scale * segmentVerticalZoom_)));
    return height <= std::max(minimum, collapseHeight) ? minimum : height;
}

void TimelineEditorPanel::setLaneHeight(int index, int height)
{
    if (viewKind_ != ViewKind::Segment || index < 0 || index >= laneCount())
        return;
    const auto guid = laneGuid(index);
    const double baseHeight = height > 0
        ? height / (segmentVerticalZoom_ * themeManager_->snapshot()->uiScale) : 0.0;
    if (laneHeights_.value(guid) == baseHeight)
        return;
    if (height == 0)
        laneHeights_.remove(guid);
    else
        laneHeights_.insert(guid, baseHeight);
    syncLaneGeometry();
    refreshTimelinePaint();
}

int TimelineEditorPanel::headerSelectedLane() const
{
    return canvas_ ? canvas_->selectedLaneIndex() : -1;
}

void TimelineEditorPanel::setLaneHeaderWidth(int width)
{
    const qreal clamped = std::max(timelineMetrics().laneHeaderMinimumWidth, width)
        / themeManager_->snapshot()->uiScale;
    if (laneHeaderWidth_ == clamped)
        return;
    laneHeaderWidth_ = clamped;
    applyLaneHeaderWidth();
}

void TimelineEditorPanel::resetLaneHeaderWidth()
{
    if (laneHeaderWidth_ == 0)
        return;
    laneHeaderWidth_ = 0;
    applyLaneHeaderWidth();
}

void TimelineEditorPanel::setLaneHeaderResizeHighlighted(bool highlighted)
{
    laneHeaderResizeLine_->setVisible(highlighted);
    if (highlighted)
        laneHeaderResizeLine_->raise();
}

void TimelineEditorPanel::applyLaneHeaderWidth()
{
    const int width = laneHeaderWidth();
    const int divider = laneHeaderDividerWidth();
    if (headerColumn_) {
        headerColumn_->setFixedWidth(width - divider);
        laneHost_->layout()->setSpacing(divider);
    }
    if (horizontalSpacer_) {
        horizontalSpacer_->setFixedWidth(width - divider);
        scrollRow_->setColumnMinimumWidth(0, width);
    }
    if (ruler_) {
        ruler_->refresh();
        const int margin = (ruler_->timeRulerHeight() - addTrackButton_->height()) / 2;
        addTrackButton_->move(themeManager_->metrics().spacingXSmall, margin);
    }
    if (laneHeaderResizeBar_ && ruler_) {
        const QRect contents = timelinePage_->contentsRect();
        const int resizeTop = ruler_->y() + ruler_->height();
        const int border = themeManager_->metrics().borderWidth;
        const int dividerLeft = contents.left() + width - divider;
        const int gapLeft = dividerLeft + border;
        const int gap = std::max(0, divider - 2 * border);
        laneHeaderGapEdges_->setGeometry(dividerLeft, resizeTop, divider, contents.bottom() - resizeTop + 1);
        laneHeaderGapEdges_->raise();
        if (gap > 0) {
            const QRect gapColumn(gapLeft, 0, gap, timelinePage_->height());
            const QRegion frame = QRegion(timelinePage_->rect()) - contents;
            timelinePage_->setMask(QRegion(timelinePage_->rect()) - (frame & gapColumn));
        } else {
            timelinePage_->clearMask();
        }
        laneHeaderResizeBar_->setGeometry(gapLeft, resizeTop, gap, contents.bottom() - resizeTop + 1);
        laneHeaderResizeBar_->raise();
        laneHeaderRulerResizeBar_->setGeometry(gapLeft, ruler_->y(), gap, ruler_->height());
        laneHeaderRulerResizeBar_->raise();
        const int inset = std::max(0, gap - border) / 2;
        laneHeaderResizeLine_->setGeometry(gapLeft + inset, ruler_->y(), gap - 2 * inset, contents.bottom() - ruler_->y() + 1);
        laneHeaderResizeLine_->raise();
    }
    refreshHorizontalRange();
    refreshTimelinePaint();
}

void TimelineEditorPanel::refreshLaneSelectionChrome()
{
    for (auto* row : findChildren<QWidget*>(QStringLiteral("timelineLane")))
        QtControlSkin::setSemanticProperty(row, "selected",
            selectedLanes_.contains(laneGuid(headerColumn_->laneIndexOf(row))));
    if (headerColumn_)
        headerColumn_->update();
}

void TimelineEditorPanel::applyThemeMetrics()
{
    const auto& metrics = themeManager_->metrics();
    applyPresentation();
    breadcrumbLayout_->setSpacing(metrics.layout.controlGap);
    toolbar_->setFixedHeight(std::max(metrics.timeline.rulerHeight, toolbar_->layout()->sizeHint().height()));
    const int extent = horizontalScrollBar_->sizeHint().height();
    for (auto* button : {zoomInButton_, zoomOutButton_,
                         verticalZoomInButton_, verticalZoomOutButton_}) {
        button->setFixedSize(extent, extent);
        button->setIconSize(QSize(extent, extent));
    }
    const int addExtent = metrics.iconExtent;
    addTrackButton_->setFixedSize(addExtent, addExtent);
    addTrackButton_->setIconSize(QSize(addExtent, addExtent));
    refreshThemeIcons();
    verticalTools_->setFixedWidth(extent + metrics.borderWidth);
    scrollCorner_->setFixedWidth(verticalTools_->width());
    headerColumn_->refreshRows();
    applyLaneHeaderWidth();
    syncLaneGeometry();
    if (laneResizeDrag_) {
        laneResizeDrag_->height = laneRect(laneResizeDrag_->lane).height();
        laneResizeDrag_->pointerY = QCursor::pos().y();
    }
    if (headerResizeDrag_) {
        headerResizeDrag_->width = laneHeaderWidth();
        headerResizeDrag_->pointerX = QCursor::pos().x();
    }
    refreshHorizontalRange();
    refreshTimelinePaint();
}

void TimelineEditorPanel::refreshThemeIcons()
{
    const ThemeAssetVariant addVariant{addTrackButton_->iconSize(), devicePixelRatioF(), 0,
        themeManager_->colors().textPrimary};
    addTrackButton_->setIcon(themeManager_->resolveIcon(
        QString::fromLatin1(ThemeAssetIds::TableAdd), addVariant).icon);
    const ThemeAssetVariant zoomVariant{zoomInButton_->iconSize(), devicePixelRatioF(), 0,
        themeManager_->colors().textPrimary};
    zoomInButton_->setIcon(themeManager_->resolveIcon(
        QString::fromLatin1(ThemeAssetIds::TableAdd), zoomVariant).icon);
    zoomOutButton_->setIcon(themeManager_->resolveIcon(
        QString::fromLatin1(ThemeAssetIds::TableRemove), zoomVariant).icon);
    verticalZoomInButton_->setIcon(zoomInButton_->icon());
    verticalZoomOutButton_->setIcon(zoomOutButton_->icon());
    headerColumn_->refreshTexts();
}

void TimelineEditorPanel::applyPresentation()
{
    const int margin = themeManager_->metrics().spacingSmall;
    layout()->setContentsMargins(margin, margin, margin, margin);
    QtControlSkin::setSemanticProperty(horizontalSpacer_, "amplitudeRuler", viewKind_ == ViewKind::Track);
    laneHeaderResizeBar_->setVisible(viewKind_ == ViewKind::Segment);
    laneHeaderGapEdges_->setVisible(viewKind_ == ViewKind::Segment);
    laneHeaderRulerResizeBar_->setVisible(viewKind_ == ViewKind::Segment);
    verticalTools_->setVisible(viewKind_ == ViewKind::Segment);
    scrollCorner_->setVisible(viewKind_ == ViewKind::Segment);
    scrollArea_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
}

void TimelineEditorPanel::setPinned(bool pinned)
{
    if (pinned_ == pinned)
        return;
    pinned_ = pinned;
    emit pinToggled(pinned_);
}

QString TimelineEditorPanel::stateText() const
{
    return stateLabel_->text();
}

const TimelineLane* TimelineEditorPanel::lane(int index) const
{
    return index >= 0 && index < laneCount() ? &lanes_[index] : nullptr;
}

bool TimelineEditorPanel::isTrackLane(int index) const
{
    const TimelineLane* row = lane(index);
    return row && !row->group;
}

int TimelineEditorPanel::laneIndex(const QUuid& guid) const
{
    const auto row = std::find_if(lanes_.begin(), lanes_.end(),
        [&guid](const TimelineLane& candidate) { return candidate.guid == guid; });
    return row == lanes_.end() ? -1 : static_cast<int>(row - lanes_.begin());
}

QUuid TimelineEditorPanel::laneGuid(int index) const
{
    const TimelineLane* row = lane(index);
    return row ? row->guid : QUuid();
}

QString TimelineEditorPanel::laneName(int index) const
{
    const TimelineLane* row = lane(index);
    return row ? row->name : QString();
}

int TimelineEditorPanel::clipCount(int laneIndex) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    return timeline ? static_cast<int>(timeline->clips.items.size()) : 0;
}

QUuid TimelineEditorPanel::clipGuid(int laneIndex, int clipIndex) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    return timeline && clipIndex >= 0 && clipIndex < static_cast<int>(timeline->clips.items.size())
        ? timeline->clips.items[clipIndex].clipGuid : QUuid();
}

QUuid TimelineEditorPanel::clipTargetGuid(int laneIndex, int clipIndex) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    return timeline && clipIndex >= 0 && clipIndex < static_cast<int>(timeline->clips.items.size())
        ? timeline->clips.items[clipIndex].targetGuid : QUuid();
}

ProjectItem* TimelineEditorPanel::clipTarget(int laneIndex, int clipIndex) const
{
    const QUuid guid = clipTargetGuid(laneIndex, clipIndex);
    const auto found = clipTargets_.constFind(guid);
    if (found != clipTargets_.cend())
        return *found;
    auto* item = ProjectManager::instance().findItemByGuid(guid);
    clipTargets_.insert(guid, item);
    return item;
}

int64_t TimelineEditorPanel::clipStart(int laneIndex, int clipIndex) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    return timeline && clipIndex >= 0 && clipIndex < static_cast<int>(timeline->clips.items.size())
        ? timeline->clips.items[clipIndex].start : 0;
}

int64_t TimelineEditorPanel::clipDuration(int laneIndex, int clipIndex) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    return timeline && clipIndex >= 0 && clipIndex < static_cast<int>(timeline->clips.items.size())
        ? timeline->clips.items[clipIndex].duration : 0;
}

std::optional<int64_t> TimelineEditorPanel::clipSourceDuration(int laneIndex, int clipIndex) const
{
    QSet<QUuid> visiting;
    const auto source = sourceSpan(clipTarget(laneIndex, clipIndex), visiting);
    if (!source) return std::nullopt;
    const auto duration = TimelineCoordinates::fromNanoseconds(*source, effectiveTimeSpec(laneIndex));
    return duration && duration.value > 0 ? std::optional<int64_t>(duration.value) : std::nullopt;
}

QSet<QUuid> TimelineEditorPanel::selectedClipGuids() const
{
    return canvas_ ? canvas_->selectedClipGuids() : QSet<QUuid>();
}

QUuid TimelineEditorPanel::selectedClipAnchor() const
{
    return canvas_ ? canvas_->selectedClipAnchor() : QUuid();
}

int TimelineEditorPanel::findLaneOfClip(const QUuid& guid) const
{
    if (guid.isNull())
        return -1;
    for (int index = 0; index < laneCount(); ++index) {
        if (findClipIndex(index, guid) >= 0)
            return index;
    }
    return -1;
}

int TimelineEditorPanel::findClipIndex(int laneIndex, const QUuid& guid) const
{
    if (guid.isNull())
        return -1;
    const int count = clipCount(laneIndex);
    for (int index = 0; index < count; ++index) {
        if (clipGuid(laneIndex, index) == guid)
            return index;
    }
    return -1;
}

int TimelineEditorPanel::minimumZoomPercent()
{
    return 100;
}

double TimelineEditorPanel::minimumSpan() const
{
    return timelineDomain() == TimelineDomain::Musical ? 1.0 : kMinimumViewNanoseconds;
}

double TimelineEditorPanel::maximumZoomPercent() const
{
    return NanosecondPosition{viewOriginCoordinate()}.distanceTo(contentEndCoordinate()) / minimumSpan() * 100.0;
}

double TimelineEditorPanel::horizontalScrollMaximum() const
{
    return std::max(0.0, (canvas_->width() - 1) * (zoomPercent_ / 100.0 - 1.0));
}

double TimelineEditorPanel::shownSpan() const
{
    if (heldSpan_)
        return *heldSpan_;
    const double total = NanosecondPosition{viewRange_.start}.distanceTo(viewRange_.end);
    return zoomPercent_ >= total / minimumSpan() * 100.0 ? minimumSpan() : total / (zoomPercent_ / 100.0);
}

double TimelineEditorPanel::viewSpan() const
{
    viewRange();
    return shownSpan();
}

NanosecondPosition TimelineEditorPanel::positionAtPixel(double pixel) const
{
    const int width = std::max(1, canvas_->width() - 1);
    if (zoomPercent_ <= 100.0 && pixel > width / 2.0)
        return NanosecondPosition{contentEndCoordinate()}.shifted((pixel - width) * viewSpan() / width);
    return viewStart_.shifted(pixel * viewSpan() / width);
}

double TimelineEditorPanel::horizontalRatio() const
{
    const int64_t origin = viewOriginCoordinate();
    const double maximum = NanosecondPosition{origin}.distanceTo(contentEndCoordinate()) - viewSpan();
    return maximum > 0.0 ? std::clamp(-viewStart_.distanceTo(origin) / maximum, 0.0, 1.0) : 0.0;
}

void TimelineEditorPanel::setHorizontalRatio(double ratio)
{
    const NanosecondPosition origin{viewOriginCoordinate()};
    const NanosecondPosition end{contentEndCoordinate()};
    const double maximum = std::max(0.0, origin.distanceTo(end.nanoseconds) - viewSpan());
    ratio = std::clamp(ratio, 0.0, 1.0);
    setViewStart(ratio <= 0.5 ? origin.shifted(ratio * maximum)
        : end.shifted(-viewSpan()).shifted(-(1.0 - ratio) * maximum));
}

void TimelineEditorPanel::setViewStart(NanosecondPosition position)
{
    const int64_t origin = viewOriginCoordinate();
    const NanosecondPosition latest = zoomPercent_ <= 100.0
        ? NanosecondPosition{origin} : NanosecondPosition{contentEndCoordinate()}.shifted(-viewSpan());
    if (position.nanoseconds > latest.nanoseconds
        || (position.nanoseconds == latest.nanoseconds && position.fraction > latest.fraction))
        position = latest;
    if (position.nanoseconds < origin)
        position = {origin};
    viewStart_ = position;
    const QSignalBlocker blocker(horizontalScrollBar_);
    horizontalScrollBar_->setValue(int(std::lround(
        horizontalRatio() * horizontalScrollBar_->maximum())));
    refreshTimelinePaint();
}

double TimelineEditorPanel::zoomPercent() const
{
    return zoomPercent_;
}

int TimelineEditorPanel::pixelOrigin() const
{
    return 0;
}

int TimelineEditorPanel::timelineViewportWidth() const
{
    return canvas_ ? canvas_->width() : 0;
}

double TimelineEditorPanel::pixelsPerUnit() const
{
    return std::max(1, canvas_->width() - 1) * double(timelineCoordinateUnit(effectiveTimeSpec(0))) / viewSpan();
}

double TimelineEditorPanel::horizontalScroll() const
{
    return std::round(-viewStart_.distanceTo(viewOriginCoordinate())
        / viewSpan() * std::max(1, canvas_->width() - 1));
}

TimeAxisTicks TimelineEditorPanel::timeTicks() const
{
    return hasMeasureBeatsPrimaryAxis() ? axes().measures.ticks : axes().seconds.ticks;
}

TimeAxisTicks TimelineEditorPanel::secondaryTicks() const
{
    if (!hasSecondaryAxis()) return {};
    return hasMeasureBeatsPrimaryAxis() ? axes().seconds.ticks : axes().measures.ticks;
}

TimelineEditorPanel::AxisMode TimelineEditorPanel::axisMode() const
{
    return timelineDomain() == TimelineDomain::Musical ? axisMode_ : AxisMode::Seconds;
}

void TimelineEditorPanel::setAxisMode(AxisMode mode)
{
    if (axisMode_ == mode || (mode != AxisMode::Seconds && timelineDomain() != TimelineDomain::Musical))
        return;
    axisMode_ = mode;
    refreshTimelinePaint();
    refreshStatusBar();
}

bool TimelineEditorPanel::hasMeasureBeatsPrimaryAxis() const
{
    const auto mode = axisMode();
    return mode == AxisMode::MeasureBeats || mode == AxisMode::MeasureBeatsWithSeconds;
}

bool TimelineEditorPanel::hasSecondaryAxis() const
{
    const auto mode = axisMode();
    return mode == AxisMode::SecondsWithMeasureBeats || mode == AxisMode::MeasureBeatsWithSeconds;
}

int64_t TimelineEditorPanel::previewedOrigin() const
{
    return markerDrag_ && markerKind(markerIndex(markerDrag_->guid)) == MarkerKind::Entry
        ? markerDrag_->previewPosition : 0;
}

const TimelineAxes& TimelineEditorPanel::axes() const
{
    const NanosecondPosition start{viewStart_.nanoseconds - previewedOrigin(), viewStart_.fraction};
    const double span = viewSpan();
    const int width = canvas_->width();
    const bool timePrimary = !hasMeasureBeatsPrimaryAxis();
    const QFontMetrics secondsFont(FontManager::instance().getFont(
        timePrimary ? FontRole::Body : FontRole::Caption), canvas_);
    const QFontMetrics measuresFont(FontManager::instance().getFont(
        timePrimary ? FontRole::Caption : FontRole::Body), canvas_);
    const auto time = effectiveTimeSpec(0);
    const auto& spacing = timelineMetrics();
    if (!axesCache_ || axesCache_->start.nanoseconds != start.nanoseconds
        || axesCache_->start.fraction != start.fraction
        || axesCache_->span != span || axesCache_->width != width
        || axesCache_->secondsFont != secondsFont || axesCache_->measuresFont != measuresFont
        || axesCache_->time != time || axesCache_->labelSpacing != spacing.minLabelSpacing
        || axesCache_->tickSpacing != spacing.minTickSpacing)
        axesCache_ = AxesCache{start, span, width, secondsFont, measuresFont, time,
            spacing.minLabelSpacing, spacing.minTickSpacing,
            buildTimelineAxes(time, start, span, width, secondsFont, measuresFont, spacing)};
    return axesCache_->axes;
}

void TimelineEditorPanel::resetView()
{
    cursorHovered_ = false;
    ToolTip::hideText();
    finishLaneResize(true);
    ruler_->markerLane()->cancelInteraction();
    laneHeights_.clear();
    collapsedGroups_.clear();
    releaseHeldView();
    const auto* timeline = bounds();
    followedOrigin_ = timeline ? timeline->originShift : 0;
    if (cursorValueEditor_) cursorValueEditor_->reject();
    endCursorDrag();
    editCursor_ = 0;
    playhead_.reset();
    zoomPercent_ = 100.0;
    viewStart_ = {viewOriginCoordinate()};
    pendingHorizontalRatio_.reset();
    segmentVerticalZoom_ = 1.0;
    selectedLaneGuid_ = QUuid();
    selectedLanes_.clear();
    laneAnchor_ = QUuid();
    scrollArea_->verticalScrollBar()->setValue(0);
}

void TimelineEditorPanel::followOrigin()
{
    const auto* timeline = bounds();
    const int64_t moved = timeline ? timeline->originShift - followedOrigin_ : 0;
    if (moved == 0) return;
    const double span = shownSpan();
    followedOrigin_ += moved;
    viewStart_.nanoseconds -= moved;
    editCursor_ -= moved;
    if (playhead_) *playhead_ -= moved;
    if (cursorDrag_) cursorDrag_->originalCoordinate -= moved;
    endMarkerDrag(true);
    canvas_->cancelClipDrag();
    heldView_ = TimelineSpan{viewStart_.nanoseconds, viewStart_.shifted(span).rounded()};
    viewRangeValid_ = false;
    zoomPercent_ = NanosecondPosition{viewOriginCoordinate()}.distanceTo(contentEndCoordinate()) / span * 100.0;
    heldSpan_ = span;
}

QVariantMap TimelineEditorPanel::snapshotState() const
{
    QVariantMap state{
        {QStringLiteral("itemGuid"), boundGuid_.toString(QUuid::WithoutBraces)},
        {QStringLiteral("zoom"), zoomPercent()},
        {QStringLiteral("axisMode"), QString::fromLatin1(
            QMetaEnum::fromType<AxisMode>().valueToKey(static_cast<int>(axisMode_)))},
        {QStringLiteral("cursor"), QString::number(editCursor_)},
        {QStringLiteral("laneHeaderWidth"), laneHeaderWidth_},
        {QStringLiteral("selectedLaneGuid"), selectedLaneGuid_.toString(QUuid::WithoutBraces)},
        {QStringLiteral("verticalScroll"), scrollArea_->verticalScrollBar()->value()},
        {QStringLiteral("segmentVerticalZoom"), segmentVerticalZoom_},
        {QStringLiteral("timelineViewport"), QVariantMap{
            {QStringLiteral("startCoordinate"), QString::number(viewStart_.nanoseconds)},
            {QStringLiteral("startFraction"), viewStart_.fraction}}}
    };
    QVariantList selected;
    QVariantList collapsed;
    QVariantMap heights;
    for (auto it = laneHeights_.cbegin(); it != laneHeights_.cend(); ++it)
        heights.insert(it.key().toString(QUuid::WithoutBraces), it.value());
    state.insert(QStringLiteral("laneHeights"), heights);
    for (const auto& guid : collapsedGroups_) collapsed.append(guid.toString(QUuid::WithoutBraces));
    state.insert(QStringLiteral("collapsedGroups"), collapsed);
    for (const auto& guid : selectedClipGuids()) selected.append(guid.toString(QUuid::WithoutBraces));
    state.insert(QStringLiteral("selectedClips"), selected);
    state.insert(QStringLiteral("selectionAnchor"), selectedClipAnchor().toString(QUuid::WithoutBraces));
    QVariantList frames;
    for (const DrillFrame& frame : drillPath_) {
        frames.append(QVariantMap{
            {QStringLiteral("timelineGuid"), frame.timelineGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("ownerTrackGuid"), frame.ownerTrackGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("clipGuid"), frame.clipGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("targetGuid"), frame.targetGuid.toString(QUuid::WithoutBraces)},
            {QStringLiteral("viewport"), frame.viewport}
        });
    }
    if (!frames.isEmpty()) state.insert(QStringLiteral("drillFrames"), frames);
    return state;
}

void TimelineEditorPanel::bindItem(ProjectItem* item)
{
    if (suppressSelectionPush_) return;
    ProjectItem* owner = timelineOwner(item);
    if (!owner) {
        clearEditor();
        return;
    }
    bindOwner(owner, item->guid());
}

void TimelineEditorPanel::bindOwner(ProjectItem* owner, const QUuid& part)
{
    pendingRestoreState_.clear();
    if (boundItem_ != owner || boundGuid_ != owner->guid()) {
        drillPath_.clear();
        selectedMarkerGuid_ = QUuid();
        canvas_->restoreSelectedClips({}, {});
        boundItem_ = owner;
        boundGuid_ = owner->guid();
        lanes_.clear();
        resetView();
        rebuild();
    }
    selectLane(part);
}

void TimelineEditorPanel::bindGuid(const QUuid& guid)
{
    pendingRestoreState_.clear();
    if (auto* item = ProjectManager::instance().findItemByGuid(guid)) {
        bindItem(item);
        return;
    }
    clearEditor();
    boundGuid_ = guid;
    if (!guid.isNull())
        showState(ViewKind::Empty, {});
}

void TimelineEditorPanel::clearEditor()
{
    finishLaneResize(true);
    laneHeights_.clear();
    collapsedGroups_.clear();
    drillPath_.clear();
    selectedMarkerGuid_ = QUuid();
    if (canvas_)
        canvas_->restoreSelectedClips({}, QUuid());
    boundGuid_ = QUuid();
    boundItem_ = nullptr;
    selectedLaneGuid_ = QUuid();
    selectedLanes_.clear();
    laneAnchor_ = QUuid();
    pendingRestoreState_.clear();
    lanes_.clear();
    showState(ViewKind::Empty, {});
}

void TimelineEditorPanel::setZoomPercent(double percent)
{
    if (!std::isfinite(percent)) return;
    const bool released = percent <= 100.0 && heldView_;
    if (released) releaseHeldView();
    const double clamped = std::clamp(percent, 100.0, maximumZoomPercent());
    if (zoomPercent_ == clamped && !released) return;
    const double ratio = horizontalRatio();
    zoomPercent_ = clamped;
    heldSpan_.reset();
    setHorizontalRatio(ratio);
    refreshHorizontalRange();
    refreshTimelinePaint();
    refreshStatusBar();
}

void TimelineEditorPanel::releaseHeldView()
{
    heldView_.reset();
    heldSpan_.reset();
    viewRangeValid_ = false;
}

void TimelineEditorPanel::setHorizontalScroll(double value)
{
    const double maximum = horizontalScrollMaximum();
    setHorizontalRatio(maximum > 0.0 ? value / maximum : 0.0);
}

void TimelineEditorPanel::panHorizontally(double pixels)
{
    setViewStart(viewStart_.shifted(pixels * viewSpan()
        / std::max(1, canvas_->width() - 1)));
}

void TimelineEditorPanel::scrollTracks(QWheelEvent* event)
{
    auto* viewport = scrollArea_->viewport();
    QWheelEvent wheel(viewport->mapFromGlobal(event->globalPosition()), event->globalPosition(),
        event->pixelDelta(), event->angleDelta(), event->buttons(), event->modifiers(),
        event->phase(), event->inverted(), event->source(), event->pointingDevice());
    QCoreApplication::sendEvent(viewport, &wheel);
    event->setAccepted(wheel.isAccepted());
}

QRect TimelineEditorPanel::trackWaveformRect() const
{
    const auto& metrics = themeManager_->metrics();
    const int top = TimelineRenderer::clipTitleHeight(metrics);
    return QRect(0, top, canvas_->width(),
                 std::max(0, canvas_->height() - top - metrics.timeline.clipBottomInset));
}

int TimelineEditorPanel::verticalScroll() const
{
    return scrollArea_->verticalScrollBar()->value();
}

void TimelineEditorPanel::setVerticalScroll(int value)
{
    scrollArea_->verticalScrollBar()->setValue(value);
}

void TimelineEditorPanel::setAmplitudeExponent(double exponent)
{
    amplitudeExponent_ = std::clamp(exponent, 0.0, 1.0);
    refreshTimelinePaint();
}

void TimelineEditorPanel::zoomVertically(int canvasY, double factor)
{
    if (viewKind_ != ViewKind::Segment || lanes_.empty()
        || !std::isfinite(factor) || factor <= 0.0)
        return;
    finishLaneResize(true);
    const int scroll = verticalScroll();
    const int anchor = std::clamp(canvasY - scroll, 0, scrollArea_->viewport()->height());
    int anchorLane = laneCount() - 1;
    for (int index = 0; index < laneCount(); ++index) {
        if (laneRect(index).bottom() >= scroll + anchor) {
            anchorLane = index;
            break;
        }
    }
    const QRect area = laneRect(anchorLane);
    const double fraction = area.height() > 0
        ? std::clamp(double(scroll + anchor - area.top()) / area.height(), 0.0, 1.0) : 0.0;
    const double zoom = std::clamp(segmentVerticalZoom_ * factor, minimumVerticalZoom(), 32.0);
    if (zoom == segmentVerticalZoom_) return;
    segmentVerticalZoom_ = zoom;
    syncLaneGeometry();
    const QRect scaled = laneRect(anchorLane);
    setVerticalScroll(int(std::lround(scaled.top() + scaled.height() * fraction)) - anchor);
    refreshVerticalRange();
    refreshTimelinePaint();
}

double TimelineEditorPanel::minimumVerticalZoom() const
{
    const auto& metrics = themeManager_->metrics();
    const int minimum = TimelineRenderer::clipTitleHeight(metrics)
        + metrics.timeline.clipBottomInset;
    const int collapse = std::max({minimum, metrics.table.rowHeight,
        headerColumn_->fontMetrics().height() + metrics.table.cellPaddingY * 2 + metrics.borderWidth});
    const qreal scale = themeManager_->snapshot()->uiScale;
    double largest = 0.0;
    for (const TimelineLane& row : lanes_)
        if (!row.group)
            largest = std::max(largest,
                laneHeights_.value(row.guid, metrics.timeline.laneHeight / scale) * scale);
    return largest > 0.0 ? std::min(1.0, collapse / largest) : 1.0;
}

void TimelineEditorPanel::refreshVerticalRange()
{
    auto* scroll = scrollArea_->verticalScrollBar();
    const QSignalBlocker blocker(verticalScrollBar_);
    verticalScrollBar_->setRange(scroll->minimum(), scroll->maximum());
    verticalScrollBar_->setPageStep(scroll->pageStep());
    verticalScrollBar_->setSingleStep(scroll->singleStep());
    verticalScrollBar_->setValue(scroll->value());
    verticalScrollBar_->setEnabled(scroll->maximum() > scroll->minimum());
    const bool enabled = viewKind_ == ViewKind::Segment && !lanes_.empty();
    verticalZoomInButton_->setEnabled(enabled && segmentVerticalZoom_ < 32.0);
    verticalZoomOutButton_->setEnabled(enabled && segmentVerticalZoom_ > minimumVerticalZoom());
}

void TimelineEditorPanel::setEditCursorVisible(bool visible)
{
    if (editCursorVisible_ == visible)
        return;
    editCursorVisible_ = visible;
    if (!visible) {
        cursorHovered_ = false;
        ToolTip::hideText();
        endCursorDrag(true);
        if (cursorValueEditor_)
            cursorValueEditor_->reject();
        if (auto* menu = findChild<QMenu*>(QStringLiteral("timelineCursorContextMenu")))
            menu->close();
    }
    refreshTimelinePaint();
}

void TimelineEditorPanel::setEditCursor(int64_t coordinate, bool disableSnap)
{
    editCursor_ = std::max(viewOriginCoordinate(), snapCoordinate(0, coordinate, disableSnap));
    refreshTimelinePaint();
    refreshStatusBar();
}

bool TimelineEditorPanel::hitsEditCursor(int viewportX) const
{
    if (!isEditCursorVisible())
        return false;
    const int x = viewportPixelAtCoordinate(0, editCursor_);
    return x >= 0 && x < timelineViewportWidth() && std::abs(viewportX - x) <= 5;
}

void TimelineEditorPanel::setCursorHovered(bool hovered)
{
    hovered = hovered && isEditCursorVisible();
    if (cursorHovered_ == hovered)
        return;
    cursorHovered_ = hovered;
    if (!hovered)
        ToolTip::hideText();
    ruler_->update();
    ruler_->markerLane()->update();
    canvas_->update();
}

QString TimelineEditorPanel::cursorTooltip() const
{
    const auto spec = effectiveTimeSpec(0);
    const auto time = TimelineCoordinates::toNanoseconds(editCursor_, spec);
    QString text = tr("Cursor\nTime: %1").arg(time
        ? formatTimeMinutesSecondsMilliseconds(time.value) : tr("Unknown"));
    if (spec.domain == TimelineDomain::Musical)
        text += tr("\nClock: %1").arg(TimelineSemantics::formatReadableCoordinate(editCursor_, spec));
    return text;
}

void TimelineEditorPanel::beginCursorDrag(int canvasX, bool disableSnap, bool locate)
{
    if (!isEditCursorVisible())
        return;
    ToolTip::hideText();
    cursorEdgeScroll_->stop();
    const int offset = locate ? 0 : canvasX - viewportPixelAtCoordinate(0, editCursor_);
    cursorDrag_ = CursorDrag{canvasX, offset, disableSnap, false, editCursor_};
    if (locate)
        applyCursorDrag();
    else
        refreshTimelinePaint();
}

void TimelineEditorPanel::updateCursorDrag(int canvasX, bool disableSnap)
{
    if (!cursorDrag_)
        return;
    cursorDrag_->moved = cursorDrag_->moved || canvasX != cursorDrag_->pointerX;
    cursorDrag_->pointerX = canvasX;
    cursorDrag_->disableSnap = disableSnap;
    if (cursorDrag_->moved)
        applyCursorDrag();
}

int TimelineEditorPanel::edgeScrollStep(int viewportX) const
{
    const int width = std::max(1, timelineViewportWidth());
    const int outside = viewportX < 0 ? viewportX : viewportX >= width ? viewportX - width + 1 : 0;
    const bool available = outside < 0 ? viewStart_.distanceTo(viewOriginCoordinate()) < 0.0
        : outside > 0 && viewStart_.distanceTo(contentEndCoordinate()) > viewSpan();
    const int limit = std::max(1, width * 8 / 100);
    return available ? std::clamp(outside, -limit, limit) : 0;
}

void TimelineEditorPanel::applyCursorDrag()
{
    const int intendedX = cursorDrag_->pointerX - cursorDrag_->grabOffset;
    const int x = std::clamp(intendedX, 0, std::max(1, timelineViewportWidth()) - 1);
    const int64_t coordinate = snapCoordinate(0,
        coordinateAtViewportPixel(0, x), cursorDrag_->disableSnap);
    setEditCursor(std::clamp(coordinate, viewOriginCoordinate(), contentEndCoordinate()), true);
    if (edgeScrollStep(intendedX) == 0)
        cursorEdgeScroll_->stop();
    else if (!cursorEdgeScroll_->isActive())
        cursorEdgeScroll_->start();
}

void TimelineEditorPanel::scrollCursorDrag()
{
    panHorizontally(edgeScrollStep(cursorDrag_->pointerX - cursorDrag_->grabOffset));
    applyCursorDrag();
}

void TimelineEditorPanel::endCursorDrag(bool cancel)
{
    if (!cursorDrag_)
        return;
    const int64_t original = cursorDrag_->originalCoordinate;
    cursorEdgeScroll_->stop();
    cursorDrag_.reset();
    cursorHovered_ = false;
    emit cursorDragFinished();
    if (cancel)
        setEditCursor(original, true);
    else
        refreshTimelinePaint();
}

void TimelineEditorPanel::setPlayhead(std::optional<int64_t> coordinate)
{
    playhead_ = coordinate;
    refreshTimelinePaint();
}

void TimelineEditorPanel::editCursorValue()
{
    if (!isEditCursorVisible())
        return;
    endCursorDrag(true);
    if (cursorValueEditor_)
        cursorValueEditor_->reject();
    ToolTip::hideText();
    const int64_t initial = editCursor_;
    const QUuid owner = boundGuid_;
    auto* dialog = new QDialog(this, Qt::Popup);
    QtControlSkin::setSemanticProperty(dialog, "surfaceRole", QStringLiteral("popup"));
    cursorValueEditor_ = dialog;
    dialog->setObjectName(QStringLiteral("timelineCursorValueEditor"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QHBoxLayout(dialog);
    ThemeLayout::margins(layout, ThemeLayout::Space::Panel, *themeManager_);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section, *themeManager_);
    auto* label = new QLabel(tr("Cursor"), dialog);
    label->setProperty("textRole", QStringLiteral("formLabel"));
    layout->addWidget(label);
    auto* spin = new DecimalSpinBox(dialog);
    spin->setObjectName(QStringLiteral("timelineCursorValueInput"));
    spin->setKeyboardTracking(false);
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setDecimals(9);
    const bool musical = timelineDomain() == TimelineDomain::Musical;
    const double divisor = musical ? TimelineCoordinates::kPpq : TimelineCoordinates::kNanosecondsPerSecond;
    spin->setRange(double(viewOriginCoordinate()) / divisor,
        double(std::max(initial, contentEndCoordinate())) / divisor);
    spin->setSingleStep(musical ? 1.0 / TimelineCoordinates::kPpq : 0.001);
    spin->setSuffix(musical ? tr(" beats") : QStringLiteral(" s"));
    spin->setValue(double(initial) / divisor);
    const double initialValue = spin->value();
    ThemeManager::instance().bindMetrics(spin, [spin](const ThemeMetrics& metrics) {
        spin->setMinimumWidth(metrics.popup.minimumWidth);
    });
    layout->addWidget(spin);
    for (int key : {Qt::Key_Return, Qt::Key_Enter}) {
        auto* shortcut = new QShortcut(QKeySequence(key), dialog);
        connect(shortcut, &QShortcut::activated, dialog, [dialog, spin] {
            spin->interpretText();
            dialog->accept();
        });
    }
    connect(dialog, &QDialog::accepted, this, [this, owner, initial, initialValue, spin, musical] {
        if (!hasTimeline() || boundGuid_ != owner
            || editCursor_ != initial || spin->value() == initialValue)
            return;
        const auto coordinate = musical ? TimelineCoordinates::beatsToTicks(spin->value())
            : TimelineCoordinates::fromSeconds(spin->value(), {});
        if (coordinate)
            setEditCursor(std::clamp(coordinate.value, viewOriginCoordinate(), contentEndCoordinate()), true);
    });
    connect(dialog, &QDialog::finished, this, [this] { cursorValueEditor_.clear(); });
    dialog->adjustSize();
    const QRect axis = ruler_->timeAxisRect();
    const int x = axis.left() + std::clamp(viewportPixelAtCoordinate(0, initial), 0, axis.width() - 1);
    const QPoint anchor = ruler_->mapToGlobal(QPoint(x, axis.top()));
    QPoint position(anchor.x() - dialog->width() / 2, anchor.y() - dialog->height() - 6);
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const QRect available = screen->availableGeometry();
        position.setX(std::clamp(position.x(), available.left(),
            std::max(available.left(), available.right() - dialog->width() + 1)));
        position.setY(std::max(available.top(), position.y()));
    }
    dialog->move(position);
    dialog->show();
    spin->setFocus();
    spin->selectAll();
}

void TimelineEditorPanel::showCursorContextMenu(const QPoint& position)
{
    if (!isEditCursorVisible())
        return;
    endCursorDrag(true);
    if (cursorValueEditor_)
        cursorValueEditor_->reject();
    ToolTip::hideText();
    const QUuid owner = boundGuid_;
    auto* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("timelineCursorContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    auto* enter = menu->addAction(tr("Enter Value..."), this, [this, owner] {
        if (boundGuid_ == owner)
            editCursorValue();
    });
    enter->setObjectName(QStringLiteral("timelineCursorEnterValue"));
    menu->popup(position);
}

void TimelineEditorPanel::restoreViewport(const QVariantMap& state)
{
    finishLaneResize(true);
    bool validAxisMode = false;
    const int axisMode = QMetaEnum::fromType<AxisMode>().keyToValue(
        state.value(QStringLiteral("axisMode")).toString().toLatin1().constData(), &validAxisMode);
    axisMode_ = validAxisMode ? static_cast<AxisMode>(axisMode) : AxisMode::SecondsWithMeasureBeats;
    releaseHeldView();
    QSet<QUuid> collapsed;
    for (const auto& value : state.value(QStringLiteral("collapsedGroups")).toList())
        collapsed.insert(QUuid::fromString(value.toString()));
    if (collapsedGroups_ != collapsed) {
        collapsedGroups_ = collapsed;
        rebuild();
    }
    laneHeights_.clear();
    const auto heights = state.value(QStringLiteral("laneHeights")).toMap();
    for (auto it = heights.cbegin(); it != heights.cend(); ++it) {
        const auto guid = QUuid::fromString(it.key());
        if (!guid.isNull() && std::isfinite(it.value().toDouble()) && it.value().toDouble() > 0)
            laneHeights_.insert(guid, it.value().toDouble());
    }
    const double zoom = state.value(QStringLiteral("segmentVerticalZoom"), 1.0).toDouble();
    segmentVerticalZoom_ = viewKind_ == ViewKind::Segment && std::isfinite(zoom)
        ? std::clamp(zoom, minimumVerticalZoom(), 32.0) : 1.0;
    syncLaneGeometry();
    laneHeaderWidth_ = std::max(0.0, state.value(QStringLiteral("laneHeaderWidth")).toDouble());
    applyLaneHeaderWidth();
    const auto viewport = state.value(QStringLiteral("timelineViewport"),
        state.value(QStringLiteral("trackViewport"))).toMap();
    if (!viewport.isEmpty()) {
        zoomPercent_ = std::max(100.0, state.value(QStringLiteral("zoom"), 100).toDouble());
        if (viewport.contains(QStringLiteral("startCoordinate"))
            || viewport.contains(QStringLiteral("startNanoseconds"))) {
            viewStart_ = NanosecondPosition{viewport.value(QStringLiteral("startCoordinate"),
                viewport.value(QStringLiteral("startNanoseconds"))).toLongLong()}
                .shifted(std::clamp(viewport.value(QStringLiteral("startFraction")).toDouble(), 0.0, 1.0));
        } else {
            pendingHorizontalRatio_ = std::clamp(viewport.value(QStringLiteral("horizontalRatio")).toDouble(), 0.0, 1.0);
        }
    } else if (const auto* item = ProjectManager::instance().findItemByGuid(
                   QUuid::fromString(state.value(QStringLiteral("itemGuid")).toString()));
               item && item->type == ProjectItem::Type::Track) {
        zoomPercent_ = 100.0;
        viewStart_ = {viewOriginCoordinate()};
    } else {
        const double scale = std::clamp(state.value(QStringLiteral("zoom"), 100).toDouble(), 4.0, 800.0);
        const double unit = double(timelineCoordinateUnit(effectiveTimeSpec(0)));
        const double span = std::max(1, timelineViewportWidth() - 1) / scale * unit;
        zoomPercent_ = std::max(100.0,
            NanosecondPosition{viewOriginCoordinate()}.distanceTo(contentEndCoordinate()) / span * 100.0);
        viewStart_ = NanosecondPosition{viewOriginCoordinate()}.shifted(
            (state.value(QStringLiteral("horizontalScroll")).toDouble() - 8) / scale * unit);
    }
    refreshHorizontalRange();
    setEditCursor(state.value(QStringLiteral("cursor")).toLongLong(), true);
    QSet<QUuid> clips;
    for (const auto& value : state.value(QStringLiteral("selectedClips")).toList())
        clips.insert(QUuid::fromString(value.toString()));
    canvas_->restoreSelectedClips(clips,
        QUuid::fromString(state.value(QStringLiteral("selectionAnchor")).toString()));
    publishClipSelection();
    if (canvas_->selectedClipGuids().isEmpty())
        selectLane(QUuid::fromString(state.value(QStringLiteral("selectedLaneGuid")).toString()));
    scrollArea_->verticalScrollBar()->setValue(state.value(QStringLiteral("verticalScroll")).toInt());
    refreshLaneSelectionChrome();
    refreshTimelinePaint();
}

void TimelineEditorPanel::restoreState(const QVariantMap& state)
{
    const QUuid guid = QUuid::fromString(state.value(QStringLiteral("itemGuid")).toString());
    bindGuid(guid);
    if (!boundItem_) {
        if (!guid.isNull() && !ProjectManager::instance().findItemByGuid(guid)) pendingRestoreState_ = state;
        return;
    }
    if (boundGuid_ != guid) return;
    restoreViewport(state);
    drillPath_.clear();
    const QVariantList frames = state.value(QStringLiteral("drillFrames")).toList();
    for (const QVariant& value : frames) {
        const QVariantMap stored = value.toMap();
        DrillFrame frame{
            QUuid::fromString(stored.value(QStringLiteral("timelineGuid")).toString()),
            QUuid::fromString(stored.value(QStringLiteral("ownerTrackGuid")).toString()),
            QUuid::fromString(stored.value(QStringLiteral("clipGuid")).toString()),
            QUuid::fromString(stored.value(QStringLiteral("targetGuid")).toString()),
            stored.value(QStringLiteral("viewport")).toMap(),
        };
        const auto* timelineItem = ProjectManager::instance().findItemByGuid(frame.timelineGuid);
        auto* track = ProjectManager::instance().findItemByGuid(frame.ownerTrackGuid);
        const auto* timeline = track ? track->comp<VTrack>() : nullptr;
        const bool valid = timeline && timelineOwner(track) == timelineItem
            && std::any_of(timeline->clips.items.begin(), timeline->clips.items.end(),
                           [&frame](const Clip& clip) {
                               return clip.clipGuid == frame.clipGuid
                                   && clip.targetGuid == frame.targetGuid;
                           })
            && (drillPath_.empty() || drillPath_.back().targetGuid == frame.timelineGuid);
        if (!valid) {
            drillPath_.clear();
            break;
        }
        drillPath_.push_back(std::move(frame));
    }
    if (!drillPath_.empty() && drillPath_.back().targetGuid != boundGuid_)
        drillPath_.clear();
    refreshBreadcrumbs();
}

SegmentTimeSpec TimelineEditorPanel::effectiveTimeSpec(int) const
{
    return TimelineEditing::timeSpecForTrackParent(boundItem_);
}

QString TimelineEditorPanel::formatCoordinate(int laneIndex, int64_t coordinate) const
{
    if (viewKind_ == ViewKind::Unsupported || !TimelineCoordinates::validate(effectiveTimeSpec(laneIndex)))
        return tr("Unsupported arrangement");
    if (effectiveTimeSpec(laneIndex).domain == TimelineDomain::Musical)
        return TimelineSemantics::formatReadableCoordinate(coordinate, effectiveTimeSpec(laneIndex));
    return QStringLiteral("%1 s").arg(formatTimeNanoseconds(coordinate, 0,
        axisReadoutDecimalsForStep(timeTicks().majorStep)));
}

int64_t TimelineEditorPanel::coordinateAtPixel(int, double pixel) const
{
    if (viewKind_ == ViewKind::Unsupported) return 0;
    return NanosecondPosition{viewOriginCoordinate()}.shifted(
        pixel * viewSpan() / std::max(1, canvas_->width() - 1)).rounded();
}

double TimelineEditorPanel::pixelAtCoordinate(int, int64_t coordinate) const
{
    if (viewKind_ == ViewKind::Unsupported) return 0.0;
    return NanosecondPosition{viewOriginCoordinate()}.distanceTo(coordinate)
        / viewSpan() * std::max(1, canvas_->width() - 1);
}

int64_t TimelineEditorPanel::coordinateAtViewportPixel(int, double pixel) const
{
    return viewKind_ == ViewKind::Unsupported ? 0 : positionAtPixel(pixel).rounded();
}

double TimelineEditorPanel::viewportPositionAtCoordinate(int, int64_t coordinate) const
{
    return viewStart_.distanceTo(coordinate) / viewSpan() * std::max(1, canvas_->width() - 1);
}

int TimelineEditorPanel::viewportPixelAtCoordinate(int laneIndex, int64_t coordinate) const
{
    return int(std::clamp(std::round(viewportPositionAtCoordinate(laneIndex, coordinate)),
        -double(QWIDGETSIZE_MAX), double(QWIDGETSIZE_MAX)));
}

std::optional<int64_t> TimelineEditorPanel::emergenceCoordinate(
    int laneIndex, int clipIndex) const
{
    ProjectItem* target = clipTarget(laneIndex, clipIndex);
    const auto* sound = target ? target->comp<VSound>() : nullptr;
    if (!sound || sound->scheduleOffsetSec <= 0.0) return std::nullopt;
    const SegmentTimeSpec spec = effectiveTimeSpec(laneIndex);
    const CoordinateResult offset = TimelineCoordinates::fromSeconds(
        sound->scheduleOffsetSec, spec);
    if (!offset) return std::nullopt;
    const int64_t start = clipStart(laneIndex, clipIndex);
    if (offset.value > 0 && start > std::numeric_limits<int64_t>::max() - offset.value)
        return std::numeric_limits<int64_t>::max();
    return start + offset.value;
}

TimelineDomain TimelineEditorPanel::timelineDomain() const
{
    return effectiveTimeSpec(0).domain;
}

const TimelineBounds* TimelineEditorPanel::bounds() const
{
    return TimelineEditing::boundsOf(static_cast<const ProjectItem*>(boundItem_));
}

bool TimelineEditorPanel::exitFollowsContent() const
{
    const auto* timeline = bounds();
    return timeline && timeline->exitFollowsContent;
}

bool TimelineEditorPanel::setExitFollowsContent(bool follows)
{
    return commitTimelineAction(TimelineEditing::setExitFollowsContent(
        &ProjectManager::instance(), boundItem_, follows, this));
}

int TimelineEditorPanel::markerCount() const
{
    const auto* timeline = bounds();
    return timeline ? static_cast<int>(timeline->markers.items.size()) : 0;
}

QUuid TimelineEditorPanel::markerGuid(int index) const
{
    const auto* timeline = bounds();
    return timeline && index >= 0 && index < static_cast<int>(timeline->markers.items.size())
        ? timeline->markers.items[index].markerGuid : QUuid{};
}

MarkerKind TimelineEditorPanel::markerKind(int index) const
{
    const auto* timeline = bounds();
    return timeline && index >= 0 && index < static_cast<int>(timeline->markers.items.size())
        ? timeline->markers.items[index].kind : MarkerKind::Custom;
}

QString TimelineEditorPanel::markerName(int index) const
{
    const auto* timeline = bounds();
    return timeline && index >= 0 && index < static_cast<int>(timeline->markers.items.size())
        ? timeline->markers.items[index].name : QString{};
}

int64_t TimelineEditorPanel::markerPosition(int index) const
{
    const auto* timeline = bounds();
    return timeline && index >= 0 && index < static_cast<int>(timeline->markers.items.size())
        ? timeline->markers.items[index].position : 0;
}

int64_t TimelineEditorPanel::markerDisplayPosition(int index) const
{
    if (markerDrag_ && markerDrag_->guid == markerGuid(index))
        return markerDrag_->previewPosition;
    return markerFollowsContent(index) ? previewedExit().value_or(markerPosition(index)) : markerPosition(index);
}

bool TimelineEditorPanel::markerFollowsContent(int index) const
{
    const bool moved = markerDrag_ && markerDrag_->guid == markerGuid(index)
        && markerDrag_->previewPosition != markerDrag_->originalPosition;
    return markerKind(index) == MarkerKind::Exit && exitFollowsContent() && !moved;
}

std::optional<int64_t> TimelineEditorPanel::previewedExit() const
{
    bool previewing = false;
    int64_t end = 0;
    visitTracks(*boundItem_, [&](const ProjectItem& track) {
        for (const Clip& clip : track.comp<VTrack>()->clips.items) {
            const auto preview = canvas_->previewSpan(clip.clipGuid);
            previewing = previewing || preview;
            end = std::max(end, preview ? preview->end : clipEnd(clip));
        }
    });
    return previewing ? std::optional(end) : std::nullopt;
}

QUuid TimelineEditorPanel::hoveredMarkerGuid() const
{
    return hoveredMarkerGuid_;
}

int TimelineEditorPanel::markerIndex(const QUuid& guid) const
{
    for (int index = 0; index < markerCount(); ++index)
        if (markerGuid(index) == guid)
            return index;
    return -1;
}

QUuid TimelineEditorPanel::markerAtViewportPixel(int x) const
{
    QUuid nearest;
    int nearestDistance = 6;
    for (int index = markerCount() - 1; index >= 0; --index) {
        if (markerKind(index) == MarkerKind::Custom)
            continue;
        const int markerX = viewportPixelAtCoordinate(0, markerDisplayPosition(index));
        if (markerX < 0 || markerX >= timelineViewportWidth())
            continue;
        const int distance = std::abs(x - markerX);
        if (distance < nearestDistance) {
            nearestDistance = distance;
            nearest = markerGuid(index);
        }
    }
    return nearest;
}

void TimelineEditorPanel::setHoveredMarker(const QUuid& guid)
{
    if (hoveredMarkerGuid_ == guid)
        return;
    hoveredMarkerGuid_ = guid;
    ruler_->update();
    ruler_->markerLane()->update();
    canvas_->update();
}

QUuid TimelineEditorPanel::draggingMarkerGuid() const
{
    return markerDrag_ ? markerDrag_->guid : QUuid();
}

int64_t TimelineEditorPanel::markerDragPreviewPosition() const
{
    return markerDrag_ ? markerDrag_->previewPosition : 0;
}

QString TimelineEditorPanel::markerCaption(const QUuid& guid) const
{
    const int index = markerIndex(guid);
    return markerKind(index) == MarkerKind::Entry ? tr("Entry Marker") : tr("Exit Marker");
}

QString TimelineEditorPanel::markerReadout(const QUuid& guid) const
{
    const int index = markerIndex(guid);
    if (index < 0 || markerKind(index) == MarkerKind::Custom)
        return {};
    const auto spec = effectiveTimeSpec(0);
    const int64_t position = markerDisplayPosition(index);
    QString text = tr("%1\nTime: %2").arg(markerCaption(guid),
        formatTimeMinutesSecondsMilliseconds(TimelineCoordinates::toNanoseconds(position, spec).value));
    if (spec.domain == TimelineDomain::Musical)
        text += tr("\nClock: %1").arg(TimelineSemantics::formatReadableCoordinate(position, spec));
    if (markerKind(index) == MarkerKind::Entry)
        if (const auto clips = clipExtent(); clips && clips->start < position)
            text += tr("\nPre-Entry: %1").arg(formatTimeMinutesSecondsMilliseconds(
                TimelineCoordinates::toNanoseconds(position - clips->start, spec).value));
    return text;
}

QString TimelineEditorPanel::markerTooltip(const QUuid& guid) const
{
    const QString readout = markerReadout(guid);
    if (readout.isEmpty())
        return {};
    const int index = markerIndex(guid);
    if (markerKind(index) == MarkerKind::Entry)
        return tr("%1\nTime starts here. The content stays in place when Entry moves.").arg(readout);
    return markerFollowsContent(index) ? tr("%1\nFollows the end of the content until it is moved.").arg(readout)
                                       : tr("%1\nFixed. Follow Content in the context menu releases it.").arg(readout);
}

int64_t TimelineEditorPanel::clampMarkerPosition(const QUuid& guid, int64_t position) const
{
    if (markerKind(markerIndex(guid)) != MarkerKind::Entry)
        return std::max<int64_t>(0, position);
    const auto* exit = bounds()->markers.find(MarkerKind::Exit);
    const auto clips = clipExtent();
    const int64_t limit = exit ? exit->position : clips ? clips->end : std::numeric_limits<int64_t>::max();
    return std::min(position, limit);
}

void TimelineEditorPanel::beginMarkerDrag(const QUuid& guid, int viewportX, bool disableSnap)
{
    const int index = markerIndex(guid);
    if (index < 0 || markerKind(index) == MarkerKind::Custom)
        return;
    cancelMarkerInteraction();
    endCursorDrag(true);
    setCursorHovered(false);
    canvas_->setSelectedClip(-1, {});
    setSelectedMarker(guid);
    setHoveredMarker(guid);
    const int64_t position = markerPosition(index);
    markerDrag_ = MarkerDrag{guid, viewportX, viewportX,
        viewportX - viewportPixelAtCoordinate(0, position), disableSnap, false, position, position};
    ToolTip::hideText();
    showMarkerValue();
    refreshTimelinePaint();
}

void TimelineEditorPanel::updateMarkerDrag(int viewportX, bool disableSnap)
{
    if (!markerDrag_)
        return;
    markerDrag_->pointerX = viewportX;
    markerDrag_->disableSnap = disableSnap;
    markerDrag_->moved = markerDrag_->moved || std::abs(viewportX - markerDrag_->pressX) >= 3;
    if (markerDrag_->moved)
        applyMarkerDrag();
}

void TimelineEditorPanel::applyMarkerDrag()
{
    const int intendedX = markerDrag_->pointerX - markerDrag_->grabOffset;
    const int x = std::clamp(intendedX, 0, std::max(1, timelineViewportWidth()) - 1);
    markerDrag_->previewPosition = clampMarkerPosition(markerDrag_->guid,
        snapCoordinate(0, coordinateAtViewportPixel(0, x), markerDrag_->disableSnap));
    if (edgeScrollStep(intendedX) == 0)
        markerEdgeScroll_->stop();
    else if (!markerEdgeScroll_->isActive())
        markerEdgeScroll_->start();
    showMarkerValue();
    refreshTimelinePaint();
}

void TimelineEditorPanel::scrollMarkerDrag()
{
    panHorizontally(edgeScrollStep(markerDrag_->pointerX - markerDrag_->grabOffset));
    applyMarkerDrag();
}

void TimelineEditorPanel::endMarkerDrag(bool cancel)
{
    if (!markerDrag_)
        return;
    const MarkerDrag drag = *markerDrag_;
    markerEdgeScroll_->stop();
    markerDrag_.reset();
    hoveredMarkerGuid_ = QUuid();
    markerValue_->hide();
    emit markerDragFinished();
    const int index = markerIndex(drag.guid);
    if (!cancel && drag.moved && drag.previewPosition != drag.originalPosition
        && index >= 0 && markerPosition(index) == drag.originalPosition)
        moveMarker(drag.guid, drag.previewPosition, true);
    refreshTimelinePaint();
}

void TimelineEditorPanel::cancelMarkerInteraction()
{
    endMarkerDrag(true);
    if (markerValueEditor_)
        markerValueEditor_->reject();
    for (auto* menu : findChildren<QMenu*>(QStringLiteral("timelineMarkerContextMenu")))
        menu->close();
    setHoveredMarker({});
    ToolTip::hideText();
}

void TimelineEditorPanel::showMarkerValue()
{
    if (!markerDrag_)
        return;
    markerValue_->setText(markerReadout(markerDrag_->guid));
    markerValue_->adjustSize();
    const QRect axis = ruler_->timeAxisRect();
    const int x = axis.left() + viewportPixelAtCoordinate(0, markerDrag_->previewPosition);
    const QPoint anchor = ruler_->mapToGlobal(QPoint(std::clamp(x, axis.left(), axis.right()), axis.top()));
    QPoint position(anchor.x() - markerValue_->width() / 2, anchor.y() - markerValue_->height() - 6);
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const QRect available = screen->availableGeometry();
        position.setX(std::clamp(position.x(), available.left(),
            std::max(available.left(), available.right() - markerValue_->width() + 1)));
        position.setY(std::max(available.top(), position.y()));
    }
    markerValue_->move(position);
    markerValue_->show();
}

void TimelineEditorPanel::editMarkerValue(const QUuid& guid)
{
    const int index = markerIndex(guid);
    if (index < 0 || markerKind(index) == MarkerKind::Custom)
        return;
    cancelMarkerInteraction();
    endCursorDrag(true);
    canvas_->setSelectedClip(-1, {});
    setSelectedMarker(guid);
    const int64_t initial = markerPosition(index);
    const QUuid owner = boundGuid_;
    auto* dialog = new QDialog(this, Qt::Popup);
    QtControlSkin::setSemanticProperty(dialog, "surfaceRole", QStringLiteral("popup"));
    markerValueEditor_ = dialog;
    dialog->setObjectName(QStringLiteral("timelineMarkerEditor"));
    dialog->setProperty("markerGuid", guid);
    dialog->setProperty("markerPosition", QVariant::fromValue(initial));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* layout = new QHBoxLayout(dialog);
    ThemeLayout::margins(layout, ThemeLayout::Space::Panel, *themeManager_);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section, *themeManager_);
    auto* label = new QLabel(markerCaption(guid), dialog);
    label->setProperty("textRole", QStringLiteral("formLabel"));
    layout->addWidget(label);
    auto* spin = new DecimalSpinBox(dialog);
    spin->setObjectName(QStringLiteral("timelineMarkerPositionSpin"));
    spin->setKeyboardTracking(false);
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setDecimals(9);
    const bool musical = timelineDomain() == TimelineDomain::Musical;
    const double divisor = musical ? TimelineCoordinates::kPpq : TimelineCoordinates::kNanosecondsPerSecond;
    const double limit = std::nextafter(double(std::numeric_limits<int64_t>::max()) / divisor, 0.0);
    spin->setRange(
        std::max(-limit, double(clampMarkerPosition(guid, std::numeric_limits<int64_t>::min())) / divisor),
        std::min(limit, double(clampMarkerPosition(guid, std::numeric_limits<int64_t>::max())) / divisor));
    spin->setSingleStep(musical ? 1.0 / TimelineCoordinates::kPpq : 0.001);
    spin->setSuffix(musical ? tr(" beats") : QStringLiteral(" s"));
    spin->setValue(double(initial) / divisor);
    const double initialValue = spin->value();
    ThemeManager::instance().bindMetrics(spin, [spin](const ThemeMetrics& metrics) {
        spin->setMinimumWidth(metrics.popup.minimumWidth);
    });
    layout->addWidget(spin);
    for (int key : {Qt::Key_Return, Qt::Key_Enter}) {
        auto* shortcut = new QShortcut(QKeySequence(key), dialog);
        connect(shortcut, &QShortcut::activated, dialog, [dialog, spin] {
            spin->interpretText();
            dialog->accept();
        });
    }
    connect(dialog, &QDialog::accepted, this, [this, guid, owner, initial, initialValue, spin, musical] {
        const int current = markerIndex(guid);
        if (boundGuid_ != owner || current < 0
            || markerPosition(current) != initial || spin->value() == initialValue)
            return;
        const auto coordinate = musical ? TimelineCoordinates::beatsToTicks(spin->value())
            : TimelineCoordinates::fromSeconds(spin->value(), {});
        if (!coordinate || !moveMarker(guid, clampMarkerPosition(guid, coordinate.value), true))
            return;
        const int pixel = viewportPixelAtCoordinate(0, markerPosition(markerIndex(guid)));
        if (pixel < 0 || pixel >= timelineViewportWidth())
            revealMarker(guid);
    });
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        if (markerValueEditor_ == dialog)
            markerValueEditor_.clear();
    });
    dialog->adjustSize();
    const QRect axis = ruler_->timeAxisRect();
    const int x = axis.left() + std::clamp(viewportPixelAtCoordinate(0, initial), 0, axis.width() - 1);
    const QPoint anchor = ruler_->mapToGlobal(QPoint(x, axis.top()));
    QPoint position(anchor.x() - dialog->width() / 2, anchor.y() - dialog->height() - 6);
    if (const auto* screen = QGuiApplication::screenAt(anchor)) {
        const QRect available = screen->availableGeometry();
        position.setX(std::clamp(position.x(), available.left(),
            std::max(available.left(), available.right() - dialog->width() + 1)));
        position.setY(std::max(available.top(), position.y()));
    }
    dialog->move(position);
    dialog->show();
    spin->setFocus();
    spin->selectAll();
}

QMenu* TimelineEditorPanel::createMarkerContextMenu(const QUuid& guid, QWidget* parent)
{
    auto* menu = new QMenu(parent ? parent : this);
    menu->setObjectName(QStringLiteral("timelineMarkerContextMenu"));
    const int index = markerIndex(guid);
    if (index < 0 || markerKind(index) == MarkerKind::Custom)
        return menu;
    canvas_->setSelectedClip(-1, {});
    setSelectedMarker(guid);
    const QUuid owner = boundGuid_;
    auto* enter = menu->addAction(tr("Enter Value..."), this, [this, guid, owner] {
        if (boundGuid_ == owner)
            editMarkerValue(guid);
    });
    enter->setObjectName(QStringLiteral("timelineMarkerEnterValue"));
    if (markerKind(index) == MarkerKind::Exit) {
        auto* follow = menu->addAction(tr("Follow Content"));
        follow->setObjectName(QStringLiteral("timelineExitFollowContent"));
        follow->setCheckable(true);
        follow->setChecked(exitFollowsContent());
        connect(follow, &QAction::triggered, this, [this, owner](bool checked) {
            if (boundGuid_ == owner)
                setExitFollowsContent(checked);
        });
    }
    menu->addSeparator();
    menu->addAction(tr("Delete Marker"), this, [this, guid, owner] {
        if (boundGuid_ == owner && deleteMarker(guid))
            setSelectedMarker({});
    });
    return menu;
}

void TimelineEditorPanel::showMarkerContextMenu(const QUuid& guid, const QPoint& globalPos)
{
    cancelMarkerInteraction();
    auto* menu = createMarkerContextMenu(guid);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->popup(globalPos);
}

void TimelineEditorPanel::setSelectedMarker(const QUuid& guid)
{
    if (selectedMarkerGuid_ == guid)
        return;
    selectedMarkerGuid_ = guid;
    refreshTimelinePaint();
}

bool TimelineEditorPanel::hasMarkerKind(MarkerKind kind) const
{
    const auto* timeline = bounds();
    return timeline && timeline->markers.find(kind) != nullptr;
}

TimelineSemanticsResult TimelineEditorPanel::timelineSemantics() const
{
    if (ProjectManager::instance().isClosing())
        return TimelineSemanticsResult::unknown(
            TimelineError::MissingTimeline, QStringLiteral("The project is closing"));
    if (viewKind_ == ViewKind::Unsupported)
        return TimelineSemanticsResult::unknown(
            TimelineError::InvalidTimeSpec, stateText());
    auto resolver = [](const QUuid& guid) -> const ProjectItem* {
        return ProjectManager::instance().findItemByGuid(guid);
    };
    const ProjectItem* bound = resolver(boundGuid_);
    if (!bound)
        return TimelineSemanticsResult::unknown(
            TimelineError::MissingTimeline, QStringLiteral("Timeline item is unavailable"));
    if (bound->type == ProjectItem::Type::Segment)
        return TimelineSemantics::segmentNominalSpan(*bound, resolver);
    if (bound->type == ProjectItem::Type::Track)
        return TimelineSemantics::trackNominalSpan(*bound, resolver, effectiveTimeSpec(0));
    return TimelineSemanticsResult::unknown(
        TimelineError::InvalidTargetType,
        QStringLiteral("Nominal span is defined only for Track and Segment"));
}

QString TimelineEditorPanel::nominalSummary() const
{
    return TimelineSemantics::formatNominalSummary(timelineSemantics());
}

std::vector<TimelineSpan> TimelineEditorPanel::overlapRegions(int laneIndex) const
{
    ClipLedger clips;
    for (int index = 0; index < clipCount(laneIndex); ++index) {
        Clip clip{clipGuid(laneIndex, index), clipTargetGuid(laneIndex, index),
                  clipStart(laneIndex, index), clipDuration(laneIndex, index)};
        if (!clips.mintOccurrenceOrdinal(&clip)) return {};
        clips.items.push_back(std::move(clip));
    }
    return TimelineSemantics::overlapRegions(clips);
}

int64_t TimelineEditorPanel::snapCoordinate(int laneIndex, int64_t coordinate,
    bool disableSnap, bool* ok, const QSet<QUuid>& excludedClips) const
{
    if (viewKind_ == ViewKind::Unsupported
        || !TimelineCoordinates::validate(effectiveTimeSpec(laneIndex))) {
        if (ok) *ok = false;
        return coordinate;
    }
    if (disableSnap) {
        if (ok) *ok = true;
        return coordinate;
    }
    CoordinateResult snapped;
    if (hasMeasureBeatsPrimaryAxis()) {
        snapped = TimelineCoordinates::snap(coordinate, axes().measures.grid);
    } else {
        const auto spec = effectiveTimeSpec(laneIndex);
        const auto nanoseconds = TimelineCoordinates::toNanoseconds(coordinate, spec);
        const auto time = nanoseconds
            ? TimelineCoordinates::snap(nanoseconds.value, axes().seconds.grid) : nanoseconds;
        snapped = time ? TimelineCoordinates::fromNanoseconds(time.value, spec) : time;
    }
    if (ok) *ok = snapped.ok();
    if (!snapped) return coordinate;
    int64_t best = snapped.value;
    const auto distance = [coordinate](int64_t candidate) {
        return candidate > coordinate ? uint64_t(candidate) - uint64_t(coordinate)
            : uint64_t(coordinate) - uint64_t(candidate);
    };
    const double span = viewSpan();
    const int viewportWidth = std::max(1, timelineViewportWidth() - 1);
    const auto consider = [&](int64_t candidate) {
        const double pixels = std::abs(NanosecondPosition{coordinate}.distanceTo(candidate))
            / span * viewportWidth;
        if (pixels <= 6.0 && (distance(candidate) < distance(best)
            || (distance(candidate) == distance(best) && candidate < best))) best = candidate;
    };
    const int top = scrollArea_->verticalScrollBar()->value();
    const int bottom = top + scrollArea_->viewport()->height();
    for (int index = 0; index < laneCount(); ++index) {
        const auto row = laneRect(index);
        if (row.bottom() < top || row.top() > bottom) continue;
        for (int clip = 0; clip < clipCount(index); ++clip) {
            if (excludedClips.contains(clipGuid(index, clip))) continue;
            const int64_t start = clipStart(index, clip);
            const int64_t duration = clipDuration(index, clip);
            consider(start);
            if (start <= std::numeric_limits<int64_t>::max() - duration) consider(start + duration);
        }
    }
    for (int marker = 0; marker < markerCount(); ++marker) {
        if (excludedClips.contains(markerGuid(marker))) continue;
        if (markerDrag_ && markerDrag_->guid == markerGuid(marker)) continue;
        consider(markerPosition(marker));
    }
    return best;
}

int64_t TimelineEditorPanel::viewOriginCoordinate() const
{
    return viewRange().start;
}

bool TimelineEditorPanel::arrivesInTrack(const ProjectItem* target, int laneIndex) const
{
    return target && isTrackLane(laneIndex) && target->parent() != laneItem(laneIndex);
}

bool TimelineEditorPanel::validateTrackArrival(const ProjectItem* target, int laneIndex, QString* error) const
{
    return ProjectManager::instance().validateMoveConstraints(target, laneItem(laneIndex), error);
}

void TimelineEditorPanel::moveIntoTrack(const ProjectItem* target, int laneIndex, int64_t start)
{
    QTimer::singleShot(0, this, [this, item = target->guid(), track = laneGuid(laneIndex), start] {
        auto& manager = ProjectManager::instance();
        ProjectItem* moving = manager.findItemByGuid(item);
        ProjectItem* destination = manager.findItemByGuid(track);
        if (moving && destination && !TimelineParts::place(*moving, *destination, start))
            rejectInteraction(tr("The object could not be added here."));
    });
}

bool TimelineEditorPanel::validateClipTarget(ProjectItem* target, int laneIndex,
                                             QString* error) const
{
    if (!isTrackLane(laneIndex)) {
        if (error) *error = tr("Drop onto a Track lane.");
        return false;
    }
    ProjectItem* track = laneItem(laneIndex);
    if (!target || ProjectManager::instance().findItemByGuid(target->guid()) != target) {
        if (error) *error = tr("The dropped target no longer exists.");
        return false;
    }
    ClipLedger clips = track->comp<VTrack>()->clips;
    Clip clip{QUuid::createUuid(), target->guid(), 0, 1};
    if (!clips.mintOccurrenceOrdinal(&clip)) {
        if (error) *error = tr("The Track occurrence ordinal space is exhausted.");
        return false;
    }
    const auto resolve = [](const QUuid& guid) {
        return ProjectManager::instance().findItemByGuid(guid);
    };
    const TimelineValidation authoring = AuthoringPolicy::validateNewSubtree(
        *target, nullptr, resolve);
    if (!authoring) {
        if (error) *error = authoring.message;
        return false;
    }
    if (boundItem_) {
        const TimelineValidation destination = AuthoringPolicy::validateTimeline(*boundItem_, resolve);
        if (!destination) {
            if (error) *error = destination.message;
            return false;
        }
    }
    clips.items.push_back(std::move(clip));
    const TimelineValidation placement = TimelineEditing::validateClipPlacement(
        &ProjectManager::instance(), track, clips);
    if (!placement && error) *error = placement.message;
    return placement.ok();
}

bool TimelineEditorPanel::commitTimelineAction(ActionResult result)
{
    if (!result.success) {
        rejectInteraction(result.errorMessage);
        return false;
    }
    lastInteractionError_.clear();
    if (result.undoFn) {
        UndoRedoManager::instance().push(new RuntimeActionCommand(
            result.undoText, std::move(result.undoFn), std::move(result.redoFn),
            result.mergeId, nullptr, std::move(result.canReplay),
            std::move(result.authoringWriteSet), result.projectMetadataWrite));
    }
    setStatusMessage({}, false);
    refreshStatusBar();
    return true;
}

bool TimelineEditorPanel::commitTimelineActions(std::vector<ActionResult> results,
                                                const QString& undoText)
{
    if (results.empty())
        return false;
    for (const ActionResult& result : results) {
        if (!result.success) {
            for (auto it = results.rbegin(); it != results.rend(); ++it) {
                if (it->success && it->undoFn)
                    it->undoFn();
            }
            rejectInteraction(result.errorMessage);
            return false;
        }
    }
    std::vector<std::function<void()>> undos;
    std::vector<std::function<void()>> redos;
    QSet<QUuid> writes;
    bool projectMetadataWrite = false;
    undos.reserve(results.size());
    redos.reserve(results.size());
    for (ActionResult& result : results) {
        if (!result.undoFn)
            continue;
        undos.push_back(std::move(result.undoFn));
        redos.push_back(std::move(result.redoFn));
        writes |= result.authoringWriteSet;
        projectMetadataWrite = projectMetadataWrite || result.projectMetadataWrite;
    }
    if (!undos.empty()) {
        UndoRedoManager::instance().push(new RuntimeActionCommand(
            undoText,
            [undos]() {
                for (auto it = undos.rbegin(); it != undos.rend(); ++it)
                    (*it)();
            },
            [redos]() {
                for (const auto& redo : redos)
                    redo();
            },
            0, nullptr, {}, std::move(writes), projectMetadataWrite));
    }
    lastInteractionError_.clear();
    setStatusMessage({}, false);
    refreshStatusBar();
    return true;
}

void TimelineEditorPanel::rejectInteraction(const QString& error)
{
    lastInteractionError_ = error.isEmpty() ? tr("Timeline edit was rejected.") : error;
    setStatusMessage(lastInteractionError_, true);
}

bool TimelineEditorPanel::commitClipMoves(const std::vector<TimelineEditing::ClipMove>& moves)
{
    const auto selection = canvas_->selectedClipGuids();
    const auto anchor = canvas_->selectedClipAnchor();
    QScopedValueRollback<bool> selectionGuard(suppressSelectionPush_, true);
    QString error;
    auto command = TimelineEditing::makeClipMoveCommand(&ProjectManager::instance(), moves, &error);
    const bool success = command ? command->tryReplay(true) : error.isEmpty();
    if (success && command)
        UndoRedoManager::instance().push(command.release());
    canvas_->restoreSelectedClips(selection, anchor);
    publishClipSelection();
    if (!success) {
        rejectInteraction(error.isEmpty() ? tr("The Clips could not be moved.") : error);
        return false;
    }
    lastInteractionError_.clear();
    setStatusMessage({}, false);
    refreshTimelinePaint();
    return true;
}

bool TimelineEditorPanel::placeItem(ProjectItem* target, int laneIndex, int64_t start,
                                    bool disableSnap)
{
    QString error;
    ProjectItem* track = laneItem(laneIndex);
    if (!validateClipTarget(target, laneIndex, &error)) {
        rejectInteraction(error);
        return false;
    }
    bool snapped = false;
    start = snapCoordinate(laneIndex, start, disableSnap, &snapped);
    if (!snapped) {
        rejectInteraction(tr("The Clip position cannot be represented in this timeline."));
        return false;
    }
    Clip clip{QUuid::createUuid(), target->guid(), start,
              TimelineEditing::initialClipLength(*track, *target, start)};
    return commitTimelineAction(TimelineEditing::addClip(
        &ProjectManager::instance(), track, clip, this));
}

bool TimelineEditorPanel::moveClip(int sourceLaneIndex, const QUuid& guid,
                                   int destinationLaneIndex, int64_t start,
                                   bool disableSnap)
{
    ProjectItem* source = laneItem(sourceLaneIndex);
    ProjectItem* destination = laneItem(destinationLaneIndex);
    if (!source || !destination || guid.isNull()) {
        rejectInteraction(tr("The Clip or destination Track is unavailable."));
        return false;
    }
    bool snapped = false;
    start = snapCoordinate(destinationLaneIndex, start, disableSnap, &snapped, {guid});
    if (!snapped) {
        rejectInteraction(tr("The Clip position cannot be represented in the destination Track."));
        return false;
    }
    return commitClipMoves({{source->guid(), destination->guid(), guid, start}});
}

bool TimelineEditorPanel::resizeClip(int laneIndex, const QUuid& guid,
                                     int64_t start, int64_t duration,
                                     bool disableSnap)
{
    ProjectItem* track = laneItem(laneIndex);
    if (!track || guid.isNull()) {
        rejectInteraction(tr("The Clip is unavailable."));
        return false;
    }
    bool snapped = false;
    start = snapCoordinate(laneIndex, start, disableSnap, &snapped, {guid});
    if (!snapped) {
        rejectInteraction(tr("The Clip position cannot be represented in this Track."));
        return false;
    }
    return commitTimelineAction(TimelineEditing::resizeClip(
        &ProjectManager::instance(), track, guid, start, duration, this));
}

bool TimelineEditorPanel::deleteClip(int laneIndex, const QUuid& guid)
{
    ProjectItem* track = laneItem(laneIndex);
    if (!track || guid.isNull()) {
        rejectInteraction(tr("The Clip is unavailable."));
        return false;
    }
    return commitTimelineAction(TimelineEditing::removeClip(
        &ProjectManager::instance(), track, guid, this));
}

bool TimelineEditorPanel::setTime(const TimeSettings& settings)
{
    return commitTimelineAction(TimelineEditing::setTime(
        &ProjectManager::instance(), boundItem_, settings, this));
}

void TimelineEditorPanel::addTrack(ProjectItem* parent)
{
    renameNewLane(ProjectManager::instance().createItem(
        parent, QStringLiteral("Track"), ProjectItem::Type::Track));
}

void TimelineEditorPanel::addContainer(ProjectItem* parent, SelectionMode mode)
{
    renameNewLane(TimelineParts::createContainer(*parent, mode));
}

bool TimelineEditorPanel::groupLanes(const QList<ProjectItem*>& parts, SelectionMode mode)
{
    const ProjectItem* container = TimelineParts::createParent(parts, mode);
    if (!container) {
        rejectInteraction(tr("The selected parts could not be placed in a new Container."));
        return false;
    }
    renameNewLane(container);
    return true;
}

void TimelineEditorPanel::renameNewLane(const ProjectItem* item)
{
    if (!item) return;
    rebuild();
    selectLane(item->guid(), true);
    QTimer::singleShot(0, this, [this, guid = item->guid()] {
        if (selectedLaneGuid_ == guid) headerColumn_->renameLane(guid);
    });
}

bool TimelineEditorPanel::addMarker(MarkerKind kind, int64_t position, const QString& name)
{
    Marker marker{QUuid::createUuid(), kind, kind == MarkerKind::Custom ? name : QString{}, position};
    const QUuid guid = marker.markerGuid;
    if (!commitTimelineAction(TimelineEditing::addMarker(
            &ProjectManager::instance(), boundItem_, std::move(marker), this)))
        return false;
    setSelectedMarker(guid);
    return true;
}

bool TimelineEditorPanel::moveMarker(const QUuid& guid, int64_t position, bool disableSnap)
{
    const auto* timeline = bounds();
    if (!timeline || guid.isNull()) {
        rejectInteraction(tr("The Marker is unavailable."));
        return false;
    }
    const auto it = std::find_if(timeline->markers.items.begin(), timeline->markers.items.end(),
                                 [&guid](const Marker& marker) { return marker.markerGuid == guid; });
    if (it == timeline->markers.items.end()) {
        rejectInteraction(tr("The Marker is unavailable."));
        return false;
    }
    bool snapped = false;
    position = snapCoordinate(-1, position, disableSnap, &snapped, {guid});
    if (!snapped) {
        rejectInteraction(tr("The Marker position cannot be represented in this timeline."));
        return false;
    }
    Marker marker = *it;
    marker.position = position;
    return commitTimelineAction(TimelineEditing::updateMarker(
        &ProjectManager::instance(), boundItem_, marker, this));
}

bool TimelineEditorPanel::renameMarker(const QUuid& guid, const QString& name)
{
    const auto* timeline = bounds();
    if (!timeline || guid.isNull()) {
        rejectInteraction(tr("The Marker is unavailable."));
        return false;
    }
    const auto it = std::find_if(timeline->markers.items.begin(), timeline->markers.items.end(),
                                 [&guid](const Marker& marker) { return marker.markerGuid == guid; });
    if (it == timeline->markers.items.end() || it->kind != MarkerKind::Custom) {
        rejectInteraction(tr("Only Custom Marker names can be edited."));
        return false;
    }
    Marker marker = *it;
    marker.name = name;
    return commitTimelineAction(TimelineEditing::updateMarker(
        &ProjectManager::instance(), boundItem_, marker, this));
}

bool TimelineEditorPanel::deleteMarker(const QUuid& guid)
{
    if (!bounds() || guid.isNull()) {
        rejectInteraction(tr("The Marker is unavailable."));
        return false;
    }
    if (draggingMarkerGuid() == guid || hoveredMarkerGuid_ == guid
        || (markerValueEditor_ && markerValueEditor_->property("markerGuid").toUuid() == guid))
        cancelMarkerInteraction();
    return commitTimelineAction(TimelineEditing::removeMarker(
        &ProjectManager::instance(), boundItem_, guid, this));
}

bool TimelineEditorPanel::drillIntoClip(int laneIndex, const QUuid& guid)
{
    ProjectItem* ownerTrack = laneItem(laneIndex);
    const int clipIndex = findClipIndex(laneIndex, guid);
    ProjectItem* target = clipIndex >= 0
        ? ProjectManager::instance().findItemByGuid(clipTargetGuid(laneIndex, clipIndex))
        : nullptr;
    if (!ownerTrack || !target || target->type != ProjectItem::Type::Segment) {
        rejectInteraction(tr("Only Segment Clips can be opened in Timeline."));
        return false;
    }
    auto viewport = snapshotState();
    viewport.remove(QStringLiteral("drillFrames"));
    drillPath_.push_back({boundGuid_, ownerTrack->guid(), guid, target->guid(), viewport});
    bindDrillItem(target);
    return true;
}

bool TimelineEditorPanel::drillBack()
{
    return drillToDepth(static_cast<int>(drillPath_.size()) - 1);
}

bool TimelineEditorPanel::drillToDepth(int depth)
{
    if (depth < 0 || depth > static_cast<int>(drillPath_.size()))
        return false;
    if (depth == static_cast<int>(drillPath_.size()))
        return true;
    const auto viewport = drillPath_[static_cast<size_t>(depth)].viewport;
    const QUuid targetGuid = drillPath_[static_cast<size_t>(depth)].timelineGuid;
    drillPath_.resize(static_cast<size_t>(depth));
    ProjectItem* target = ProjectManager::instance().findItemByGuid(targetGuid);
    if (!target) {
        drillPath_.clear();
        rejectInteraction(tr("The previous Timeline item no longer exists."));
        return false;
    }
    bindDrillItem(target);
    if (!viewport.isEmpty()) restoreViewport(viewport);
    return true;
}

PlacementContext TimelineEditorPanel::drillPlacementContext() const
{
    PlacementContext context;
    for (const DrillFrame& frame : drillPath_) {
        context = context.withNearestOccurrence({
            frame.ownerTrackGuid, frame.clipGuid, frame.targetGuid});
    }
    return context;
}

PlacementContext TimelineEditorPanel::placementContextForClip(
    int laneIndex, const QUuid& guid) const
{
    const ProjectItem* track = laneItem(laneIndex);
    const auto* timeline = track ? track->comp<VTrack>() : nullptr;
    if (!timeline || guid.isNull())
        return {};
    const auto it = std::find_if(
        timeline->clips.items.begin(), timeline->clips.items.end(),
        [&guid](const Clip& clip) { return clip.clipGuid == guid; });
    if (it == timeline->clips.items.end())
        return {};
    return drillPlacementContext().withNearestOccurrence(
        {track->guid(), it->clipGuid, it->targetGuid});
}

PlacementContext TimelineEditorPanel::placementContextForLane(int laneIndex) const
{
    return laneItem(laneIndex) ? drillPlacementContext() : PlacementContext{};
}

bool TimelineEditorPanel::requestBlueprintForClip(int laneIndex, const QUuid& guid)
{
    const PlacementContext context = placementContextForClip(laneIndex, guid);
    if (context.empty()) {
        rejectInteraction(tr("The Clip is unavailable."));
        return false;
    }
    ProjectItem* subject = ProjectManager::instance().findItemByGuid(
        context.occurrences().front().targetGuid);
    if (!subject) {
        rejectInteraction(tr("The Clip target is unavailable."));
        return false;
    }
    lastInteractionError_.clear();
    QScopedValueRollback<bool> selectionGuard(suppressSelectionPush_, true);
    emit blueprintRequested(subject, context);
    return true;
}

bool TimelineEditorPanel::requestBlueprintForLane(int laneIndex)
{
    ProjectItem* track = laneItem(laneIndex);
    if (!track) {
        rejectInteraction(tr("The Track is unavailable."));
        return false;
    }
    lastInteractionError_.clear();
    QScopedValueRollback<bool> selectionGuard(suppressSelectionPush_, true);
    emit blueprintRequested(track, placementContextForLane(laneIndex));
    return true;
}

bool TimelineEditorPanel::inspectClip(int laneIndex, const QUuid& guid)
{
    const PlacementContext context = placementContextForClip(laneIndex, guid);
    if (context.empty()) {
        rejectInteraction(tr("The Clip is unavailable."));
        return false;
    }
    ProjectItem* subject = ProjectManager::instance().findItemByGuid(
        context.occurrences().front().targetGuid);
    return inspectItem(subject, context);
}

bool TimelineEditorPanel::selectLane(const QUuid& guid, bool publish)
{
    if (suppressSelectionPush_) return laneIndex(guid) >= 0;
    if (guid.isNull()) {
        laneAnchor_ = QUuid();
        applyLaneSelection({}, {});
        return true;
    }
    if (!showLane(guid)) return false;
    laneAnchor_ = guid;
    applyLaneSelection({guid}, guid);
    const int index = laneIndex(guid);
    const auto row = laneRect(index);
    scrollArea_->ensureVisible(0, row.center().y(), 0, row.height() / 2);
    if (publish) {
        QScopedValueRollback<bool> guard(suppressSelectionPush_, true);
        emit laneSelectionRequested(laneItem(index), placementContextForLane(index));
    }
    return true;
}

void TimelineEditorPanel::toggleLaneSelection(const QUuid& guid)
{
    QSet<QUuid> lanes = selectedLanes_;
    if (!lanes.remove(guid)) lanes.insert(guid);
    laneAnchor_ = guid;
    applyLaneSelection(lanes, lanes.contains(guid) ? guid : QUuid());
}

void TimelineEditorPanel::extendLaneSelection(const QUuid& guid)
{
    const int target = laneIndex(guid);
    const int anchor = laneIndex(laneAnchor_);
    if (anchor < 0) {
        selectLane(guid);
        return;
    }
    QSet<QUuid> lanes;
    for (int index = std::min(anchor, target); index <= std::max(anchor, target); ++index)
        lanes.insert(laneGuid(index));
    applyLaneSelection(lanes, guid);
}

void TimelineEditorPanel::applyLaneSelection(QSet<QUuid> lanes, QUuid current)
{
    for (const TimelineLane& row : lanes_)
        if (current.isNull() && lanes.contains(row.guid)) current = row.guid;
    const int index = laneIndex(current);
    const QUuid anchor = laneAnchor_;
    if (headerSelectedLane() != index || !selectedClipGuids().isEmpty())
        canvas_->setSelectedClip(index, {});
    laneAnchor_ = anchor;
    selectedLaneGuid_ = current;
    selectedLanes_ = std::move(lanes);
    refreshLaneSelectionChrome();
}

bool TimelineEditorPanel::showLane(const QUuid& guid)
{
    if (laneIndex(guid) >= 0) return true;
    const ProjectItem* item = ProjectManager::instance().findItemByGuid(guid);
    if (!hasTimeline() || !item || item == boundItem_
        || TimelineEditing::timelineOwner(const_cast<ProjectItem*>(item)) != boundItem_)
        return false;
    for (const ProjectItem* parent = item->parent(); parent != boundItem_; parent = parent->parent())
        collapsedGroups_.remove(parent->guid());
    rebuild();
    return laneIndex(guid) >= 0;
}

void TimelineEditorPanel::setGroupCollapsed(const QUuid& guid, bool collapsed)
{
    if (collapsedGroups_.contains(guid) == collapsed) return;
    if (collapsed) collapsedGroups_.insert(guid);
    else collapsedGroups_.remove(guid);
    rebuild();
}

QList<ProjectItem*> TimelineEditorPanel::lanesForMenu(int index)
{
    if (!selectedLanes_.contains(laneGuid(index))) selectLane(laneGuid(index));
    QList<ProjectItem*> items;
    for (const TimelineLane& row : lanes_)
        if (selectedLanes_.contains(row.guid)) items.append(row.item);
    return TimelineParts::withoutNested(items);
}

QMenu* TimelineEditorPanel::createLaneMenu(int index)
{
    return headerColumn_->createLaneMenu(index);
}

void TimelineEditorPanel::addPartActions(QMenu& menu, ProjectItem* parent)
{
    const auto resolve = [guid = parent->guid()] { return ProjectManager::instance().findItemByGuid(guid); };
    menu.addAction(tr("New Track"), this, [this, resolve] {
        if (ProjectItem* parent = resolve()) addTrack(parent);
    })->setObjectName(QStringLiteral("timelineAddTrack"));
    TimelineParts::addModeMenu(menu, tr("New Container"), QStringLiteral("timelineAddContainer"), true,
        [this, resolve](SelectionMode mode) { if (ProjectItem* parent = resolve()) addContainer(parent, mode); });
}

int TimelineEditorPanel::siblingLane(int index, const ProjectItem* parent) const
{
    const ProjectItem* item = laneItem(index);
    while (item && item->parent() != parent) item = item->parent();
    return item ? laneIndex(item->guid()) : -1;
}

int TimelineEditorPanel::lastLaneUnder(int index) const
{
    int last = index;
    while (last + 1 < laneCount() && lanes_[last + 1].depth > lanes_[index].depth) ++last;
    return last;
}

bool TimelineEditorPanel::canReorderLane(int from, int to) const
{
    if (viewKind_ != ViewKind::Segment || !lane(from) || !lane(to)) return false;
    const int sibling = siblingLane(to, lanes_[from].item->parent());
    return sibling >= 0 && sibling != from && to == (to < from ? sibling : lastLaneUnder(sibling));
}

bool TimelineEditorPanel::reorderLane(int from, int to)
{
    if (!canReorderLane(from, to)) return false;
    const ProjectItem* moving = laneItem(from);
    const ProjectItem* sibling = laneItem(siblingLane(to, moving->parent()));
    QStringList order;
    for (const auto& child : moving->parent()->children())
        order.append(child->guid().toString(QUuid::WithoutBraces));
    order.move(order.indexOf(moving->guid().toString(QUuid::WithoutBraces)),
               order.indexOf(sibling->guid().toString(QUuid::WithoutBraces)));
    const auto result = ActionManager::instance().execute(QStringLiteral("reorder_container_children"),
        {{QStringLiteral("id"), moving->parent()->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("child_ids"), QJsonArray::fromStringList(order)}}, ActionSource::Internal, this);
    if (!result.success) {
        rejectInteraction(result.errorMessage);
        return false;
    }
    rebuild();
    selectLane(moving->guid(), true);
    return true;
}

int TimelineEditorPanel::laneStepTarget(int from, int direction) const
{
    if (viewKind_ != ViewKind::Segment || !lane(from)) return -1;
    const int depth = lanes_[from].depth;
    int target = direction > 0 ? lastLaneUnder(from) + 1 : from - 1;
    while (target >= 0 && target < laneCount() && lanes_[target].depth > depth) --target;
    if (target < 0 || target >= laneCount() || lanes_[target].depth < depth) return -1;
    return direction > 0 ? lastLaneUnder(target) : target;
}

bool TimelineEditorPanel::stepLane(int direction)
{
    const int from = laneIndex(selectedLaneGuid_);
    return reorderLane(from, laneStepTarget(from, direction));
}

ProjectItem* TimelineEditorPanel::arrivalParent(int index) const
{
    if (viewKind_ != ViewKind::Segment) return nullptr;
    const TimelineLane* row = lane(index);
    return !row ? boundItem_ : row->group ? row->item : nullptr;
}

bool TimelineEditorPanel::acceptArrival(const QMimeData* mime, int index, bool commit, QString* message)
{
    ProjectItem* destination = arrivalParent(index);
    QList<ProjectItem*> items;
    for (const QUuid& guid : ProjectItemMime::readGuids(mime))
        if (ProjectItem* item = ProjectManager::instance().findItemByGuid(guid)) items.append(item);
    items = TimelineParts::withoutNested(items);
    if (!TimelineParts::canAdd(items, *destination, message)) {
        clearArrival();
        return false;
    }
    *message = items.size() == 1 ? tr("Add %1 to %2").arg(items.front()->name(), destination->name())
                                 : tr("Add %n objects to %1", nullptr, int(items.size())).arg(destination->name());
    if (!commit) {
        const TimelineLane* row = lane(index);
        const int last = row ? lastLaneUnder(index) : laneCount() - 1;
        arrivalPreview_->present(
            TimelineParts::preview(items, *destination, row ? row->number : QString(), row ? row->depth + 1 : 0),
            last < 0 ? 0 : laneRect(last).bottom() + 1, headerColumn_->numberWidth(), canvas_->x());
        return true;
    }
    clearArrival();
    QList<QUuid> guids;
    for (const ProjectItem* item : items) guids.append(item->guid());
    QTimer::singleShot(0, this, [this, guids, parent = destination->guid()] {
        auto& manager = ProjectManager::instance();
        ProjectItem* destination = manager.findItemByGuid(parent);
        QList<ProjectItem*> items;
        for (const QUuid& guid : guids)
            if (ProjectItem* item = manager.findItemByGuid(guid)) items.append(item);
        if (!destination || items.isEmpty()) return;
        if (!TimelineParts::add(items, *destination)) {
            rejectInteraction(tr("The object could not be added here."));
            return;
        }
        rebuild();
        selectLane(TimelineParts::laneItemOf(*items.front())->guid(), true);
    });
    return true;
}

void TimelineEditorPanel::clearArrival()
{
    arrivalPreview_->hide();
}

bool TimelineEditorPanel::revealClip(const QUuid& guid)
{
    if (hasTimeline())
        visitTracks(*boundItem_, [&](const ProjectItem& track) {
            const auto& clips = track.comp<VTrack>()->clips.items;
            if (std::any_of(clips.begin(), clips.end(),
                    [&guid](const Clip& clip) { return clip.clipGuid == guid; }))
                showLane(track.guid());
        });
    const int index = findLaneOfClip(guid);
    const int clip = findClipIndex(index, guid);
    if (index < 0 || clip < 0 || !canvas_) return false;
    setSelectedMarker({});
    canvas_->setSelectedClip(index, guid);
    panHorizontally(viewportPositionAtCoordinate(index, clipStart(index, clip))
                    - timelineViewportWidth() * 0.25);
    if (viewKind_ == ViewKind::Segment && scrollArea_) {
        const auto row = laneRect(index);
        scrollArea_->ensureVisible(0, row.center().y(), 0, row.height() / 2);
    }
    inspectClip(index, guid);
    canvas_->setFocus(Qt::OtherFocusReason);
    return true;
}

bool TimelineEditorPanel::revealMarker(const QUuid& guid)
{
    for (int index = 0; index < markerCount(); ++index) {
        if (markerGuid(index) != guid) continue;
        if (canvas_) canvas_->setSelectedClip(-1, {});
        setSelectedMarker(guid);
        panHorizontally(viewportPositionAtCoordinate(0, markerDisplayPosition(index))
                        - timelineViewportWidth() * 0.25);
        if (canvas_) canvas_->setFocus(Qt::OtherFocusReason);
        return true;
    }
    return false;
}

bool TimelineEditorPanel::inspectItem(ProjectItem* item, const PlacementContext& context)
{
    if (!item) {
        rejectInteraction(tr("The object is unavailable."));
        return false;
    }
    lastInteractionError_.clear();
    QScopedValueRollback<bool> selectionGuard(suppressSelectionPush_, true);
    emit clipSelectionRequested(item, context);
    return true;
}

bool TimelineEditorPanel::deleteSelectedClips()
{
    if (!canvas_)
        return false;
    const QSet<QUuid> guids = canvas_->selectedClipGuids();
    if (guids.isEmpty())
        return false;
    std::vector<ActionResult> results;
    results.reserve(static_cast<size_t>(guids.size()));
    for (const QUuid& guid : guids) {
        const int lane = findLaneOfClip(guid);
        ProjectItem* track = laneItem(lane);
        if (!track) {
            rejectInteraction(tr("The Clip is unavailable."));
            return false;
        }
        results.push_back(TimelineEditing::removeClip(
            &ProjectManager::instance(), track, guid, this));
    }
    if (!commitTimelineActions(std::move(results), tr("Delete Clips")))
        return false;
    canvas_->restoreSelectedClips({}, QUuid());
    return true;
}

bool TimelineEditorPanel::acceptAudioArrival(const QMimeData* mime, int index, bool commit, QString* message)
{
    const TimelineLane* row = lane(index);
    const QStringList files = AudioImportGate::extractAudioFiles(mime);
    if (!row || !row->group || files.isEmpty()) return false;
    *message = tr("Import into %1").arg(row->name) + QLatin1Char('\n')
        + PartArrivalText::importPreview(static_cast<int>(files.size()), row->item);
    return !commit || importAudioParts(files, index);
}

bool TimelineEditorPanel::importAudioParts(const QStringList& files, int laneIndex)
{
    ProjectItem* group = arrivalParent(laneIndex);
    const ProjectFileBinding* binding = group
        ? findFileBindingForItem(*ProjectManager::instance().currentProject(), group) : nullptr;
    const auto* command = binding ? ImportAssetsCommand::pushImport(files, binding, group) : nullptr;
    if (!command || command->successCount() <= 0) {
        rejectInteraction(tr("Audio import failed."));
        return false;
    }
    setStatusMessage(tr("Imported into %1").arg(group->name()), false);
    return true;
}

bool TimelineEditorPanel::importAudioFiles(const QStringList& files, int laneIndex,
                                           int64_t start, bool disableSnap)
{
    if (!isTrackLane(laneIndex)) {
        rejectInteraction(tr("The destination Track is unavailable."));
        return false;
    }
    ProjectItem* track = laneItem(laneIndex);
    const ImportPlacement placement = AudioImportGate::resolveImportParent(track);
    if (placement.kind != ImportPlacementKind::Parent || !placement.parent) {
        rejectInteraction(tr("Audio cannot be imported into this Track."));
        return false;
    }
    ProjectData* project = ProjectManager::instance().currentProject();
    const ProjectFileBinding* binding = project
        ? findFileBindingForItem(*project, placement.parent) : nullptr;
    if (!binding) {
        rejectInteraction(tr("Could not resolve an import target for the dropped files."));
        return false;
    }
    const int64_t origin = bounds()->originShift;
    auto* command = ImportAssetsCommand::pushImport(files, binding, placement.parent);
    if (!command || command->successCount() <= 0) {
        rejectInteraction(tr("Audio import failed."));
        return false;
    }
    bool placed = false;
    for (const QUuid& guid : command->importedItemGuids()) {
        ProjectItem* sound = ProjectManager::instance().findItemByGuid(guid);
        if (!sound)
            continue;
        const auto& clips = track->comp<VTrack>()->clips.items;
        const auto clip = std::find_if(clips.begin(), clips.end(),
            [sound](const Clip& entry) { return entry.targetGuid == sound->guid(); });
        if (clip == clips.end()
            || !moveClip(laneIndex, clip->clipGuid, laneIndex, start - (bounds()->originShift - origin), disableSnap))
            return false;
        placed = true;
    }
    if (!placed) {
        rejectInteraction(tr("Imported audio could not be placed as a Clip."));
        return false;
    }
    setStatusMessage(tr("Imported into %1").arg(track->name()), false);
    return true;
}

void TimelineEditorPanel::zoomAroundPixel(int canvasX, double factor)
{
    canvasX = std::clamp(canvasX, 0, std::max(0, canvas_->width() - 1));
    if (!std::isfinite(factor) || factor <= 0.0) return;
    const double anchor = double(canvasX) / std::max(1, canvas_->width() - 1);
    const auto focus = positionAtPixel(canvasX);
    const double previous = zoomPercent_;
    setZoomPercent(zoomPercent_ * factor);
    if (previous != zoomPercent_)
        setViewStart(focus.shifted(-anchor * viewSpan()));
}

void TimelineEditorPanel::setStatusMessage(const QString& text, bool error)
{
    statusMessage_ = error ? QString() : text;
    refreshStatusBar();
}

void TimelineEditorPanel::refreshStatusBar()
{
    const bool active = hasTimeline();
    addTrackButton_->setVisible(viewKind_ == ViewKind::Segment);
    zoomOutButton_->setEnabled(active && zoomPercent() > 100.0);
    zoomInButton_->setEnabled(active && zoomPercent() < maximumZoomPercent());
}

void TimelineEditorPanel::fitClips()
{
    setZoomPercent(100.0);
    setViewStart({viewOriginCoordinate()});
}

void TimelineEditorPanel::publishClipSelection()
{
    selectedLaneGuid_ = laneGuid(headerSelectedLane());
    selectedLanes_ = selectedLaneGuid_.isNull() ? QSet<QUuid>() : QSet<QUuid>{selectedLaneGuid_};
    laneAnchor_ = selectedLaneGuid_;
    refreshLaneSelectionChrome();
    refreshStatusBar();
}

void TimelineEditorPanel::bindDrillItem(ProjectItem* item)
{
    boundGuid_ = item->guid();
    boundItem_ = item;
    lanes_.clear();
    resetView();
    rebuild();
}

void TimelineEditorPanel::refreshBreadcrumbs()
{
    if (!breadcrumbLayout_)
        return;
    toolbar_->setVisible(!drillPath_.empty());
    while (QLayoutItem* item = breadcrumbLayout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    titleLabel_ = nullptr;

    struct Crumb {
        QString name;
        int depth = 0;
        bool current = false;
    };
    std::vector<Crumb> crumbs;
    auto& manager = ProjectManager::instance();
    QUuid rootGuid;
    if (!drillPath_.empty())
        rootGuid = drillPath_.front().timelineGuid;
    else if (boundItem_)
        rootGuid = boundItem_->guid();
    if (const ProjectItem* root = manager.findItemByGuid(rootGuid))
        crumbs.push_back({root->name(), 0, drillPath_.empty()});
    else if (boundItem_ && drillPath_.empty())
        crumbs.push_back({boundItem_->name(), 0, true});
    for (size_t i = 0; i < drillPath_.size(); ++i) {
        const ProjectItem* item = manager.findItemByGuid(drillPath_[i].targetGuid);
        crumbs.push_back({item ? item->name() : tr("Missing"),
                          static_cast<int>(i + 1),
                          i + 1 == drillPath_.size()});
    }
    if (crumbs.empty())
        crumbs.push_back({boundItem_ ? boundItem_->name() : tr("Timeline"), 0, true});

    const bool collapse = crumbs.size() > 4
        || (crumbs.size() > 2 && breadcrumbBar_->width() < 320);
    auto addSeparator = [this] {
        auto* separator = new QLabel(QStringLiteral("›"), breadcrumbBar_);
        separator->setObjectName(QStringLiteral("timelineBreadcrumbSeparator"));
        QtControlSkin::setSemanticProperty(separator, "textRole",
                                           QStringLiteral("muted"));
        breadcrumbLayout_->addWidget(separator);
    };
    auto addCrumb = [this](const Crumb& crumb) {
        if (crumb.current) {
            auto* label = new QLabel(crumb.name, breadcrumbBar_);
            label->setObjectName(QStringLiteral("timelineBreadcrumbCurrent"));
            label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            label->setToolTip(crumb.name);
            QtControlSkin::setSemanticProperty(label, "textRole",
                                               QStringLiteral("secondary"));
            breadcrumbLayout_->addWidget(label, 1);
            titleLabel_ = label;
            return;
        }
        auto* button = new QToolButton(breadcrumbBar_);
        button->setObjectName(QStringLiteral("timelineBreadcrumb"));
        button->setText(crumb.name);
        button->setToolTip(crumb.name);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        button->setAutoRaise(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setProperty("drillDepth", crumb.depth);
        QtControlSkin::setSemanticProperty(button, "textRole",
                                           QStringLiteral("secondary"));
        connect(button, &QToolButton::clicked, this, [this, depth = crumb.depth] {
            drillToDepth(depth);
        });
        breadcrumbLayout_->addWidget(button, 1);
    };

    QStringList fullPath;
    for (const Crumb& crumb : crumbs)
        fullPath << crumb.name;
    if (collapse) {
        addCrumb(crumbs.front());
        addSeparator();
        auto* ellipsis = new QLabel(QStringLiteral("…"), breadcrumbBar_);
        ellipsis->setObjectName(QStringLiteral("timelineBreadcrumbEllipsis"));
        ellipsis->setToolTip(fullPath.join(QStringLiteral(" › ")));
        QtControlSkin::setSemanticProperty(ellipsis, "textRole",
                                           QStringLiteral("muted"));
        breadcrumbLayout_->addWidget(ellipsis);
        addSeparator();
        addCrumb(crumbs.back());
    } else {
        for (size_t i = 0; i < crumbs.size(); ++i) {
            if (i > 0)
                addSeparator();
            addCrumb(crumbs[i]);
        }
    }
    if (!titleLabel_) {
        titleLabel_ = new QLabel(tr("Timeline"), breadcrumbBar_);
        titleLabel_->setObjectName(QStringLiteral("timelineTitle"));
        breadcrumbLayout_->addWidget(titleLabel_);
    }
    breadcrumbBar_->setToolTip(fullPath.join(QStringLiteral(" › ")));
}

bool TimelineEditorPanel::eventFilter(QObject* watched, QEvent* event)
{
    auto* laneResizeBar = qobject_cast<QFrame*>(watched);
    if (laneResizeBar && laneResizeBar->objectName() != QLatin1String("timelineLaneResizeBar"))
        laneResizeBar = nullptr;
    if (laneResizeBar) {
        const int lane = laneResizeBar->property("laneIndex").toInt();
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                laneResizeBar->setFocus(Qt::MouseFocusReason);
                laneResizeDrag_ = LaneResizeDrag{lane, mouse->globalPosition().toPoint().y(),
                    laneRect(lane).height(), laneHeights_.value(laneGuid(lane))};
                laneResizeBar->grabMouse();
                QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted", true);
                event->accept();
                return true;
            }
            break;
        }
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const bool released = event->type() == QEvent::MouseButtonRelease
                && mouse->button() == Qt::LeftButton;
            if (laneResizeDrag_ && (released || mouse->buttons().testFlag(Qt::LeftButton))) {
                setLaneHeight(laneResizeDrag_->lane, std::max(1, laneResizeDrag_->height
                    + mouse->globalPosition().toPoint().y() - laneResizeDrag_->pointerY));
                if (released) {
                    finishLaneResize(false);
                    QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted",
                        laneResizeBar->rect().contains(laneResizeBar->mapFromGlobal(
                            mouse->globalPosition().toPoint())));
                }
                event->accept();
                return true;
            }
            break;
        }
        case QEvent::MouseButtonDblClick:
            if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
                finishLaneResize(false);
                setLaneHeight(lane, 0);
                QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted",
                    laneResizeBar->rect().contains(laneResizeBar->mapFromGlobal(
                        static_cast<QMouseEvent*>(event)->globalPosition().toPoint())));
                event->accept();
                return true;
            }
            break;
        case QEvent::KeyPress:
            if (laneResizeDrag_ && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
                finishLaneResize(true);
                return true;
            }
            break;
        case QEvent::Enter:
            canvas_->clearHover();
            QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted", true);
            break;
        case QEvent::Leave:
            QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted",
                laneResizeDrag_ && laneResizeDrag_->lane == lane);
            break;
        case QEvent::Hide:
            finishLaneResize(true);
            QtControlSkin::setSemanticProperty(laneResizeBar, "highlighted", false);
            break;
        case QEvent::Wheel:
            scrollTracks(static_cast<QWheelEvent*>(event));
            return true;
        default:
            break;
        }
    }
    if ((watched == laneHost_ || watched == headerColumn_
            || watched->objectName() == QLatin1String("timelineLane"))
        && (event->type() == QEvent::Resize || event->type() == QEvent::Move)) {
        updateLaneResizeBars();
        canvas_->update();
    }
    if (watched == laneHeaderRulerResizeBar_ && dynamic_cast<QMouseEvent*>(event)) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const QPoint global = mouse->globalPosition().toPoint();
        const bool onCursorHandle = ruler_->cursorHandleRect().contains(ruler_->mapFromGlobal(global));
        if ((event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick)
            && !headerResizeDrag_)
            forwardingRulerPress_ = onCursorHandle;
        if (forwardingRulerPress_) {
            QMouseEvent mapped(mouse->type(), QPointF(ruler_->mapFromGlobal(global)), mouse->globalPosition(),
                               mouse->button(), mouse->buttons(), mouse->modifiers());
            QCoreApplication::sendEvent(ruler_, &mapped);
            if (event->type() == QEvent::MouseButtonRelease)
                forwardingRulerPress_ = false;
            return true;
        }
        if (event->type() == QEvent::MouseMove && !headerResizeDrag_) {
            laneHeaderRulerResizeBar_->setCursor(onCursorHandle ? ruler_->cursor() : QCursor(Qt::SplitHCursor));
            setLaneHeaderResizeHighlighted(!onCursorHandle);
        }
    }
    if (watched == laneHeaderResizeBar_ || watched == laneHeaderRulerResizeBar_) {
        auto* bar = static_cast<QWidget*>(watched);
        switch (event->type()) {
        case QEvent::MouseButtonPress: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                bar->setFocus(Qt::MouseFocusReason);
                headerResizeDrag_ = HeaderResizeDrag{mouse->globalPosition().toPoint().x(), laneHeaderWidth()};
                setLaneHeaderResizeHighlighted(true);
                event->accept();
                return true;
            }
            break;
        }
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const bool released = event->type() == QEvent::MouseButtonRelease
                && mouse->button() == Qt::LeftButton;
            if (headerResizeDrag_ && (released || mouse->buttons().testFlag(Qt::LeftButton))) {
                setLaneHeaderWidth(headerResizeDrag_->width
                    + mouse->globalPosition().toPoint().x() - headerResizeDrag_->pointerX);
                if (released) {
                    headerResizeDrag_.reset();
                    setLaneHeaderResizeHighlighted(bar->rect().contains(
                        bar->mapFromGlobal(mouse->globalPosition().toPoint())));
                }
                event->accept();
                return true;
            }
            break;
        }
        case QEvent::MouseButtonDblClick: {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                headerResizeDrag_.reset();
                resetLaneHeaderWidth();
                setLaneHeaderResizeHighlighted(bar->rect().contains(
                    bar->mapFromGlobal(mouse->globalPosition().toPoint())));
                event->accept();
                return true;
            }
            break;
        }
        case QEvent::Enter:
            canvas_->clearHover();
            setLaneHeaderResizeHighlighted(true);
            break;
        case QEvent::Leave:
            setLaneHeaderResizeHighlighted(headerResizeDrag_.has_value());
            break;
        case QEvent::Hide:
            headerResizeDrag_.reset();
            setLaneHeaderResizeHighlighted(false);
            break;
        default:
            break;
        }
    }
    if (watched == ruler_ && event->type() == QEvent::Hide && cursorValueEditor_)
        cursorValueEditor_->reject();
    if (watched == canvas_ && event->type() == QEvent::Resize)
        refreshVerticalRange();
    const bool navigationControl = watched == ruler_ || watched == horizontalScrollBar_
        || watched == zoomInButton_ || watched == zoomOutButton_
        || (viewKind_ == ViewKind::Track && watched == headerColumn_)
        || (viewKind_ == ViewKind::Segment && (watched == verticalScrollBar_ || watched == verticalTools_
            || watched == verticalZoomInButton_ || watched == verticalZoomOutButton_));
    if (hasTimeline() && navigationControl && event->type() == QEvent::Wheel) {
        auto* source = static_cast<QWheelEvent*>(event);
        if (viewKind_ == ViewKind::Segment
            && (watched == verticalScrollBar_ || watched == verticalTools_
                || watched == verticalZoomInButton_ || watched == verticalZoomOutButton_)
            && !source->modifiers().testFlag(Qt::ControlModifier)
            && !source->modifiers().testFlag(Qt::ShiftModifier)) {
            scrollTracks(source);
            return true;
        }
        if (watched == headerColumn_ && source->modifiers().testFlag(Qt::ShiftModifier)) {
            scrollTracks(source);
            return true;
        }
        QWheelEvent wheel(canvas_->mapFromGlobal(source->globalPosition()), source->globalPosition(),
            source->pixelDelta(), source->angleDelta(), source->buttons(), source->modifiers(),
            source->phase(), source->inverted(), source->source());
        QCoreApplication::sendEvent(canvas_, &wheel);
        event->setAccepted(wheel.isAccepted());
        return wheel.isAccepted();
    }
    if (hasTimeline() && navigationControl && event->type() == QEvent::Enter)
        canvas_->clearHover();
    if ((watched == timelinePage_ || (scrollArea_ && watched == scrollArea_->viewport()))
        && event->type() == QEvent::Resize)
        applyLaneHeaderWidth();
    if (event->type() == QEvent::Resize || event->type() == QEvent::FontChange) {
        if (auto* label = qobject_cast<QLabel*>(watched);
            label && label == titleLabel_) {
            label->setText(label->fontMetrics().elidedText(
                label->toolTip(), Qt::ElideRight, label->contentsRect().width()));
        } else if (auto* button = qobject_cast<QToolButton*>(watched);
                   button && button->objectName() == QLatin1String("timelineBreadcrumb")) {
            button->setText(button->fontMetrics().elidedText(
                button->toolTip(), Qt::ElideRight,
                std::max(0, button->width() - themeManager_->metrics().spacingSmall * 2)));
        }
    }
    if (FocusFilter::dispatch(this, watched, event) && event->type() == QEvent::FocusIn)
        emit panelFocused(panelId_);
    return QWidget::eventFilter(watched, event);
}

void TimelineEditorPanel::focusInEvent(QFocusEvent* event)
{
    emit panelFocused(panelId_);
    QWidget::focusInEvent(event);
}

void TimelineEditorPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    applyLaneHeaderWidth();
    refreshHorizontalRange();
    refreshTimelinePaint();
    refreshStatusBar();
}

void TimelineEditorPanel::rebuild()
{
    cancelMarkerInteraction();
    finishLaneResize(true);
    if (!boundItem_) {
        lanes_.clear();
        showState(ViewKind::Empty, {});
        return;
    }
    if (ProjectItem* owner = timelineOwner(boundItem_); owner != boundItem_) {
        bindOwner(owner, boundItem_->guid());
        return;
    }
    const TimelineValidation authoring = AuthoringPolicy::validateTimeline(
        *boundItem_, [](const QUuid& guid) {
            return ProjectManager::instance().findItemByGuid(guid);
        });
    if (!authoring) {
        lanes_.clear();
        showState(ViewKind::Unsupported,
                  tr("Unsupported arrangement. This timeline is read-only. %1")
                      .arg(authoring.message));
        return;
    }
    lanes_ = currentLanes();
    viewKind_ = boundItem_->type == ProjectItem::Type::Track ? ViewKind::Track : ViewKind::Segment;
    rebuildTimelinePage();
}

std::vector<TimelineLane> TimelineEditorPanel::currentLanes() const
{
    return buildTimelineLanes(*boundItem_, collapsedGroups_,
        currentWorldPlatformScope(PlatformContextService::instance().context()));
}

void TimelineEditorPanel::refreshTimeBar()
{
    timeBar_->setVisible(viewKind_ == ViewKind::Segment);
    if (viewKind_ == ViewKind::Segment) timeBar_->display(*boundItem_);
}

void TimelineEditorPanel::rebuildTimelinePage()
{
    invalidateModelCache();
    applyPresentation();
    refreshTimeBar();
    refreshBreadcrumbs();
    const auto selectedClips = canvas_->selectedClipGuids();
    const auto selectedAnchor = canvas_->selectedClipAnchor();
    qDeleteAll(laneResizeBars_);
    laneResizeBars_.clear();
    headerColumn_->rebuildRows();
    if (viewKind_ == ViewKind::Segment) {
        for (int index = 0; index < laneCount(); ++index) {
            if (!isTrackLane(index)) continue;
            auto* bar = new QFrame(laneHost_);
            bar->setObjectName(QStringLiteral("timelineLaneResizeBar"));
            bar->setProperty("laneIndex", index);
            bar->setCursor(Qt::SplitVCursor);
            bar->setFocusPolicy(Qt::ClickFocus);
            bar->setAccessibleName(tr("Resize track height"));
            bar->installEventFilter(this);
            auto* line = new HighlightLineOverlay(bar, Qt::Horizontal);
            line->followEdge(Qt::BottomEdge);
            line->bindProperty("highlighted");
            laneResizeBars_.push_back(bar);
        }
    }
    canvas_->restoreSelectedClips(selectedClips, selectedAnchor);
    if (canvas_->selectedClipGuids().isEmpty()) {
        QSet<QUuid> lanes = selectedLanes_;
        lanes.removeIf([this](const QUuid& guid) { return laneIndex(guid) < 0; });
        applyLaneSelection(lanes, lanes.contains(selectedLaneGuid_) ? selectedLaneGuid_ : QUuid());
    }
    applyThemeMetrics();
    refreshLaneSelectionChrome();
    stack_->setCurrentWidget(timelinePage_);
}

void TimelineEditorPanel::refreshTimelinePaint()
{
    if (ruler_)
        ruler_->refresh();
    if (canvas_)
        canvas_->update();
    if (headerColumn_)
        headerColumn_->update();
    refreshStatusBar();
}

void TimelineEditorPanel::refreshLaneChrome()
{
    invalidateModelCache();
    if (ProjectManager::instance().isClosing())
        return;
    if (markerDrag_) {
        const int index = markerIndex(markerDrag_->guid);
        if (index < 0 || markerPosition(index) != markerDrag_->originalPosition)
            cancelMarkerInteraction();
    }
    if (markerValueEditor_) {
        const int index = markerIndex(markerValueEditor_->property("markerGuid").toUuid());
        if (index < 0 || markerPosition(index) != markerValueEditor_->property("markerPosition").toLongLong())
            markerValueEditor_->reject();
    }
    if (boundItem_) {
        const bool supported = bool(AuthoringPolicy::validateTimeline(
            *boundItem_, [](const QUuid& guid) {
                return ProjectManager::instance().findItemByGuid(guid);
            }));
        if (supported == (viewKind_ == ViewKind::Unsupported)) {
            rebuild();
            return;
        }
    }
    if (hasTimeline()) {
        auto lanes = currentLanes();
        if (!std::equal(lanes.begin(), lanes.end(), lanes_.begin(), lanes_.end(),
                [](const TimelineLane& left, const TimelineLane& right) { return left.sameRow(right); })) {
            rebuild();
            return;
        }
        lanes_ = std::move(lanes);
        headerColumn_->refreshTexts();
        syncLaneGeometry();
        refreshBreadcrumbs();
        refreshTimeBar();
    }
    if (canvas_ && !canvas_->selectedClipGuids().isEmpty()) {
        canvas_->restoreSelectedClips(canvas_->selectedClipGuids(),
                                      canvas_->selectedClipAnchor());
        publishClipSelection();
    }
    refreshLaneSelectionChrome();
    refreshHorizontalRange();
    refreshTimelinePaint();
    refreshStatusBar();
}

void TimelineEditorPanel::syncLaneGeometry()
{
    headerColumn_->refreshRows();
    if (viewKind_ == ViewKind::Track) {
        canvas_->setMinimumHeight(0);
        laneHost_->setMinimumHeight(0);
        refreshVerticalRange();
        return;
    }
    const int contentHeight = laneLayout_->totalSizeHint().height();
    canvas_->setMinimumHeight(contentHeight);
    laneHost_->setMinimumHeight(contentHeight);
    laneHost_->resize(laneHost_->width(), std::max(contentHeight, scrollArea_->viewport()->height()));
    updateLaneResizeBars();
    refreshVerticalRange();
}

void TimelineEditorPanel::updateLaneResizeBars()
{
    const auto& metrics = themeManager_->metrics();
    for (auto* bar : laneResizeBars_) {
        const auto area = laneRect(bar->property("laneIndex").toInt());
        bar->setGeometry(0, area.bottom() + 1 - metrics.spacingXSmall,
            headerColumn_->width() - metrics.borderWidth, metrics.spacingXSmall);
        bar->setVisible(!area.isEmpty());
        bar->raise();
    }
}

void TimelineEditorPanel::finishLaneResize(bool cancel)
{
    if (!laneResizeDrag_) return;
    const auto drag = *laneResizeDrag_;
    laneResizeDrag_.reset();
    const auto bar = std::find_if(laneResizeBars_.begin(), laneResizeBars_.end(),
        [&drag](const QFrame* candidate) { return candidate->property("laneIndex").toInt() == drag.lane; });
    if (bar == laneResizeBars_.end()) return;
    (*bar)->releaseMouse();
    if (cancel) {
        const auto guid = laneGuid(drag.lane);
        if (drag.storedHeight > 0)
            laneHeights_.insert(guid, drag.storedHeight);
        else
            laneHeights_.remove(guid);
        syncLaneGeometry();
        refreshTimelinePaint();
    }
    QtControlSkin::setSemanticProperty(*bar, "highlighted", (*bar)->underMouse());
}

int64_t TimelineEditorPanel::contentEndCoordinate() const
{
    return viewRange().end;
}

void TimelineEditorPanel::invalidateModelCache()
{
    viewRangeValid_ = false;
    clipTargets_.clear();
    axesCache_.reset();
}

std::optional<TimelineSpan> TimelineEditorPanel::clipExtent() const
{
    std::optional<TimelineSpan> extent;
    if (bounds())
        visitTracks(*boundItem_, [&extent](const ProjectItem& track) {
            for (const Clip& clip : track.comp<VTrack>()->clips.items)
                extent = extent ? TimelineSpan{std::min(extent->start, clip.start), std::max(extent->end, clipEnd(clip))}
                                : TimelineSpan{clip.start, clipEnd(clip)};
        });
    return extent;
}

TimelineSpan TimelineEditorPanel::contentExtent() const
{
    TimelineSpan extent;
    if (const auto clips = clipExtent())
        extent = {std::min<int64_t>(0, clips->start), std::max<int64_t>(0, clips->end)};
    for (int marker = 0; marker < markerCount(); ++marker)
        extent.end = std::max(extent.end, markerPosition(marker));
    return extent;
}

const TimelineSpan& TimelineEditorPanel::viewRange() const
{
    if (viewRangeValid_)
        return viewRange_;
    TimelineSpan range = contentExtent();
    range.end = std::max(range.end, range.start + TimelineCoordinates::fromSeconds(
        VSegment::kDefaultDurationSeconds, effectiveTimeSpec(0)).value);
    const double room = std::ceil(NanosecondPosition{range.start}.distanceTo(range.end) / kEdgeRoomDivisor);
    range.start = NanosecondPosition{range.start}.shifted(-room).nanoseconds;
    range.end = NanosecondPosition{range.end}.shifted(room).nanoseconds;
    if (heldView_) {
        range.start = std::min(range.start, heldView_->start);
        range.end = std::max(range.end, heldView_->end);
    }
    if (viewRange_ != range) heldSpan_.reset();
    viewRange_ = range;
    viewRangeValid_ = true;
    return viewRange_;
}

void TimelineEditorPanel::refreshHorizontalRange()
{
    if (!horizontalScrollBar_ || !canvas_)
        return;
    zoomPercent_ = std::clamp(zoomPercent_, 100.0, maximumZoomPercent());
    const int page = std::clamp(int(std::lround(kScrollSteps * 100.0 / zoomPercent_)),
        1, kScrollSteps);
    const QSignalBlocker blocker(horizontalScrollBar_);
    horizontalScrollBar_->setRange(0, kScrollSteps - page);
    horizontalScrollBar_->setPageStep(page);
    horizontalScrollBar_->setSingleStep(std::max(1, page / 10));
    if (pendingHorizontalRatio_) {
        const double ratio = *pendingHorizontalRatio_;
        pendingHorizontalRatio_.reset();
        setHorizontalRatio(ratio);
    } else {
        setViewStart(viewStart_);
    }
    horizontalScrollBar_->show();
    horizontalSpacer_->show();
    horizontalScrollBar_->setEnabled(page < kScrollSteps);
    refreshStatusBar();
}

void TimelineEditorPanel::showState(ViewKind kind, const QString& text)
{
    cancelMarkerInteraction();
    cursorHovered_ = false;
    ToolTip::hideText();
    invalidateModelCache();
    finishLaneResize(true);
    qDeleteAll(laneResizeBars_);
    laneResizeBars_.clear();
    endCursorDrag();
    if (laneLayout_)
        clearLayout(laneLayout_);
    viewKind_ = kind;
    applyPresentation();
    refreshTimeBar();
    refreshBreadcrumbs();
    if (titleLabel_ && kind == ViewKind::Unsupported)
        titleLabel_->setText(tr("Timeline unavailable"));
    else if (titleLabel_ && !boundItem_)
        titleLabel_->clear();
    stateLabel_->setText(text);
    stack_->setCurrentWidget(stateLabel_);
    refreshStatusBar();
}

ProjectItem* TimelineEditorPanel::laneItem(int index) const
{
    const TimelineLane* row = lane(index);
    return row ? row->item : nullptr;
}

}
