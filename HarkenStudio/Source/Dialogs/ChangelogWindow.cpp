#include "ChangelogWindow.h"

#include "Core/AppSettings.h"
#include "Core/FontManager.h"
#include "Core/HelpCatalog.h"
#include "Core/ThemeLayout.h"
#include "Core/ThemeManager.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextFrame>
#include <QVBoxLayout>

namespace harken::studio {

namespace {

constexpr qreal kVersionTitleScale = 1.35;
constexpr int kLineHeightPercent = 120;

}

void ChangelogWindow::open(QWidget* parent)
{
    auto* window = parent->findChild<ChangelogWindow*>(Qt::FindDirectChildrenOnly);
    if (!window)
        window = new ChangelogWindow(parent);
    window->show();
    window->raise();
    window->activateWindow();
}

ChangelogWindow::ChangelogWindow(QWidget* parent)
    : BaseDialog(parent)
{
    setObjectName(QStringLiteral("changelogWindow"));
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Changelog"));
    const auto& metrics = ThemeManager::instance().metrics();
    resize(metrics.dialog.preferredWidth, metrics.dialog.preferredHeight);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* content = new QWidget(this);
    content->setAttribute(Qt::WA_StyledBackground);
    content->setProperty("surfaceRole", QStringLiteral("content"));
    auto* contentLayout = new QVBoxLayout(content);
    view_ = new QTextBrowser(content);
    view_->setObjectName(QStringLiteral("changelogText"));
    view_->setFrameShape(QFrame::NoFrame);
    view_->setOpenExternalLinks(true);
    contentLayout->addWidget(view_);
    root->addWidget(content, 1);

    footer_ = new QWidget(this);
    auto* footerLayout = new QHBoxLayout(footer_);
    link_ = new QLabel(footer_);
    link_->setObjectName(QStringLiteral("changelogDetailsLink"));
    link_->setTextFormat(Qt::RichText);
    link_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    link_->setOpenExternalLinks(true);
    footerLayout->addWidget(link_);
    footerLayout->addStretch(1);
    root->addWidget(footer_);

    ThemeManager::instance().bindMetrics(contentLayout, [contentLayout](const ThemeMetrics& metrics) {
        contentLayout->setContentsMargins(metrics.spacingLarge, metrics.spacingLarge,
                                          metrics.layout.controlGap, 0);
    });
    ThemeManager::instance().bindMetrics(footerLayout, [footerLayout](const ThemeMetrics& metrics) {
        footerLayout->setContentsMargins(metrics.spacingLarge, metrics.layout.panelPadding,
                                         metrics.spacingLarge, metrics.layout.panelPadding);
    });
    connect(&AppSettings::instance(), &AppSettings::languageChanged, this, &ChangelogWindow::render);
    connect(&FontManager::instance(), &FontManager::fontChanged, this, &ChangelogWindow::render);
    render();
}

void ChangelogWindow::render()
{
    const Changelog changelog = HelpCatalog::changelog();
    const ThemeMetrics& metrics = ThemeManager::instance().metrics();
    const FontManager& fonts = FontManager::instance();
    const QString version = changelog.isReleased() ? changelog.version : tr("(Current)");

    view_->setFont(fonts.getFont(FontRole::Body));
    QTextDocument* document = view_->document();
    document->setIndentWidth(metrics.spacingLarge);
    document->setMarkdown(QStringLiteral("# Harken Studio %1\n\n%2").arg(version, changelog.body),
                          QTextDocument::MarkdownDialectCommonMark);

    QTextFrameFormat page = document->rootFrame()->frameFormat();
    page.setMargin(0);
    page.setRightMargin(metrics.spacingMedium);
    page.setBottomMargin(metrics.spacingLarge);
    document->rootFrame()->setFrameFormat(page);

    for (QTextBlock block = document->begin(); block.isValid(); block = block.next()) {
        QTextCursor cursor(block);
        QTextBlockFormat format = block.blockFormat();
        const int level = format.headingLevel();
        format.setLineHeight(kLineHeightPercent, QTextBlockFormat::ProportionalHeight);
        format.setTopMargin(level > 1 ? metrics.spacingLarge : 0);
        format.setBottomMargin(metrics.spacingSmall);
        cursor.setBlockFormat(format);
        if (level == 0)
            continue;
        QFont font = fonts.getFont(FontRole::Title);
        if (level == 1)
            font.setPointSizeF(font.pointSizeF() * kVersionTitleScale);
        QTextCharFormat text;
        text.setFont(font);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        cursor.setCharFormat(text);
    }
    view_->moveCursor(QTextCursor::Start);

    footer_->setVisible(!changelog.link.isEmpty());
    link_->setText(QStringLiteral("<a href=\"%1\">%2</a>")
                       .arg(changelog.link.toString(QUrl::FullyEncoded).toHtmlEscaped(),
                            tr("View Details Online")));
}

}
