#include "ProjectInstance.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSemaphore>
#include <QThread>
#include <QTimer>

#ifdef Q_OS_WIN
#include <QEventLoop>
#include <QLocalServer>
#include <QLocalSocket>
#include <windows.h>
#include <sddl.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <unistd.h>
#endif

namespace harken::studio {

namespace {

using Role = ProjectInstance::Role;

QJsonObject occupantInfo(Role role)
{
    const auto name = role == Role::Editor ? "editor" : role == Role::Build ? "build" : "cli";
    return {{"role", name}, {"pid", QCoreApplication::applicationPid()}};
}

constexpr int kActivationTimeoutMs = 5000;
constexpr int kInspectTimeoutMs = 300;
constexpr int kRetryIntervalMs = 50;

QJsonObject parseOccupant(const QJsonObject& hello, bool requireProtocol)
{
    if (requireProtocol && hello.value(QStringLiteral("protocol")).toInt() != 1)
        return {};
    const qint64 processId = hello.value(QStringLiteral("pid")).toInteger();
    if (processId <= 0)
        return {};
#ifdef Q_OS_WIN
    if (processId > MAXDWORD)
        return {};
#endif
    const auto roleValue = hello.value(QStringLiteral("role"));
    const QString role = roleValue.isUndefined() ? QStringLiteral("editor") : roleValue.toString();
    if (role.isEmpty())
        return {};
    return {{QStringLiteral("role"), role}, {QStringLiteral("pid"), processId}};
}

QHash<QString, std::weak_ptr<ProjectInstance>>& instances()
{
    static QHash<QString, std::weak_ptr<ProjectInstance>> value;
    return value;
}

void (*activationHandler)() = nullptr;
bool pendingActivation = false;

QString currentUserIdentity()
{
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    QByteArray storage(static_cast<qsizetype>(size), Qt::Uninitialized);
    if (!GetTokenInformation(token, TokenUser, storage.data(), size, &size)) {
        CloseHandle(token);
        return {};
    }
    LPWSTR sid = nullptr;
    const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.constData());
    const bool converted = ConvertSidToStringSidW(user->User.Sid, &sid);
    QString result = converted ? QString::fromWCharArray(sid) : QString();
    if (sid)
        LocalFree(sid);
    CloseHandle(token);
    DWORD sessionId = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
        return {};
    if (!result.isEmpty())
        result += QStringLiteral(".%1").arg(sessionId);
    return result;
#elif defined(Q_OS_MACOS)
    return QString::number(getuid());
#else
    return {};
#endif
}

QString channelName(const QString& identity, const QString& user)
{
    const QByteArray digest = QCryptographicHash::hash(
        user.toUtf8() + '\0' + identity.toUtf8(), QCryptographicHash::Sha256).toHex();
    return QStringLiteral("com.harkensound.studio.project.%1")
        .arg(QString::fromLatin1(digest));
}

#ifdef Q_OS_WIN

constexpr qint64 kMaxMessageBytes = 1024;

QByteArray readMessage(QLocalSocket& socket, QDeadlineTimer& deadline)
{
    QByteArray buffer;
    while (!deadline.hasExpired()) {
        buffer.append(socket.readAll());
        if (buffer.size() > kMaxMessageBytes)
            return {};
        if (buffer.endsWith('\n'))
            return buffer;
        if (socket.state() != QLocalSocket::ConnectedState)
            return {};
        socket.waitForReadyRead(static_cast<int>(deadline.remainingTime()));
    }
    return {};
}

bool contactOwner(const QString& name, QDeadlineTimer& deadline, bool activate, QJsonObject& occupant)
{
    QLocalSocket socket;
    socket.setReadBufferSize(kMaxMessageBytes + 1);
    socket.connectToServer(name);
    if (!socket.waitForConnected(
            qMin(kRetryIntervalMs, static_cast<int>(deadline.remainingTime()))))
        return false;
    const QJsonObject hello = QJsonDocument::fromJson(readMessage(socket, deadline)).object();
    const QJsonObject parsed = parseOccupant(hello, true);
    if (parsed.isEmpty())
        return false;
    occupant = parsed;
    if (!activate || occupant.value(QStringLiteral("role")) != QLatin1String("editor"))
        return false;
    AllowSetForegroundWindow(static_cast<DWORD>(occupant.value(QStringLiteral("pid")).toInteger()));
    socket.write("activate\n");
    socket.flush();
    return readMessage(socket, deadline) == QByteArrayLiteral("activated\n");
}

#elif defined(Q_OS_MACOS)

constexpr SInt32 kActivate = 1;
constexpr SInt32 kQueryOwner = 2;

QByteArray sendMessage(CFMessagePortRef remote, SInt32 message, QDeadlineTimer& deadline)
{
    CFDataRef reply = nullptr;
    const CFTimeInterval timeout = deadline.remainingTime() / 1000.0;
    const CFTimeInterval sendTimeout = qMin(0.1, timeout);
    const SInt32 result = CFMessagePortSendRequest(remote, message, nullptr, sendTimeout,
        timeout - sendTimeout, kCFRunLoopDefaultMode, &reply);
    QByteArray data;
    if (reply) {
        if (result == kCFMessagePortSuccess)
            data = QByteArray(reinterpret_cast<const char*>(CFDataGetBytePtr(reply)), CFDataGetLength(reply));
        CFRelease(reply);
    }
    return data;
}

#endif

}

struct ProjectInstance::NativeData
{
    Role role = Role::Editor;
    std::unique_ptr<QThread> responder;
#ifdef Q_OS_WIN
    HANDLE mutex = nullptr;
    bool ownsMutex = false;
    std::unique_ptr<QLocalServer> server;
    int activeClients = 0;

    ~NativeData()
    {
        if (responder) {
            responder->quit();
            responder->wait();
        }
        server.reset();
        if (ownsMutex)
            ReleaseMutex(mutex);
        if (mutex)
            CloseHandle(mutex);
    }

    bool listen(const QString& name, ProjectInstance* owner)
    {
        if (role == Role::Editor) return startServer(name, owner);
        QSemaphore ready;
        bool listening = false;
        responder.reset(QThread::create([this, name, &ready, &listening] {
            QEventLoop loop;
            listening = startServer(name, nullptr);
            if (!listening) {
                server.reset();
                ready.release();
                return;
            }
            QTimer::singleShot(0, &loop, [&ready] { ready.release(); });
            loop.exec();
            server.reset();
        }));
        responder->start();
        ready.acquire();
        return listening;
    }

    bool startServer(const QString& name, ProjectInstance* owner)
    {
        server = std::make_unique<QLocalServer>();
        server->setSocketOptions(QLocalServer::UserAccessOption);
        server->setMaxPendingConnections(8);
        auto hello = occupantInfo(role);
        hello.insert("protocol", 1);
        const auto greeting = QJsonDocument(hello).toJson(QJsonDocument::Compact) + '\n';
        QObject::connect(server.get(), &QLocalServer::newConnection, server.get(), [this, owner, greeting]() {
            while (QLocalSocket* client = server->nextPendingConnection()) {
                if (activeClients >= 8) {
                    client->abort();
                    client->deleteLater();
                    continue;
                }
                ++activeClients;
                QObject::connect(client, &QObject::destroyed, server.get(),
                                 [this]() { --activeClients; });
                QObject::connect(client, &QLocalSocket::disconnected,
                                 client, &QObject::deleteLater);
                QTimer::singleShot(owner ? kActivationTimeoutMs : kInspectTimeoutMs, client, [client]() {
                    client->abort();
                    client->deleteLater();
                });
                client->write(greeting);
                client->flush();
                if (!owner) {
                    client->disconnectFromServer();
                    continue;
                }
                client->setReadBufferSize(kMaxMessageBytes + 1);
                const auto buffer = std::make_shared<QByteArray>();
                QObject::connect(client, &QLocalSocket::readyRead, owner,
                                 [owner, client, buffer]() {
                    buffer->append(client->readAll());
                    if (buffer->size() > kMaxMessageBytes ||
                        (buffer->contains('\n') && *buffer != "activate\n")) {
                        client->abort();
                        return;
                    }
                    if (*buffer != "activate\n")
                        return;
                    owner->receiveActivation();
                    client->write("activated\n");
                    client->disconnectFromServer();
                });
            }
        });
        return server->listen(name);
    }
#elif defined(Q_OS_MACOS)
    ProjectInstance* owner = nullptr;
    CFMessagePortRef port = nullptr;
    CFRunLoopSourceRef source = nullptr;
    CFRunLoopRef runLoop = nullptr;

    static void signalReady(CFRunLoopObserverRef, CFRunLoopActivity, void* info)
    {
        static_cast<QSemaphore*>(info)->release();
    }

    void listen()
    {
        if (role == Role::Editor) {
            runLoop = CFRunLoopGetMain();
            CFRetain(runLoop);
            CFRunLoopAddSource(runLoop, source, kCFRunLoopCommonModes);
            return;
        }
        QSemaphore ready;
        responder.reset(QThread::create([this, &ready] {
            runLoop = CFRunLoopGetCurrent();
            CFRetain(runLoop);
            CFRunLoopAddSource(runLoop, source, kCFRunLoopCommonModes);
            CFRunLoopObserverContext observerContext{0, &ready, nullptr, nullptr, nullptr};
            CFRunLoopObserverRef observer = CFRunLoopObserverCreate(
                kCFAllocatorDefault, kCFRunLoopEntry, false, 0, &NativeData::signalReady, &observerContext);
            if (observer)
                CFRunLoopAddObserver(runLoop, observer, kCFRunLoopDefaultMode);
            else
                ready.release();
            CFRunLoopRun();
            if (observer) {
                CFRunLoopRemoveObserver(runLoop, observer, kCFRunLoopDefaultMode);
                CFRelease(observer);
            }
            CFRunLoopRemoveSource(runLoop, source, kCFRunLoopCommonModes);
        }));
        responder->start();
        ready.acquire();
    }

    ~NativeData()
    {
        if (responder) {
            if (runLoop) CFRunLoopStop(runLoop);
            responder->wait();
        } else if (source && runLoop) {
            CFRunLoopRemoveSource(runLoop, source, kCFRunLoopCommonModes);
        }
        if (runLoop) CFRelease(runLoop);
        if (source) CFRelease(source);
        if (port) {
            CFMessagePortInvalidate(port);
            CFRelease(port);
        }
    }

    static CFDataRef receive(CFMessagePortRef, SInt32 messageId, CFDataRef data, void* context)
    {
        if (data && CFDataGetLength(data) != 0) return nullptr;
        auto* native = static_cast<NativeData*>(context);
        if (messageId == kQueryOwner) {
            const auto hello = QJsonDocument(occupantInfo(native->role)).toJson(QJsonDocument::Compact);
            return CFDataCreate(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(hello.constData()), hello.size());
        }
        if (messageId != kActivate || native->role != Role::Editor) return nullptr;
        native->owner->receiveActivation();
        const UInt8 response = 1;
        return CFDataCreate(kCFAllocatorDefault, &response, 1);
    }
#endif
};

ProjectInstance::ProjectInstance()
    : native_(std::make_unique<NativeData>())
{
}

ProjectInstance::~ProjectInstance() = default;

ProjectInstance::Role ProjectInstance::role() const
{
    return native_->role;
}

QString ProjectInstance::identityForProject(const QString& projectFile)
{
    if (projectFile.trimmed().isEmpty())
        return {};
    QFileInfo file(projectFile);
    if (const QString canonicalFile = file.canonicalFilePath(); !canonicalFile.isEmpty())
        file.setFile(canonicalFile);
    QString path = file.isDir() ? file.absoluteFilePath() : file.absolutePath();
    QStringList suffix;
    QString canonical;
    for (;;) {
        const QFileInfo ancestor(path);
        canonical = ancestor.canonicalFilePath();
        if (!canonical.isEmpty())
            break;
        const QString parent = ancestor.absolutePath();
        if (parent == path)
            return {};
        suffix.prepend(ancestor.fileName());
        path = parent;
    }
    if (!suffix.isEmpty())
        canonical = QDir(canonical).filePath(suffix.join('/'));
    canonical = QDir::cleanPath(canonical);
#ifdef Q_OS_WIN
    canonical = canonical.toCaseFolded();
#endif
    return canonical;
}

ProjectInstance::Acquisition ProjectInstance::acquire(const QString& projectFile, Role role,
                                                     bool activateExisting)
{
    if (!QCoreApplication::instance() ||
        QThread::currentThread() != QCoreApplication::instance()->thread())
        return {Status::Failed, {}, QStringLiteral("Project activation requires the application thread.")};
    const QString identity = identityForProject(projectFile);
    const QString user = currentUserIdentity();
    if (identity.isEmpty() || user.isEmpty())
        return {Status::Failed, {}, QStringLiteral("Could not identify the project activation channel.")};
    auto& registry = instances();
    if (const auto existing = registry.value(identity).lock())
        return {Status::Acquired, existing, {}};
    for (auto it = registry.begin(); it != registry.end();) {
        if (it.value().expired())
            it = registry.erase(it);
        else
            ++it;
    }
    const QString name = channelName(identity, user);
    auto instance = std::shared_ptr<ProjectInstance>(new ProjectInstance());
    instance->native_->role = role;
    const bool activate = activateExisting && role == Role::Editor;
    QJsonObject occupant;
    QDeadlineTimer deadline(activate ? kActivationTimeoutMs : kInspectTimeoutMs);
#ifdef Q_OS_WIN
    const QString mutexName = QStringLiteral("Local\\") + name;
    instance->native_->mutex = CreateMutexW(
        nullptr, FALSE, reinterpret_cast<LPCWSTR>(mutexName.utf16()));
    if (!instance->native_->mutex)
        return {Status::Failed, {}, QStringLiteral("Could not create the project activation guard.")};
    do {
        const DWORD state = WaitForSingleObject(instance->native_->mutex, 0);
        if (state == WAIT_OBJECT_0 || state == WAIT_ABANDONED) {
            instance->native_->ownsMutex = true;
            if (!instance->native_->listen(name, instance.get()))
                return {Status::Failed, {}, QStringLiteral("Could not start the project activation channel.")};
            registry.insert(identity, instance);
            return {Status::Acquired, instance, {}};
        }
        if (state == WAIT_FAILED)
            return {Status::Failed, {}, QStringLiteral("Could not inspect the project activation guard.")};
        if (contactOwner(name, deadline, activate, occupant))
            return {Status::Forwarded, {}, {}};
        if (!activate && !occupant.isEmpty()) break;
        if (!deadline.hasExpired())
            QThread::msleep(kRetryIntervalMs);
    } while (!deadline.hasExpired());
#elif defined(Q_OS_MACOS)
    const QByteArray encodedName = name.toUtf8();
    CFStringRef portName = CFStringCreateWithBytes(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(encodedName.constData()),
        encodedName.size(), kCFStringEncodingUTF8, false);
    instance->native_->owner = instance.get();
    do {
        CFMessagePortContext context{0, instance->native_.get(), nullptr, nullptr, nullptr};
        instance->native_->port = CFMessagePortCreateLocal(
            kCFAllocatorDefault, portName, NativeData::receive, &context, nullptr);
        if (instance->native_->port) {
            instance->native_->source = CFMessagePortCreateRunLoopSource(
                kCFAllocatorDefault, instance->native_->port, 0);
            if (!instance->native_->source) {
                CFRelease(portName);
                return {Status::Failed, {}, QStringLiteral("Could not start the project activation channel.")};
            }
            instance->native_->listen();
            CFRelease(portName);
            registry.insert(identity, instance);
            return {Status::Acquired, instance, {}};
        }
        if (CFMessagePortRef remote = CFMessagePortCreateRemote(kCFAllocatorDefault, portName)) {
            const auto hello = QJsonDocument::fromJson(sendMessage(remote, kQueryOwner, deadline)).object();
            const auto parsed = parseOccupant(hello, false);
            if (!parsed.isEmpty()) occupant = parsed;
            const bool mayActivate = parsed.isEmpty()
                || parsed.value(QStringLiteral("role")) == QLatin1String("editor");
            const bool activated = activate && !deadline.hasExpired() && mayActivate
                && sendMessage(remote, kActivate, deadline) == QByteArray(1, 1);
            CFRelease(remote);
            if (activated) {
                CFRelease(portName);
                return {Status::Forwarded, {}, {}};
            }
        }
        if (!activate && !occupant.isEmpty()) break;
        if (!deadline.hasExpired())
            QThread::msleep(kRetryIntervalMs);
    } while (!deadline.hasExpired());
    CFRelease(portName);
#endif
    const auto occupantRole = occupant.value(QStringLiteral("role")).toString();
    if (occupantRole == QLatin1String("cli"))
        return {Status::Failed, {}, tr("This project is in use by a Harken Studio CLI session or project creation process."), occupant};
    if (occupantRole == QLatin1String("build"))
        return {Status::Failed, {}, tr("This project is in use by a Harken Studio pack build."), occupant};
    if (!activate) {
        if (occupantRole == QLatin1String("editor"))
            return {Status::Failed, {}, tr("This project is open in another Harken Studio instance."), occupant};
        return {Status::Failed, {}, tr("The project is in use by another process."), occupant};
    }
    return {Status::Failed, {}, tr("The project is already opening in another Studio instance, but that instance did not respond to activation. Try again after it finishes opening."), occupant};
}

void ProjectInstance::setActivationHandler(void (*handler)(), bool windowAvailable)
{
    activationHandler = handler;
    if (windowAvailable && pendingActivation) {
        pendingActivation = false;
        activationHandler();
    }
}

void ProjectInstance::activateWindow()
{
    pendingActivation = true;
    if (activationHandler)
        activationHandler();
}

void ProjectInstance::receiveActivation()
{
    activateWindow();
    emit activationRequested();
}

}
