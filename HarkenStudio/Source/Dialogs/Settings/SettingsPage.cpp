
#include "Dialogs/Settings/SettingsPage.h"
#include "Core/ThemeLayout.h"

#include "Core/QtControlSkin.h"
#include "Core/ContextInfo.h"
#include "Widgets/Common/InspectorTabContainer.h"
#include "Widgets/Common/PanelScrollArea.h"
#include "Widgets/Common/SearchField.h"
#include "Widgets/Common/ToastPresenter.h"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QComboBox>
#include <QLabel>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace harken::studio {

namespace {

QWidget* makeSectionContent()
{
    auto* content = new QWidget();
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    ThemeManager::instance().bindMetrics(layout, [layout](const ThemeMetrics& metrics) {
        layout->setSpacing(metrics.form.rowSpacing);
    });
    return content;
}

void appendModelSearchText(const QAbstractItemModel* model, const QModelIndex& parent,
                           QStringList& text)
{
    for (int row = 0; row < model->rowCount(parent); ++row) {
        for (int column = 0; column < model->columnCount(parent); ++column) {
            const auto index = model->index(row, column, parent);
            text.append(index.data(Qt::DisplayRole).toString());
            text.append(index.data(Qt::ToolTipRole).toString());
        }
        appendModelSearchText(model, model->index(row, 0, parent), text);
    }
}

void appendWidgetSearchText(const QWidget* widget, QStringList& text)
{
    if (qobject_cast<const SearchField*>(widget))
        return;

    text.append(widget->toolTip());
    text.append(widget->accessibleName());
    text.append(widget->accessibleDescription());

    if (auto* label = qobject_cast<const QLabel*>(widget))
        text.append(label->text());
    else if (auto* button = qobject_cast<const QAbstractButton*>(widget))
        text.append(button->text());
    else if (auto* combo = qobject_cast<const QComboBox*>(widget)) {
        for (int index = 0; index < combo->count(); ++index) {
            text.append(combo->itemText(index));
            text.append(combo->itemData(index, Qt::ToolTipRole).toString());
        }
        return;
    }
    else if (auto* view = qobject_cast<const QAbstractItemView*>(widget)) {
        if (const auto* model = view->model()) {
            for (int column = 0; column < model->columnCount(); ++column)
                text.append(model->headerData(column, Qt::Horizontal).toString());
            appendModelSearchText(model, view->rootIndex(), text);
        }
        return;
    }
    else if (qobject_cast<const QLineEdit*>(widget))
        return;

    const auto children = widget->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
    for (const auto* child : children)
        appendWidgetSearchText(child, text);
}

}

SettingsPage::SettingsPage(QWidget* parent)
    : QWidget(parent)
{
    setProperty("surfaceRole", QStringLiteral("content"));
    setAttribute(Qt::WA_StyledBackground);
}

bool SettingsPage::applySearchFilter(const QString& query)
{
    const auto terms = query.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    const auto matches = [&](QWidget* widget, const QString& sectionTitle = {}) {
        if (terms.isEmpty())
            return true;
        QStringList text{categoryLabel(), sectionTitle};
        appendWidgetSearchText(widget, text);
        const QString searchableText = text.join(QLatin1Char(' '));
        return std::all_of(terms.cbegin(), terms.cend(), [&](const QString& term) {
            return searchableText.contains(term, Qt::CaseInsensitive);
        });
    };

    if (sections_.isEmpty())
        return matches(this);

    bool anyMatch = false;
    for (const auto& section : sections_) {
        bool match = false;
        if (section.tabs) {
            for (int i = 0; i < section.tabs->tabCount(); ++i) {
                const bool tabMatch = matches(section.tabs->tabWidget(i), section.widget->accessibleName());
                section.tabs->setTabVisible(i, tabMatch);
                match = match || tabMatch;
            }
        } else {
            match = matches(section.widget);
        }
        section.widget->setVisible(match);
        anyMatch = anyMatch || match;
    }
    return anyMatch;
}

void SettingsPage::showError(const QString& message)
{
    if (!feedback_)
        feedback_ = new ToastPresenter(this);
    feedback_->showMessage(message);
}

QVBoxLayout* SettingsPage::makePageBody()
{
    ContextInfo::tag(this, ContextTopic::forPanel(QStringLiteral("settings.") + pageId()));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* scroll = new PanelScrollArea(this);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* content = new QWidget(scroll);
    scroll->setWidget(content);
    content->setAutoFillBackground(false);
    outer->addWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    ThemeLayout::margins(layout, ThemeLayout::Space::Panel);
    ThemeLayout::spacing(layout, ThemeLayout::Space::Section);
    return layout;
}

QWidget* SettingsPage::makeSection(const QString& title, InspectorTabContainer* tabs)
{
    auto* section = makeSectionContent();
    auto* inner = static_cast<QVBoxLayout*>(section->layout());
    section->setAccessibleName(title);
    if (!title.isEmpty()) {
        auto* label = new QLabel(title, section);
        QtControlSkin::setSemanticProperty(label, "settingsRole",
                                           QStringLiteral("subtitle"));
        inner->addWidget(label);
    }
    if (tabs)
        inner->addWidget(tabs, 1);
    sections_.append({section, tabs});
    return section;
}

QWidget* SettingsPage::makeFieldSection(const QString& title)
{
    auto* section = makeSection(title);
    section->setProperty("surfaceRole", QStringLiteral("fields"));
    section->setAttribute(Qt::WA_StyledBackground);
    return section;
}

QWidget* SettingsPage::makeTab(InspectorTabContainer* tabs, const QString& title)
{
    auto* content = makeSectionContent();
    content->setAccessibleName(title);
    tabs->addTab(content, title, {});
    return content;
}

DialogFormLayout* SettingsPage::makeForm()
{
    return new DialogFormLayout();
}

}
