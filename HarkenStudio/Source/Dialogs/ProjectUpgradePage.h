#pragma once

#include <QStringList>
#include <QWidget>

#include <functional>

class QLabel;
class QLineEdit;
class QPushButton;

namespace harken::studio {

// Asks for an upgrade inside the startup window.
class ProjectUpgradePage final : public QWidget
{
    Q_OBJECT

public:
    struct Content
    {
        QString title;
        QString description;
        QStringList changes;
        QString backupNote;
        QString browseFrom;
        // Returns why a folder cannot hold the backup, or an empty string when it can.
        std::function<QString(const QString&)> backupProblem;
    };

    explicit ProjectUpgradePage(Content content, QWidget* parent = nullptr);

    QString backupDirectory() const;
    void setBackupDirectory(const QString& directory);

    // Lays the page out for a width and returns its height; only the change list gives way to the limit.
    int fit(int width, int maximumHeight);

signals:
    void accepted();
    void rejected();

private:
    class ChangeList;

    void browse();

    Content content_;
    ChangeList* changes_ = nullptr;
    QLineEdit* backupField_ = nullptr;
    QLabel* backupNote_ = nullptr;
    QPushButton* updateButton_ = nullptr;
};

}
