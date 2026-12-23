#include "TransitionFadeEditor.h"
#include "TransitionFadeTimeline.h"
#include "TransitionWhenLateDiagram.h"

#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/ContextInfo.h"
#include "Core/ProjectManager.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeLayout.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/DecimalSpinBox.h"
#include "Widgets/Common/NumericToolTip.h"
#include "Widgets/Common/SegmentedControl.h"

#include <QButtonGroup>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace harken::studio {
namespace {

constexpr double kMaximumSeconds = 600.0;
constexpr double kScrollUnitsPerSecond = 1000.0;
constexpr int kSecondsDecimals = 3;
constexpr double kSecondsStep = 0.01;

size_t slot(TransitionFadeSide side)
{
    return static_cast<size_t>(side);
}

bool sameSeconds(double left, double right)
{
    const double scale = std::pow(10.0, kSecondsDecimals);
    return std::llround(left * scale) == std::llround(right * scale);
}

QLabel* createLabel(const QString& text, const QString& role, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    QtControlSkin::setSemanticProperty(label, "textRole", role);
    return label;
}

}

TransitionFadeEditor::TransitionFadeEditor(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("transitionFadeEditor"));
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    auto* scrollArea = new QScrollArea(this);
    scrollArea->setWidgetResizable(true);
    scrollArea->setFrameShape(QFrame::NoFrame);
    scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    root->addWidget(scrollArea);
    auto* content = new QWidget(scrollArea);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section);
    layout->addWidget(buildViewport(), 1);
    layout->addWidget(buildFields());
    scrollArea->setWidget(content);

    connect(timeline_, &TransitionFadeTimeline::fadePreviewed, this,
            [this](TransitionFadeSide side, const TransitionFadeDef& fade) { refreshFade(side, {fade}); });
    connect(timeline_, &TransitionFadeTimeline::fadeCommitted, this,
            [this](TransitionFadeSide side, const TransitionFadeDef& fade) {
        editFade(side, [&fade](TransitionFadeDef& edited) { edited = fade; });
    });
    connect(timeline_, &TransitionFadeTimeline::gestureFinished, this, &TransitionFadeEditor::refresh);
    connect(timeline_, &TransitionFadeTimeline::viewChanged, this, &TransitionFadeEditor::refreshScroll);
    connect(scroll_, &QScrollBar::valueChanged, this, [this](int value) {
        timeline_->setViewStart(value / kScrollUnitsPerSecond);
    });
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged, this, &TransitionFadeEditor::refreshTheme);
    refreshTheme();

    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(0);
    connect(&refreshTimer_, &QTimer::timeout, this, &TransitionFadeEditor::refresh);
    const auto scheduleRefresh = [this] {
        if (!containerGuid_.isNull()) refreshTimer_.start();
    };
    auto& manager = ProjectManager::instance();
    connect(&manager, &ProjectManager::itemPropertyChanged, this,
            [this, scheduleRefresh](ProjectItem* item, const QString& property, const QObject*) {
        if (TransitionRuleEditing::affectsPreview(property)
            || (item && item->guid() == containerGuid_ && TransitionRuleEditing::affectsRules(property)))
            scheduleRefresh();
    });
    connect(&manager, &ProjectManager::itemCreated, this, scheduleRefresh);
    connect(&manager, &ProjectManager::itemRenamed, this, scheduleRefresh);
    connect(&manager, &ProjectManager::itemMoved, this, scheduleRefresh);
    connect(&manager, &ProjectManager::itemDeleted, this, scheduleRefresh);
    connect(&AssetRegistry::instance(), &AssetRegistry::assetModified, this, scheduleRefresh);
    connect(&manager, &ProjectManager::activePropertyEditsFinishing, timeline_,
            &TransitionFadeTimeline::finishGesture);
}

QWidget* TransitionFadeEditor::buildViewport()
{
    auto* viewport = new QFrame(this);
    viewport->setObjectName(QStringLiteral("transitionFadeViewport"));
    viewport->setFrameShape(QFrame::NoFrame);
    auto* layout = new QVBoxLayout(viewport);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    timeline_ = new TransitionFadeTimeline(viewport);
    ContextInfo::tag(timeline_, ContextTopic::forPanel(QStringLiteral("transition.fade")));
    layout->addWidget(timeline_, 1);

    auto* controls = new QFrame(viewport);
    controls->setObjectName(QStringLiteral("transitionFadeScrollControls"));
    controls->setFrameShape(QFrame::NoFrame);
    auto* controlsLayout = new QHBoxLayout(controls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(0);
    const auto zoomButton = [this, controls](const QString& name, const QString& text, double factor) {
        auto* button = new QToolButton(controls);
        button->setObjectName(name);
        button->setToolTip(text);
        button->setAccessibleName(text);
        button->setAutoRaise(true);
        button->setProperty("flatIconButton", true);
        button->setCursor(Qt::PointingHandCursor);
        connect(button, &QToolButton::clicked, this, [this, factor] { timeline_->zoomBy(factor); });
        return button;
    };
    zoomIn_ = zoomButton(QStringLiteral("transitionFadeZoomIn"), tr("Zoom in time"), 2.0);
    zoomOut_ = zoomButton(QStringLiteral("transitionFadeZoomOut"), tr("Zoom out time"), 0.5);
    scroll_ = new QScrollBar(Qt::Horizontal, controls);
    scroll_->setObjectName(QStringLiteral("transitionFadeHorizontalScroll"));
    QtControlSkin::setSemanticProperty(scroll_, "scrollRole", QStringLiteral("canvas"));
    controlsLayout->addWidget(zoomIn_);
    controlsLayout->addWidget(scroll_, 1);
    controlsLayout->addWidget(zoomOut_);
    layout->addWidget(controls);
    return viewport;
}

QWidget* TransitionFadeEditor::buildFields()
{
    auto* fields = new QWidget(this);
    auto* grid = new QGridLayout(fields);
    grid->setContentsMargins(0, 0, 0, 0);
    ThemeLayout::horizontalSpacing(grid, ThemeLayout::Space::Section);
    ThemeLayout::verticalSpacing(grid, ThemeLayout::Space::Control);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);
    grid->addWidget(createLabel(tr("Start (s)"), QStringLiteral("secondary"), fields), 0, 1);
    grid->addWidget(createLabel(tr("Duration (s)"), QStringLiteral("secondary"), fields), 0, 2);
    buildFadeRow(grid, 1, TransitionFadeSide::Out);
    buildFadeRow(grid, 2, TransitionFadeSide::In);
    buildWhenLateRow(grid, 3);
    return fields;
}

void TransitionFadeEditor::buildFadeRow(QGridLayout* grid, int row, TransitionFadeSide side)
{
    const bool out = side == TransitionFadeSide::Out;
    const TransitionFieldId id = out ? TransitionFieldId::FadeOut : TransitionFieldId::FadeIn;
    const QString name = out ? QStringLiteral("transitionFadeOut") : QStringLiteral("transitionFadeIn");
    auto* label = createLabel(out ? tr("Fade-Out") : tr("Fade-In"), QStringLiteral("formLabel"), this);
    label->setToolTip(TransitionText::description(id));
    FadeRow& fields = fades_[slot(side)];
    fields.start = createSpin(name + QStringLiteral("Start"), -kMaximumSeconds);
    fields.duration = createSpin(name + QStringLiteral("Duration"), 0.0);
    fields.start->setAccessibleName(tr("%1 Start").arg(label->text()));
    fields.duration->setAccessibleName(tr("%1 Duration").arg(label->text()));
    fields.reason = createReason(name + QStringLiteral("Reason"));
    for (QWidget* widget : std::initializer_list<QWidget*>{label, fields.start, fields.duration, fields.reason})
        ContextInfo::tag(widget, ContextTopic::forPanel(QStringLiteral("transition.fade")));
    grid->addWidget(label, row, 0);
    grid->addWidget(fields.start, row, 1);
    grid->addWidget(fields.duration, row, 2);
    grid->addWidget(fields.reason, row, 1, 1, 2);
    connect(fields.start, &QDoubleSpinBox::valueChanged, this, [this, side](double value) {
        editFade(side, [value](TransitionFadeDef& fade) { fade.offsetSeconds = float(value); });
    });
    connect(fields.duration, &QDoubleSpinBox::valueChanged, this, [this, side](double value) {
        editFade(side, [value](TransitionFadeDef& fade) { fade.durationSeconds = float(value); });
    });
}

void TransitionFadeEditor::buildWhenLateRow(QGridLayout* grid, int row)
{
    auto* label = createLabel(tr("When Late"), QStringLiteral("formLabel"), this);
    label->setToolTip(TransitionText::description(TransitionFieldId::WhenLate));
    ThemeManager::instance().bindMetrics(label, [label](const ThemeMetrics&) {
        label->setFixedHeight(QtControlSkin::current().fieldHeight());
    });
    whenLate_ = new QWidget(this);
    auto* layout = new QVBoxLayout(whenLate_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    whenLateChoice_ = new SegmentedControl(whenLate_);
    whenLateChoice_->setObjectName(QStringLiteral("transitionFadeWhenLate"));
    QList<QPair<QString, QVariant>> options;
    for (const TransitionWhenLate value : {TransitionWhenLate::Postpone, TransitionWhenLate::StayOnTime})
        options.append({TransitionText::name(value), static_cast<int>(value)});
    whenLateChoice_->setOptions(options);
    for (int index = 0; auto* button = whenLateChoice_->button(index); ++index)
        button->setToolTip(TransitionText::description(
            static_cast<TransitionWhenLate>(button->property("segmentValue").toInt())));
    whenLateDiagram_ = new TransitionWhenLateDiagram(whenLate_);
    layout->addWidget(whenLateChoice_);
    layout->addWidget(whenLateDiagram_);
    whenLateReason_ = createReason(QStringLiteral("transitionFadeWhenLateReason"));
    for (QWidget* widget : std::initializer_list<QWidget*>{label, whenLate_, whenLateReason_})
        ContextInfo::tag(widget, ContextTopic::forPanel(QStringLiteral("transition.whenLate")));
    grid->addWidget(label, row, 0, Qt::AlignTop);
    grid->addWidget(whenLate_, row, 1, 1, 2);
    grid->addWidget(whenLateReason_, row, 1, 1, 2);
    connect(whenLateChoice_->buttonGroup(), &QButtonGroup::buttonClicked, this, [this](QAbstractButton* button) {
        editWhenLate(static_cast<TransitionWhenLate>(button->property("segmentValue").toInt()));
    });
    connect(whenLateDiagram_, &TransitionWhenLateDiagram::picked, this, &TransitionFadeEditor::editWhenLate);
}

QLabel* TransitionFadeEditor::createReason(const QString& name)
{
    auto* label = createLabel({}, QStringLiteral("muted"), this);
    label->setObjectName(name);
    label->setWordWrap(true);
    ThemeManager::instance().bindMetrics(label, [label](const ThemeMetrics&) {
        label->setMinimumHeight(QtControlSkin::current().fieldHeight());
    });
    label->hide();
    return label;
}

QDoubleSpinBox* TransitionFadeEditor::createSpin(const QString& name, double minimum)
{
    auto* spin = new DecimalSpinBox(this);
    spin->setObjectName(name);
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setDecimals(kSecondsDecimals);
    spin->setSingleStep(kSecondsStep);
    spin->setRange(minimum, kMaximumSeconds);
    spin->setKeyboardTracking(false);
    spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    new NumericToolTip(spin, QStringLiteral("s"));
    return spin;
}

void TransitionFadeEditor::bindRule(const QUuid& containerGuid, const TransitionEndpoints& endpoints)
{
    const bool changed = containerGuid_ != containerGuid || endpoints_ != endpoints;
    if (changed) {
        timeline_->finishGesture(false);
        followed_.reset();
    }
    containerGuid_ = containerGuid;
    endpoints_ = endpoints;
    refresh();
    if (changed) timeline_->fitView();
}

void TransitionFadeEditor::clear()
{
    bindRule({}, {});
}

ProjectItem* TransitionFadeEditor::container() const
{
    ProjectItem* item = containerGuid_.isNull() ? nullptr
        : ProjectManager::instance().findItemByGuid(containerGuid_);
    return item && TransitionSemantics::applies(*item) ? item : nullptr;
}

const TransitionRuleDef* TransitionFadeEditor::rule() const
{
    return TransitionRuleEditing::find(container(), endpoints_);
}

bool TransitionFadeEditor::hasRule() const
{
    return rule() != nullptr;
}

void TransitionFadeEditor::followRule()
{
    const TransitionTableDef* table = TransitionRuleEditing::table(container());
    if (!table) return;
    if (table->indexOf(endpoints_) < 0 && followed_ && table->rules.size() == ruleCount_) {
        const TransitionRuleDef& candidate = table->rules[static_cast<size_t>(followedIndex_)];
        TransitionRuleDef expected = *followed_;
        static_cast<TransitionEndpoints&>(expected) = candidate.endpoints();
        const auto left = [owner = container()](const TransitionEndpoint& endpoint) {
            return endpoint.isChild() && std::none_of(owner->children().begin(), owner->children().end(),
                [&endpoint](const auto& child) { return child->guid() == endpoint.child; });
        };
        if (candidate == expected
            && (candidate.source == followed_->source || candidate.target == followed_->target
                || (left(followed_->source) && left(followed_->target))))
            endpoints_ = candidate.endpoints();
    }
    followedIndex_ = table->indexOf(endpoints_);
    followed_ = followedIndex_ < 0 ? std::nullopt
        : std::optional(table->rules[static_cast<size_t>(followedIndex_)]);
    ruleCount_ = table->rules.size();
}

void TransitionFadeEditor::refresh()
{
    refreshTimer_.stop();
    const TransitionEndpoints before = endpoints_;
    followRule();
    if (const TransitionRuleDef* current = rule()) {
        const TransitionPreview preview = buildTransitionPreview(*container(), *current);
        timeline_->setPreview(preview);
        refreshFade(TransitionFadeSide::Out, preview.rule.fadeOut);
        refreshFade(TransitionFadeSide::In, preview.rule.fadeIn);
        refreshWhenLate(preview.rule.whenLate);
    } else {
        timeline_->finishGesture(false);
    }
    if (endpoints_ != before || hasRule() != available_) {
        available_ = hasRule();
        emit ruleChanged();
    }
}

void TransitionFadeEditor::refreshFade(TransitionFadeSide side, const TransitionField<TransitionFadeDef>& field)
{
    const FadeRow& fields = fades_[slot(side)];
    fields.start->setVisible(field.used());
    fields.duration->setVisible(field.used());
    fields.reason->setVisible(!field.used());
    if (!field.used()) {
        fields.reason->setText(TransitionText::reason(
            side == TransitionFadeSide::Out ? TransitionFieldId::FadeOut : TransitionFieldId::FadeIn,
            field.reason));
        return;
    }
    const auto show = [](QDoubleSpinBox* spin, double value) {
        if (sameSeconds(spin->value(), value)) return;
        const QSignalBlocker blocker(spin);
        spin->setValue(value);
    };
    show(fields.start, field.value.offsetSeconds);
    show(fields.duration, field.value.durationSeconds);
}

void TransitionFadeEditor::refreshWhenLate(const TransitionField<TransitionWhenLate>& field)
{
    whenLate_->setVisible(field.used());
    whenLateReason_->setVisible(!field.used());
    whenLateReason_->setText(TransitionText::reason(TransitionFieldId::WhenLate, field.reason));
    whenLateDiagram_->setValue(field.value);
    for (int index = 0; auto* button = whenLateChoice_->button(index); ++index)
        button->setChecked(button->property("segmentValue").toInt() == static_cast<int>(field.value));
}

void TransitionFadeEditor::refreshScroll()
{
    const QSignalBlocker blocker(scroll_);
    const double span = timeline_->viewSpan();
    scroll_->setRange(int(std::floor(timeline_->contentStart() * kScrollUnitsPerSecond)),
                      int(std::ceil((timeline_->contentEnd() - span) * kScrollUnitsPerSecond)));
    scroll_->setPageStep(int(std::lround(span * kScrollUnitsPerSecond)));
    scroll_->setSingleStep(std::max(1, scroll_->pageStep() / 10));
    scroll_->setValue(int(std::lround(timeline_->viewStart() * kScrollUnitsPerSecond)));
}

void TransitionFadeEditor::refreshTheme()
{
    auto& theme = ThemeManager::instance();
    const int extent = scroll_->sizeHint().height();
    const ThemeAssetVariant variant{QSize(extent, extent), devicePixelRatioF(), 0, theme.colors().textPrimary};
    zoomIn_->setIcon(theme.resolveIcon(QString::fromLatin1(ThemeAssetIds::TableAdd), variant).icon);
    zoomOut_->setIcon(theme.resolveIcon(QString::fromLatin1(ThemeAssetIds::TableRemove), variant).icon);
    for (QToolButton* button : {zoomIn_, zoomOut_}) {
        button->setFixedSize(extent, extent);
        button->setIconSize(QSize(extent, extent));
    }
}

void TransitionFadeEditor::editFade(TransitionFadeSide side, const std::function<void(TransitionFadeDef&)>& edit)
{
    const bool out = side == TransitionFadeSide::Out;
    TransitionRuleEditing::update(container(), endpoints_, [&](TransitionRuleDef& edited) {
        edit(out ? edited.fadeOut : edited.fadeIn);
    }, out ? tr("Set Transition Fade-Out") : tr("Set Transition Fade-In"), this);
    refresh();
}

void TransitionFadeEditor::editWhenLate(TransitionWhenLate value)
{
    TransitionRuleEditing::update(container(), endpoints_, [value](TransitionRuleDef& edited) {
        edited.whenLate = value;
    }, tr("Set Transition When Late"), this);
    refresh();
}

}
