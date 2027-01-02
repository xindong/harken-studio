#include "ProjectUpgradePage.h"

#include "ChangelogWindow.h"
#include "Core/QtControlSkin.h"
#include "Core/ThemeLayout.h"
#include "Core/ThemeManager.h"
#include "Widgets/Common/PanelScrollArea.h"

#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShortcut>
#include <QVBoxLayout>

#include <utility>

namespace harken::studio {

class ProjectUpgradePage::ChangeList final : public PanelScrollArea
{
public:
    ChangeList(QStringList changes, QWidget* parent) : PanelScrollArea(parent)
    {
        setObjectName(QStringLiteral("projectUpgradeChangesScroll"));
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);

        auto* label = new QLabel(this);
        label->setObjectName(QStringLiteral("projectUpgradeChanges"));
        label->setTextFormat(Qt::RichText);
        label->setWordWrap(true);
        label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        ThemeManager::instance().bindMetrics(label, [label, changes = std::move(changes)](const ThemeMetrics& metrics) {
            QString text;
            for (const QString& change : changes) {
                text += QStringLiteral("<p style=\"margin:%1px 0 0 0\">%2</p>")
                            .arg(text.isEmpty() ? 0 : metrics.spacingSmall)
                            .arg(change.toHtmlEscaped());
            }
            label->setText(text);
        });
        setWidget(label);
    }

    void setHeightLimit(int limit)
    {
        limit_ = limit;
        updateGeometry();
    }

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override
    {
        return qMin(widget()->heightForWidth(width), limit_);
    }

private:
    int limit_ = QWIDGETSIZE_MAX;
};

namespace {

QLabel* createText(const QString& text, const char* role, QWidget* parent, bool wrap = true)
{
    auto* label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(wrap);
    label->setProperty("upgradePageText", QString::fromLatin1(role));
    return label;
}

}

ProjectUpgradePage::ProjectUpgradePage(Content content, QWidget* parent)
    : QWidget(parent)
    , content_(std::move(content))
{
    setObjectName(QStringLiteral("projectUpgradePage"));

    auto* root = new QVBoxLayout(this);
    root->setSpacing(0);
    root->addWidget(createText(content_.title, "title", this));
    ThemeLayout::addSpacing(root, ThemeLayout::Space::Control);
    root->addWidget(createText(content_.description, "note", this));

    auto* fields = new QGridLayout;
    fields->setColumnStretch(1, 1);
    int row = 0;
    if (!content_.changes.isEmpty()) {
        changes_ = new ChangeList(content_.changes, this);
        fields->addWidget(createText(tr("Important Changes"), "label", this, false), row, 0, Qt::AlignTop);
        fields->addWidget(changes_, row++, 1);
    }

    auto* backupLabel = createText(tr("Backup Folder"), "label", this, false);
    backupField_ = new QLineEdit(this);
    backupField_->setObjectName(QStringLiteral("projectUpgradeBackupFolder"));
    backupField_->setReadOnly(true);
    backupField_->setPlaceholderText(tr("Choose a folder"));
    backupField_->setAccessibleName(backupLabel->text());
    auto* browseButton = new QPushButton(tr("Browse..."), this);
    browseButton->setObjectName(QStringLiteral("projectUpgradeBrowse"));
    connect(browseButton, &QPushButton::clicked, this, &ProjectUpgradePage::browse);
    auto* folder = new QHBoxLayout;
    ThemeLayout::spacing(folder, ThemeLayout::Space::Control);
    folder->addWidget(backupField_, 1);
    folder->addWidget(browseButton);
    backupNote_ = createText(content_.backupNote, "note", this);
    auto* backup = new QVBoxLayout;
    ThemeLayout::spacing(backup, ThemeLayout::Space::Control);
    backup->addLayout(folder);
    backup->addWidget(backupNote_);
    fields->addWidget(backupLabel, row, 0, Qt::AlignTop);
    fields->addLayout(backup, row, 1);

    auto* actions = new QHBoxLayout;
    ThemeLayout::spacing(actions, ThemeLayout::Space::Control);
    auto* changelogButton = new QPushButton(tr("View Changelog"), this);
    changelogButton->setObjectName(QStringLiteral("projectUpgradeChangelog"));
    connect(changelogButton, &QPushButton::clicked, this, [this] { ChangelogWindow::open(window()); });
    updateButton_ = new QPushButton(tr("Update and Open"), this);
    updateButton_->setObjectName(QStringLiteral("projectUpgradeAccept"));
    updateButton_->setEnabled(false);
    QtControlSkin::setSemanticProperty(updateButton_, "primaryAction", true);
    connect(updateButton_, &QPushButton::clicked, this, &ProjectUpgradePage::accepted);
    auto* cancelButton = new QPushButton(tr("Cancel"), this);
    cancelButton->setObjectName(QStringLiteral("projectUpgradeCancel"));
    connect(cancelButton, &QPushButton::clicked, this, &ProjectUpgradePage::rejected);
    connect(new QShortcut(QKeySequence::Cancel, this), &QShortcut::activated,
            this, &ProjectUpgradePage::rejected);
    actions->addWidget(changelogButton);
    actions->addStretch(1);
    actions->addWidget(updateButton_);
    actions->addWidget(cancelButton);

    root->addLayout(fields);
    root->addLayout(actions);

    ThemeManager::instance().bindMetrics(this, [=](const ThemeMetrics& metrics) {
        root->setContentsMargins(metrics.startup.contentPaddingX, metrics.spacingLarge,
                                 metrics.startup.contentPaddingX, metrics.spacingLarge);
        fields->setContentsMargins(0, metrics.spacingLarge, 0, metrics.spacingXLarge);
        fields->setHorizontalSpacing(metrics.startup.contentPaddingX);
        fields->setVerticalSpacing(metrics.spacingLarge);
        backupLabel->setMinimumHeight(metrics.layout.fieldHeight);
        for (QPushButton* button : {updateButton_, cancelButton})
            button->setMinimumWidth(metrics.control.buttonMinimumWidth);
    });
    browseButton->setFocus();
}

QString ProjectUpgradePage::backupDirectory() const
{
    return QDir::fromNativeSeparators(backupField_->text());
}

void ProjectUpgradePage::setBackupDirectory(const QString& directory)
{
    const QString problem = content_.backupProblem(directory);
    backupField_->setText(QDir::toNativeSeparators(directory));
    backupField_->setCursorPosition(0);
    backupNote_->setText(problem.isEmpty() ? content_.backupNote : problem);
    QtControlSkin::setSemanticProperty(backupNote_, "upgradePageText",
                                       problem.isEmpty() ? QStringLiteral("note") : QStringLiteral("error"));
    updateButton_->setEnabled(problem.isEmpty());
}

int ProjectUpgradePage::fit(int width, int maximumHeight)
{
    const auto measure = [this, width](int changesLimit) {
        if (changes_)
            changes_->setHeightLimit(changesLimit);
        layout()->invalidate();
        layout()->activate();
        return heightForWidth(width);
    };
    const int height = measure(QWIDGETSIZE_MAX);
    if (!changes_ || height <= maximumHeight)
        return height;
    return measure(qMax(fontMetrics().height(), maximumHeight - measure(0)));
}

void ProjectUpgradePage::browse()
{
    const QString directory = QFileDialog::getExistingDirectory(
        this, tr("Choose Backup Folder"),
        backupField_->text().isEmpty() ? content_.browseFrom : backupDirectory());
    if (!directory.isEmpty())
        setBackupDirectory(directory);
}

}
