#include "RuntimeLink.h"
#include "PreviewBridge.h"
#include "NativeValues.h"
#include "RuntimeLinkInternal.h"
#ifdef _WIN32
#include "WindowsOutputWatcher.h"
#endif

#include "DiagnosticsBridge.h"
#include "MediaRegistry.h"
#include "MediaServices.h"
#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"
#include "Tooling/Harkenizer/ResourceCompiler/ResidentVorbis.h"
#include "CurrentWorldSyncBridgeInternal.h"

#include <harken/Harken.h>
#include <harken/HarkenDevelopment.h>
#include <harken_pack/PackMedia.h>

#include <QCoreApplication>
#include <QFileInfo>
#include <QDebug>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace harken::studio {
namespace bridge {
namespace Detail {

static_assert(VN_OK == 0, "EngineResult success expects harken_core zero success");
static_assert(kEngineStaleHandle == static_cast<EngineResult>(VN_STALE_HANDLE));
static_assert(kEngineNoVoice == static_cast<EngineResult>(VN_NO_VOICE));
static_assert(kEngineCapabilityUnavailable ==
              static_cast<EngineResult>(VN_CAPABILITY_UNAVAILABLE));
static_assert(kEngineRuntimeRecreateRequired ==
              static_cast<EngineResult>(VN_RUNTIME_RECREATE_REQUIRED));
static_assert(VN_BUS_MASTER == toNative(kEngineMasterBusId));
static_assert(sizeof(VnVoiceHandle) == sizeof(uint64_t), "Voice handles must fit the bridge handle");

namespace {

void runtimeTrace(const QString& message)
{
    if (!qEnvironmentVariableIsSet("HARKEN_STARTUP_TRACE"))
        return;
    QDir().mkpath(QStringLiteral(".temp"));
    QFile f(QStringLiteral(".temp/editor_startup_trace.log"));
    if (!f.open(QIODevice::Append | QIODevice::Text))
        return;
    const QString line = QStringLiteral("%1 %2\n")
        .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), message);
    f.write(line.toUtf8());
}

struct SoundBinding {
    harken::studio::types::ObjectId soundId = {};
    uint32_t sourceId = 0;
    uint32_t loopCount = 1;
    bool spatialized3D = false;
    harken::studio::types::ObjectId objectId = {};
    harken::studio::types::ObjectId attenuationId = {};
};

enum class RuntimePlaybackKind : uint8_t {
    Preview,
    Action,
    RawPcm
};

struct RuntimePlayback {
    RuntimePlaybackKind kind = RuntimePlaybackKind::Preview;
    uint64_t nativeHandle = 0;
    VnEmitterHandle emitter = 0;
    QString actionName;
};

struct RuntimeActionSeek {
    VnActionFiringHandle music = 0;
    VnActionSeekTicket nativeTicket = 0;
    ActionSeekInfo info;
};

struct LoadedPack {
    VnPackHandle handle = 0;
    uint64_t stableId = 0;
    uint32_t kind = 0;
    QByteArray bytes;
};

struct RuntimeState {
    bool initialized = false;
    bool outputRunning = false;
    VnVec3 listenerPosition{};
    VnVec3 listenerForward{0.0f, 0.0f, -1.0f};
    VnMonitorHostSessionV1 monitorHostSession{};
    uint64_t monitorHostSequence = 0;
    EngineSessionConfig requestedConfig;
    int sampleRate = 48000;
    int blockFrames = 256;
    bool realtimeAnchorValid = false;
    std::chrono::steady_clock::time_point realtimeAnchor{};
    uint64_t realtimeBlocksPumped = 0;
    VnSnapshot snapshot{};
    bool snapshotValid = false;
    VnPreviewChannelPeaksV1 meterPeaks{};
    bool meterPeaksValid = false;
    std::vector<VnBusState> busStates;
    std::function<void(int level, const QString& msg)> logHandler;
    std::unordered_map<harken::studio::types::ObjectId, SoundBinding> soundsById;
    std::unordered_map<harken::studio::types::ObjectId, QString> soundNameByObjectId;
    std::unordered_map<harken::studio::types::ObjectId, harken::studio::types::ObjectId> soundIdByObjectId;
    std::unordered_map<QString, harken::studio::types::ObjectId> actionsByName;
    std::unordered_map<harken::studio::types::ObjectId, QString> actionNameById;
    struct RawPcmDecodeCache {
        QString path;
        std::vector<float> interleaved;
        int channels = 0;
        int sampleRate = 0;
        uint64_t windowStartFrame = 0;
        uint64_t windowFrameCount = 0;
        uint64_t registeredStartFrame = 0;
        uint64_t registeredFrameCount = 0;
        bool loops = false;
        uint64_t voiceHandle = 0;
        uint64_t playbackHandle = 0;
    };

    std::unordered_set<harken::studio::types::ObjectId> registeredSounds;
    std::unordered_map<harken::studio::types::ObjectId, uint64_t> registeredSoundRevisions;
    std::unordered_set<harken::studio::types::ObjectId> preparedSounds;
    std::unordered_set<harken::studio::types::ObjectId> registeredRawPcm;
    std::unordered_map<harken::studio::types::ObjectId, RawPcmDecodeCache> rawPcmDecodes;
    std::unordered_map<QString, LoadedPack> loadedPacksByPath;
    VnPackHandle initPackHandle = 0;
    uint64_t packSetRevision = 0;
    std::unordered_set<uint64_t> liveVoices;
    std::unordered_map<uint64_t, QString> voiceNameByHandle;
    std::unordered_map<uint64_t, RuntimePlayback> playbacks;
    std::unordered_map<uint64_t, uint64_t> playbackByPreview;
    std::unordered_map<uint64_t, uint64_t> playbackByAction;
    std::unordered_map<uint64_t, uint64_t> playbackByRawVoice;
    std::unordered_map<uint64_t, RuntimeActionSeek> actionSeeks;
    std::vector<uint64_t> endedPlaybackHandles;
    std::vector<EngineNotification> pendingNotifications;
    uint64_t droppedVoiceLimitEvents = 0;
    uint64_t notificationGeneration = 0;
    QMutex notificationMutex;
    uint64_t nextPlaybackHandle = 1;
    uint64_t nextActionSeekOperationId = 1;
    std::unordered_map<QString, float> voicePitchCentsByName;
    std::unordered_map<QString, float> voiceVolumeDbByName;
    std::unordered_map<QString, float> voiceSpatMixByName;
    std::unordered_map<QString, float> voiceDistanceScaleByName;
    std::unordered_map<QString, std::vector<std::pair<harken::studio::types::ObjectId, float>>> voiceSendsByName;
    std::unordered_map<harken::studio::types::ObjectId, harken::studio::types::ObjectId> objectBusById;
};

RuntimeState g_runtime;

VnResult provideLoadedPack(void* context, uint64_t stableId, const char*, uint32_t,
                           uint64_t, VnPackByteSpan* span)
{
    const auto& pack = *static_cast<const LoadedPack*>(context);
    if (pack.stableId != stableId) return VN_CONTENT_NOT_LOADED;
    *span = {sizeof(VnPackByteSpan), 0,
        reinterpret_cast<const uint8_t*>(pack.bytes.constData()),
        static_cast<uint64_t>(pack.bytes.size())};
    return VN_OK;
}

bool activatePackSet(std::unordered_map<QString, LoadedPack> desired, EngineResult* outResult)
{
    if (outResult) *outResult = VN_REVISION_CONFLICT;
    if (g_runtime.packSetRevision == UINT64_MAX) return false;
    std::vector<LoadedPack*> packs;
    for (auto& [path, pack] : desired) {
        Q_UNUSED(path);
        packs.push_back(&pack);
    }
    std::sort(packs.begin(), packs.end(), [](const auto* a, const auto* b) {
        if (a->kind != b->kind) return a->kind == VN_CANONICAL_PACK_SET_MEMBER_INIT;
        return a->stableId < b->stableId;
    });
    if (outResult) *outResult = VN_CONTENT_NOT_LOADED;
    if (packs.empty() || packs.front()->kind != VN_CANONICAL_PACK_SET_MEMBER_INIT)
        return false;
    std::vector<VnCanonicalPackSetMemberV2> members(packs.size());
    std::vector<VnCanonicalPackSetMemberResultV1> results(packs.size());
    for (size_t i = 0; i < packs.size(); ++i) {
        auto& member = members[i];
        member.structSize = sizeof(member);
        member.operation = packs[i]->handle ? VN_PACK_MEMBER_KEEP : VN_PACK_MEMBER_CONTENT;
        auto& source = member.source;
        source.structSize = sizeof(source);
        source.packStableId = packs[i]->stableId;
        source.expectedHandle = packs[i]->handle;
        source.packKind = packs[i]->kind;
        if (member.operation == VN_PACK_MEMBER_CONTENT) {
            source.flags = VN_CANONICAL_PACK_SET_MEMBER_PROVIDER;
            source.providerUserData = packs[i];
            source.provide = provideLoadedPack;
            source.release = [](void*, uint64_t, VnPackByteSpan) {};
        }
        results[i].structSize = sizeof(results[i]);
    }
    VnCanonicalPackSetActivationDescV2 desc{};
    desc.structSize = sizeof(desc);
    desc.expectedCurrentInitHandle = g_runtime.initPackHandle;
    desc.baseSetRevision = g_runtime.packSetRevision;
    desc.setRevision = g_runtime.packSetRevision + 1;
    desc.memberCount = static_cast<uint32_t>(members.size());
    desc.memberStructSize = sizeof(VnCanonicalPackSetMemberV2);
    desc.members = members.data();
    desc.outputMemberCapacity = static_cast<uint32_t>(results.size());
    desc.outputMemberStructSize = sizeof(VnCanonicalPackSetMemberResultV1);
    desc.outputMembers = results.data();
    VnCanonicalPackSetActivationReportV1 report{};
    report.structSize = sizeof(report);
    const auto result = Vn_ActivateCanonicalPackSetV2(&desc, &report);
    if (outResult) *outResult = result;
    if (result != VN_OK) {
        qWarning() << "[PlaybackRoute] pack set activation failed: result=" << result;
        return false;
    }
    for (size_t i = 0; i < packs.size(); ++i) packs[i]->handle = results[i].handle;
    g_runtime.initPackHandle = report.initHandle;
    g_runtime.packSetRevision = report.resultSetRevision;
    g_runtime.loadedPacksByPath = std::move(desired);
    return true;
}

uint64_t allocatePlaybackHandle()
{
    for (;;)
    {
        const uint64_t handle = g_runtime.nextPlaybackHandle++;
        if (g_runtime.nextPlaybackHandle == 0)
            g_runtime.nextPlaybackHandle = 1;
        if (handle != 0 && g_runtime.playbacks.find(handle) == g_runtime.playbacks.end())
            return handle;
    }
}

uint64_t registerPlayback(RuntimePlaybackKind kind, uint64_t nativeHandle,
                          VnEmitterHandle emitter = 0,
                          const QString& actionName = {})
{
    if (nativeHandle == 0)
        return 0;
    const uint64_t playbackHandle = allocatePlaybackHandle();
    g_runtime.playbacks.emplace(
        playbackHandle, RuntimePlayback{kind, nativeHandle, emitter, actionName});
    if (kind == RuntimePlaybackKind::Preview)
        g_runtime.playbackByPreview[nativeHandle] = playbackHandle;
    else if (kind == RuntimePlaybackKind::Action)
        g_runtime.playbackByAction[nativeHandle] = playbackHandle;
    else
        g_runtime.playbackByRawVoice[nativeHandle] = playbackHandle;
    return playbackHandle;
}

uint64_t allocateActionSeekOperationId()
{
    for (;;)
    {
        const uint64_t id = g_runtime.nextActionSeekOperationId++;
        if (g_runtime.nextActionSeekOperationId == 0)
            g_runtime.nextActionSeekOperationId = 1;
        if (id != 0 && g_runtime.actionSeeks.find(id) == g_runtime.actionSeeks.end())
            return id;
    }
}

bool hasAcceptedActionSeek()
{
    return std::any_of(
        g_runtime.actionSeeks.cbegin(), g_runtime.actionSeeks.cend(),
        [](const auto& entry) {
            return entry.second.info.state == ActionSeekState::Accepted;
        });
}

VnResult controlMusic(VnActionFiringHandle firing, VnMusicActionCommand command,
                      int64_t positionFrame, VnMusicActionStatusV1& status)
{
    VnMusicActionControlV1 control{};
    control.structSize = sizeof(control);
    control.command = command;
    control.firing = firing;
    control.positionFrame = positionFrame;
    status = {};
    status.structSize = sizeof(status);
    return Vn_ControlMusicAction(&control, &status);
}

void serviceMusicSeek(RuntimeActionSeek& operation)
{
    ActionSeekInfo& info = operation.info;
    if (info.state != ActionSeekState::Accepted)
        return;
    VnMusicActionStatusV1 status;
    const VnResult queryResult =
        controlMusic(operation.music, VN_MUSIC_ACTION_QUERY, 0, status);
    if (queryResult == VN_OK && status.state == VN_MUSIC_ACTION_SEEKING)
        return;
    info.result = static_cast<EngineResult>(
        queryResult == VN_OK ? status.result : queryResult);
    const bool applied = info.result == kEngineOk;
    info.state = applied ? ActionSeekState::Applied : ActionSeekState::Cancelled;
    (applied ? info.appliedCount : info.cancelledCount) = info.targetCount;
    info.nativeReleaseResult = kEngineOk;
    info.nativeReleased = true;
}

void serviceActionSeeks()
{
    for (auto& [operationId, operation] : g_runtime.actionSeeks)
    {
        Q_UNUSED(operationId);
        if (operation.music != 0)
        {
            serviceMusicSeek(operation);
            continue;
        }
        if (operation.info.state == ActionSeekState::Accepted)
        {
            VnActionSeekInfoV1 native{};
            native.structSize = sizeof(native);
            const VnResult queryResult =
                Vn_QueryActionSeek(operation.nativeTicket, &native);
            operation.info.serviceResult =
                static_cast<EngineResult>(queryResult);
            if (queryResult != VN_OK)
            {
                operation.info.result =
                    static_cast<EngineResult>(queryResult);
                operation.info.state = ActionSeekState::Cancelled;
            }
            else
            {
                operation.info.result =
                    static_cast<EngineResult>(native.result);
                operation.info.targetCount = native.targetCount;
                operation.info.appliedCount = native.appliedCount;
                operation.info.cancelledCount = native.cancelledCount;
                operation.info.acceptedLogicSequence =
                    native.acceptedLogicSequence;
                operation.info.appliedAudioBlockSequence =
                    native.appliedAudioBlockSequence;
                operation.info.minimumAppliedSourceFrame =
                    native.minimumAppliedSourceFrame;
                operation.info.maximumAppliedSourceFrame =
                    native.maximumAppliedSourceFrame;
                if (native.state == VN_ACTION_SEEK_APPLIED)
                    operation.info.state = ActionSeekState::Applied;
                else if (native.state == VN_ACTION_SEEK_CANCELLED)
                    operation.info.state = ActionSeekState::Cancelled;
            }
        }

        if (operation.info.state == ActionSeekState::Accepted
            || operation.info.nativeReleased) {
            continue;
        }
        const VnResult releaseResult =
            Vn_ReleaseActionSeek(operation.nativeTicket);
        operation.info.nativeReleaseResult =
            static_cast<EngineResult>(releaseResult);
        if (releaseResult == VN_OK || releaseResult == VN_STALE_HANDLE)
        {
            operation.info.nativeReleased = true;
            operation.nativeTicket = 0;
        }
    }
}

void releasePlayback(uint64_t playbackHandle, bool reportEnded)
{
    const auto it = g_runtime.playbacks.find(playbackHandle);
    if (it == g_runtime.playbacks.end())
        return;
    const RuntimePlayback playback = it->second;
    if (playback.kind == RuntimePlaybackKind::Preview)
        g_runtime.playbackByPreview.erase(playback.nativeHandle);
    else if (playback.kind == RuntimePlaybackKind::Action)
        g_runtime.playbackByAction.erase(playback.nativeHandle);
    else
        g_runtime.playbackByRawVoice.erase(playback.nativeHandle);
    if (playback.emitter != 0 && g_runtime.initialized)
        Vn_DestroyEmitter(playback.emitter);
    g_runtime.playbacks.erase(it);
    if (reportEnded)
        g_runtime.endedPlaybackHandles.push_back(playbackHandle);
}

void collectCompletedPlaybacks()
{
    std::vector<uint64_t> completed;
    completed.reserve(g_runtime.playbackByPreview.size() +
                      g_runtime.playbackByAction.size());
    for (const auto& [nativeHandle, playbackHandle] :
         g_runtime.playbackByPreview)
    {
        VnPreviewPlayableStateV2 state{};
        state.structSize = sizeof(state);
        const VnPreviewResult result = VnPreview_QueryPlayable(
            static_cast<VnPreviewPlayableHandle>(nativeHandle), &state);
        if (result == VN_PREVIEW_STALE_HANDLE)
            completed.push_back(playbackHandle);
    }
    for (const auto& [nativeHandle, playbackHandle] : g_runtime.playbackByAction)
    {
        VnActionFiringInfo info{};
        info.structSize = sizeof(info);
        const auto firing = static_cast<VnActionFiringHandle>(nativeHandle);
        const VnResult result = Vn_QueryActionFiring(firing, &info);
        if (result == VN_STALE_HANDLE)
            completed.push_back(playbackHandle);
        else if (result == VN_OK &&
                 info.state == VN_ACTION_FIRING_TERMINAL_RETAINED)
        {
            const VnResult releaseResult = Vn_ReleaseActionFiring(firing);
            if (releaseResult == VN_OK || releaseResult == VN_STALE_HANDLE)
                completed.push_back(playbackHandle);
        }
    }
    for (uint64_t playbackHandle : completed)
        releasePlayback(playbackHandle, true);
}

uint32_t positiveOrDefault(int value, uint32_t fallback)
{
    return value > 0 ? static_cast<uint32_t>(value) : fallback;
}

float linearToDb(float linear)
{
    if (!(linear > 0.0f))
        return -96.0f;
    return 20.0f * std::log10(linear);
}

// Vn_SetVoicePitch accepts ratios in [1/64, 64], i.e. +/-7200 cents.
float pitchRatioFromCents(float cents)
{
    return std::pow(2.0f, qBound(-7200.0f, cents, 7200.0f) / 1200.0f);
}

void logCallback(void* userData, uint32_t level, uint32_t, const char* text)
{
    Q_UNUSED(userData);
    if (!g_runtime.logHandler)
        return;
    g_runtime.logHandler(static_cast<int>(level),
                         QString::fromUtf8(text ? text : ""));
}

void enqueueStudioNotification(uint32_t type,
                               uint64_t voiceHandle,
                               uint64_t blockTimestamp)
{
    EngineNotification n;
    n.voiceHandle = voiceHandle;
    n.playingId = voiceHandle;
    n.blockTimestamp = blockTimestamp;
    n.domain = kExecErrorDomainUnclassified;
    switch (type)
    {
    case VN_NOTIFY_DEGRADATION_OCCURRED:
        n.kind = EngineNotification::Kind::ExecError;
        n.errorType = QStringLiteral("DEGRADATION_OCCURRED");
        n.severity = 2;
        break;
    case VN_NOTIFY_VOICE_STARVED:
        n.kind = EngineNotification::Kind::ExecError;
        n.errorType = QStringLiteral("VOICE_STARVED");
        n.severity = 2;
        break;
    case VN_NOTIFY_VOICE_STOLEN:
        n.kind = EngineNotification::Kind::VoiceStolen;
        break;
    case VN_NOTIFY_VOICE_PARKED:
        n.kind = EngineNotification::Kind::VoiceParked;
        break;
    case VN_NOTIFY_VOICE_RETURNED:
        n.kind = EngineNotification::Kind::VoiceReturned;
        break;
    default:
        return;
    }

    uint64_t generation = 0;
    {
        QMutexLocker lock(&g_runtime.notificationMutex);
        generation = g_runtime.notificationGeneration;
    }

    const auto deliver = [n, generation]() {
        QMutexLocker lock(&g_runtime.notificationMutex);
        if (generation != g_runtime.notificationGeneration)
            return;
        g_runtime.pendingNotifications.push_back(n);
    };

    if (QCoreApplication::instance() == nullptr
        || QThread::currentThread() == QCoreApplication::instance()->thread())
    {
        deliver();
        return;
    }
    QMetaObject::invokeMethod(
        QCoreApplication::instance(), deliver, Qt::QueuedConnection);
}

void notificationCallback(const VnNotification* notification, void*)
{
    if (!notification)
        return;

    const uint32_t type = notification->type;
    const uint64_t voiceHandle = notification->voiceHandle;
    const uint64_t blockTimestamp = notification->blockTimestamp;

    if (voiceHandle != 0
        && (type == VN_NOTIFY_VOICE_ENDED
            || type == VN_NOTIFY_VOICE_STOPPED_BY_FADE
            || type == VN_NOTIFY_VOICE_STOLEN))
    {
        g_runtime.liveVoices.erase(voiceHandle);
        g_runtime.voiceNameByHandle.erase(voiceHandle);
        const auto rawIt = g_runtime.playbackByRawVoice.find(voiceHandle);
        if (rawIt != g_runtime.playbackByRawVoice.end()) {
            const uint64_t playbackHandle = rawIt->second;
            const auto deliver = [playbackHandle]() {
                releasePlayback(playbackHandle, true);
            };
            if (QCoreApplication::instance() == nullptr
                || QThread::currentThread() == QCoreApplication::instance()->thread())
            {
                deliver();
            } else {
                QMetaObject::invokeMethod(
                    QCoreApplication::instance(), deliver, Qt::QueuedConnection);
            }
        }
    }

    enqueueStudioNotification(type, voiceHandle, blockTimestamp);
}

VnConfig makeConfig(const EngineSessionConfig& config)
{
    VnConfig c{};
    c.structSize = sizeof(VnConfig);
    c.sampleRate = positiveOrDefault(config.sampleRate, 48000);
    c.blockFrames = positiveOrDefault(config.bufferSize, 256);
    c.maxVoices = static_cast<uint32_t>(std::max(config.maxVoices, 0));
    c.maxActions = 65536;
    c.voiceSendSlots = 8;
    c.fxSlotsPerVoice = 8;
    c.deviceMode = config.deviceMode == EngineDeviceMode::Real
        ? VN_DEVICE_REAL
        : VN_DEVICE_NULL;
    c.mixChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    c.deviceChannelLayout = VN_CHANNEL_LAYOUT_STEREO;
    c.onNotification = &notificationCallback;
    c.logCallback = &logCallback;
    return c;
}

bool ensureRuntimeStarted()
{
    if (g_runtime.initialized)
        return true;

    VnAbiVersionInfo abi{};
    abi.structSize = sizeof(abi);
    if (Vn_QueryAbiVersion(&abi) != VN_OK || abi.major != VN_ABI_VERSION_MAJOR)
    {
        qWarning() << "RuntimeLink: Engine ABI major" << abi.major
                   << "does not match" << VN_ABI_VERSION_MAJOR;
        return false;
    }

    VnConfig c = makeConfig(g_runtime.requestedConfig);
    qInfo() << "RuntimeLink: before Vn_Init"
            << "sampleRate=" << c.sampleRate
            << "blockFrames=" << c.blockFrames
            << "deviceLayout=" << c.deviceChannelLayout;
    runtimeTrace(QStringLiteral("RuntimeLink: before Vn_Init"));
    const VnResult result = Vn_Init(&c);
    runtimeTrace(QStringLiteral("RuntimeLink: after Vn_Init result=%1")
                 .arg(static_cast<int>(result)));
    qInfo() << "RuntimeLink: after Vn_Init result=" << static_cast<int>(result);
    if (result != VN_OK)
        return false;

    const VnResult suspendResult = Vn_Suspend();
    if (suspendResult != VN_OK)
    {
        Vn_Term();
        return false;
    }

    if (VnPreview_EnableChannelPeakMetering() != VN_OK)
    {
        Vn_Term();
        return false;
    }

#ifdef _WIN32
    if (g_runtime.requestedConfig.deviceMode == EngineDeviceMode::Real)
        startWindowsOutputWatcher();
#endif
    g_runtime.initialized = true;
    g_runtime.outputRunning = false;
    g_runtime.listenerPosition = {};
    g_runtime.listenerForward = {0.0f, 0.0f, -1.0f};
    g_runtime.monitorHostSession = {};
    g_runtime.monitorHostSequence = 0;
    g_runtime.sampleRate = static_cast<int>(c.sampleRate);
    g_runtime.blockFrames = static_cast<int>(c.blockFrames);
    g_runtime.realtimeAnchorValid = false;
    g_runtime.snapshot = VnSnapshot{};
    g_runtime.snapshot.structSize = sizeof(VnSnapshot);
    g_runtime.snapshotValid = false;
    g_runtime.meterPeaks = {};
    g_runtime.meterPeaksValid = false;
    g_runtime.busStates.clear();
    g_runtime.liveVoices.clear();
    g_runtime.voiceNameByHandle.clear();
    g_runtime.playbacks.clear();
    g_runtime.playbackByPreview.clear();
    g_runtime.playbackByAction.clear();
    g_runtime.playbackByRawVoice.clear();
    g_runtime.actionSeeks.clear();
    g_runtime.registeredSounds.clear();
    g_runtime.registeredSoundRevisions.clear();
    g_runtime.preparedSounds.clear();
    g_runtime.registeredRawPcm.clear();
    g_runtime.rawPcmDecodes.clear();
    g_runtime.loadedPacksByPath.clear();
    g_runtime.initPackHandle = 0;
    g_runtime.packSetRevision = 0;
    return true;
}

bool decodeMedia(const QString& path, std::vector<float>& outInterleaved,
                 int& outChannels, int& outSampleRate)
{
    const auto services = mediaServices();
    return services && services->decodeInterleaved(path, outInterleaved, outChannels, outSampleRate);
}

VnResult registerDecodedSound(harken::studio::types::ObjectId soundId, const std::vector<float>& samples,
                                uint32_t channels, uint32_t sampleRate,
                                uint64_t loopStartFrame, uint64_t loopEndFrame,
                                uint64_t expectedRevision = 0)
{
    if (harken::studio::types::IsNull(soundId) || channels == 0 || channels > 8
        || sampleRate == 0 || samples.empty() || samples.size() % channels != 0)
        return VN_INVALID_ARG;
    const auto cached = g_runtime.registeredSoundRevisions.find(soundId);
    if (cached != g_runtime.registeredSoundRevisions.end() || expectedRevision != 0) {
        const auto revision = soundPcmContentRevision(samples, channels, sampleRate,
                                                      loopStartFrame, loopEndFrame);
        if (revision == 0) return VN_INVALID_ARG;
        if (expectedRevision != 0 && expectedRevision != revision) return VN_REVISION_CONFLICT;
        if (cached != g_runtime.registeredSoundRevisions.end() && cached->second == revision)
            return VN_OK;
    }

    VnPCMDesc desc{};
    desc.structSize = sizeof(desc);
    desc.sampleRate = sampleRate;
    desc.channels = channels;
    desc.layout = VN_PCM_LAYOUT_INTERLEAVED;
    desc.policy = VN_PCM_POLICY_COPY;
    desc.frames = samples.size() / channels;
    desc.samplesInterleaved = samples.data();
    uint64_t revision = 0;
    const auto result = VnPreview_RegisterPcm(
        toNative(soundId), &desc, loopStartFrame, loopEndFrame, &revision);
    if (result != VN_OK) {
        if (result != VN_BACKPRESSURE)
            qWarning() << "[PlaybackRoute] PCM registration failed:"
                       << soundId << "result=" << result;
        return result;
    }
    g_runtime.registeredSounds.insert(soundId);
    g_runtime.registeredSoundRevisions[soundId] = revision;
    return VN_OK;
}

bool registerPcmForBinding(const SoundBinding& binding)
{
    if (binding.sourceId == 0)
        return false;

    const harken::studio::types::ObjectId soundId = binding.soundId;
    if (g_runtime.preparedSounds.count(soundId) != 0)
        return g_runtime.registeredSoundRevisions.count(soundId) != 0;
    const QString path = mediaRegistryFindPath(binding.sourceId);
    if (path.isEmpty() || !QFileInfo::exists(path))
    {
        qWarning() << "[PlaybackRoute] runtime pcm register failed:"
                   << "sourceId=" << binding.sourceId
                   << "path missing";
        return false;
    }

    std::vector<float> interleaved;
    int channels = 0;
    int sampleRate = 0;
    if (!decodeMedia(path, interleaved, channels, sampleRate))
    {
        qWarning() << "[PlaybackRoute] runtime pcm register failed:"
                   << "sourceId=" << binding.sourceId
                   << "decode failed" << path;
        return false;
    }
    if (channels <= 0 || sampleRate <= 0 || interleaved.empty())
    {
        qWarning() << "[PlaybackRoute] runtime pcm register failed:"
                   << "sourceId=" << binding.sourceId
                   << "empty decode" << path;
        return false;
    }

    return registerDecodedSound(soundId, interleaved,
                                  static_cast<uint32_t>(channels),
                                  static_cast<uint32_t>(sampleRate), 0, 0) == VN_OK;
}

void forgetRawPcmPlayback(harken::studio::types::ObjectId soundId);

EngineResult registerDecodedPcmSlice(harken::studio::types::ObjectId soundId,
                                     const std::vector<float>& interleaved,
                                     int channels,
                                     int sampleRate,
                                     uint64_t startFrame,
                                     uint64_t frameCount)
{
    if (harken::studio::types::IsNull(soundId) || channels <= 0 || sampleRate <= 0 || interleaved.empty())
        return kEngineInvalidArg;

    const uint64_t decodedFrames =
        interleaved.size() / static_cast<size_t>(channels);
    if (decodedFrames == 0
        || interleaved.size() % static_cast<size_t>(channels) != 0)
        return kEngineInvalidArg;
    if (frameCount == 0 || startFrame >= decodedFrames)
        return kEngineInvalidArg;
    if (frameCount > decodedFrames - startFrame)
        return kEngineInvalidArg;

    VnPCMDesc desc{};
    desc.structSize = sizeof(VnPCMDesc);
    desc.sampleRate = static_cast<uint32_t>(sampleRate);
    desc.channels = static_cast<uint32_t>(channels);
    desc.layout = VN_PCM_LAYOUT_INTERLEAVED;
    desc.policy = VN_PCM_POLICY_COPY;
    desc.frames = frameCount;
    desc.samplesInterleaved =
        interleaved.data() + startFrame * static_cast<uint64_t>(channels);

    const bool alreadyRegistered =
        g_runtime.registeredSounds.find(soundId) != g_runtime.registeredSounds.end()
        || g_runtime.registeredRawPcm.find(soundId) != g_runtime.registeredRawPcm.end();
    if (alreadyRegistered)
        forgetRawPcmPlayback(soundId);
    VnResult result = alreadyRegistered
        ? Vn_ReplacePCM(toNative(soundId), &desc)
        : Vn_RegisterPCM(toNative(soundId), &desc);
    if (result != VN_OK)
        return static_cast<EngineResult>(result);

    g_runtime.registeredRawPcm.insert(soundId);
    return kEngineOk;
}

EngineResult registerRotatedPcmWindow(harken::studio::types::ObjectId soundId,
                                      const std::vector<float>& interleaved,
                                      int channels,
                                      int sampleRate,
                                      uint64_t windowStartFrame,
                                      uint64_t windowFrameCount,
                                      uint64_t startFrame)
{
    if (harken::studio::types::IsNull(soundId) || channels <= 0 || sampleRate <= 0 || interleaved.empty())
        return kEngineInvalidArg;
    if (windowFrameCount == 0)
        return kEngineInvalidArg;

    const uint64_t decodedFrames =
        interleaved.size() / static_cast<size_t>(channels);
    if (decodedFrames == 0
        || interleaved.size() % static_cast<size_t>(channels) != 0)
        return kEngineInvalidArg;
    if (windowStartFrame >= decodedFrames
        || windowFrameCount > decodedFrames - windowStartFrame)
        return kEngineInvalidArg;
    if (startFrame < windowStartFrame
        || startFrame >= windowStartFrame + windowFrameCount)
        return kEngineInvalidArg;

    const uint64_t offset = startFrame - windowStartFrame;
    if (offset == 0) {
        return registerDecodedPcmSlice(soundId, interleaved, channels, sampleRate,
                                       windowStartFrame, windowFrameCount);
    }

    const size_t channelCount = static_cast<size_t>(channels);
    const size_t windowSamples = static_cast<size_t>(windowFrameCount) * channelCount;
    const size_t headSamples = static_cast<size_t>(offset) * channelCount;
    std::vector<float> rotated(windowSamples);
    const float* window = interleaved.data()
        + static_cast<size_t>(windowStartFrame) * channelCount;
    std::copy(window + headSamples, window + windowSamples, rotated.begin());
    std::copy(window, window + headSamples, rotated.begin() + (windowSamples - headSamples));
    return registerDecodedPcmSlice(soundId, rotated, channels, sampleRate, 0, windowFrameCount);
}

void rememberRawPcmDecode(harken::studio::types::ObjectId soundId,
                          const QString& path,
                          std::vector<float> interleaved,
                          int channels,
                          int sampleRate,
                          uint64_t windowStartFrame,
                          uint64_t windowFrameCount,
                          uint64_t registeredStartFrame,
                          uint64_t registeredFrameCount,
                          bool loops)
{
    RuntimeState::RawPcmDecodeCache cache;
    cache.path = path;
    cache.interleaved = std::move(interleaved);
    cache.channels = channels;
    cache.sampleRate = sampleRate;
    cache.windowStartFrame = windowStartFrame;
    cache.windowFrameCount = windowFrameCount;
    cache.registeredStartFrame = registeredStartFrame;
    cache.registeredFrameCount = registeredFrameCount;
    cache.loops = loops;
    g_runtime.rawPcmDecodes[soundId] = std::move(cache);
}

void forgetRawPcmPlayback(harken::studio::types::ObjectId soundId)
{
    const auto cachedIt = g_runtime.rawPcmDecodes.find(soundId);
    if (cachedIt == g_runtime.rawPcmDecodes.end() || cachedIt->second.voiceHandle == 0)
        return;
    const uint64_t voiceHandle = cachedIt->second.voiceHandle;
    const uint64_t playbackHandle = cachedIt->second.playbackHandle;
    Vn_Stop(static_cast<VnVoiceHandle>(voiceHandle), 0);
    if (playbackHandle != 0)
        releasePlayback(playbackHandle, false);
    cachedIt->second.voiceHandle = 0;
    cachedIt->second.playbackHandle = 0;
}

} // namespace

bool runtimeInit(const EngineSessionConfig& config)
{
    g_runtime.requestedConfig = config;
    return ensureRuntimeStarted();
}

void runtimeTerm()
{
#ifdef _WIN32
    stopWindowsOutputWatcher();
#endif
    const auto cancelled = discardPendingCurrentWorld();
    if (cancelled)
        qDebug() << "[CurrentWorldSync] cancelled pending world during teardown";
    if (g_runtime.initialized) {
        if (g_runtime.monitorHostSession.sdkSession != 0)
            Vn_MonitorEndHostSession(g_runtime.monitorHostSession.engineInstance,
                                    g_runtime.monitorHostSession.sdkSession);
        Vn_Term();
    }
    g_runtime.initialized = false;
    g_runtime.outputRunning = false;
    g_runtime.monitorHostSession = {};
    g_runtime.monitorHostSequence = 0;
    g_runtime.snapshotValid = false;
    g_runtime.meterPeaks = {};
    g_runtime.meterPeaksValid = false;
    g_runtime.busStates.clear();
    g_runtime.registeredSounds.clear();
    g_runtime.registeredSoundRevisions.clear();
    g_runtime.preparedSounds.clear();
    g_runtime.registeredRawPcm.clear();
    g_runtime.rawPcmDecodes.clear();
    g_runtime.loadedPacksByPath.clear();
    g_runtime.initPackHandle = 0;
    g_runtime.packSetRevision = 0;
    g_runtime.liveVoices.clear();
    g_runtime.voiceNameByHandle.clear();
    while (!g_runtime.playbacks.empty())
        releasePlayback(g_runtime.playbacks.begin()->first, true);
    g_runtime.actionSeeks.clear();
    {
        QMutexLocker lock(&g_runtime.notificationMutex);
        ++g_runtime.notificationGeneration;
        g_runtime.pendingNotifications.clear();
    }
    g_runtime.droppedVoiceLimitEvents = 0;
    g_runtime.voicePitchCentsByName.clear();
    g_runtime.voiceVolumeDbByName.clear();
    g_runtime.voiceSpatMixByName.clear();
    g_runtime.voiceDistanceScaleByName.clear();
    g_runtime.voiceSendsByName.clear();
    g_runtime.objectBusById.clear();
}

bool runtimeIsActive()
{
    return g_runtime.initialized;
}

uint64_t runtimeCreatePreviewEmitter(EngineResult* outResult)
{
    VnEmitterHandle emitter = 0;
    VnResult result = g_runtime.initialized ? Vn_CreateEmitter(&emitter) : VN_NOT_INITIALIZED;
    if (result == VN_OK && g_runtime.monitorHostSession.sdkSession == 0) {
        VnMonitorHostSessionV1 session{};
        session.structSize = sizeof(session);
        result = Vn_MonitorBeginHostSession(&session);
        if (result == VN_OK)
            g_runtime.monitorHostSession = session;
    }
    if (result == VN_OK) {
        if (g_runtime.monitorHostSequence == UINT64_MAX) {
            result = VN_MONITOR_SEQUENCE_EXHAUSTED;
        } else {
            VnMonitorHostRegistrationV2 registration{};
            registration.structSize = sizeof(registration);
            registration.ownershipKind = VN_MONITOR_HOST_STUDIO_DEFAULT_EMITTER;
            registration.engineInstance = g_runtime.monitorHostSession.engineInstance;
            registration.sdkSession = g_runtime.monitorHostSession.sdkSession;
            registration.emitter = emitter;
            registration.localSequence = ++g_runtime.monitorHostSequence;
            registration.registrationRevision = 1;
            constexpr char name[] = "Emitter";
            registration.nameBytes = sizeof(name) - 1;
            std::memcpy(registration.name, name, registration.nameBytes);
            result = Vn_MonitorRegisterHostV2(&registration);
        }
    }
    if (result != VN_OK && emitter != 0)
        Vn_DestroyEmitter(emitter);
    if (outResult != nullptr)
        *outResult = static_cast<EngineResult>(result);
    return result == VN_OK ? emitter : 0;
}

bool runtimeCaptureSnapshot(VnSnapshot& outSnapshot)
{
    outSnapshot = {};
    outSnapshot.structSize = sizeof(VnSnapshot);
    if (!g_runtime.initialized)
        return false;
    if (Vn_CaptureSnapshot(&outSnapshot) != VN_OK)
        return false;
    g_runtime.snapshot = outSnapshot;
    g_runtime.snapshotValid = true;
    return true;
}

VnResult runtimeCaptureBusStates(std::vector<VnBusState>& outStates)
{
    outStates.clear();
    std::array<VnBusState, 64> chunk{};
    uint32_t next = 0;
    while (next != UINT32_MAX)
    {
        uint32_t count = 0;
        const VnResult status = Vn_CaptureBusStates(
            next, chunk.data(), static_cast<uint32_t>(chunk.size()), &count, &next);
        if (status != VN_OK)
        {
            outStates.clear();
            return status;
        }
        if (count == 0)
            break;
        outStates.insert(outStates.end(), chunk.begin(), chunk.begin() + count);
    }
    return VN_OK;
}

void runtimeSetLogHandler(std::function<void(int, const QString&)> handler)
{
    g_runtime.logHandler = std::move(handler);
}

EngineResult runtimeStartOutput()
{
    if (!ensureRuntimeStarted())
        return static_cast<EngineResult>(VN_DEVICE_ERROR);
    if (g_runtime.outputRunning)
        return kEngineOk;
    const VnResult result = Vn_Resume();
    if (result == VN_OK)
        g_runtime.outputRunning = true;
    return static_cast<EngineResult>(result);
}

void runtimeStopOutput()
{
    runtimeStopAll(0);
    runtimeUpdate();
    runtimeTerm();
}

static void pumpNullRealtime()
{
    if (g_runtime.requestedConfig.deviceMode != EngineDeviceMode::NullRealtime)
        return;
    if (!g_runtime.outputRunning) {
        g_runtime.realtimeAnchorValid = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!g_runtime.realtimeAnchorValid) {
        g_runtime.realtimeAnchorValid = true;
        g_runtime.realtimeAnchor = now;
        g_runtime.realtimeBlocksPumped = 0;
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - g_runtime.realtimeAnchor).count();
    const auto due = static_cast<uint64_t>(elapsed * g_runtime.sampleRate / g_runtime.blockFrames);
    if (due > g_runtime.realtimeBlocksPumped) {
        VnPreview_PumpNullMixer(static_cast<uint32_t>(due - g_runtime.realtimeBlocksPumped));
        g_runtime.realtimeBlocksPumped = due;
    }
}

void runtimeUpdate()
{
    if (!g_runtime.initialized)
        return;
#ifdef _WIN32
    serviceWindowsOutputChange(g_runtime.outputRunning);
#endif
    pumpNullRealtime();
    if (g_runtime.requestedConfig.deviceMode == EngineDeviceMode::Null
        && hasAcceptedActionSeek()) {
        VnPreview_PumpNullMixer(1);
    }
    Vn_Update();
    runtimeDrainProjectGenerationAcks();
    servicePendingCurrentWorld();
    serviceActionSeeks();
    collectCompletedPlaybacks();
    VnSnapshot snapshot{};
    snapshot.structSize = sizeof(VnSnapshot);
    if (Vn_CaptureSnapshot(&snapshot) == VN_OK)
    {
        g_runtime.snapshot = snapshot;
        g_runtime.snapshotValid = true;
    }
}

int runtimeActiveVoiceCount()
{
    return g_runtime.snapshotValid ? static_cast<int>(g_runtime.snapshot.activeVoiceCount) : 0;
}

void runtimeDrainEndedPlaybacks(std::vector<uint64_t>& out)
{
    out = std::move(g_runtime.endedPlaybackHandles);
    g_runtime.endedPlaybackHandles.clear();
}

void runtimeDrainStudioNotifications(std::vector<EngineNotification>& out)
{
    QMutexLocker lock(&g_runtime.notificationMutex);
    out = std::move(g_runtime.pendingNotifications);
    g_runtime.pendingNotifications.clear();
}

uint64_t runtimeDrainVoiceLimitEvents(std::vector<VoiceLimitEvent>& out)
{
    if (!g_runtime.initialized)
        return 0;
    std::array<VnVoiceLimitEventV1, 64> events;
    uint32_t count = 0;
    uint64_t dropped = g_runtime.droppedVoiceLimitEvents;
    do {
        count = 0;
        if (Vn_DrainVoiceLimitEvents(events.data(), static_cast<uint32_t>(events.size()),
                                     &count, &dropped) != VN_OK)
            break;
        for (uint32_t i = 0; i < count; ++i) {
            const auto& event = events[i];
            out.push_back({fromNative(event.soundId), fromNative(event.limitId), event.emitter,
                event.maxInstances, static_cast<VoiceLimitEvent::Scope>(event.scope),
                event.behavior == VN_VOICE_LIMIT_STOP_OLDEST});
        }
    } while (count == events.size());
    return dropped - std::exchange(g_runtime.droppedVoiceLimitEvents, dropped);
}

void runtimePublishMeterPeaks()
{
    VnPreviewChannelPeaksV1 peaks{};
    peaks.structSize = sizeof(peaks);
    g_runtime.meterPeaksValid = g_runtime.initialized
        && VnPreview_TakeChannelPeaks(&peaks) == VN_OK;
    g_runtime.meterPeaks = peaks;
    if (!g_runtime.initialized || runtimeCaptureBusStates(g_runtime.busStates) != VN_OK)
        g_runtime.busStates.clear();
}

bool runtimeBusMeterPeak(harken::studio::types::ObjectId busId, float& l, float& r)
{
    l = r = 0.0f;
    if (harken::studio::types::IsNull(busId))
        return false;
    const auto nativeId = toNative(busId);
    if (g_runtime.meterPeaksValid)
    {
        const auto& peaks = g_runtime.meterPeaks;
        for (uint32_t bus = 0; bus < peaks.busCount; ++bus)
        {
            if (peaks.busIds[bus] != nativeId)
                continue;
            l = peaks.channelPeaks[bus * VN_MAX_CHANNELS];
            r = peaks.channelPeaks[bus * VN_MAX_CHANNELS + (peaks.mixChannelCount == 1 ? 0 : 1)];
            return true;
        }
    }
    for (const auto& state : g_runtime.busStates)
    {
        if (state.busId != nativeId)
            continue;
        if ((state.flags & VN_BUS_STATE_VALID) == 0u)
            return false;
        l = state.peakPostEffects;
        r = state.peakPostEffects;
        return true;
    }
    return false;
}

void runtimeMasterMeterPeak(float& l, float& r)
{
    runtimeBusMeterPeak(kEngineMasterBusId, l, r);
}

float runtimeAudioCpuPercent()
{
    if (!g_runtime.snapshotValid || g_runtime.sampleRate <= 0 || g_runtime.blockFrames <= 0)
        return 0.0f;
    const double blockUs =
        (static_cast<double>(g_runtime.blockFrames) * 1000000.0) /
        static_cast<double>(g_runtime.sampleRate);
    if (blockUs <= 0.0)
        return 0.0f;
    return static_cast<float>(
        (static_cast<double>(g_runtime.snapshot.audioCpuLastUs) / blockUs) * 100.0);
}

double runtimeOutputLatency()
{
    if (g_runtime.sampleRate <= 0)
        return 0.0;
    return static_cast<double>(g_runtime.blockFrames) / static_cast<double>(g_runtime.sampleRate);
}

int runtimeActualSampleRate()
{
    return g_runtime.sampleRate;
}

int32_t runtimeBufferSize()
{
    return g_runtime.blockFrames;
}

EngineResult runtimeReconfigureBufferSize(int32_t newBlockSize)
{
    if (newBlockSize <= 0)
        return static_cast<EngineResult>(VN_INVALID_ARG);
    const bool wasInitialized = g_runtime.initialized;
    const bool wasOutputRunning = g_runtime.outputRunning;
    if (wasInitialized)
        runtimeTerm();
    g_runtime.requestedConfig.bufferSize = newBlockSize;
    if (!ensureRuntimeStarted())
        return static_cast<EngineResult>(VN_DEVICE_ERROR);
    if (!wasOutputRunning)
        return kEngineOk;
    const VnResult result = Vn_Resume();
    if (result == VN_OK)
        g_runtime.outputRunning = true;
    return static_cast<EngineResult>(result);
}

bool runtimeSetMasterFade(float volume, int fadeMs)
{
    if (!g_runtime.initialized)
        return false;
    return Vn_SetBusOutputVolume(VN_BUS_MASTER, linearToDb(volume),
                    fadeMs > 0 ? static_cast<uint32_t>(fadeMs) : 0u) == VN_OK;
}

void runtimeRegisterSoundName(const QString& name, harken::studio::types::ObjectId objectId,
                              harken::studio::types::ObjectId soundId, uint32_t sourceId,
                              uint32_t loopCount, bool spatialized3D,
                              harken::studio::types::ObjectId attenuationId)
{
    if (name.isEmpty() || harken::studio::types::IsNull(soundId) || sourceId == 0)
        return;
    const SoundBinding binding{ soundId, sourceId, loopCount, spatialized3D,
                                objectId, attenuationId };
    g_runtime.soundsById[soundId] = binding;
    if (!harken::studio::types::IsNull(objectId))
    {
        g_runtime.soundNameByObjectId[objectId] = name;
        g_runtime.soundIdByObjectId[objectId] = soundId;
    }
}

bool runtimePrepareMedia(uint32_t sourceId)
{
    bool prepared = true;
    for (const auto& [soundId, binding] : g_runtime.soundsById)
    {
        Q_UNUSED(soundId);
        if (binding.sourceId == sourceId)
            prepared = registerPcmForBinding(binding) && prepared;
    }
    return prepared;
}

uint64_t runtimeRegisteredSoundRevision(harken::studio::types::ObjectId soundId)
{
    const auto found = g_runtime.registeredSoundRevisions.find(soundId);
    return found == g_runtime.registeredSoundRevisions.end() ? 0 : found->second;
}

std::optional<PreparedPreviewMedia> runtimePreparePreviewMedia(
    const harken::studio::SoundSourceDerivative::MaterializedArtifact& artifact, QString* error)
{
    const auto fail = [&](const QString& message) -> std::optional<PreparedPreviewMedia> {
        if (error) *error = message;
        return std::nullopt;
    };
    PreparedPreviewMedia prepared;
    if (artifact.format == ConversionFormat::Vorbis) {
        if (!artifact.residentVorbis || artifact.residentVorbis->bytes.size() < sizeof(HkPackVorbisHeader))
            return fail(QStringLiteral("Vorbis preview has no encoded media"));
        HkPackVorbisHeader header;
        std::memcpy(&header, artifact.residentVorbis->bytes.data(), sizeof(header));
        if (header.channels != artifact.channels || header.sampleRate != artifact.sampleRate ||
            header.loopStartFrame != artifact.loopStartFrame || header.loopEndFrame != artifact.loopEndFrame)
            return fail(QStringLiteral("Vorbis preview metadata does not match the artifact"));
        prepared.vorbis = artifact.residentVorbis;
        prepared.contentRevision = prepared.vorbis->revision();
        return prepared;
    }
    if (artifact.format != ConversionFormat::PCM)
        return fail(QStringLiteral("Preview media format is invalid"));
    if (!artifact.samples || artifact.channels == 0 || artifact.channels > 8 || artifact.sampleRate == 0
        || artifact.samples->empty() || artifact.samples->size() % artifact.channels != 0)
        return fail(QStringLiteral("Preview media samples are invalid"));
    const auto frames = artifact.samples->size() / artifact.channels;
    if (artifact.loopEndFrame == 0 ? artifact.loopStartFrame != 0
        : artifact.loopStartFrame >= artifact.loopEndFrame || artifact.loopEndFrame > frames)
        return fail(QStringLiteral("Preview media loop range is invalid"));
    prepared.contentRevision = soundPcmContentRevision(*artifact.samples, artifact.channels,
        artifact.sampleRate, artifact.loopStartFrame, artifact.loopEndFrame);
    if (prepared.contentRevision == 0)
        return fail(QStringLiteral("Cannot compute preview media revision"));
    prepared.pcm = std::make_shared<const SoundSourceDerivative::MaterializedArtifact>(artifact);
    return prepared;
}

VnResult runtimeRegisterPreviewMedia(harken::studio::types::ObjectId soundId, const PreparedPreviewMedia& media)
{
    if (types::IsNull(soundId) || media.contentRevision == 0)
        return VN_INVALID_ARG;
    if (media.vorbis) {
        if (media.vorbis->revision() != media.contentRevision)
            return VN_REVISION_CONFLICT;
        if (runtimeRegisteredSoundRevision(soundId) != media.contentRevision) {
            uint64_t revision = 0;
            const auto& bytes = media.vorbis->bytes;
            const VnPackByteSpan span{sizeof(VnPackByteSpan), 0, bytes.data(), bytes.size()};
            const auto result = VnPreview_RegisterResidentVorbis(
                toNative(soundId), &span, &revision);
            if (result != VN_OK) return result;
            g_runtime.registeredSounds.insert(soundId);
            g_runtime.registeredSoundRevisions[soundId] = revision;
        }
    } else {
        if (!media.pcm || !media.pcm->samples) return VN_INVALID_ARG;
        const auto& pcm = *media.pcm;
        const auto result = registerDecodedSound(soundId, *pcm.samples, pcm.channels,
            pcm.sampleRate, pcm.loopStartFrame, pcm.loopEndFrame, media.contentRevision);
        if (result != VN_OK) return result;
    }
    g_runtime.preparedSounds.insert(soundId);
    return VN_OK;
}

VnResult runtimeRegisterSoundPcm(harken::studio::types::ObjectId soundId, const std::vector<float>& samples,
                                  uint32_t channels, uint32_t sampleRate,
                                  uint64_t loopStartFrame, uint64_t loopEndFrame)
{
    const auto result = registerDecodedSound(soundId, samples, channels, sampleRate,
                                              loopStartFrame, loopEndFrame);
    if (result == VN_OK)
        g_runtime.preparedSounds.insert(soundId);
    return result;
}

void runtimeUnregisterSoundObject(harken::studio::types::ObjectId objectId)
{
    g_runtime.soundNameByObjectId.erase(objectId);

    const auto idIt = g_runtime.soundIdByObjectId.find(objectId);
    if (idIt != g_runtime.soundIdByObjectId.end())
    {
        g_runtime.soundsById.erase(idIt->second);
        g_runtime.soundIdByObjectId.erase(idIt);
    }
}

void runtimeSetObjectOutputBus(harken::studio::types::ObjectId objectId, harken::studio::types::ObjectId busId)
{
    if (harken::studio::types::IsNull(objectId))
        return;
    if (harken::studio::types::IsNull(busId))
        g_runtime.objectBusById.erase(objectId);
    else
        g_runtime.objectBusById[objectId] = busId;
}

void runtimeRegisterActionName(const QString& name, harken::studio::types::ObjectId actionId)
{
    if (name.isEmpty() || harken::studio::types::IsNull(actionId))
        return;
    g_runtime.actionsByName[name] = actionId;
    g_runtime.actionNameById[actionId] = name;
}

void runtimeUnregisterActionName(harken::studio::types::ObjectId actionId)
{
    const auto it = g_runtime.actionNameById.find(actionId);
    if (it == g_runtime.actionNameById.end())
        return;
    g_runtime.actionsByName.erase(it->second);
    g_runtime.actionNameById.erase(it);
}

void runtimeClearActionNames()
{
    g_runtime.actionsByName.clear();
    g_runtime.actionNameById.clear();
}

void runtimeClearSoundNames()
{
    runtimeStopAll(0);
    runtimeUpdate();
    if (g_runtime.initialized)
    {
        std::unordered_set<harken::studio::types::ObjectId> sounds = g_runtime.registeredSounds;
        sounds.insert(g_runtime.registeredRawPcm.begin(),
                      g_runtime.registeredRawPcm.end());
        for (harken::studio::types::ObjectId soundId : sounds)
            Vn_UnregisterPCM(toNative(soundId));
    }
    g_runtime.soundsById.clear();
    g_runtime.soundNameByObjectId.clear();
    g_runtime.soundIdByObjectId.clear();
    runtimeClearActionNames();
    g_runtime.registeredSounds.clear();
    g_runtime.registeredSoundRevisions.clear();
    g_runtime.preparedSounds.clear();
    g_runtime.registeredRawPcm.clear();
    g_runtime.rawPcmDecodes.clear();
    g_runtime.liveVoices.clear();
    g_runtime.voiceNameByHandle.clear();
    g_runtime.voicePitchCentsByName.clear();
    g_runtime.voiceVolumeDbByName.clear();
    g_runtime.voiceSpatMixByName.clear();
    g_runtime.voiceDistanceScaleByName.clear();
    g_runtime.voiceSendsByName.clear();
    g_runtime.objectBusById.clear();
}

harken::studio::types::ObjectId runtimeMintRawPcmSoundId()
{
    if (!g_runtime.initialized) return {};
    for (;;) {
        const auto id = harken::studio::createObjectId();
        if (!g_runtime.registeredSounds.contains(id) && !g_runtime.registeredRawPcm.contains(id))
            return id;
    }
}

EngineResult runtimeRegisterRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        const QString& absolutePath,
                                        uint64_t startFrame,
                                        uint64_t frameCount,
                                        bool loops,
                                        uint32_t* outChannels,
                                        uint32_t* outSampleRate,
                                        uint64_t* outWindowStartFrame,
                                        uint64_t* outWindowFrameCount)
{
    if (outChannels)
        *outChannels = 0;
    if (outSampleRate)
        *outSampleRate = 0;
    if (outWindowStartFrame)
        *outWindowStartFrame = 0;
    if (outWindowFrameCount)
        *outWindowFrameCount = 0;
    if (harken::studio::types::IsNull(soundId) || absolutePath.isEmpty() || frameCount == 0)
        return kEngineInvalidArg;
    if (!ensureRuntimeStarted())
        return kEngineNotInit;
    if (g_runtime.registeredSounds.find(soundId) != g_runtime.registeredSounds.end()
        && g_runtime.registeredRawPcm.find(soundId) == g_runtime.registeredRawPcm.end())
        return kEngineInUse;

    const QString normalized = QFileInfo(absolutePath).absoluteFilePath();
    auto cachedIt = g_runtime.rawPcmDecodes.find(soundId);
    const bool reuseDecode = cachedIt != g_runtime.rawPcmDecodes.end()
        && cachedIt->second.path == normalized;

    std::vector<float> decoded;
    int channels = 0;
    int sampleRate = 0;
    const std::vector<float>* interleaved = nullptr;
    if (reuseDecode) {
        interleaved = &cachedIt->second.interleaved;
        channels = cachedIt->second.channels;
        sampleRate = cachedIt->second.sampleRate;
    } else {
        if (!decodeMedia(normalized, decoded, channels, sampleRate))
            return kEngineInvalidArg;
        interleaved = &decoded;
    }

    const EngineResult result = registerDecodedPcmSlice(
        soundId, *interleaved, channels, sampleRate, startFrame, frameCount);
    if (result != kEngineOk)
        return result;
    if (reuseDecode) {
        cachedIt->second.windowStartFrame = startFrame;
        cachedIt->second.windowFrameCount = frameCount;
        cachedIt->second.registeredStartFrame = startFrame;
        cachedIt->second.registeredFrameCount = frameCount;
        cachedIt->second.loops = loops;
    } else {
        rememberRawPcmDecode(soundId, normalized, std::move(decoded),
                             channels, sampleRate, startFrame, frameCount,
                             startFrame, frameCount, loops);
    }
    if (outChannels)
        *outChannels = static_cast<uint32_t>(channels);
    if (outSampleRate)
        *outSampleRate = static_cast<uint32_t>(sampleRate);
    if (outWindowStartFrame)
        *outWindowStartFrame = startFrame;
    if (outWindowFrameCount)
        *outWindowFrameCount = frameCount;
    return kEngineOk;
}

EngineResult runtimeRegisterRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        std::vector<float> interleaved,
                                        int channels, int sampleRate,
                                        uint64_t startFrame, uint64_t frameCount,
                                        bool loops)
{
    if (harken::studio::types::IsNull(soundId) || frameCount == 0)
        return kEngineInvalidArg;
    if (!ensureRuntimeStarted())
        return kEngineNotInit;
    if (g_runtime.registeredSounds.contains(soundId)
        && !g_runtime.registeredRawPcm.contains(soundId))
        return kEngineInUse;

    const EngineResult result = registerDecodedPcmSlice(
        soundId, interleaved, channels, sampleRate, startFrame, frameCount);
    if (result == kEngineOk)
        rememberRawPcmDecode(soundId, {}, std::move(interleaved), channels,
                             sampleRate, startFrame, frameCount,
                             startFrame, frameCount, loops);
    return result;
}

EngineResult runtimeRelocateRawPcmSlice(harken::studio::types::ObjectId soundId,
                                        uint64_t startFrame,
                                        uint64_t* outStartFrame,
                                        uint64_t* outFrameCount,
                                        uint32_t* outChannels,
                                        uint32_t* outSampleRate,
                                        uint64_t* outWindowStartFrame,
                                        uint64_t* outWindowFrameCount,
                                        bool* outLoops)
{
    if (outStartFrame)
        *outStartFrame = 0;
    if (outFrameCount)
        *outFrameCount = 0;
    if (outChannels)
        *outChannels = 0;
    if (outSampleRate)
        *outSampleRate = 0;
    if (outWindowStartFrame)
        *outWindowStartFrame = 0;
    if (outWindowFrameCount)
        *outWindowFrameCount = 0;
    if (outLoops)
        *outLoops = false;
    if (harken::studio::types::IsNull(soundId))
        return kEngineInvalidArg;
    if (!g_runtime.initialized)
        return kEngineNotInit;

    const auto cachedIt = g_runtime.rawPcmDecodes.find(soundId);
    if (cachedIt == g_runtime.rawPcmDecodes.end()
        || g_runtime.registeredRawPcm.find(soundId) == g_runtime.registeredRawPcm.end())
        return kEngineUnknownId;

    RuntimeState::RawPcmDecodeCache& cached = cachedIt->second;
    const uint64_t windowEnd = cached.windowStartFrame + cached.windowFrameCount;
    if (startFrame < cached.windowStartFrame || startFrame >= windowEnd)
        return kEngineInvalidArg;

    const uint64_t frameCount = cached.loops
        ? cached.windowFrameCount
        : (windowEnd - startFrame);
    if (cached.registeredStartFrame == startFrame
        && cached.registeredFrameCount == frameCount) {
        if (outStartFrame)
            *outStartFrame = startFrame;
        if (outFrameCount)
            *outFrameCount = frameCount;
        if (outChannels)
            *outChannels = static_cast<uint32_t>(cached.channels);
        if (outSampleRate)
            *outSampleRate = static_cast<uint32_t>(cached.sampleRate);
        if (outWindowStartFrame)
            *outWindowStartFrame = cached.windowStartFrame;
        if (outWindowFrameCount)
            *outWindowFrameCount = cached.windowFrameCount;
        if (outLoops)
            *outLoops = cached.loops;
        return kEngineOk;
    }

    const EngineResult result = cached.loops
        ? registerRotatedPcmWindow(soundId, cached.interleaved, cached.channels,
                                   cached.sampleRate, cached.windowStartFrame,
                                   cached.windowFrameCount, startFrame)
        : registerDecodedPcmSlice(soundId, cached.interleaved, cached.channels,
                                  cached.sampleRate, startFrame, frameCount);
    if (result != kEngineOk)
        return result;

    cached.registeredStartFrame = startFrame;
    cached.registeredFrameCount = frameCount;
    if (outStartFrame)
        *outStartFrame = startFrame;
    if (outFrameCount)
        *outFrameCount = frameCount;
    if (outChannels)
        *outChannels = static_cast<uint32_t>(cached.channels);
    if (outSampleRate)
        *outSampleRate = static_cast<uint32_t>(cached.sampleRate);
    if (outWindowStartFrame)
        *outWindowStartFrame = cached.windowStartFrame;
    if (outWindowFrameCount)
        *outWindowFrameCount = cached.windowFrameCount;
    if (outLoops)
        *outLoops = cached.loops;
    return kEngineOk;
}

EngineResult runtimeUnregisterRawPcm(harken::studio::types::ObjectId soundId)
{
    if (harken::studio::types::IsNull(soundId))
        return kEngineInvalidArg;
    if (!g_runtime.initialized)
        return kEngineNotInit;
    if (g_runtime.registeredRawPcm.find(soundId) == g_runtime.registeredRawPcm.end())
        return kEngineUnknownId;

    forgetRawPcmPlayback(soundId);
    runtimeUpdate();
    const VnResult result = Vn_UnregisterPCM(toNative(soundId));
    if (result != VN_OK)
        return static_cast<EngineResult>(result);
    g_runtime.registeredRawPcm.erase(soundId);
    g_runtime.rawPcmDecodes.erase(soundId);
    return kEngineOk;
}

uint64_t runtimePlayRawPcm(harken::studio::types::ObjectId soundId, bool loops, EngineResult* outResult)
{
    if (outResult)
        *outResult = kEngineOk;
    if (harken::studio::types::IsNull(soundId)) {
        if (outResult)
            *outResult = kEngineInvalidArg;
        return 0;
    }
    if (!ensureRuntimeStarted()) {
        if (outResult)
            *outResult = kEngineNotInit;
        return 0;
    }
    const auto cachedIt = g_runtime.rawPcmDecodes.find(soundId);
    if (cachedIt == g_runtime.rawPcmDecodes.end()
        || g_runtime.registeredRawPcm.find(soundId) == g_runtime.registeredRawPcm.end()) {
        if (outResult)
            *outResult = kEngineUnknownId;
        return 0;
    }

    if (cachedIt->second.playbackHandle != 0)
        runtimeStopRawPcm(cachedIt->second.playbackHandle, 0);

    VnPlayDesc play{};
    play.structSize = sizeof(VnPlayDesc);
    play.soundId = toNative(soundId);
    play.busId = VN_BUS_MASTER;
    play.loopCount = loops ? 0u : 1u;
    VnVoiceHandle voiceHandle = 0;
    const VnResult result = VnPreview_PlayVoiceRaw(&play, &voiceHandle);
    if (outResult)
        *outResult = static_cast<EngineResult>(result);
    if (result != VN_OK || voiceHandle == 0)
        return 0;

    const uint64_t playbackHandle =
        registerPlayback(RuntimePlaybackKind::RawPcm, voiceHandle);
    g_runtime.liveVoices.insert(voiceHandle);
    cachedIt->second.loops = loops;
    cachedIt->second.voiceHandle = voiceHandle;
    cachedIt->second.playbackHandle = playbackHandle;
    return playbackHandle;
}

bool runtimeStopRawPcm(uint64_t playbackHandle, uint32_t fadeMs)
{
    if (!g_runtime.initialized || playbackHandle == 0)
        return false;
    const auto playback = g_runtime.playbacks.find(playbackHandle);
    if (playback == g_runtime.playbacks.end()
        || playback->second.kind != RuntimePlaybackKind::RawPcm)
        return false;

    const RuntimePlayback record = playback->second;
    const VnResult result =
        Vn_Stop(static_cast<VnVoiceHandle>(record.nativeHandle), fadeMs);
    const bool stale = result == VN_STALE_HANDLE;
    if (result == VN_OK || stale) {
        for (auto& [soundId, cache] : g_runtime.rawPcmDecodes) {
            Q_UNUSED(soundId);
            if (cache.playbackHandle == playbackHandle) {
                cache.voiceHandle = 0;
                cache.playbackHandle = 0;
                break;
            }
        }
        releasePlayback(playbackHandle, stale);
        if (result == VN_OK)
            runtimeUpdate();
        return true;
    }
    return false;
}

bool runtimeLoadCanonicalPack(const QString& path, const QByteArray& bytes,
                              uint64_t packStableId, uint32_t packKind,
                              EngineResult* outResult)
{
    if (outResult) *outResult = VN_INVALID_ARG;
    if (path.isEmpty() || packStableId == 0
        || (packKind != VN_CANONICAL_PACK_SET_MEMBER_INIT
            && packKind != VN_CANONICAL_PACK_SET_MEMBER_CONTENT))
        return false;
    if (outResult) *outResult = VN_DEVICE_ERROR;
    if (!ensureRuntimeStarted())
        return false;
    const QFileInfo file(path);
    const QString normalized = file.absoluteFilePath();
    if (g_runtime.loadedPacksByPath.find(normalized) != g_runtime.loadedPacksByPath.end()) {
        if (outResult) *outResult = VN_OK;
        return true;
    }
    if (outResult) *outResult = VN_INVALID_ARG;
    for (const auto& [loadedPath, loaded] : g_runtime.loadedPacksByPath) {
        Q_UNUSED(loadedPath);
        if (loaded.stableId == packStableId
            || (loaded.kind == VN_CANONICAL_PACK_SET_MEMBER_INIT
                && packKind == VN_CANONICAL_PACK_SET_MEMBER_INIT))
            return false;
    }
    if (packKind == VN_CANONICAL_PACK_SET_MEMBER_INIT) {
        // Byte providers carry no path. Match file activation's Media directory beside Init.
        const auto media = file.absoluteDir().filePath(QStringLiteral("Media")).toUtf8();
        const auto result = Vn_SetMediaRoot(media.constData());
        if (result != VN_OK) {
            if (outResult) *outResult = result;
            return false;
        }
    }
    auto desired = g_runtime.loadedPacksByPath;
    desired.emplace(normalized, LoadedPack{0, packStableId, packKind, bytes});
    return activatePackSet(std::move(desired), outResult);
}

bool runtimeUnloadPack(const QString& path, EngineResult* outResult)
{
    if (outResult) *outResult = VN_NOT_INITIALIZED;
    if (!g_runtime.initialized)
        return false;
    const QString normalized = QFileInfo(path).absoluteFilePath();
    const auto it = g_runtime.loadedPacksByPath.find(normalized);
    if (outResult) *outResult = VN_UNKNOWN_ID;
    if (it == g_runtime.loadedPacksByPath.end())
        return false;
    runtimeUpdate();
    runtimePumpNullMixer(1);
    runtimeUpdate();
    if (it->second.kind == VN_CANONICAL_PACK_SET_MEMBER_INIT) {
        if (outResult) *outResult = VN_REVISION_CONFLICT;
        if (g_runtime.packSetRevision == UINT64_MAX) return false;
        VnCanonicalPackSetUnloadDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.expectedInitHandle = g_runtime.initPackHandle;
        desc.baseSetRevision = g_runtime.packSetRevision;
        desc.unloadRevision = g_runtime.packSetRevision + 1;
        const auto result = Vn_UnloadCanonicalPackSetV1(&desc);
        if (outResult) *outResult = result;
        if (result != VN_OK) {
            qWarning() << "[PlaybackRoute] pack set unload failed: result=" << result;
            return false;
        }
        g_runtime.loadedPacksByPath.clear();
        g_runtime.initPackHandle = 0;
        g_runtime.packSetRevision = 0;
        return true;
    }
    auto desired = g_runtime.loadedPacksByPath;
    desired.erase(normalized);
    return activatePackSet(std::move(desired), outResult);
}

bool runtimeSetListenerTransform(VnVec3 position, VnVec3 forward, VnVec3 up)
{
    if (!g_runtime.initialized || Vn_SetListener(position, forward, up) != VN_OK)
        return false;
    g_runtime.listenerPosition = position;
    g_runtime.listenerForward = forward;
    return true;
}

bool runtimeListenerTransform(VnVec3& position, VnVec3& forward)
{
    if (!g_runtime.initialized) return false;
    position = g_runtime.listenerPosition;
    forward = g_runtime.listenerForward;
    return true;
}

uint32_t runtimeLoadedPackCount()
{
    return static_cast<uint32_t>(g_runtime.loadedPacksByPath.size());
}

QStringList runtimeLoadedPackPaths()
{
    QStringList paths;
    paths.reserve(static_cast<qsizetype>(g_runtime.loadedPacksByPath.size()));
    for (const auto& [path, pack] : g_runtime.loadedPacksByPath) {
        Q_UNUSED(pack);
        paths.append(path);
    }
    paths.sort();
    return paths;
}

bool runtimeHasActionProgram(harken::studio::types::ObjectId actionId)
{
    if (!g_runtime.initialized || harken::studio::types::IsNull(actionId))
        return false;
    return VnPreview_HasAction(toNative(actionId)) != 0;
}

uint64_t runtimePlayByName(const QString& name, bool spatialized,
                           float x, float y, float z,
                           EngineResult* outResult,
                           uint64_t borrowedActionEmitter)
{
    if (outResult != nullptr)
        *outResult = kEngineOk;
    if (!ensureRuntimeStarted())
    {
        if (outResult != nullptr)
            *outResult = static_cast<EngineResult>(VN_NOT_INITIALIZED);
        qWarning() << "[PlaybackRoute] runtime play unavailable:" << name;
        return 0;
    }

    const auto actionIt = g_runtime.actionsByName.find(name);
    if (actionIt != g_runtime.actionsByName.end())
    {
        VnEmitterHandle emitter = 0;
        if (spatialized)
        {
            VnResult emitterResult = Vn_CreateEmitter(&emitter);
            if (emitterResult == VN_OK)
            {
                const VnVec3 position{x, y, z};
                emitterResult = Vn_SetEmitterPosition(emitter, position);
            }
            if (emitterResult != VN_OK)
            {
                if (outResult != nullptr)
                    *outResult = static_cast<EngineResult>(emitterResult);
                if (emitter != 0)
                    Vn_DestroyEmitter(emitter);
                return 0;
            }
        }

        VnPostActionDesc desc{};
        desc.structSize = sizeof(desc);
        desc.actionId = toNative(actionIt->second);
        // Only the locally created spatial emitter belongs to this firing.
        // The shared Studio preview emitter survives individual retirements.
        desc.emitter = emitter != 0 ? emitter : borrowedActionEmitter;
        VnActionFiringHandle actionHandle = 0;
        const VnResult result = Vn_PostAction(&desc, &actionHandle);
        if (outResult != nullptr)
            *outResult = static_cast<EngineResult>(result);
        if (result == VN_OK && actionHandle != 0)
        {
            const uint64_t playbackHandle = registerPlayback(
                RuntimePlaybackKind::Action, actionHandle, emitter, name);
            qInfo() << "[PlaybackRoute] trigger runtime action:" << name
                    << "instance=" << static_cast<qulonglong>(actionHandle)
                    << "playback=" << static_cast<qulonglong>(playbackHandle);
            return playbackHandle;
        }
        if (emitter != 0)
            Vn_DestroyEmitter(emitter);
        qWarning() << "[PlaybackRoute] runtime action trigger failed, fallback eligible:"
                   << name << "result=" << static_cast<int>(result);
        return 0;
    }

    const SoundBinding* binding = nullptr;
    for (const auto& [objectId, soundName] : g_runtime.soundNameByObjectId) {
        if (soundName != name) continue;
        if (binding) {
            if (outResult) *outResult = static_cast<EngineResult>(VN_INVALID_ARG);
            qWarning() << "[PlaybackRoute] ambiguous sound name; select by GUID:" << name;
            return 0;
        }
        const auto soundId = g_runtime.soundIdByObjectId.find(objectId);
        if (soundId == g_runtime.soundIdByObjectId.end()) continue;
        const auto sound = g_runtime.soundsById.find(soundId->second);
        if (sound != g_runtime.soundsById.end()) binding = &sound->second;
    }
    if (!binding)
    {
        if (outResult != nullptr)
            *outResult = static_cast<EngineResult>(VN_UNKNOWN_ID);
        qWarning() << "[PlaybackRoute] runtime play miss, fallback eligible:" << name;
        return 0;
    }

    VnEmitterHandle emitter = 0;
    if (spatialized || binding->spatialized3D)
    {
        VnResult emitterResult = Vn_CreateEmitter(&emitter);
        if (emitterResult == VN_OK)
        {
            const VnVec3 position{x, y, z};
            emitterResult = Vn_SetEmitterPosition(emitter, position);
        }
        if (emitterResult != VN_OK)
        {
            if (outResult != nullptr)
                *outResult = static_cast<EngineResult>(emitterResult);
            if (emitter != 0)
                Vn_DestroyEmitter(emitter);
            return 0;
        }
    }

    auto tryPlay = [&]() -> std::pair<VnPreviewResult,
                                      VnPreviewPlayableHandle> {
        VnPreviewPlayPlayableDescV2 play{};
        play.structSize = sizeof(play);
        play.playableKind = VN_PREVIEW_PLAYABLE_KIND_SOUND;
        play.stableId = toNative(binding->objectId);
        play.emitterHandle = emitter;
        VnPreviewPlayableHandle h = 0;
        const VnPreviewResult r = VnPreview_PlayPlayable(&play, &h);
        return {r, h};
    };

    auto [playResult, handle] = tryPlay();
    if (playResult == VN_PREVIEW_UNKNOWN_ID)
    {
        if (!registerPcmForBinding(*binding))
        {
            if (outResult != nullptr)
                *outResult = static_cast<EngineResult>(VN_UNKNOWN_ID);
            if (emitter != 0)
                Vn_DestroyEmitter(emitter);
            qWarning() << "[PlaybackRoute] runtime play media miss, fallback eligible:"
                       << name << "sourceId=" << binding->sourceId;
            return 0;
        }
        std::tie(playResult, handle) = tryPlay();
    }
    if (outResult != nullptr)
        *outResult = static_cast<EngineResult>(playResult);

    if (playResult != VN_PREVIEW_OK || handle == 0)
    {
        if (emitter != 0)
            Vn_DestroyEmitter(emitter);
        qWarning() << "[PlaybackRoute] runtime play failed, fallback eligible:" << name;
        return 0;
    }
    const uint64_t playbackHandle =
        registerPlayback(RuntimePlaybackKind::Preview, handle, emitter);
    qInfo() << "[PlaybackRoute] play runtime:" << name
            << "playback=" << static_cast<qulonglong>(playbackHandle);
    return playbackHandle;
}

static ActionSeekStartResult startSeek(VnActionFiringHandle firing, double positionMs,
                                       bool relative, uint64_t playbackHandle = 0,
                                       const QString& actionName = {})
{
    ActionSeekStartResult result;
    if (g_runtime.actionSeeks.size() >= 256u)
    {
        result.result = static_cast<EngineResult>(VN_BACKPRESSURE);
        return result;
    }
    RuntimeActionSeek operation;
    VnMusicActionStatusV1 music;
    VnResult nativeResult = controlMusic(firing, VN_MUSIC_ACTION_QUERY, 0, music);
    if (nativeResult == VN_OK)
    {
        const double frame = positionMs * music.mixRate / 1000.0
            + (relative ? static_cast<double>(music.positionFrame) : 0.0);
        operation.music = firing;
        operation.info.targetCount = music.rootCount;
        nativeResult = controlMusic(firing, VN_MUSIC_ACTION_SEEK,
                                    std::llround(std::clamp(frame, -9.0e18, 9.0e18)), music);
    }
    else
    {
        VnActionSeekDescV1 desc{};
        desc.structSize = sizeof(desc);
        desc.firing = firing;
        desc.positionMs = positionMs;
        desc.mode = relative ? VN_ACTION_SEEK_RELATIVE : VN_ACTION_SEEK_ABSOLUTE;
        nativeResult = Vn_SeekActionFiring(&desc, &operation.nativeTicket);
    }
    result.result = static_cast<EngineResult>(nativeResult);
    if (nativeResult != VN_OK)
        return result;

    result.operationId = allocateActionSeekOperationId();
    operation.info.playbackHandle = playbackHandle;
    operation.info.actionName = actionName;
    g_runtime.actionSeeks.emplace(result.operationId, std::move(operation));
    return result;
}

ActionSeekStartResult runtimeSeekPreview(uint64_t previewHandle, double positionMs)
{
    if (!g_runtime.initialized)
        return {0, static_cast<EngineResult>(VN_NOT_INITIALIZED)};
    VnActionFiringHandle firing = 0;
    const VnPreviewResult result = VnPreview_QueryPlayableFiring(
        static_cast<VnPreviewPlayableHandle>(previewHandle), &firing);
    if (result != VN_PREVIEW_OK)
        return {0, static_cast<EngineResult>(result == VN_PREVIEW_NOT_SUPPORTED
            ? VN_CAPABILITY_UNAVAILABLE : VN_STALE_HANDLE)};
    return startSeek(firing, positionMs, false);
}

std::optional<int64_t> runtimePreviewPosition(uint64_t previewHandle)
{
    VnActionFiringHandle firing = 0;
    VnMusicActionStatusV1 status;
    if (!g_runtime.initialized
        || VnPreview_QueryPlayableFiring(static_cast<VnPreviewPlayableHandle>(previewHandle), &firing) != VN_PREVIEW_OK
        || controlMusic(firing, VN_MUSIC_ACTION_QUERY, 0, status) != VN_OK)
        return std::nullopt;
    return status.positionFrame;
}

ActionSeekStartResult runtimeSeekAction(uint64_t playbackHandle,
                                        const QString& expectedActionName,
                                        double positionMs, bool relative)
{
    ActionSeekStartResult result;
    if (!g_runtime.initialized)
    {
        result.result = static_cast<EngineResult>(VN_NOT_INITIALIZED);
        return result;
    }
    const auto playback = g_runtime.playbacks.find(playbackHandle);
    if (playback == g_runtime.playbacks.end())
    {
        result.result = static_cast<EngineResult>(VN_STALE_HANDLE);
        return result;
    }
    if (playback->second.kind != RuntimePlaybackKind::Action)
    {
        result.result = static_cast<EngineResult>(VN_INVALID_ARG);
        return result;
    }
    if (!expectedActionName.isEmpty()
        && playback->second.actionName != expectedActionName)
    {
        result.result = static_cast<EngineResult>(VN_INVALID_ARG);
        return result;
    }

    return startSeek(static_cast<VnActionFiringHandle>(playback->second.nativeHandle),
                     positionMs, relative, playbackHandle, playback->second.actionName);
}

EngineResult runtimeQueryActionSeek(uint64_t operationId,
                                    ActionSeekInfo& outInfo)
{
    outInfo = {};
    if (!g_runtime.initialized)
        return static_cast<EngineResult>(VN_NOT_INITIALIZED);
    const auto operation = g_runtime.actionSeeks.find(operationId);
    if (operation == g_runtime.actionSeeks.end())
        return static_cast<EngineResult>(VN_STALE_HANDLE);
    outInfo = operation->second.info;
    return kEngineOk;
}

EngineResult runtimeReleaseActionSeek(uint64_t operationId)
{
    if (!g_runtime.initialized)
        return static_cast<EngineResult>(VN_NOT_INITIALIZED);
    const auto operation = g_runtime.actionSeeks.find(operationId);
    if (operation == g_runtime.actionSeeks.end())
        return static_cast<EngineResult>(VN_STALE_HANDLE);
    if (operation->second.info.serviceResult != kEngineOk)
    {
        const EngineResult serviceResult =
            operation->second.info.serviceResult;
        g_runtime.actionSeeks.erase(operation);
        return serviceResult;
    }
    if (operation->second.info.state == ActionSeekState::Accepted
        || !operation->second.info.nativeReleased)
    {
        return static_cast<EngineResult>(VN_IN_USE);
    }
    g_runtime.actionSeeks.erase(operation);
    return kEngineOk;
}

EngineResult runtimeStopPlayback(uint64_t handle, uint32_t fadeMs)
{
    if (!g_runtime.initialized)
        return kEngineNotInit;
    if (handle == 0)
        return kEngineInvalidArg;
    const auto playback = g_runtime.playbacks.find(handle);
    if (playback == g_runtime.playbacks.end())
        return kEngineStaleHandle;
    const RuntimePlayback record = playback->second;
    const int32_t result =
        record.kind == RuntimePlaybackKind::Preview
            ? VnPreview_StopPlayable(
                  static_cast<VnPreviewPlayableHandle>(record.nativeHandle),
                  fadeMs)
            : record.kind == RuntimePlaybackKind::Action
                ? Vn_StopActionFiring(
                      static_cast<VnActionFiringHandle>(record.nativeHandle),
                      fadeMs)
                : Vn_Stop(static_cast<VnVoiceHandle>(record.nativeHandle), fadeMs);
    const bool stale = record.kind == RuntimePlaybackKind::Preview
        ? result == VN_PREVIEW_STALE_HANDLE
        : result == VN_STALE_HANDLE;
    if (stale)
        releasePlayback(handle, true);
    if (result == 0 || stale)
    {
        qInfo() << "[PlaybackRoute] stop runtime:"
                << "playback=" << static_cast<qulonglong>(handle)
                << "native=" << static_cast<qulonglong>(record.nativeHandle)
                << "result=" << static_cast<int>(result);
    }
    if (stale)
        return kEngineStaleHandle;
    if (record.kind == RuntimePlaybackKind::Preview) {
        if (result == VN_PREVIEW_BACKPRESSURE)
            return kEngineBackpressure;
        return result == VN_PREVIEW_OK ? kEngineOk : kEngineDeviceError;
    }
    return static_cast<EngineResult>(result);
}

bool runtimeStopAll(uint32_t fadeMs)
{
    if (!g_runtime.initialized)
        return false;
    const VnResult result = Vn_StopAll(fadeMs);
    if (result != VN_OK)
        qWarning() << "[PlaybackRoute] stop all failed result="
                   << static_cast<int>(result);
    return result == VN_OK;
}

bool runtimeHasCurrentWorldPlayableConsumers()
{
    return runtimeIsActive() && VnPreview_HasPlayableConsumers() != 0;
}

bool runtimeHasEffectChainConsumers()
{
    return runtimeIsActive() && VnPreview_HasEffectChainConsumers() != 0;
}

uint64_t runtimePreviewVoiceWorldGeneration(uint64_t voiceInstance)
{
    return runtimeIsActive() ? VnPreview_QueryVoiceWorldGeneration(voiceInstance) : 0;
}

bool runtimeHasPreviewWorldGeneration(uint64_t generation)
{
    return runtimeIsActive() && VnPreview_HasWorldGeneration(generation) != 0;
}

EngineResult runtimeSetPreviewVoiceEffectChain(uint64_t voiceInstance,
    const std::vector<PreviewVoiceEffectEntry>& chain)
{
    if (chain.size() > VN_PREVIEW_EFFECT_CHAIN_CAPACITY) return kEngineInvalidArg;
    VnPreviewVoiceEffectChainV1 native{};
    native.structSize = sizeof(native);
    native.entryCount = static_cast<uint32_t>(chain.size());
    for (std::size_t i = 0; i < chain.size(); ++i) {
        const auto& entry = chain[i];
        native.entries[i] = {toNative(entry.effectId), entry.effectType,
            entry.bypass ? 1u : 0u, entry.ceilingDb, entry.releaseMs};
    }
    return VnPreview_SetVoiceEffectChain(voiceInstance, &native);
}

EngineResult runtimeRefreshPreviewVoiceBindings(uint64_t voiceInstance)
{
    return VnPreview_RefreshVoiceBindings(voiceInstance);
}

EngineResult runtimeSetPreviewVoiceProperty(uint64_t voiceInstance, uint8_t property,
    float value, harken::studio::types::ObjectId sendBusId)
{
    return VnPreview_SetVoiceProperty(voiceInstance, property, value, toNative(sendBusId));
}

EngineResult runtimeSetPreviewVoiceEffect(uint64_t voiceInstance, harken::studio::types::ObjectId effectId,
    uint32_t effectType, const std::vector<float>& parameters, bool bypass)
{
    return VnPreview_SetVoiceEffect(voiceInstance, toNative(effectId), effectType,
        parameters.data(), static_cast<uint32_t>(parameters.size()), bypass ? 1u : 0u);
}

EngineResult runtimeSetPreviewBusEffect(uint64_t ownerId, harken::studio::types::ObjectId busId,
    harken::studio::types::ObjectId effectId, uint32_t effectType,
    const std::vector<float>& parameters, bool bypass)
{
    return VnPreview_SetBusEffect(ownerId, toNative(busId), toNative(effectId), effectType,
        parameters.data(), static_cast<uint32_t>(parameters.size()), bypass ? 1u : 0u);
}

void runtimeSetVoicePitchByName(const QString& name, float cents)
{
    if (name.isEmpty())
        return;
    if (cents == 0.0f)
        g_runtime.voicePitchCentsByName.erase(name);
    else
        g_runtime.voicePitchCentsByName[name] = cents;
    if (!g_runtime.initialized)
        return;
    const float ratio = pitchRatioFromCents(cents);
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        Vn_SetVoicePitch(static_cast<VnVoiceHandle>(handle), ratio);
    }
}

void runtimeSetVoiceVolumeByName(const QString& name, float volumeDb)
{
    if (name.isEmpty())
        return;
    if (volumeDb == 0.0f)
        g_runtime.voiceVolumeDbByName.erase(name);
    else
        g_runtime.voiceVolumeDbByName[name] = volumeDb;
    if (!g_runtime.initialized)
        return;
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        Vn_SetVoiceVolume(static_cast<VnVoiceHandle>(handle), volumeDb, 20);
    }
}

void runtimeSetVoiceOutputVolumeByName(const QString& name, float volumeDb)
{
    if (name.isEmpty())
        return;
    if (!g_runtime.initialized)
        return;
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        Vn_SetVoiceOutputVolume(static_cast<VnVoiceHandle>(handle), volumeDb, 20);
    }
}

void runtimeSetVoiceSpatMixByName(const QString& name, float mix)
{
    if (name.isEmpty())
        return;
    if (mix == 1.0f)
        g_runtime.voiceSpatMixByName.erase(name);
    else
        g_runtime.voiceSpatMixByName[name] = mix;
    if (!g_runtime.initialized)
        return;
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        Vn_SetVoiceSpatializationMix(static_cast<VnVoiceHandle>(handle), mix);
    }
}

void runtimeSetVoiceDistanceScaleByName(const QString& name, float scale)
{
    if (name.isEmpty())
        return;
    if (scale == 1.0f)
        g_runtime.voiceDistanceScaleByName.erase(name);
    else
        g_runtime.voiceDistanceScaleByName[name] = scale;
    if (!g_runtime.initialized)
        return;
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        Vn_SetVoiceDistanceScale(static_cast<VnVoiceHandle>(handle), scale);
    }
}

void runtimeSetVoiceSendsByName(const QString& name,
                                const std::vector<std::pair<harken::studio::types::ObjectId, float>>& sends)
{
    if (name.isEmpty())
        return;
    uint32_t prevCount = 0;
    if (const auto it = g_runtime.voiceSendsByName.find(name);
        it != g_runtime.voiceSendsByName.end())
        prevCount = static_cast<uint32_t>(it->second.size());
    if (sends.empty())
        g_runtime.voiceSendsByName.erase(name);
    else
        g_runtime.voiceSendsByName[name] = sends;
    if (!g_runtime.initialized)
        return;
    for (const auto& [handle, voiceName] : g_runtime.voiceNameByHandle)
    {
        if (voiceName != name)
            continue;
        if (g_runtime.liveVoices.find(handle) == g_runtime.liveVoices.end())
            continue;
        uint32_t slot = 0;
        for (const auto& [busId, levelDb] : sends)
            Vn_SetVoiceSend(static_cast<VnVoiceHandle>(handle), slot++,
                            toNative(busId), levelDb);
        for (; slot < prevCount; ++slot)
            Vn_ClearVoiceSend(static_cast<VnVoiceHandle>(handle), slot);
    }
}

bool runtimeSetPlaybackPosition(uint64_t handle, float x, float y, float z)
{
    if (!g_runtime.initialized || handle == 0)
        return false;
    const auto playback = g_runtime.playbacks.find(handle);
    if (playback == g_runtime.playbacks.end())
        return false;
    const RuntimePlayback& record = playback->second;
    const VnResult result = record.emitter != 0
        ? Vn_SetEmitterPosition(record.emitter, VnVec3{x, y, z})
        : VN_INVALID_ARG;
    return result == VN_OK;
}

bool runtimeOwnsPlayback(uint64_t handle)
{
    return g_runtime.playbacks.find(handle) != g_runtime.playbacks.end();
}

RuntimeLiveOwnerRevision runtimeLiveOwnerRevision(std::uint64_t ownerId)
{
    RuntimeLiveOwnerRevision result;
    result.engineActive = runtimeIsActive();
    if (result.engineActive && ownerId != 0)
        result.found = VnPreview_QueryOwnerRevision(ownerId, &result.currentRevision) != 0;
    return result;
}

RuntimeProjectGenerationPrepareStatus runtimePrepareProjectGeneration(
    const VnPreviewProjectDescV1& view, RuntimePreparedProject& out)
{
    if (out.Valid())
        return RuntimeProjectGenerationPrepareStatus::InvalidView;
    if (!runtimeIsActive())
        return RuntimeProjectGenerationPrepareStatus::RuntimeUnavailable;
    return static_cast<RuntimeProjectGenerationPrepareStatus>(
        VnPreview_PrepareProject(&view, &out.handle));
}

RuntimeProjectGenerationPrepareStatus runtimePrepareProjectGeneration(
    const VnPreviewProjectDescV5& view, RuntimePreparedProject& out)
{
    if (out.Valid())
        return RuntimeProjectGenerationPrepareStatus::InvalidView;
    if (!runtimeIsActive())
        return RuntimeProjectGenerationPrepareStatus::RuntimeUnavailable;
    return static_cast<RuntimeProjectGenerationPrepareStatus>(
        VnPreview_PrepareProjectV5(&view, &out.handle));
}

RuntimeProjectGenerationCommitStatus runtimeCommitPreparedProjectGeneration(
    RuntimePreparedProject& prepared, std::uint64_t* outInstalledWorldGeneration)
{
    if (!runtimeIsActive())
        return RuntimeProjectGenerationCommitStatus::RuntimeUnavailable;
    const auto status = VnPreview_CommitProject(prepared.handle, outInstalledWorldGeneration);
    if (status == VN_PREVIEW_COMMIT_OK)
        prepared.handle = 0;
    return static_cast<RuntimeProjectGenerationCommitStatus>(status);
}

void runtimeCancelPreparedProjectGeneration(RuntimePreparedProject&& prepared)
{
    VnPreview_CancelProject(std::exchange(prepared.handle, 0));
}

std::uint32_t runtimeDrainProjectGenerationAcks()
{
    return runtimeIsActive() ? VnPreview_DrainProjectAcks() : 0;
}

bool runtimeCurrentWorldBusAdmissionIsOpen(std::uint64_t worldGeneration)
{
    return runtimeIsActive() && VnPreview_ProjectIsOpen(worldGeneration) != 0;
}

void runtimePumpNullMixer(std::uint32_t blockCount)
{
    if (runtimeIsActive())
        VnPreview_PumpNullMixer(blockCount);
}

void runtimeConfirmBusTopologyWithoutApply(
    const std::vector<RuntimeBusDefinition>& buses,
    const std::vector<RuntimeBusSendDefinition>& sends)
{
    EngineSession::confirmActiveBusTopologyWithoutApply(buses, sends);
}

EngineResult runtimeSetBusMute(harken::studio::types::ObjectId busId, bool mute, std::uint32_t fadeMs)
{
    if (!runtimeIsActive())
        return kEngineNotInit;
    return static_cast<EngineResult>(
        Vn_SetBusMute(toNative(busId), mute ? 1u : 0u, fadeMs));
}

EngineResult runtimeSetBusSolo(harken::studio::types::ObjectId busId, bool solo, std::uint32_t fadeMs)
{
    if (!runtimeIsActive())
        return kEngineNotInit;
    return static_cast<EngineResult>(
        Vn_SetBusSolo(toNative(busId), solo ? 1u : 0u, fadeMs));
}

EngineResult runtimeSetBusOutputVolume(harken::studio::types::ObjectId busId, float db,
                                       std::uint32_t fadeMs)
{
    if (!runtimeIsActive())
        return kEngineNotInit;
    return static_cast<EngineResult>(
        Vn_SetBusOutputVolume(toNative(busId), db, fadeMs));
}

} // namespace Detail
} // namespace bridge
} // namespace harken::studio
