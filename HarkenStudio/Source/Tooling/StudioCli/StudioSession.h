#pragma once

#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <memory>

namespace harken::studio { class IPCServer; }

namespace harken::studio::cli {

class StudioInstanceClient;

QJsonObject failure(const QString& code, const QString& message);
QJsonObject projectInUse(const QString& message, const QJsonObject& occupant);
bool succeeded(const QJsonObject& response);

class StudioSession {
public:
    explicit StudioSession(const QString& instanceId = {}, int timeoutMs = 300000,
                           std::function<bool()> canceled = {});
    explicit StudioSession(harken::studio::IPCServer& dispatcher, int timeoutMs = 300000,
                           std::function<bool()> canceled = {});
    ~StudioSession();
    void setNoWait(bool noWait) { noWait_ = noWait; }
    bool isAttached() const { return !state_; }
    bool isRemote() const { return instance_ != nullptr; }
    QJsonObject open(const QString& path, int timeoutMs, const std::function<bool()>& canceled);
    QJsonObject commands() const;
    QJsonObject describe(const QString& name) const;
    QJsonObject validate(const QString& name, const QJsonObject& args) const;
    QJsonObject execute(const QString& name, const QJsonObject& args,
                        int timeoutMs, const std::function<bool()>& canceled);
    QJsonObject save();

private:
    QJsonObject executeOnce(const QString& name, const QJsonObject& args,
                            int timeoutMs, const std::function<bool()>& canceled,
                            const QString& expectedProjectSession);
    QJsonObject dispatchDesktop(const QString& name, const QJsonObject& args,
                                int timeoutMs, const std::function<bool()>& canceled,
                                const QString& expectedProjectSession = {}) const;
    QJsonObject finishOperation(QJsonObject response, int timeoutMs,
                                const std::function<bool()>& canceled);
    QJsonObject waitForProjectClose(int timeoutMs, const std::function<bool()>& canceled);
    struct State;
    std::unique_ptr<State> state_;
    std::unique_ptr<StudioInstanceClient> instance_;
    QPointer<harken::studio::IPCServer> desktopDispatcher_;
    bool noWait_ = false;
    int timeoutMs_;
    std::function<bool()> canceled_;
};

}
