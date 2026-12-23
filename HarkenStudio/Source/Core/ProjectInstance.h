#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

class QWidget;

namespace harken::studio {

class ProjectInstance : public QObject
{
    Q_OBJECT

public:
    enum class Status { Acquired, Forwarded, Failed };
    enum class Role { Editor, Cli, Build };

    struct Acquisition {
        Status status = Status::Failed;
        std::shared_ptr<ProjectInstance> instance;
        QString error;
        QJsonObject occupant = {};
    };

    ~ProjectInstance() override;

    Role role() const;
    static Acquisition acquire(const QString& projectFile, Role role = Role::Editor,
                               bool activateExisting = true);
    static QString identityForProject(const QString& projectFile);
    static void setActivationWindow(QWidget* window);
    static void activateWindow();

signals:
    void activationRequested();

private:
    struct NativeData;

    ProjectInstance();
    void receiveActivation();
    static void setActivationHandler(void (*handler)(), bool windowAvailable);

    std::unique_ptr<NativeData> native_;
};

}
