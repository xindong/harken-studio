#include "PlaybackControls.h"
#include "PreviewModeToggle.h"

#include "Core/ContextInfo.h"
#include "Core/ItemTypeCatalog.h"
#include "Core/ProjectManager.h"
#include "Core/ShortcutManager.h"
#include "Core/ThemeAssetCatalog.h"
#include "Core/ThemeManager.h"

#include <QHBoxLayout>
#include <QIconEngine>
#include <QStyle>
#include <QStyleOption>
#include <QStylePainter>
#include <QToolButton>

namespace harken::studio {

namespace {

class DisabledVariantIconEngine final : public QIconEngine
{
public:
    DisabledVariantIconEngine(QIcon normal, QIcon disabled)
        : normal_(std::move(normal)), disabled_(std::move(disabled)) {}
    QIconEngine* clone() const override { return new DisabledVariantIconEngine(normal_, disabled_); }
    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State state) override
    {
        pick(mode).paint(painter, rect, Qt::AlignCenter, mode, state);
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return pick(mode).pixmap(size, mode, state);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override
    {
        return pick(mode).pixmap(size, scale, mode, state);
    }
    QSize actualSize(const QSize& size, QIcon::Mode mode, QIcon::State state) override
    {
        return pick(mode).actualSize(size, mode, state);
    }

private:
    const QIcon& pick(QIcon::Mode mode) const { return mode == QIcon::Disabled ? disabled_ : normal_; }

    QIcon normal_;
    QIcon disabled_;
};

}

PlaybackControls::PlaybackControls(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("playbackControls"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(1);
    layout->setSizeConstraint(QLayout::SetFixedSize);

    previewModeToggle_ = new PreviewModeToggle(this);
    layout->addWidget(previewModeToggle_);
    playBtn_ = new QToolButton(this);
    stopBtn_ = new QToolButton(this);
    resetBtn_ = new QToolButton(this);
    playBtn_->setObjectName(QStringLiteral("playBtn"));
    stopBtn_->setObjectName(QStringLiteral("stopBtn"));
    resetBtn_->setObjectName(QStringLiteral("resetBtn"));
    playBtn_->setAccessibleName(tr("Play"));
    stopBtn_->setAccessibleName(tr("Stop"));
    resetBtn_->setAccessibleName(tr("Reset container selection"));
    stopBtn_->setToolTip(tr("Stop"));
    resetBtn_->setEnabled(false);
    for (auto* button : {playBtn_, stopBtn_, resetBtn_}) {
        button->setProperty("flatIconButton", true);
        ThemeManager::instance().bindMetrics(button, [button](const ThemeMetrics& metrics) {
            button->setFixedWidth(qMax(metrics.control.largeHeight, metrics.iconExtent + 2 * metrics.borderWidth));
            button->setIconSize(QSize(metrics.iconExtent, metrics.iconExtent));
        });
        button->setAutoRaise(true);
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setCursor(Qt::PointingHandCursor);
        button->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(button);
    }
    connect(playBtn_, &QToolButton::clicked, this, &PlaybackControls::playClicked);
    connect(stopBtn_, &QToolButton::clicked, this, &PlaybackControls::stopClicked);
    connect(resetBtn_, &QToolButton::clicked, this, &PlaybackControls::resetClicked);
    ContextInfo::tag(playBtn_, ContextTopic::forPanel(QStringLiteral("audition.play")));
    ContextInfo::tag(stopBtn_, ContextTopic::forPanel(QStringLiteral("audition.stop")));
    ContextInfo::tag(resetBtn_, ContextTopic::forPanel(QStringLiteral("audition.reset")));
    connect(&ThemeManager::instance(), &ThemeManager::appearanceChanged,
            this, &PlaybackControls::applyTheme);
    connect(&ShortcutManager::instance(), &ShortcutManager::shortcutChanged,
            this, [this](const QString& id, const QKeySequence&) {
                if (id == Shortcuts::PlayStop || id == Shortcuts::PlaybackReset)
                    refreshShortcuts();
            });
    connect(&ShortcutManager::instance(), &ShortcutManager::shortcutsReset,
            this, &PlaybackControls::refreshShortcuts);
    auto& projects = ProjectManager::instance();
    connect(&projects, &ProjectManager::projectOpened, this, &PlaybackControls::refreshPreviewModeToggle);
    connect(&projects, &ProjectManager::projectClosed, this, &PlaybackControls::refreshPreviewModeToggle);
    refreshPreviewModeToggle();
    setAuditionTarget(nullptr);
    setPlaying(false);
    applyTheme();
    refreshShortcuts();
}

void PlaybackControls::paintEvent(QPaintEvent*)
{
    QStyleOption option;
    option.initFrom(this);
    QStylePainter painter(this);
    painter.setClipRegion(childrenRegion());
    painter.drawPrimitive(QStyle::PE_Widget, option);
}

void PlaybackControls::setAuditionTarget(ProjectItem* item)
{
    const bool playable = item && ItemTypeCatalog::isAuditionable(item->type);
    playBtn_->setEnabled(playable);
}

void PlaybackControls::setPlaying(bool playing)
{
    playBtn_->setProperty("playing", playing);
    playBtn_->style()->unpolish(playBtn_);
    playBtn_->style()->polish(playBtn_);
    playBtn_->update();
}

void PlaybackControls::setResetEnabled(bool enabled)
{
    resetBtn_->setEnabled(enabled);
}

bool PlaybackControls::isResetEnabled() const
{
    return resetBtn_->isEnabled();
}

void PlaybackControls::applyTheme()
{
    auto& manager = ThemeManager::instance();
    const auto& colors = manager.snapshot()->ui.colors;
    const auto apply = [&](QToolButton* button, const char* asset, const QColor& color) {
        const auto resolve = [&](const QColor& tint) {
            return manager.resolveIcon(QString::fromLatin1(asset),
                ThemeAssetVariant{button->iconSize(), devicePixelRatioF(), 0, tint}).icon;
        };
        const int gray = qGray(color.rgb());
        button->setIcon(QIcon(new DisabledVariantIconEngine(
            resolve(color), resolve(QColor(gray, gray, gray, color.alpha())))));
    };
    apply(playBtn_, ThemeAssetIds::AuditionPlay, colors.toolPlay);
    apply(stopBtn_, ThemeAssetIds::AuditionStop, colors.toolStop);
    apply(resetBtn_, ThemeAssetIds::AuditionReset, colors.toolReset);
}

void PlaybackControls::refreshPreviewModeToggle()
{
    const bool visible = ProjectManager::instance().isProjectOpen();
    previewModeToggle_->setVisible(visible);
    playBtn_->setProperty("clusterStart", !visible);
    playBtn_->style()->unpolish(playBtn_);
    playBtn_->style()->polish(playBtn_);
}

void PlaybackControls::refreshShortcuts()
{
    auto& shortcuts = ShortcutManager::instance();
    const QString play = shortcuts.shortcut(Shortcuts::PlayStop).toString(QKeySequence::NativeText);
    playBtn_->setToolTip(play.isEmpty() ? tr("Play/Stop") : tr("Play/Stop (%1)").arg(play));
    const QString reset = shortcuts.shortcut(Shortcuts::PlaybackReset).toString(QKeySequence::NativeText);
    resetBtn_->setToolTip(reset.isEmpty()
        ? tr("Reset container selection")
        : tr("Reset container selection (%1)").arg(reset));
}

}
