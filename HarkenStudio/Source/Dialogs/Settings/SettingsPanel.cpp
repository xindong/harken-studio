
#include "Dialogs/Settings/SettingsPanel.h"
#include "Core/ThemeLayout.h"

#include "Core/ContextInfo.h"
#include "Widgets/Common/SearchField.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace harken::studio {

namespace {

class SettingsCategoryList final : public QListWidget
{
public:
    SettingsCategoryList(QScrollBar* outerScrollBar, QWidget* parent)
        : QListWidget(parent), outerScrollBar_(outerScrollBar)
    {
        outerScrollBar_->hide();
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        connect(verticalScrollBar(), &QScrollBar::valueChanged, outerScrollBar_, &QScrollBar::setValue);
        connect(outerScrollBar_, &QScrollBar::valueChanged, verticalScrollBar(), &QScrollBar::setValue);
    }

protected:
    void updateGeometries() override
    {
        QListWidget::updateGeometries();
        const auto* bar = verticalScrollBar();
        const QSignalBlocker blocker(outerScrollBar_);
        outerScrollBar_->setRange(bar->minimum(), bar->maximum());
        outerScrollBar_->setPageStep(bar->pageStep());
        outerScrollBar_->setSingleStep(bar->singleStep());
        outerScrollBar_->setValue(bar->value());
        outerScrollBar_->setVisible(bar->minimum() < bar->maximum());
    }

    QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex& index, const QEvent*) const override
    {
        return index.isValid() ? QItemSelectionModel::ClearAndSelect : QItemSelectionModel::NoUpdate;
    }

    void scrollContentsBy(int dx, int dy) override
    {
        QListWidget::scrollContentsBy(dx, dy);
        viewport()->update();
    }

    void paintEvent(QPaintEvent* event) override
    {
        QListWidget::paintEvent(event);
        const auto& theme = ThemeManager::instance();
        const QRect bounds = viewport()->rect();
        const int width = theme.metrics().borderWidth;
        const QRect divider(isRightToLeft() ? 0 : bounds.width() - width, 0, width, bounds.height());
        const QRect current = visualRect(currentIndex());
        QRegion edges = QRegion(divider).subtracted(current);
        if (outerScrollBar_->isVisibleTo(parentWidget()))
            edges += QRect(isRightToLeft() ? bounds.width() - width : 0, 0, width, bounds.height());
        if (current.intersects(bounds)) {
            if (current.top() > bounds.top())
                edges += QRect(0, current.top(), bounds.width(), width);
            if (current.bottom() < bounds.bottom() || horizontalScrollBar()->isVisibleTo(this))
                edges += QRect(0, current.bottom() - width + 1, bounds.width(), width);
        }
        QPainter painter(viewport());
        painter.setClipRegion(edges);
        painter.fillRect(bounds, theme.colors().borderZone);
    }

private:
    QScrollBar* outerScrollBar_;
};

}

SettingsPanel::SettingsPanel(QWidget* parent)
    : QWidget(parent)
{
    ContextInfo::tag(this, ContextTopic::forPanel(QStringLiteral("settings")));
    setAttribute(Qt::WA_StyledBackground);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    auto* searchContainer = new QWidget(this);
    searchContainer->setObjectName(QStringLiteral("settingsSearchBar"));
    searchContainer->setAttribute(Qt::WA_StyledBackground, true);
    auto* searchLayout = new QHBoxLayout(searchContainer);
    ThemeLayout::margins(searchLayout, ThemeLayout::Space::Panel);
    searchField_ = new SearchField(searchContainer);
    searchField_->setObjectName(QStringLiteral("settingsSearchField"));
    searchField_->setPlaceholderText(tr("Search settings..."));
    searchField_->setAccessibleName(tr("Search settings"));
    connect(searchField_, &QLineEdit::textChanged, this, &SettingsPanel::applySearchFilter);
    searchLayout->addWidget(searchField_);
    mainLayout->addWidget(searchContainer);

    auto* contentLayout = new QHBoxLayout();
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(0);

    categorySidebar_ = new QWidget(this);
    categorySidebar_->setObjectName(QStringLiteral("settingsCategorySidebar"));
    categorySidebar_->setAttribute(Qt::WA_StyledBackground, true);
    auto* sidebarLayout = new QHBoxLayout(categorySidebar_);
    sidebarLayout->setContentsMargins(0, 0, 0, 0);
    sidebarLayout->setSpacing(0);
    auto* categoryScrollBar = new QScrollBar(Qt::Vertical, categorySidebar_);
    sidebarLayout->addWidget(categoryScrollBar);
    categoryList_ = new SettingsCategoryList(categoryScrollBar, categorySidebar_);
    categoryList_->setObjectName(QStringLiteral("settingsCategoryList"));
    categoryList_->setTextElideMode(Qt::ElideNone);
    categoryList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    categoryList_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
    sidebarLayout->addWidget(categoryList_, 1);
    ThemeManager::instance().bindMetrics(categorySidebar_, [this](const ThemeMetrics&) {
        updateCategoryWidth();
    });
    connect(categoryList_, &QListWidget::currentRowChanged,
            this, &SettingsPanel::onCategoryChanged);
    contentLayout->addWidget(categorySidebar_);

    contentStack_ = new QStackedWidget();
    contentStack_->setObjectName(QStringLiteral("settingsContentStack"));
    contentLayout->addWidget(contentStack_, 1);

    emptyState_ = new QLabel(tr("No matching settings."), this);
    emptyState_->setObjectName(QStringLiteral("settingsSearchEmptyState"));
    emptyState_->setProperty("surfaceRole", QStringLiteral("content"));
    emptyState_->setProperty("textRole", QStringLiteral("muted"));
    emptyState_->setAlignment(Qt::AlignCenter);
    emptyState_->setWordWrap(true);
    emptyState_->hide();
    contentLayout->addWidget(emptyState_, 1);

    mainLayout->addLayout(contentLayout, 1);
}

void SettingsPanel::addPage(SettingsPage* page)
{
    page->setObjectName(QStringLiteral("settingsPage_%1").arg(page->pageId()));
    pages_.append(page);
    contentStack_->addWidget(page);
    categoryList_->addItem(page->categoryLabel());
}

void SettingsPanel::loadPages()
{
    for (SettingsPage* page : pages_)
        page->load();
    if (categoryList_->count() > 0)
        categoryList_->setCurrentRow(0);
}

bool SettingsPanel::showPage(const QString& pageId)
{
    for (int i = 0; i < pages_.size(); ++i)
    {
        if (pages_.at(i)->pageId() == pageId)
        {
            searchField_->clear();
            categoryList_->setCurrentRow(i);
            return true;
        }
    }
    return false;
}

void SettingsPanel::onCategoryChanged(int index)
{
    if (index >= 0 && index < pages_.size())
    {
        contentStack_->setCurrentIndex(index);
        ContextInfo::tag(categoryList_, ContextTopic::forPanel(
            QStringLiteral("settings.") + pages_.at(index)->pageId()));
    }
    else
        ContextInfo::tag(categoryList_, ContextTopic::forPanel(QStringLiteral("settings")));
}

void SettingsPanel::applySearchFilter(const QString& text)
{
    int current = contentStack_->currentIndex();
    int firstMatch = -1;
    {
        const QSignalBlocker blocker(categoryList_);
        for (int i = 0; i < pages_.size(); ++i)
        {
            const bool matches = pages_.at(i)->applySearchFilter(text);
            categoryList_->item(i)->setHidden(!matches);
            if (matches && firstMatch < 0)
                firstMatch = i;
        }
        if (current < 0 || categoryList_->item(current)->isHidden())
            current = firstMatch;
        categoryList_->setCurrentRow(current);
    }
    onCategoryChanged(current);
    contentStack_->setVisible(current >= 0);
    emptyState_->setVisible(current < 0);
}

QString SettingsPanel::currentPageId() const
{
    const int index = contentStack_->currentIndex();
    return index >= 0 && index < pages_.size() ? pages_.at(index)->pageId() : QString();
}

QSize SettingsPanel::sizeHint() const
{
    const auto& metrics = ThemeManager::instance().metrics().dialog;
    return QSize(metrics.wideWidth, metrics.wideHeight);
}

void SettingsPanel::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    updateCategoryWidth();
}

void SettingsPanel::updateCategoryWidth()
{
    categorySidebar_->setFixedWidth(qMin(ThemeManager::instance().metrics().panel.sidebarWidth,
                                        contentsRect().width() / 3));
}

}
