#include "UnitTest/StudioObjectIdTestSupport.h"
#include "Support/AITestSupport.h"
#include "AudioEngine.h"
#include "CompileTargetProfileCatalog.h"
#include "ActionManager.h"
#include "ActionClosureSemantics.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/MediaPool.h"
#include "Tooling/Harkenizer/Core/CurrentWorldProjectAdapter.h"
#include "Tooling/Harkenizer/Core/SoundSourceDerivative.h"
#include "Components/VAction.h"
#include "Components/VTrack.h"
#include "Components/VEffect.h"
#include "Components/VConversion.h"
#include "ConversionEditing.h"
#include "PlayablePropertyAuthoringV1.h"
#include "Components/VMixNode.h"
#include "PlatformContextService.h"
#include "PreviewMediaModeService.h"
#include "Widgets/EffectEditor/EffectEditorPanel.h"
#include "Widgets/Common/ParameterSlider.h"
#include "Widgets/Common/ParameterBinding.h"
#include "Widgets/Timeline/TimelineAudition.h"
#include "Widgets/Timeline/TimelineEditorPanel.h"
#include "Components/VAudio.h"
#include "Core/Timeline/TimelineCoordinates.h"
#include "IPC/IPCServer.h"
#include "ObjectRegistry.h"
#include "PlaybackReadiness.h"
#include "ProjectManager.h"
#include "ProjectTypes.h"
#include "PropertyEditSession.h"
#include "UndoCommands.h"
#include "RuntimeSyncCoordinator.h"
#include "RuntimeCapabilityMatrix.h"
#include "AuditionManager.h"
#include "Core/Build/CurrentWorldCompile.h"
#include "RuntimeBridge/CurrentWorldSyncBridgeInternal.h"
#include "RuntimeBridge/ProjectSyncBridge.h"
#include "Core/Build/PackagingBridge.h"
#include "RuntimeBridge/MeterBridge.h"
#include "RuntimeBridge/MonitorBridge.h"
#include "RuntimeBridge/PreviewBridge.h"
#include "RuntimeBridge/RuntimeLink.h"
#include "harken/Harken.h"
#include <harken_bus_compiler/BusCompiler.h>
#include <harken/HarkenDevelopment.h>

#include <gtest/gtest.h>

#include <QApplication>
#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace {

bool pendingDiscardObserved = false;
bool runtimeActiveDuringPendingDiscard = false;
harken::studio::bridge::CurrentWorldSyncToken discardedPendingToken;

harken::studio::bridge::CurrentWorldTestInstallResult backpressuredWorldInstall() noexcept
{
    harken::studio::bridge::CurrentWorldTestInstallResult result;
    result.status = harken::studio::bridge::CurrentWorldTestInstallResult::Status::Backpressure;
    return result;
}

void observePendingDiscard(
    harken::studio::bridge::CurrentWorldSyncToken token,
    bool runtimeActive) noexcept
{
    pendingDiscardObserved = true;
    runtimeActiveDuringPendingDiscard = runtimeActive;
    discardedPendingToken = token;
}

void ensureApp()
{
    if (qApp)
        return;
    static int argc = 1;
    static char arg0[] = "harken_studio_tests";
    static char* argv[] = {arg0, nullptr};
    static QApplication app(argc, argv);
}

std::shared_ptr<harken::studio::build::CurrentWorldSyncRequest>
makeValidCurrentWorldRequest()
{
    auto request =
        std::make_shared<harken::studio::build::CurrentWorldSyncRequest>();
    const harken::studio::project_schema::AuthoringGuid masterGuid{0x4d4153544552, 1};
    const auto identity = harken::studio::project_schema::BuildRuntimeIdentityIndexV1({
        {1, {masterGuid,
             harken::studio::project_schema::RuntimeIdentityKindV1::Bus,
             masterGuid,
             {masterGuid, harken::studio::project_schema::RuntimeIdentityKindV1::Bus,
              0, masterGuid}}},
    });
    request->identityIndex = identity.index;
    harken::studio::ProjectData targetProject;
    targetProject.sampleRate = 48000;
    targetProject.channelConfig = harken::studio::AudioChannelConfig::Stereo_2_0;
    request->compileTargetProfile =
        harken::studio::CompileTargetProfileCatalog::resolve(targetProject);
    request->project.identityIndex = request->identityIndex;
    request->voiceLimits.platformId = harken::studio::createObjectId();
    request->project.compileTargetProfile = request->compileTargetProfile;
    harken::studio::bus_compiler::BusCompilerInputV1 busInput;
    busInput.identityIndex = request->identityIndex;
    busInput.compileTargetProfile = request->compileTargetProfile;
    busInput.buses.push_back({
        masterGuid, harken::studio::types::kMasterBusObjectId, 0.0f, 8, VN_CHANNEL_LAYOUT_DEFAULT,
        {masterGuid, "Busses/Master.vp", "/volume"}});
    request->busResult =
        harken::studio::bus_compiler::CompileBusProjectV1(busInput).result;
    return request;
}

bool serviceUntilCurrentWorldReady(harken::studio::AudioEngine& engine)
{
    QElapsedTimer timeout;
    timeout.start();
    while (timeout.elapsed() < 5000) {
        QMetaObject::invokeMethod(
            &engine, "onRuntimeServiceTimer", Qt::DirectConnection);
        if (Vn_Update() != VN_OK)
            return false;
        VnPreview_PumpNullMixer(1);
        if (Vn_Update() != VN_OK)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        const auto& coordinator = engine.runtimeSyncCoordinator();
        const auto barrier = coordinator.barrier(
            coordinator.currentAuthoringRevision());
        if (barrier.state
            == harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Ready) {
            return true;
        }
        if (barrier.state
                == harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Failed
            || barrier.state
                == harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Superseded
            || barrier.state
                == harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::RuntimeUnavailable) {
            ADD_FAILURE() << "World state=" << static_cast<int>(barrier.state)
                          << " failure=" << static_cast<int>(barrier.failure);
            return false;
        }
        QThread::msleep(1);
    }
    const auto& coordinator = engine.runtimeSyncCoordinator();
    const auto barrier = coordinator.barrier(coordinator.currentAuthoringRevision());
    ADD_FAILURE() << "World remained pending: revision=" << barrier.requiredRevision
                  << " installed=" << barrier.installedRevision
                  << " outstanding=" << coordinator.hasOutstandingSubmission();
    return false;
}

void appendU16(QByteArray& out, uint16_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
}

void appendU32(QByteArray& out, uint32_t value)
{
    out.append(static_cast<char>(value & 0xFFu));
    out.append(static_cast<char>((value >> 8) & 0xFFu));
    out.append(static_cast<char>((value >> 16) & 0xFFu));
    out.append(static_cast<char>((value >> 24) & 0xFFu));
}

void writeWavF32(const QString& path, const std::vector<float>& samples,
                  uint16_t channels = 1)
{
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));

    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * sizeof(float));
    const uint32_t fmtSize = 18;
    const uint32_t factSize = 4;
    const uint32_t riffSize = 4 + (8 + fmtSize) + (8 + factSize) + (8 + dataBytes);

    QByteArray bytes;
    bytes.reserve(static_cast<int>(riffSize + 8));
    bytes.append("RIFF", 4);
    appendU32(bytes, riffSize);
    bytes.append("WAVE", 4);
    bytes.append("fmt ", 4);
    appendU32(bytes, fmtSize);
    appendU16(bytes, 3);
    appendU16(bytes, channels);
    appendU32(bytes, 48000);
    appendU32(bytes, 48000 * channels * sizeof(float));
    appendU16(bytes, channels * sizeof(float));
    appendU16(bytes, 32);
    appendU16(bytes, 0);
    bytes.append("fact", 4);
    appendU32(bytes, factSize);
    appendU32(bytes, static_cast<uint32_t>(samples.size() / channels));
    bytes.append("data", 4);
    appendU32(bytes, dataBytes);
    bytes.append(reinterpret_cast<const char*>(samples.data()),
                 static_cast<qsizetype>(dataBytes));
    ASSERT_EQ(file.write(bytes), bytes.size());
}

void writeWavPcm24(const QString& path, uint32_t frameCount)
{
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));

    constexpr uint16_t channels = 2;
    constexpr uint16_t bytesPerSample = 3;
    constexpr uint16_t blockAlign = channels * bytesPerSample;
    constexpr uint32_t sampleRate = 48000;
    const uint32_t dataBytes = frameCount * blockAlign;
    const uint32_t riffSize = 4 + (8 + 16) + (8 + dataBytes);

    QByteArray bytes;
    bytes.reserve(static_cast<int>(riffSize + 8));
    bytes.append("RIFF", 4);
    appendU32(bytes, riffSize);
    bytes.append("WAVE", 4);
    bytes.append("fmt ", 4);
    appendU32(bytes, 16);
    appendU16(bytes, 1);
    appendU16(bytes, channels);
    appendU32(bytes, sampleRate);
    appendU32(bytes, sampleRate * blockAlign);
    appendU16(bytes, blockAlign);
    appendU16(bytes, 24);
    bytes.append("data", 4);
    appendU32(bytes, dataBytes);
    for (uint32_t frame = 0; frame < frameCount; ++frame) {
        const int32_t sample = (frame & 1u) == 0 ? 0x100000 : -0x100000;
        for (uint16_t channel = 0; channel < channels; ++channel) {
            bytes.append(static_cast<char>(sample & 0xFF));
            bytes.append(static_cast<char>((sample >> 8) & 0xFF));
            bytes.append(static_cast<char>((sample >> 16) & 0xFF));
        }
    }
    ASSERT_EQ(file.write(bytes), bytes.size());
}

struct AudioEnginePreviewReset {
    ~AudioEnginePreviewReset()
    {
        harken::studio::AudioEngine::instance().shutdown();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        auto& projects = harken::studio::ProjectManager::instance();
        if (projects.currentProject() != nullptr)
            projects.closeProject();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        harken::studio::AssetRegistry::instance().clear();
    }
};

struct CurrentWorldSyncStateReset {
    ~CurrentWorldSyncStateReset()
    {
        harken::studio::bridge::resetCurrentWorldSyncStateForTesting();
    }
};

float takeMasterPeak()
{
    VnPreviewChannelPeaksV1 peaks{};
    peaks.structSize = sizeof(peaks);
    if (VnPreview_TakeChannelPeaks(&peaks) != VN_OK)
        return 0.0f;
    float peak = 0.0f;
    for (uint32_t bus = 0; bus < peaks.busCount; ++bus) {
        if (peaks.busIds[bus] != VN_BUS_MASTER)
            continue;
        for (uint32_t channel = 0; channel < peaks.mixChannelCount; ++channel)
            peak = std::max(peak, peaks.channelPeaks[bus * VN_MAX_CHANNELS + channel]);
    }
    return peak;
}

float pumpUntilPreviewAudible(uint32_t maxBlocks = 32)
{
    if (VnPreview_EnableChannelPeakMetering() != VN_OK)
        return 0.0f;
    takeMasterPeak();
    for (uint32_t block = 0; block < maxBlocks; ++block) {
        if (Vn_Update() != VN_OK)
            return 0.0f;
        VnPreview_PumpNullMixer(1);
        const float peak = takeMasterPeak();
        if (peak > 0.0f)
            return peak;
    }
    return 0.0f;
}

}

TEST(AudioEnginePreview, ListenerStateChangesOnlyAfterAcceptedWritesAndResetsWithRuntime)
{
    ensureApp();
    AudioEnginePreviewReset reset;
    auto& engine = harken::studio::AudioEngine::instance();
    engine.shutdown();
    harken::studio::bridge::EngineSessionConfig config;
    config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
    ASSERT_TRUE(engine.initialize(config));
    float x = 0, y = 0, z = 0, fx = 0, fy = 0, fz = 0;
    ASSERT_TRUE(engine.getListenerInfo(1, &x, &y, &z, &fx, &fy, &fz));
    EXPECT_FLOAT_EQ(-1.0f, fz);
    EXPECT_FALSE(engine.getListenerInfo(0, &x, &y, &z, &fx, &fy, &fz));
    ASSERT_TRUE(engine.setListenerPositionById(1, 2, 3, 4, 1, 0, 0, 0, 1, 0));
    EXPECT_FALSE(engine.setListenerPositionById(0, 5, 6, 7, 1, 0, 0, 0, 1, 0));
    EXPECT_FALSE(engine.setListenerTransform({5, 6, 7}, {0, 0, 0}, {0, 1, 0}));
    ASSERT_TRUE(engine.getListenerInfo(1, &x, &y, &z, &fx, &fy, &fz));
    EXPECT_FLOAT_EQ(2.0f, x);
    EXPECT_FLOAT_EQ(3.0f, y);
    EXPECT_FLOAT_EQ(4.0f, z);
    EXPECT_FLOAT_EQ(1.0f, fx);
    EXPECT_FLOAT_EQ(0.0f, fz);
    engine.shutdown();
    EXPECT_FALSE(engine.getListenerInfo(1, &x, &y, &z, &fx, &fy, &fz));
    ASSERT_TRUE(engine.initialize(config));
    ASSERT_TRUE(engine.getListenerInfo(1, &x, &y, &z, &fx, &fy, &fz));
    EXPECT_FLOAT_EQ(0.0f, x);
    EXPECT_FLOAT_EQ(0.0f, fx);
    EXPECT_FLOAT_EQ(-1.0f, fz);
}

TEST(AudioEnginePreview,
     RuntimeLifecycleCancelsPendingWorldBeforeTermAndAdvancesEpochOnRestart)
{
    ensureApp();
    CurrentWorldSyncStateReset syncReset;
    auto& engine = harken::studio::AudioEngine::instance();
    engine.shutdown();
    harken::studio::bridge::resetCurrentWorldSyncStateForTesting();
    harken::studio::bridge::setCurrentWorldInstallBackendForTesting(
        backpressuredWorldInstall);
    harken::studio::bridge::setCurrentWorldDiscardObserverForTesting(
        observePendingDiscard);
    pendingDiscardObserved = false;
    runtimeActiveDuringPendingDiscard = false;
    discardedPendingToken = {};

    harken::studio::bridge::EngineSessionConfig config;
    config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
    ASSERT_TRUE(engine.initialize(config));
    auto& coordinator = engine.runtimeSyncCoordinator();
    const auto firstEpoch = coordinator.barrier(0).runtimeEpoch;
    ASSERT_NE(0u, firstEpoch);
    ASSERT_TRUE(engine.startOutput());

    const harken::studio::bridge::CurrentWorldSyncToken token{31, 32, firstEpoch, 33};
    auto request = makeValidCurrentWorldRequest();
    ASSERT_TRUE(harken::studio::build::syncCurrentWorld(
                    std::move(request), token).pending());

    engine.stopOutput();

    EXPECT_TRUE(pendingDiscardObserved);
    EXPECT_TRUE(runtimeActiveDuringPendingDiscard);
    EXPECT_EQ(token, discardedPendingToken);
    EXPECT_EQ(harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::RuntimeUnavailable,
              coordinator.barrier(0).state);

    ASSERT_TRUE(engine.startOutput());
    EXPECT_GT(coordinator.barrier(0).runtimeEpoch, firstEpoch);

    engine.shutdown();
}

TEST(AudioEnginePreview,
     ShutdownSettlesBackpressuredProjectCloseBeforeRuntimeTeardown)
{
    ensureApp();
    AudioEnginePreviewReset reset;
    CurrentWorldSyncStateReset syncReset;
    auto& engine = harken::studio::AudioEngine::instance();
    engine.shutdown();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    auto& projects = harken::studio::ProjectManager::instance();

    harken::studio::bridge::EngineSessionConfig config;
    config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
    ASSERT_TRUE(engine.initialize(config));
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    harken::studio::ProjectConfig projectConfig;
    projectConfig.name = QStringLiteral("BackpressuredCloseShutdown");
    projectConfig.location = directory.path();
    ASSERT_TRUE(projects.createProject(projectConfig));
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));

    harken::studio::bridge::setCurrentWorldInstallBackendForTesting(
        backpressuredWorldInstall);
    ASSERT_TRUE(projects.closeProject());
    ASSERT_TRUE(projects.isClosing());
    ASSERT_TRUE(projects.hasPendingDestruction());

    engine.shutdown();

    EXPECT_FALSE(projects.isClosing());
    EXPECT_FALSE(projects.hasPendingDestruction());
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    EXPECT_FALSE(projects.isClosing());
    EXPECT_FALSE(projects.hasPendingDestruction());
}

TEST(AudioEnginePreview, ClosedAsyncBootstrapCannotPublishRuntimePrepared)
{
    ensureApp();
    AudioEnginePreviewReset reset;
    auto& engine = harken::studio::AudioEngine::instance();
    engine.shutdown();
    auto& projects = harken::studio::ProjectManager::instance();
    if (projects.currentProject() != nullptr)
        projects.closeProject();

    harken::studio::bridge::EngineSessionConfig config;
    config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
    ASSERT_TRUE(engine.initialize(config));
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    harken::studio::ProjectConfig projectConfig;
    projectConfig.name = QStringLiteral("CancelledAsyncBootstrap");
    projectConfig.location = directory.path();
    ASSERT_TRUE(projects.createProject(projectConfig));
    ASSERT_NE(projects.createItem(
                  nullptr, QStringLiteral("Layer"),
                  harken::studio::ProjectItem::Type::Layer),
              nullptr);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);

    harken::studio::bridge::setCurrentWorldInstallBackendForTesting(
        backpressuredWorldInstall);
    bool finished = false;
    harken::studio::ProjectManager::syncProjectToRuntimeAsync(
        projects.currentProject(), &projects, [&finished]() {
            finished = true;
        });
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    EXPECT_FALSE(finished);
    EXPECT_FALSE(projects.runtimePrepared());

    ASSERT_TRUE(projects.closeProject());
    harken::studio::bridge::setCurrentWorldInstallBackendForTesting(nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(
        &engine, "onRuntimeServiceTimer", Qt::DirectConnection));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);

    EXPECT_FALSE(finished);
    EXPECT_FALSE(projects.runtimePrepared());
    EXPECT_EQ(projects.currentProject(), nullptr);
    EXPECT_FALSE(projects.hasPendingDestruction());
    harken::studio::bridge::resetCurrentWorldSyncStateForTesting();
}

namespace {

class AudioPlaybackRegression : public testing::Test {
protected:
    harken::studio::AudioEngine& engine = harken::studio::AudioEngine::instance();
    harken::studio::ProjectManager& projects = harken::studio::ProjectManager::instance();
    QTemporaryDir directory;
    harken::studio::ProjectItem* layer = nullptr;
    std::array<harken::studio::ProjectItem*, 2> sounds{};
    std::array<QString, 2> paths{};
    harken::studio::ProjectItem* action = nullptr;

    bool serviceUntilCurrentWorldReady(harken::studio::AudioEngine& target)
    {
        QElapsedTimer timeout;
        timeout.start();
        while (timeout.elapsed() < 5000) {
            QMetaObject::invokeMethod(&target, "onRuntimeServiceTimer", Qt::DirectConnection);
            QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
            target.runtimeSyncCoordinator().flushPendingMutationNow();
            const auto& coordinator = target.runtimeSyncCoordinator();
            const auto barrier = coordinator.barrier(coordinator.currentAuthoringRevision());
            if (barrier.state == harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Ready)
                return true;
            if (barrier.state != harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Pending) {
                ADD_FAILURE() << "World state=" << static_cast<int>(barrier.state)
                              << " failure=" << static_cast<int>(barrier.failure);
                return false;
            }
            VnPreview_PumpNullMixer(1);
            QThread::msleep(1);
        }
        return false;
    }

    void SetUp() override
    {
        ensureApp();
        engine.shutdown();
        if (projects.currentProject())
            projects.closeProject();
        QCoreApplication::processEvents();
        harken::studio::bridge::resetCurrentWorldSyncStateForTesting();
        harken::studio::AssetRegistry::instance().clear();
        ASSERT_TRUE(directory.isValid());
        harken::studio::bridge::EngineSessionConfig config;
        config.sampleRate = 48000;
        config.bufferSize = 64;
        config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
        ASSERT_TRUE(engine.initialize(config));
        ASSERT_TRUE(engine.startOutput());
        harken::studio::ProjectConfig projectConfig;
        projectConfig.name = QStringLiteral("PlaybackRegression");
        projectConfig.location = directory.path();
        ASSERT_TRUE(projects.createProject(projectConfig));
        layer = projects.createItem(nullptr, QStringLiteral("Layer"), harken::studio::ProjectItem::Type::Layer);
        ASSERT_NE(layer, nullptr);
        const QDir audioRoot(QFileInfo(projects.currentProject()->projectPath).absolutePath()
                             + QStringLiteral("/AudioSources"));
        for (int index = 0; index < 2; ++index) {
            const QString name = QStringLiteral("Sound%1").arg(index);
            paths[index] = audioRoot.filePath(name + QStringLiteral(".wav"));
            writeWavF32(paths[index], std::vector<float>(65536, 0.125f * (index + 1)));
            harken::studio::AssetInfo asset;
            asset.sourceID = 930001 + index;
            asset.relativePath = name + QStringLiteral(".wav");
            asset.absolutePath = paths[index];
            asset.metadata.sampleRate = 48000;
            asset.metadata.channels = 1;
            asset.metadata.bitDepth = 32;
            asset.metadata.totalSamples = 65536;
            asset.metadata.durationSec = 65536.0 / 48000.0;
            asset.metadata.fileSize = static_cast<uint64_t>(QFileInfo(paths[index]).size());
            asset.contentHash = harken::studio::AssetImporter::computeContentHash(paths[index]);
            ASSERT_TRUE(harken::studio::AssetRegistry::instance().registerAsset(asset));
            sounds[index] = projects.createAudioItem(layer, name, paths[index], asset.sourceID);
            ASSERT_NE(sounds[index], nullptr);
        }
        action = projects.createActionTargeting(sounds[0], harken::studio::VActionStep::Type::Play,
                                                QStringLiteral("Play_Good"));
        ASSERT_NE(action, nullptr);
        harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    }

    void TearDown() override
    {
        engine.shutdown();
        QCoreApplication::processEvents();
        if (projects.currentProject())
            projects.closeProject();
        QCoreApplication::processEvents();
        harken::studio::bridge::resetCurrentWorldSyncStateForTesting();
        harken::studio::AssetRegistry::instance().clear();
    }

    void expectGoodAction()
    {
        const auto result = engine.playByNameDetailed(QStringLiteral("Play_Good"));
        ASSERT_EQ(result.engineResult, harken::studio::bridge::kEngineOk);
        ASSERT_NE(result.playbackHandle, 0u);
        EXPECT_GT(pumpUntilPreviewAudible(64), 0.05f);
    }

    float settledPeak()
    {
        if (VnPreview_EnableChannelPeakMetering() != VN_OK)
            return 0.0f;
        for (int block = 0; block < 31; ++block) {
            QMetaObject::invokeMethod(&engine, "onRuntimeServiceTimer", Qt::DirectConnection);
            VnPreview_PumpNullMixer(1);
        }
        QMetaObject::invokeMethod(&engine, "onRuntimeServiceTimer", Qt::DirectConnection);
        takeMasterPeak();
        VnPreview_PumpNullMixer(1);
        return takeMasterPeak();
    }
};

TEST_F(AudioPlaybackRegression, EffectEditorDragPreviewsBeforeCommitAndCancelsWithoutUndo)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    harken::studio::EffectEntry entry;
    entry.guid = QUuid::createUuid();
    entry.mode = harken::studio::EffectMode::Custom;
    entry.custom.parameters = {0.0f, 20.0f};
    harken::studio::EffectFieldGroup group;
    ASSERT_TRUE(group.effects.replace({entry}));
    sounds[0]->fieldGroups.effects.shared = {harken::studio::FieldGroupMode::Local, group};
    projects.itemPropertyChanged(sounds[0], QStringLiteral("fieldGroups"), nullptr);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
        harken::studio::bridge::kEngineOk);
    const auto dry = settledPeak();
    harken::studio::EffectEditorPanel panel;
    panel.bindEffect(sounds[0]->guid(), entry.guid);
    auto* slider = panel.findChild<harken::studio::ParameterSlider*>(QStringLiteral("effectParameter_ceilingDb"));
    ASSERT_NE(slider, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-24);
    EXPECT_LT(settledPeak(), dry * 0.6f);
    EXPECT_EQ(0, undo->count());
    slider->binding()->cancelEdit();
    settledPeak();
    settledPeak();
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    EXPECT_EQ(0, undo->count());
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-21);
    slider->binding()->previewEdit(-24);
    EXPECT_LT(settledPeak(), dry * 0.6f);
    slider->binding()->commitEdit();
    EXPECT_EQ(1, undo->count());
    EXPECT_LT(settledPeak(), dry * 0.6f);
    undo->undo();
    settledPeak();
    settledPeak();
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
}

TEST_F(AudioPlaybackRegression, EffectEditorSharedEffectDragRestoresOnSelectionChange)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("DragSharedEffect"), harken::studio::ProjectItem::Type::Effect);
    ASSERT_NE(sharedEffect, nullptr);
    auto* effect = sharedEffect->comp<harken::studio::VEffect>();
    ASSERT_NE(effect, nullptr);
    const auto original = effect->definition.parameters[0];
    harken::studio::EffectEditorPanel panel;
    panel.bindEffect(sharedEffect->guid());
    auto* slider = panel.findChild<harken::studio::ParameterSlider*>(QStringLiteral("effectParameter_ceilingDb"));
    ASSERT_NE(slider, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-24);
    EXPECT_FLOAT_EQ(-24, effect->definition.parameters[0]);
    EXPECT_EQ(0, undo->count());
    panel.clearEditor();
    EXPECT_FLOAT_EQ(original, effect->definition.parameters[0]);
    EXPECT_EQ(0, undo->count());
}

TEST_F(AudioPlaybackRegression, EffectEditorExternalSharedEffectEditEndsDragBeforeTakingUndoSnapshot)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("ExternalSharedEffect"), harken::studio::ProjectItem::Type::Effect);
    ASSERT_NE(sharedEffect, nullptr);
    auto* effect = sharedEffect->comp<harken::studio::VEffect>();
    const auto original = effect->definition.parameters[0];
    harken::studio::EffectEditorPanel panel;
    panel.bindEffect(sharedEffect->guid());
    auto* slider = panel.findChild<harken::studio::ParameterSlider*>(QStringLiteral("effectParameter_ceilingDb"));
    ASSERT_NE(slider, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-24);
    ASSERT_TRUE(harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), sharedEffect->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("ceilingDb")},
         {QStringLiteral("value"), -12.0}}, harken::studio::ActionSource::IPC).success);
    QCoreApplication::processEvents();
    EXPECT_FLOAT_EQ(-12, effect->definition.parameters[0]);
    slider->binding()->previewEdit(-30);
    slider->binding()->commitEdit();
    EXPECT_FLOAT_EQ(-12, effect->definition.parameters[0]);
    EXPECT_EQ(1, undo->count());
    undo->undo();
    EXPECT_FLOAT_EQ(original, effect->definition.parameters[0]);
    QCoreApplication::processEvents();
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-18);
    projects.itemCreated(sharedEffect);
    EXPECT_FLOAT_EQ(original, effect->definition.parameters[0]);
    EXPECT_DOUBLE_EQ(original, slider->value());
}

TEST_F(AudioPlaybackRegression, EffectEditorBusDragCannotRestoreADeletedSharedEffectReference)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    for (const bool overlay : {false, true}) {
    SCOPED_TRACE(overlay);
    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("DeletedSharedEffect"), harken::studio::ProjectItem::Type::Effect);
    auto* bus = projects.createItem(projects.getMasterBusItem(), QStringLiteral("DragBus"), harken::studio::ProjectItem::Type::Bus);
    ASSERT_NE(sharedEffect, nullptr);
    ASSERT_NE(bus, nullptr);
    harken::studio::EffectEntry custom;
    custom.guid = QUuid::createUuid();
    custom.mode = harken::studio::EffectMode::Custom;
    custom.custom.parameters = {0.0f, 20.0f};
    harken::studio::EffectEntry reference;
    reference.guid = QUuid::createUuid();
    reference.effectGuid = sharedEffect->guid();
    auto* mix = bus->comp<harken::studio::VMixNode>();
    const auto platform = projects.currentProject()->platforms.front().id;
    ASSERT_TRUE(mix->effects.replace(overlay ? std::vector<harken::studio::EffectEntry>{custom}
        : std::vector<harken::studio::EffectEntry>{custom, reference}));
    if (overlay) ASSERT_TRUE(mix->effectPlatforms[platform].replace({custom, reference}));
    projects.currentProject()->registry().touch(bus->guid());
    harken::studio::PlatformContextService::instance().setPrimary(platform);
    const auto edited = [&]() -> const harken::studio::EffectChainLedger& {
        return overlay ? mix->effectPlatforms.at(platform) : mix->effects;
    };
    harken::studio::EffectEditorPanel panel;
    panel.bindEffect(bus->guid(), custom.guid);
    auto* slider = panel.findChild<harken::studio::ParameterSlider*>(QStringLiteral("effectParameter_ceilingDb"));
    ASSERT_NE(slider, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    slider->binding()->beginEdit();
    slider->binding()->previewEdit(-24);
    EXPECT_FLOAT_EQ(-24, edited().entries()[0].custom.parameters[0]);
    ASSERT_TRUE(projects.deleteItem(sharedEffect));
    QCoreApplication::processEvents();
    ASSERT_EQ(1u, mix->effects.entries().size());
    if (overlay) {
        ASSERT_TRUE(mix->effectPlatforms.contains(platform));
        EXPECT_EQ(1u, mix->effectPlatforms.at(platform).entries().size());
    }
    EXPECT_FLOAT_EQ(0, edited().entries()[0].custom.parameters[0]);
    EXPECT_EQ(1, undo->count());
    undo->undo();
    const auto& restored = edited();
    ASSERT_EQ(2u, restored.entries().size());
    EXPECT_FLOAT_EQ(0, restored.entries()[0].custom.parameters[0]);
    EXPECT_EQ(reference.effectGuid, restored.entries()[1].effectGuid);
    }
}

harken::studio::ProjectItem* bindRootConversion(harken::studio::ProjectManager& projects, harken::studio::ProjectItem* item,
    const harken::studio::ProjectPlatformId& platform, const QString& name)
{
    auto* root = item;
    for (auto* ancestor = item; ancestor; ancestor = ancestor->parent())
        if (harken::studio::PlayablePropertyAuthoringV1::isFieldGroupDefinitionType(ancestor->type)) root = ancestor;
    auto* conversionItem = projects.createItem(nullptr, name, harken::studio::ProjectItem::Type::Conversion);
    if (!conversionItem) return nullptr;
    conversionItem->comp<harken::studio::VConversion>()->config.rules = {{std::nullopt, 22050, harken::studio::ConversionFormat::Vorbis, 4}};
    QString error;
    if (!harken::studio::ConversionEditing::setObject(projects, root->guid(), false, conversionItem->guid(), platform, nullptr, &error)) {
        ADD_FAILURE() << error.toStdString();
        return nullptr;
    }
    return conversionItem;
}

class AuditionLifecycleTest : public AudioPlaybackRegression {
protected:
    harken::studio::AuditionManager audition{&engine};

    void makeLooping()
    {
        for (auto* sound : sounds)
            sound->comp<harken::studio::VAudio>()->loopCount = 0;
        harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    }

    harken::studio::ProjectItem* music(const char* name, int parts)
    {
        using Type = harken::studio::ProjectItem::Type;
        auto* segment = projects.createItem(layer, QString::fromLatin1(name), Type::Segment);
        for (int part = 0; part < parts; ++part) {
            auto* track = projects.createItem(segment, QStringLiteral("Part"), Type::Track);
            EXPECT_NE(projects.createAudioItem(track, QStringLiteral("Content"), paths[part], 930001 + part), nullptr);
        }
        return segment;
    }

    bool collectMedia(harken::studio::bridge::CurrentWorldSoundPreparation& preparation, QString* error)
    {
        const auto snapshot = harken::studio::buildFieldGroupEffectiveSnapshot(*projects.currentProject(),
            harken::studio::toFieldGroupScope(harken::studio::currentWorldPlatformScope(
                harken::studio::PlatformContextService::instance().context())));
        return projects.playbackReadiness().collect(snapshot, preparation, error);
    }

    void poll()
    {
        ASSERT_TRUE(QMetaObject::invokeMethod(
            &audition, "pollAuditionStates", Qt::DirectConnection));
    }

    float pump(uint32_t blocks)
    {
        if (VnPreview_EnableChannelPeakMetering() != VN_OK)
            return 0.0f;
        takeMasterPeak();
        float peak = 0.0f;
        for (uint32_t block = 0; block < blocks; ++block) {
            engine.serviceRuntime();
            VnPreview_PumpNullMixer(1);
            peak = std::max(peak, takeMasterPeak());
            engine.serviceRuntime();
            poll();
        }
        return peak;
    }
};

TEST_F(AuditionLifecycleTest, ConvertedMediaIsPreparedOnlyForRequestedPlaybackAndInvalidatedBeforeReuse)
{
    makeLooping();
    auto* project = projects.currentProject();
    ASSERT_GE(project->platforms.size(), 2);
    const auto primary = project->platforms.front().id;
    const auto other = project->platforms[1].id;
    harken::studio::PlatformContextService::instance().setPrimary(primary);
    auto* conversionItem = bindRootConversion(projects, sounds[0], primary, QStringLiteral("PrimaryConversion"));
    ASSERT_NE(conversionItem, nullptr);
    auto* otherConversion = bindRootConversion(projects, sounds[0], other, QStringLiteral("OtherConversion"));
    ASSERT_NE(otherConversion, nullptr);
    auto& modes = harken::studio::PreviewMediaModeService::instance();
    const auto previousMode = modes.mode();
    const auto restoreMode = qScopeGuard([&] { modes.setMode(previousMode); });
    modes.setMode(harken::studio::PreviewMediaMode::Converted);
    const QDir artifacts(QFileInfo(project->projectPath).dir().filePath(QStringLiteral(".cache/pack/media")));
    const auto encodedFiles = [&] {
        QStringList files;
        for (const auto& file : artifacts.entryInfoList({harken::studio::mediaArtifactFileName(QStringLiteral("*"))}, QDir::Files)) {
            if (harken::studio::SoundSourceDerivative::inspectCachedArtifact(file.completeBaseName(),
                    artifacts.path(), harken::studio::ConversionFormat::Vorbis)) files.push_back(file.fileName());
        }
        return files;
    };
    QString error;
    harken::studio::bridge::CurrentWorldSoundPreparation preparation;
    ASSERT_TRUE(collectMedia(preparation, &error));
    EXPECT_TRUE(preparation.sounds.empty());
    EXPECT_TRUE(encodedFiles().empty());
    EXPECT_EQ(preparation.contentRevisions.at(sounds[0]->runtimeId()), 0u);
    EXPECT_EQ(preparation.contentRevisions.at(sounds[1]->runtimeId()), 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_TRUE(encodedFiles().empty());

    const auto playing = audition.playItem(*action);
    ASSERT_NE(playing, 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_GT(pump(64), 0.0f);
    const auto originalFiles = encodedFiles();
    ASSERT_EQ(originalFiles.size(), 1);
    ASSERT_TRUE(collectMedia(preparation, &error));
    ASSERT_EQ(preparation.sounds.size(), 1u);
    EXPECT_EQ(preparation.sounds.front().binding.soundId, sounds[0]->runtimeId());
    const auto preparedMedia = preparation.sounds.front().media;
    ASSERT_TRUE(preparedMedia);
    EXPECT_EQ(preparation.contentRevisions.at(sounds[1]->runtimeId()), 0u);

    otherConversion->comp<harken::studio::VConversion>()->config.rules.back().vorbisQuality = 8;
    projects.itemPropertyChanged(otherConversion, QStringLiteral("conversion"));
    ASSERT_TRUE(collectMedia(preparation, &error));
    ASSERT_EQ(preparation.sounds.size(), 1u);
    EXPECT_EQ(preparation.sounds.front().media, preparedMedia);
    EXPECT_EQ(encodedFiles(), originalFiles);
    EXPECT_EQ(audition.getAudition(playing).stopState, harken::studio::AuditionStopState::None);

    conversionItem->comp<harken::studio::VConversion>()->config.rules.back().vorbisQuality = 8;
    projects.itemPropertyChanged(conversionItem, QStringLiteral("conversion"));
    ASSERT_TRUE(collectMedia(preparation, &error));
    EXPECT_TRUE(preparation.sounds.empty());
    EXPECT_EQ(preparation.contentRevisions.at(sounds[0]->runtimeId()), 0u);
    EXPECT_EQ(encodedFiles(), originalFiles);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_EQ(encodedFiles(), originalFiles);
    pump(128);
    EXPECT_EQ(audition.getAudition(playing).playingId, 0u);
    const auto replay = audition.playItem(*action);
    ASSERT_NE(replay, 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_GT(pump(64), 0.0f);
    EXPECT_EQ(encodedFiles().size(), 2);
    ASSERT_TRUE(collectMedia(preparation, &error));
    ASSERT_EQ(preparation.sounds.size(), 1u);
    EXPECT_NE(preparation.sounds.front().media, preparedMedia);
}

TEST_F(AuditionLifecycleTest, EveryProjectPlaybackPreparesConvertedMediaOnce)
{
    namespace bridge = harken::studio::bridge;
    makeLooping();
    const auto platform = projects.currentProject()->platforms.front().id;
    harken::studio::PlatformContextService::instance().setPrimary(platform);
    ASSERT_NE(bindRootConversion(projects, sounds[0], platform, QStringLiteral("Converted")), nullptr);
    auto& modes = harken::studio::PreviewMediaModeService::instance();
    const auto previousMode = modes.mode();
    const auto restoreMode = qScopeGuard([&] { modes.setMode(previousMode); });
    const auto& coordinator = engine.runtimeSyncCoordinator();
    const std::array<std::function<bridge::EngineResult()>, 4> playbacks{
        [&] { return engine.playByNameDetailed(action->name()).engineResult; },
        [&] { return engine.playByName3DDetailed(action->name(), {}).engineResult; },
        [&] {
            return engine.playPreviewPlayable(bridge::kPreviewPlayableSound, sounds[0]->runtimeId()).status
                == bridge::kPreviewOk ? bridge::kEngineOk : bridge::kEngineBackpressure;
        },
        [&] {
            audition.playItem(*action);
            return audition.lastPlayEngineResult();
        }};
    for (size_t first = 0; first < playbacks.size(); ++first) {
        SCOPED_TRACE(first);
        modes.setMode(harken::studio::PreviewMediaMode::Original);
        modes.setMode(harken::studio::PreviewMediaMode::Converted);
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
        EXPECT_FALSE(bridge::runtimeObjectExists(sounds[0]->runtimeId()));
        EXPECT_EQ(playbacks[first](), bridge::kEngineBackpressure);
        const auto prepared = coordinator.currentAuthoringRevision();
        EXPECT_EQ(playbacks[first](), bridge::kEngineBackpressure);
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
        for (const auto& play : playbacks) EXPECT_EQ(play(), bridge::kEngineOk);
        EXPECT_EQ(coordinator.currentAuthoringRevision(), prepared);
        EXPECT_GT(pump(64), 0.0f);
        audition.stopAll();
        engine.stopAll();
        pump(32);
    }
}

TEST_F(AuditionLifecycleTest, SourceRefreshInterruptsPlaybackOnlyWhenItsContentChanged)
{
    const auto waitForMedia = qScopeGuard([] { QThreadPool::globalInstance()->waitForDone(); });
    makeLooping();
    const auto platform = projects.currentProject()->platforms.front().id;
    harken::studio::PlatformContextService::instance().setPrimary(platform);
    ASSERT_NE(bindRootConversion(projects, sounds[0], platform, QStringLiteral("Converted")), nullptr);
    auto& modes = harken::studio::PreviewMediaModeService::instance();
    const auto previousMode = modes.mode();
    const auto restoreMode = qScopeGuard([&] { modes.setMode(previousMode); });
    auto& registry = harken::studio::AssetRegistry::instance();
    auto& media = harken::studio::MediaPool::instance();
    const auto& coordinator = engine.runtimeSyncCoordinator();
    float level = 0.125f;
    for (const auto mode : {harken::studio::PreviewMediaMode::Original, harken::studio::PreviewMediaMode::Converted}) {
        SCOPED_TRACE(static_cast<int>(mode));
        modes.setMode(mode);
        const auto playing = audition.playItem(*action);
        ASSERT_NE(playing, 0u);
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
        EXPECT_GT(pump(64), 0.0f);
        const auto revision = coordinator.currentAuthoringRevision();
        {
            QFile file(paths[0]);
            ASSERT_TRUE(file.open(QIODevice::ReadWrite));
            ASSERT_TRUE(file.setFileTime(QDateTime::currentDateTime().addSecs(-3600 * (1 + static_cast<int>(mode))),
                                         QFileDevice::FileModificationTime));
        }
        ASSERT_TRUE(media.refreshSourceFile(930001, paths[0]));
        emit registry.assetModified(930001);
        QCoreApplication::processEvents();
        EXPECT_GT(pump(64), 0.0f);
        EXPECT_EQ(audition.getAudition(playing).stopState, harken::studio::AuditionStopState::None);
        EXPECT_EQ(audition.getAudition(playing).playingId, playing);
        EXPECT_EQ(coordinator.currentAuthoringRevision(), revision);
        EXPECT_EQ(engine.playByNameDetailed(action->name()).engineResult, harken::studio::bridge::kEngineOk);
        engine.stopAll();
        audition.stopAll();
        pump(64);

        for (const bool keepFileTime : {false, true}) {
            SCOPED_TRACE(keepFileTime);
            const auto replaced = audition.playItem(*action);
            ASSERT_NE(replaced, 0u);
            pump(32);
            level *= 1.5f;
            const auto fileTime = QFileInfo(paths[0]).lastModified();
            writeWavF32(paths[0], std::vector<float>(65536, level));
            if (keepFileTime) {
                QFile file(paths[0]);
                ASSERT_TRUE(file.open(QIODevice::ReadWrite));
                ASSERT_TRUE(file.setFileTime(fileTime, QFileDevice::FileModificationTime));
            }
            ASSERT_TRUE(media.refreshSourceFile(930001, paths[0]));
            QCoreApplication::processEvents();
            pump(128);
            EXPECT_EQ(audition.getAudition(replaced).playingId, 0u);
            ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
            const auto updated = audition.playItem(*action);
            ASSERT_NE(updated, 0u);
            ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
            EXPECT_NEAR(pump(64), level, level * 0.2f);
            audition.stopAll();
            pump(64);
        }
    }
}

TEST_F(AuditionLifecycleTest, FirstConversionChangeAfterCreatingASoundStopsItsPreview)
{
    auto* project = projects.currentProject();
    const auto primary = project->platforms.front().id;
    harken::studio::PlatformContextService::instance().setPrimary(primary);
    auto* conversionItem = bindRootConversion(projects, layer, primary, QStringLiteral("PrimaryConversion"));
    ASSERT_NE(conversionItem, nullptr);
    auto& modes = harken::studio::PreviewMediaModeService::instance();
    const auto previousMode = modes.mode();
    const auto restoreMode = qScopeGuard([&] { modes.setMode(previousMode); });
    modes.setMode(harken::studio::PreviewMediaMode::Converted);
    auto* added = projects.createAudioItem(layer, QStringLiteral("NewConvertedSound"), paths[0], 930001);
    ASSERT_NE(added, nullptr);
    added->comp<harken::studio::VAudio>()->loopCount = 0;
    const auto playing = audition.playItem(*added);
    ASSERT_NE(playing, 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_GT(pump(64), 0.0f);
    conversionItem->comp<harken::studio::VConversion>()->config.rules.back().sampleRate = 16000;
    projects.itemPropertyChanged(conversionItem, QStringLiteral("conversion"));
    harken::studio::bridge::CurrentWorldSoundPreparation preparation;
    QString error;
    ASSERT_TRUE(collectMedia(preparation, &error));
    EXPECT_EQ(preparation.contentRevisions.at(added->runtimeId()), 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    pump(128);
    EXPECT_EQ(audition.getAudition(playing).playingId, 0u);
}

TEST_F(AuditionLifecycleTest, PlaybackMediaClosureExcludesControlAndQuantizationOnlyReferences)
{
    const auto platform = projects.currentProject()->platforms.front().id;
    auto& steps = action->comp<harken::studio::VAction>()->steps;
    steps.front().quantize.timing = harken::studio::QuantizeTiming::NextBeat;
    steps.front().quantize.referenceGuid = sounds[1]->guid();
    harken::studio::VActionStep stop;
    stop.type = harken::studio::VActionStep::Type::Stop;
    stop.targetGuid = sounds[1]->guid();
    steps.push_back(stop);
    auto* parent = projects.createActionTargeting(action, harken::studio::VActionStep::Type::PostAction,
        QStringLiteral("PlayNested"));
    ASSERT_NE(parent, nullptr);
    const auto closure = harken::studio::ActionClosureSemantics::playbackContentReferences(
        *projects.currentProject(), parent->runtimeId(), platform);
    QSet<harken::studio::types::ObjectId> media;
    for (const auto& object : closure.objects)
        if (object.type == harken::studio::ProjectItem::Type::Sound)
            media.insert(object.stableId);
    EXPECT_EQ(media, QSet<harken::studio::types::ObjectId>{sounds[0]->runtimeId()});
}

TEST_F(AuditionLifecycleTest, PlayProbabilityIsDrawnPerAuditionAndAMissEndsNormally)
{
    makeLooping();
    int failures = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::auditionStartFailed, &audition,
                     [&] { ++failures; });
    const auto setProbability = [&](int probability) {
        action->comp<harken::studio::VAction>()->steps.front().probability = probability;
        harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
        EXPECT_TRUE(serviceUntilCurrentWorldReady(engine));
    };
    const auto plays = [&] {
        EXPECT_NE(audition.playItem(*action), 0u);
        const bool heard = pump(16) > 0.0f;
        EXPECT_EQ(audition.activeAuditionCount(), heard ? 1 : 0);
        audition.stopAll();
        pump(64);
        return heard;
    };
    setProbability(0);
    for (int i = 0; i < 16; ++i) EXPECT_FALSE(plays());
    setProbability(100);
    for (int i = 0; i < 16; ++i) EXPECT_TRUE(plays());
    // 64 equal draws in a row are a 1 in 2^63 event.
    setProbability(50);
    bool hit = false;
    bool missed = false;
    for (int i = 0; i < 64 && !(hit && missed); ++i) (plays() ? hit : missed) = true;
    EXPECT_TRUE(hit);
    EXPECT_TRUE(missed);
    EXPECT_EQ(failures, 0);
}

TEST_F(AuditionLifecycleTest, SilentScheduledTreesRemainControllableUntilTheyReallyEnd)
{
    makeLooping();
    action->comp<harken::studio::VAction>()->steps.front().delay = 2000;
    auto* parent = projects.createActionTargeting(
        action, harken::studio::VActionStep::Type::PostAction, QStringLiteral("Parent"));
    ASSERT_NE(parent, nullptr);
    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));

    const auto first = audition.playItem(*action);
    const auto second = audition.playItem(*parent);
    ASSERT_NE(first, 0u);
    ASSERT_NE(second, 0u);
    EXPECT_FLOAT_EQ(pump(400), 0.0f);
    EXPECT_EQ(audition.activeAuditionCount(), 2);
    EXPECT_TRUE(audition.hasActiveNonRawAudition());

    audition.stopAll(100);
    EXPECT_FLOAT_EQ(pump(2000), 0.0f);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    audition.stopAll(100);
    EXPECT_FLOAT_EQ(pump(2000), 0.0f);
}

namespace {

harken::studio::VoiceLimit& ownLimit(harken::studio::ProjectItem& item)
{
    return item.comp<harken::studio::VMixNode>()->voiceLimit;
}

}

TEST_F(AuditionLifecycleTest, VoiceLimitsFollowAuthoringAndReportEachLimitedVoice)
{
    using harken::studio::VoiceLimit;
    using harken::studio::VoiceLimitBehavior;
    using harken::studio::VoiceLimitScope;
    makeLooping();
    auto* project = projects.currentProject();
    const auto platform = harken::studio::PlatformContextService::instance().context().primary;
    QStringList limited;
    int errors = 0;
    QObject::connect(&engine, &harken::studio::AudioEngine::voiceLimited, &audition,
                     [&](const QString& message) { limited.append(message); });
    QObject::connect(&engine, &harken::studio::AudioEngine::execErrorOccurred, &audition,
                     [&] { ++errors; });
    const auto edit = [&](harken::studio::ProjectItem* item, const VoiceLimit& limit) {
        ownLimit(*item) = limit;
        projects.itemPropertyChanged(item, QStringLiteral("voiceLimit"), nullptr);
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    };
    const auto play = [&] {
        const auto result = engine.playByNameDetailed(QStringLiteral("Play_Good"));
        EXPECT_EQ(result.engineResult, harken::studio::bridge::kEngineOk);
        pump(16);
        ASSERT_TRUE(QMetaObject::invokeMethod(&engine, "onMonitorTimer", Qt::DirectConnection));
    };
    const auto stop = [&] {
        engine.stopAll(0.0f);
        pump(32);
        ASSERT_TRUE(QMetaObject::invokeMethod(&engine, "onMonitorTimer", Qt::DirectConnection));
        ASSERT_EQ(engine.activeVoiceCount(), 0);
        limited.clear();
    };

    edit(layer, {true, 2});
    for (int i = 0; i < 3; ++i) play();
    EXPECT_EQ(engine.activeVoiceCount(), 2);
    ASSERT_EQ(limited.size(), 1);
    EXPECT_TRUE(limited.front().contains(project->itemPath(sounds[0])));
    EXPECT_TRUE(limited.front().contains(QStringLiteral("'%1'").arg(project->itemPath(layer))));

    edit(layer, {true, 3});
    play();
    EXPECT_EQ(engine.activeVoiceCount(), 3);
    EXPECT_EQ(limited.size(), 1);

    stop();
    edit(sounds[0], {true, 1, VoiceLimitScope::PerEmitter, VoiceLimitBehavior::StopOldest});
    play();
    play();
    EXPECT_EQ(engine.activeVoiceCount(), 1);
    ASSERT_EQ(limited.size(), 1);
    EXPECT_TRUE(limited.front().contains(QStringLiteral("was stopped")));

    stop();
    edit(sounds[0], {});
    edit(layer, {});
    projects.setGlobalMaxVoiceInstancesInternal(platform, 1);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    play();
    play();
    EXPECT_EQ(engine.activeVoiceCount(), 1);
    ASSERT_EQ(limited.size(), 1);
    EXPECT_TRUE(limited.front().contains(
        harken::studio::ProjectPlatformSemantics::find(project->platforms, platform)->name));
    EXPECT_EQ(errors, 0);
}

TEST_F(AuditionLifecycleTest, RawSourcePlaybackIsNeitherLimitedNorCounted)
{
    const auto platform = harken::studio::PlatformContextService::instance().context().primary;
    projects.setGlobalMaxVoiceInstancesInternal(platform, 1);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    for (int i = 0; i < 2; ++i) {
        const auto rawSound = engine.mintRawPcmSoundId();
        ASSERT_EQ(engine.registerRawPcmSlice(rawSound, std::vector<float>(48000, 0.25f), 1, 48000, 0, 48000, true).result,
            harken::studio::bridge::kEngineOk);
        ASSERT_NE(engine.playRawPcm(rawSound, true), 0u);
    }
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
        harken::studio::bridge::kEngineOk);
    pump(16);
    ASSERT_TRUE(QMetaObject::invokeMethod(&engine, "onMonitorTimer", Qt::DirectConnection));
    EXPECT_EQ(engine.activeVoiceCount(), 3);
}

TEST_F(AuditionLifecycleTest, PartsAreRefusedInFavorOfTheirSegment)
{
    using Type = harken::studio::ProjectItem::Type;
    auto& actions = harken::studio::ActionManager::instance();
    const auto reset = qScopeGuard([&] { actions.clearAllForTesting(); });
    harken::studio::registerAuditionActions(actions, &audition, &engine);
    auto* segment = projects.createItem(layer, QStringLiteral("Battle"), Type::Segment);
    auto* track = projects.createItem(segment, QStringLiteral("Drums"), Type::Track);
    ASSERT_NE(projects.createAudioItem(track, QStringLiteral("Kick"), paths[0], 930001), nullptr);
    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto play = [&](const harken::studio::ProjectItem* item) {
        return actions.execute(QStringLiteral("audition_play"),
            {{QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)}}, harken::studio::ActionSource::Internal);
    };
    const auto refused = play(track);
    EXPECT_FALSE(refused.success);
    EXPECT_EQ(refused.data.value(QStringLiteral("segment_id")).toString(), segment->guid().toString(QUuid::WithoutBraces));
    EXPECT_TRUE(refused.errorMessage.contains(segment->name()));
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    ASSERT_TRUE(play(segment).success);
    EXPECT_GT(pump(64), 0.05f);
    audition.stopAll(0);
    pump(64);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
}

TEST_F(AuditionLifecycleTest, CommandsPlaceMusicOnItsTimeline)
{
    using namespace harken::studio;
    auto& actions = ActionManager::instance();
    const auto reset = qScopeGuard([&] { actions.clearAllForTesting(); });
    registerAuditionActions(actions, &audition, &engine);
    auto* segment = music("Battle", 1);
    ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto run = [&](const char* command, const QJsonObject& args) {
        return actions.execute(QString::fromLatin1(command), args, ActionSource::Internal);
    };
    const auto play = [&](const ProjectItem* item, const QJsonValue& position) {
        return run("audition_play", {{QStringLiteral("id"), item->guid().toString(QUuid::WithoutBraces)},
                                     {QStringLiteral("sample_position"), position}});
    };
    for (const auto* item : {sounds[0], layer, action}) EXPECT_FALSE(play(item, 0).success) << item->name().toStdString();
    for (const QJsonValue& position : {QJsonValue(0.5), QJsonValue(-4800), QJsonValue(1e12)})
        EXPECT_FALSE(play(segment, position).success) << position.toDouble();
    EXPECT_EQ(audition.activeAuditionCount(), 0);

    const auto playing = play(segment, 4800);
    ASSERT_TRUE(playing.success) << playing.errorMessage.toStdString();
    EXPECT_GT(pump(64), 0.05f);
    int moved = 0;
    QObject::connect(&audition, &AuditionManager::auditionSeekFinished, &audition,
                     [&](uint32_t, quint64, int32_t result, bool applied) { moved += applied && result == bridge::kEngineOk; });
    const auto move = run("audition_set_position", {{QStringLiteral("audition_id"), playing.data.value(QStringLiteral("audition_id"))},
                                                    {QStringLiteral("sample_position"), 9600}});
    ASSERT_TRUE(move.success) << move.errorMessage.toStdString();
    pump(200);
    EXPECT_EQ(moved, 1);
}

TEST_F(AuditionLifecycleTest, ATimelineKeepsInStepWithTheAuditionOfItsObject)
{
    using namespace harken::studio;
    auto* segment = music("Battle", 1);
    auto* other = music("Other", 1);
    TimelineEditorPanel panel;
    panel.bindItem(segment);
    ASSERT_TRUE(panel.moveMarker(panel.markerGuid(1), 10 * TimelineCoordinates::kNanosecondsPerSecond, true));
    ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    auto* link = new TimelineAudition(panel, audition);
    const auto follow = [&] { EXPECT_TRUE(QMetaObject::invokeMethod(link, "follow", Qt::DirectConnection)); };
    const auto playheadAfter = [&](double seconds) {
        follow();
        for (int step = 0; step < 10; ++step) {
            pump(static_cast<uint32_t>(seconds * 48000 / 64 / 10));
            follow();
        }
        const auto playhead = panel.playheadCoordinate();
        return playhead ? static_cast<double>(*playhead) / TimelineCoordinates::kNanosecondsPerSecond : -1000;
    };
    const auto place = [&](double seconds) {
        panel.setEditCursor(std::llround(seconds * TimelineCoordinates::kNanosecondsPerSecond), true);
    };
    ASSERT_NE(audition.playItem(*other), 0u);
    EXPECT_EQ(playheadAfter(0.1), -1000);

    place(3);
    ASSERT_NE(audition.playItem(*segment), 0u);
    EXPECT_NEAR(playheadAfter(0.5), 0.5, 0.05) << "the cursor was put there before";
    place(4);
    EXPECT_NEAR(playheadAfter(0.5), 4.5, 0.05);
    place(1);
    follow();
    place(6);
    EXPECT_NEAR(playheadAfter(0.5), 6.45, 0.05) << "the later of two moves in a row";
    place(1000);
    EXPECT_NEAR(playheadAfter(0.5), 6.95, 0.05) << "there is nothing behind the content";
    ASSERT_TRUE(panel.moveMarker(panel.markerGuid(0), TimelineCoordinates::kNanosecondsPerSecond, true));
    QCoreApplication::processEvents();
    EXPECT_NEAR(playheadAfter(0.1), 6.05, 0.05) << "the Entry Point has moved by a second";
    place(2);
    EXPECT_NEAR(playheadAfter(0.5), 2.5, 0.05);
    audition.stopAll(0);
    EXPECT_EQ(playheadAfter(0.1), -1000);
}

TEST_F(AuditionLifecycleTest, ATimelineOpenedDuringTheAuditionFollowsIt)
{
    using namespace harken::studio;
    auto* segment = music("Battle", 1);
    ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_NE(audition.playItem(*segment), 0u);
    pump(64);
    TimelineEditorPanel panel;
    new TimelineAudition(panel, audition);
    panel.bindItem(segment);
    EXPECT_TRUE(TestSupport::spinUntil([&] { return panel.playheadCoordinate().has_value(); }));
}

TEST_F(AuditionLifecycleTest, MissingAudioOnlyStopsTheMusicThatUsesIt)
{
    auto* intact = music("Intact", 1);
    auto* broken = music("Broken", 2);
    ASSERT_TRUE(QFile::remove(paths[1]));
    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_EQ(audition.playItem(*broken), 0u);
    ASSERT_NE(audition.playItem(*intact), 0u);
    EXPECT_GT(pump(64), 0.05f);
}

TEST_F(AuditionLifecycleTest, CompletionAndToolbarScopeAreIndependentOfOtherAudio)
{
    const auto rawSound = engine.mintRawPcmSoundId();
    const auto registered = engine.registerRawPcmSlice(
        rawSound, std::vector<float>(48000, 0.25f), 1, 48000, 0, 48000, true);
    ASSERT_EQ(registered.result, harken::studio::bridge::kEngineOk);
    const auto rawHandle = engine.playRawPcm(rawSound, true);
    ASSERT_NE(rawHandle, 0u);
    const auto raw = audition.registerRawFilePlayback(QStringLiteral("Raw"), rawHandle);
    ASSERT_NE(audition.playItem(*action), 0u);
    EXPECT_GT(pump(1800), 0.05f);
    EXPECT_EQ(audition.activeAuditionCount(), 1);
    EXPECT_EQ(audition.getAudition(raw).playbackHandle, rawHandle);
    EXPECT_FALSE(audition.hasActiveNonRawAudition());

    ASSERT_NE(audition.playItem(*action), 0u);
    pump(32);
    audition.stopAll(100);
    pump(160);
    EXPECT_EQ(audition.activeAuditionCount(), 1);
    EXPECT_GT(pump(100), 0.05f);
    audition.stop(raw);
    pump(32);
    EXPECT_FLOAT_EQ(pump(100), 0.0f);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    EXPECT_EQ(engine.unregisterRawPcm(rawSound), harken::studio::bridge::kEngineOk);
}

TEST_F(AuditionLifecycleTest, StopCompletionFollowsAudioAndRepeatedRequestsDoNotExtendFades)
{
    makeLooping();
    const auto first = audition.playItem(*action);
    const auto second = audition.playItem(*action);
    const auto preview = audition.playItem(*sounds[1]);
    ASSERT_NE(first, 0u);
    ASSERT_NE(second, 0u);
    ASSERT_NE(preview, 0u);
    EXPECT_GT(pump(32), 0.05f);
    EXPECT_EQ(audition.getActiveAuditions().size(), 3);
    int completed = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::allAuditionsStopped,
                     &audition, [&] { ++completed; });

    audition.stopAll(100);
    EXPECT_EQ(completed, 0);
    EXPECT_EQ(audition.activeAuditionCount(), 3);
    EXPECT_EQ(audition.stopIpcSnapshot().value("state").toString(), "stopping");
    EXPECT_GT(pump(16), 0.01f);
    EXPECT_EQ(audition.activeAuditionCount(), 3);
    for (int attempt = 0; attempt < 16; ++attempt) {
        audition.stopAll(100);
        pump(10);
    }
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    EXPECT_EQ(completed, 1);
    EXPECT_FLOAT_EQ(pump(1500), 0.0f);
}

TEST_F(AuditionLifecycleTest, ReplacingAStoppingPreviewKeepsTheNewPlaybackControllable)
{
    makeLooping();
    const auto id = audition.playItem(*sounds[1]);
    ASSERT_NE(id, 0u);
    EXPECT_GT(pump(32), 0.05f);
    audition.stop(id, 100);
    ASSERT_NE(audition.playItem(*sounds[1]), 0u);
    pump(160);
    EXPECT_EQ(audition.activeAuditionCount(), 1);
    EXPECT_GT(pump(32), 0.05f);
    audition.stopAll(100);
    pump(160);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    EXPECT_FLOAT_EQ(pump(100), 0.0f);
}

TEST_F(AuditionLifecycleTest, QueuedStartsUsePublishedDefinitionsAcrossPlaybackKinds)
{
    makeLooping();
    auto& coordinator = engine.runtimeSyncCoordinator();
    harken::studio::ProjectItem* added = nullptr;
    int started = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::auditionStarted,
                     &audition, [&](uint32_t, const QString&) { ++started; });
    {
        coordinator.beginSubmissionBatch();
        const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
        added = projects.createAudioItem(layer, QStringLiteral("AddedSound"), paths[1], 930002);
        ASSERT_NE(added, nullptr);
        added->comp<harken::studio::VAudio>()->loopCount = 0;
        auto& step = action->comp<harken::studio::VAction>()->steps.front();
        step.targetGuid = sounds[1]->guid();
        coordinator.markCurrentWorldMutation();

        ASSERT_NE(audition.playItem(*added), 0u);
        ASSERT_NE(audition.playItem(*action), 0u);
        EXPECT_EQ(started, 0);
        EXPECT_FLOAT_EQ(pump(32), 0.0f);
        std::vector<harken::studio::bridge::PlaybackPathObservation> playback;
        ASSERT_TRUE(harken::studio::bridge::capturePlaybackPaths(playback));
        EXPECT_TRUE(playback.empty());
    }
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    QElapsedTimer timeout;
    timeout.start();
    while (started < 2 && timeout.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        pump(1);
        QThread::msleep(1);
    }
    ASSERT_EQ(started, 2);
    EXPECT_GT(pump(32), 0.05f);
    std::vector<harken::studio::bridge::PlaybackPathObservation> playback;
    ASSERT_TRUE(harken::studio::bridge::capturePlaybackPaths(playback));
    ASSERT_EQ(playback.size(), 2u);
    EXPECT_EQ(std::count_if(playback.begin(), playback.end(), [&](const auto& path) {
        return path.soundId == added->runtimeId();
    }), 1);
    EXPECT_EQ(std::count_if(playback.begin(), playback.end(), [&](const auto& path) {
        return path.soundId == sounds[1]->runtimeId();
    }), 1);
}

TEST_F(AuditionLifecycleTest, PendingAuthoringBlocksNewOperationsWithoutBlockingExistingAudio)
{
    makeLooping();
    auto* container = projects.createParentContainer(
        {sounds[1]}, harken::studio::ProjectItem::Type::Container, QStringLiteral("MemoryContainer"));
    ASSERT_NE(container, nullptr);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto running = audition.playItem(*action);
    ASSERT_NE(running, 0u);
    EXPECT_GT(pump(32), 0.05f);

    auto& coordinator = engine.runtimeSyncCoordinator();
    coordinator.beginSubmissionBatch();
    const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
    coordinator.markCurrentWorldMutation();
    for (const auto& result : {
             engine.playByNameDetailed(action->name()),
             engine.playByNameWithPreviewContext(action->name()),
             engine.playByName3DDetailed(action->name(), {})}) {
        EXPECT_NE(result.engineResult, harken::studio::bridge::kEngineOk);
        EXPECT_EQ(result.playbackHandle, 0u);
    }
    for (const auto& result : {
             engine.playPreviewPlayable(harken::studio::bridge::kPreviewPlayableSound,
                                        sounds[0]->runtimeId()),
             engine.playPreviewPlayable(harken::studio::bridge::kPreviewPlayableContainer,
                                        container->runtimeId())}) {
        EXPECT_NE(result.status, harken::studio::bridge::kPreviewOk);
        EXPECT_EQ(result.handle, 0u);
    }
    EXPECT_NE(engine.resetPreviewPlayable(harken::studio::bridge::kPreviewPlayableContainer,
                                          container->runtimeId()),
              harken::studio::bridge::kPreviewOk);
    EXPECT_GT(pump(32), 0.05f);
    audition.stop(running);
    pump(32);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
    EXPECT_FLOAT_EQ(pump(32), 0.0f);

    const auto rawSound = engine.mintRawPcmSoundId();
    ASSERT_EQ(engine.registerRawPcmSlice(rawSound, std::vector<float>(4096, 0.25f),
                                        1, 48000, 0, 4096, true).result,
              harken::studio::bridge::kEngineOk);
    const auto raw = engine.playRawPcm(rawSound, true);
    ASSERT_NE(raw, 0u);
    EXPECT_GT(pump(32), 0.05f);
    EXPECT_TRUE(engine.stopRawPcm(raw));
    pump(32);
    EXPECT_EQ(engine.unregisterRawPcm(rawSound), harken::studio::bridge::kEngineOk);
}

TEST_F(AuditionLifecycleTest, CanceledAndDeletedPendingTargetsNeverStartAfterPublication)
{
    int started = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::auditionStarted,
                     &audition, [&](uint32_t, const QString&) { ++started; });
    auto& coordinator = engine.runtimeSyncCoordinator();
    {
        coordinator.beginSubmissionBatch();
        const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
        coordinator.markCurrentWorldMutation();
        const auto canceled = audition.playItem(*action);
        ASSERT_NE(canceled, 0u);
        ASSERT_NE(audition.playItem(*sounds[1]), 0u);
        audition.stop(canceled);
        ASSERT_TRUE(projects.deleteItem(sounds[1]));
        sounds[1] = nullptr;
        EXPECT_FLOAT_EQ(pump(32), 0.0f);
    }
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_FLOAT_EQ(pump(64), 0.0f);
    EXPECT_EQ(started, 0);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
}

TEST_F(AuditionLifecycleTest, PendingStartsCannotCrossRuntimeOrProjectSessions)
{
    int started = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::auditionStarted,
                     &audition, [&](uint32_t, const QString&) { ++started; });
    auto& coordinator = engine.runtimeSyncCoordinator();
    {
        coordinator.beginSubmissionBatch();
        const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
        coordinator.markCurrentWorldMutation();
        ASSERT_NE(audition.playItem(*sounds[0]), 0u);
        ASSERT_NE(audition.playItem(*action), 0u);
        engine.shutdown();
        harken::studio::bridge::EngineSessionConfig config;
        config.sampleRate = 48000;
        config.bufferSize = 64;
        config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
        ASSERT_TRUE(engine.initialize(config));
        ASSERT_TRUE(engine.startOutput());
    }
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_FLOAT_EQ(pump(64), 0.0f);
    EXPECT_EQ(started, 0);
    EXPECT_EQ(audition.activeAuditionCount(), 0);

    {
        coordinator.beginSubmissionBatch();
        const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
        coordinator.markCurrentWorldMutation();
        ASSERT_NE(audition.playItem(*sounds[0]), 0u);
        ASSERT_NE(audition.playItem(*action), 0u);
        ASSERT_TRUE(projects.closeProject());
    }
    QElapsedTimer timeout;
    timeout.start();
    while (projects.isClosing() && timeout.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        pump(1);
        QThread::msleep(1);
    }
    ASSERT_FALSE(projects.isClosing());
    harken::studio::ProjectConfig replacement;
    replacement.name = QStringLiteral("ReplacementProject");
    replacement.location = directory.path();
    ASSERT_TRUE(projects.createProject(replacement));
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_FLOAT_EQ(pump(64), 0.0f);
    EXPECT_EQ(started, 0);
    EXPECT_EQ(audition.activeAuditionCount(), 0);
}

TEST_F(AuditionLifecycleTest, ClosingAProjectEndsWhatItPlays)
{
    auto* playMusic = projects.createActionTargeting(
        music("Battle", 2), harken::studio::VActionStep::Type::Play, QStringLiteral("PlayBattle"));
    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_NE(audition.playItem(*playMusic), 0u);
    EXPECT_GT(pump(64), 0.05f);
    ASSERT_TRUE(projects.closeProject());
    for (int block = 0; block < 64; ++block) {
        QCoreApplication::processEvents();
        pump(1);
    }
    EXPECT_FALSE(projects.isClosing());
    EXPECT_EQ(audition.activeAuditionCount(), 0);
}

TEST_F(AuditionLifecycleTest, FailedPublicationCannotFallBackToPreviouslyPlayableDefinitions)
{
    int started = 0;
    QObject::connect(&audition, &harken::studio::AuditionManager::auditionStarted,
                     &audition, [&](uint32_t, const QString&) { ++started; });
    auto& coordinator = engine.runtimeSyncCoordinator();
    auto& step = action->comp<harken::studio::VAction>()->steps.front();
    const auto type = step.type;
    {
        coordinator.beginSubmissionBatch();
        const auto release = qScopeGuard([&] { coordinator.endSubmissionBatch(); });
        coordinator.markCurrentWorldMutation();
        ASSERT_NE(audition.playItem(*sounds[0]), 0u);
        ASSERT_NE(audition.playItem(*action), 0u);
        step.type = static_cast<harken::studio::VActionStep::Type>(255);
        coordinator.markCurrentWorldMutation();
    }
    coordinator.flushPendingMutationNow();
    ASSERT_EQ(coordinator.barrier(coordinator.currentAuthoringRevision()).state,
              harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Failed);
    ASSERT_TRUE(coordinator.hasInstalledWorld());
    ASSERT_TRUE(engine.hasActionProgram(action->runtimeId()));
    EXPECT_EQ(audition.playItem(*sounds[0]), 0u);
    EXPECT_EQ(audition.playItem(*action), 0u);
    EXPECT_EQ(engine.playByNameDetailed(action->name()).playbackHandle, 0u);
    EXPECT_EQ(engine.playByName3DDetailed(action->name(), {}).playbackHandle, 0u);
    EXPECT_EQ(engine.playPreviewPlayable(harken::studio::bridge::kPreviewPlayableSound,
                                         sounds[0]->runtimeId()).handle, 0u);
    EXPECT_FLOAT_EQ(pump(64), 0.0f);
    EXPECT_EQ(started, 0);
    EXPECT_EQ(audition.activeAuditionCount(), 0);

    step.type = type;
    coordinator.markCurrentWorldMutation();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_FLOAT_EQ(pump(64), 0.0f);
    EXPECT_EQ(started, 0);
    expectGoodAction();
}

TEST_F(AudioPlaybackRegression, ConcurrentPreviewCancelAndUndoRemainConsistentForCurrentAndFuturePlayback)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    const auto started = engine.playByNameDetailed(QStringLiteral("Play_Good"));
    ASSERT_EQ(started.engineResult, harken::studio::bridge::kEngineOk);
    const float baseline = settledPeak();
    ASSERT_GT(baseline, 0.05f);
    harken::studio::PropertyEditSession parentPreview(layer, QStringLiteral("volume"), 0.0);
    parentPreview.preview(-6.0);
    harken::studio::PropertyEditSession soundEdit(sounds[0], QStringLiteral("volume"), 0.0);
    soundEdit.preview(-6.0);
    EXPECT_NEAR(settledPeak(), baseline * std::pow(10.0f, -12.0f / 20.0f), 0.002f);
    soundEdit.commit();
    engine.runtimeSyncCoordinator().flushPendingMutationNow();
    parentPreview.cancel();
    EXPECT_NEAR(settledPeak(), baseline * std::pow(10.0f, -6.0f / 20.0f), 0.002f);

    harken::studio::PropertyEditSession pitchEdit(sounds[0], QStringLiteral("pitch"), 0.0);
    pitchEdit.preview(100.0);
    pitchEdit.commit();
    EXPECT_NEAR(settledPeak(), baseline * std::pow(10.0f, -6.0f / 20.0f), 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    const auto scalarPeak = settledPeak();
    EXPECT_NEAR(scalarPeak, baseline * std::pow(10.0f, -6.0f / 20.0f), 0.002f);
    auto& coordinator = engine.runtimeSyncCoordinator();
    coordinator.markCurrentWorldMutation();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_NEAR(settledPeak(), scalarPeak, 0.002f);

    ASSERT_TRUE(undo->canUndo());
    undo->undo();
    EXPECT_NEAR(settledPeak(), scalarPeak, 0.002f);
    ASSERT_TRUE(undo->canUndo());
    undo->undo();
    EXPECT_NEAR(settledPeak(), baseline, 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    EXPECT_NEAR(settledPeak(), baseline, 0.002f);
}

TEST_F(AudioPlaybackRegression, LimiterEditsPreserveRunningInstancesAndApplyStructureLive)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* undo = harken::studio::UndoRedoManager::instance().undoStack();
    undo->clear();
    harken::studio::EffectEntry effect;
    effect.guid = QUuid::createUuid();
    effect.mode = harken::studio::EffectMode::Custom;
    effect.custom.parameters = {-24.0f, 1.0f};
    effect.bypass = true;
    const auto replace = [&](const QJsonArray& effects) {
        return harken::studio::ActionManager::instance().execute(QStringLiteral("replace_field_group_effects"),
            {{QStringLiteral("definition_id"), layer->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("group"), QStringLiteral("effect")},
             {QStringLiteral("scope"), QStringLiteral("Shared")},
             {QStringLiteral("effects"), effects}}, harken::studio::ActionSource::GUI).success;
    };
    ASSERT_TRUE(replace({effect.toJson()}));
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto started = engine.playByNameDetailed(QStringLiteral("Play_Good"));
    ASSERT_EQ(started.engineResult, harken::studio::bridge::kEngineOk);
    const float dry = settledPeak();
    ASSERT_GT(dry, 0.05f);
    std::vector<harken::studio::bridge::PlaybackPathObservation> before;
    ASSERT_TRUE(harken::studio::bridge::capturePlaybackPaths(before));
    ASSERT_EQ(before.size(), 1u);

    effect.bypass = false;
    ASSERT_TRUE(replace({effect.toJson()}));
    const float limited = settledPeak();
    EXPECT_GT(limited, 0.0f);
    EXPECT_LT(limited, dry * 0.7f);
    effect.custom.parameters[0] = 0.0f;
    ASSERT_TRUE(replace({effect.toJson()}));
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    ASSERT_TRUE(undo->canUndo());
    undo->undo();
    EXPECT_NEAR(settledPeak(), limited, 0.002f);
    std::vector<harken::studio::bridge::PlaybackPathObservation> after;
    ASSERT_TRUE(harken::studio::bridge::capturePlaybackPaths(after));
    ASSERT_EQ(after.size(), 1u);
    EXPECT_EQ(after.front().voiceInstance, before.front().voiceInstance);

    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("ReplacementLimiter"),
                                      harken::studio::ProjectItem::Type::Effect);
    ASSERT_NE(sharedEffect, nullptr);
    effect.mode = harken::studio::EffectMode::Shared;
    effect.effectGuid = sharedEffect->guid();
    ASSERT_TRUE(replace({effect.toJson()}));
    EXPECT_GT(settledPeak(), dry * 0.9f);
    effect.bypass = true;
    ASSERT_TRUE(replace({effect.toJson()}));
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    effect.bypass = false;
    ASSERT_TRUE(replace({effect.toJson()}));
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    EXPECT_NEAR(settledPeak(), dry, 0.002f);

    ASSERT_TRUE(harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), sharedEffect->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("ceilingDb")},
         {QStringLiteral("value"), -24.0}}, harken::studio::ActionSource::GUI).success);
    EXPECT_NEAR(settledPeak(), limited, 0.002f);
    ASSERT_TRUE(replace({}));
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
}

TEST_F(AudioPlaybackRegression, LimiterSourceReplacementBeforeFirstLiveTickAdoptsLatestSource)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("FirstTickReplacement"),
                                      harken::studio::ProjectItem::Type::Effect);
    ASSERT_NE(sharedEffect, nullptr);
    harken::studio::EffectEntry effect;
    effect.guid = QUuid::createUuid();
    effect.mode = harken::studio::EffectMode::Custom;
    effect.custom.parameters = {-24.0f, 1.0f};
    const auto replace = [&] {
        return harken::studio::ActionManager::instance().execute(QStringLiteral("replace_field_group_effects"),
            {{QStringLiteral("definition_id"), layer->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("group"), QStringLiteral("effect")},
             {QStringLiteral("scope"), QStringLiteral("Shared")},
             {QStringLiteral("effects"), QJsonArray{effect.toJson()}}}, harken::studio::ActionSource::GUI).success;
    };
    ASSERT_TRUE(replace());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    ASSERT_GT(pumpUntilPreviewAudible(), 0.0f);
    effect.mode = harken::studio::EffectMode::Shared;
    effect.effectGuid = sharedEffect->guid();
    ASSERT_TRUE(replace());
    const float limited = settledPeak();
    ASSERT_GT(limited, 0.0f);
    effect.bypass = true;
    ASSERT_TRUE(replace());
    const float dry = settledPeak();
    EXPECT_GT(limited, dry * 0.9f);
    effect.bypass = false;
    ASSERT_TRUE(replace());
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
}

TEST_F(AudioPlaybackRegression, BusLimiterSourceReplacementAppliesDuringPlayback)
{
    harken::studio::registerProjectActions(harken::studio::ActionManager::instance(), &projects, nullptr);
    auto* bus = projects.getMasterBusItem();
    ASSERT_NE(bus, nullptr);
    auto* sharedEffect = projects.createItem(nullptr, QStringLiteral("BusReplacementLimiter"),
                                      harken::studio::ProjectItem::Type::Effect);
    ASSERT_NE(sharedEffect, nullptr);
    ASSERT_TRUE(harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), sharedEffect->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("releaseMs")},
         {QStringLiteral("value"), 1.0}}, harken::studio::ActionSource::GUI).success);
    harken::studio::EffectEntry effect;
    effect.guid = QUuid::createUuid();
    effect.mode = harken::studio::EffectMode::Custom;
    effect.custom.parameters = {-24.0f, 1.0f};
    effect.bypass = true;
    harken::studio::EffectEntry added;
    added.guid = QUuid::createUuid();
    added.mode = harken::studio::EffectMode::Custom;
    bool includeAdded = false;
    const auto replace = [&] {
        QJsonArray effects{effect.toJson()};
        if (includeAdded) effects.append(added.toJson());
        return harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
            {{QStringLiteral("id"), bus->guid().toString(QUuid::WithoutBraces)},
             {QStringLiteral("property"), QStringLiteral("effects")},
             {QStringLiteral("value"), effects}},
            harken::studio::ActionSource::GUI).success;
    };
    ASSERT_TRUE(replace());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    const float dry = settledPeak();
    ASSERT_GT(dry, 0.05f);
    effect.bypass = false;
    ASSERT_TRUE(replace());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const float limited = settledPeak();
    EXPECT_GT(limited, 0.0f);
    EXPECT_LT(limited, dry * 0.7f);

    effect.mode = harken::studio::EffectMode::Shared;
    effect.effectGuid = sharedEffect->guid();
    ASSERT_TRUE(replace());
    engine.runtimeSyncCoordinator().flushPendingMutationNow();
    QElapsedTimer wait;
    wait.start();
    while (wait.elapsed() < 100) {
        QCoreApplication::processEvents();
        QMetaObject::invokeMethod(&engine, "onRuntimeServiceTimer", Qt::DirectConnection);
        QThread::msleep(1);
    }
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    effect.bypass = true;
    ASSERT_TRUE(replace());
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    effect.bypass = false;
    ASSERT_TRUE(replace());
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
    engine.stopAll(0);
    settledPeak();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    ASSERT_EQ(engine.playByNameDetailed(QStringLiteral("Play_Good")).engineResult,
              harken::studio::bridge::kEngineOk);
    EXPECT_NEAR(settledPeak(), dry, 0.002f);

    ASSERT_TRUE(harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), sharedEffect->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("ceilingDb")},
         {QStringLiteral("value"), -24.0}}, harken::studio::ActionSource::GUI).success);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_NEAR(settledPeak(), limited, 0.002f);
    includeAdded = true;
    ASSERT_TRUE(replace());
    engine.runtimeSyncCoordinator().flushPendingMutationNow();
    EXPECT_NEAR(settledPeak(), limited, 0.002f);
    ASSERT_TRUE(harken::studio::ActionManager::instance().execute(QStringLiteral("set_item_property"),
        {{QStringLiteral("id"), sharedEffect->guid().toString(QUuid::WithoutBraces)},
         {QStringLiteral("property"), QStringLiteral("ceilingDb")},
         {QStringLiteral("value"), 0.0}}, harken::studio::ActionSource::GUI).success);
    engine.runtimeSyncCoordinator().flushPendingMutationNow();
    EXPECT_NEAR(settledPeak(), dry, 0.002f);
}

TEST_F(AudioPlaybackRegression, ScalarPublicationRechecksSourceFilesAndLostRuntimeRegistration)
{
    namespace bridge = harken::studio::bridge;
    auto& coordinator = engine.runtimeSyncCoordinator();
    ASSERT_TRUE(QFile::remove(paths[1]));
    coordinator.markCurrentWorldPropertyMutation(sounds[0]->runtimeId(), 1);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_FALSE(bridge::runtimeObjectExists(sounds[1]->runtimeId()));
    writeWavF32(paths[1], std::vector<float>(65536, 0.25f));
    coordinator.markCurrentWorldPropertyMutation(sounds[0]->runtimeId(), 1);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_TRUE(bridge::runtimeObjectExists(sounds[1]->runtimeId()));
    coordinator.markCurrentWorldMutation();
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto revision = bridge::registeredSoundRevision(sounds[0]->runtimeId());
    ASSERT_NE(revision, 0u);
    bridge::removeRuntimeObject(sounds[0]->runtimeId());
    coordinator.markCurrentWorldPropertyMutation(sounds[0]->runtimeId(), 1);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    EXPECT_EQ(bridge::registeredSoundRevision(sounds[0]->runtimeId()), revision);
    expectGoodAction();
}

TEST_F(AudioPlaybackRegression, RuntimeRestartCannotAdoptAnOlderCompilation)
{
    auto& coordinator = engine.runtimeSyncCoordinator();
    coordinator.markCurrentWorldPropertyMutation(sounds[0]->runtimeId(), 1);
    coordinator.flushPendingMutationNow();
    const auto previous = coordinator.barrier(coordinator.currentAuthoringRevision()).runtimeEpoch;
    engine.stopOutput();
    ASSERT_TRUE(engine.startOutput());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    const auto barrier = coordinator.barrier(coordinator.currentAuthoringRevision());
    EXPECT_GT(barrier.runtimeEpoch, previous);
    EXPECT_EQ(coordinator.installedWorld()->runtimeEpoch, barrier.runtimeEpoch);
    expectGoodAction();
}

TEST_F(AudioPlaybackRegression, UnchangedSourceRefreshRetriesFailedWorld)
{
    const auto waitForMedia = qScopeGuard([] { QThreadPool::globalInstance()->waitForDone(); });
    ASSERT_TRUE(harken::studio::MediaPool::instance().refreshSourceFile(930001, paths[0]));
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    QThreadPool::globalInstance()->waitForDone();
    const auto stepType = action->comp<harken::studio::VAction>()->steps.front().type;
    action->comp<harken::studio::VAction>()->steps.front().type = static_cast<harken::studio::VActionStep::Type>(255);
    auto& coordinator = engine.runtimeSyncCoordinator();
    coordinator.markCurrentWorldMutation();
    coordinator.flushPendingMutationNow();
    ASSERT_EQ(coordinator.barrier(coordinator.currentAuthoringRevision()).state,
              harken::studio::RuntimeSyncCoordinator::RevisionBarrierState::Failed);

    action->comp<harken::studio::VAction>()->steps.front().type = stepType;
    ASSERT_TRUE(harken::studio::MediaPool::instance().refreshSourceFile(930001, paths[0]));
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    expectGoodAction();
}

class StudioActionSeekTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureApp();
        engine.shutdown();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        if (projects.currentProject() != nullptr)
            projects.closeProject();
        harken::studio::AssetRegistry::instance().clear();
        harken::studio::ActionManager::instance().clearAllForTesting();

        harken::studio::bridge::EngineSessionConfig config;
        config.sampleRate = 48000;
        config.bufferSize = 64;
        config.deviceMode = harken::studio::bridge::EngineDeviceMode::Null;
        ASSERT_TRUE(engine.initialize(config));
        ASSERT_TRUE(engine.startOutput());
        ASSERT_TRUE(directory.isValid());

        harken::studio::ProjectConfig projectConfig;
        projectConfig.name = QStringLiteral("StudioActionSeek");
        projectConfig.location = directory.path();
        ASSERT_TRUE(projects.createProject(projectConfig));
        auto* project = projects.currentProject();
        ASSERT_NE(project, nullptr);

        const QString audioDirectory = QDir(
            QFileInfo(project->projectPath).absolutePath())
                .filePath(QStringLiteral("AudioSources"));
        ASSERT_TRUE(QDir().mkpath(audioDirectory));
        wavPath = QDir(audioDirectory).filePath(
            QStringLiteral("seek.wav"));
        std::vector<float> samples(131072, -0.25f);
        std::fill(samples.begin() + 1024, samples.end(), 0.5f);
        writeWavF32(wavPath, samples);

        harken::studio::AssetInfo asset;
        asset.sourceID = 7901;
        asset.relativePath = QStringLiteral("seek.wav");
        asset.absolutePath = wavPath;
        asset.metadata.sampleRate = 48000;
        asset.metadata.channels = 1;
        asset.metadata.totalSamples = samples.size();
        asset.metadata.durationSec =
            static_cast<double>(samples.size()) / 48000.0;
        asset.metadata.fileSize =
            static_cast<uint64_t>(QFileInfo(wavPath).size());
        ASSERT_TRUE(harken::studio::AssetRegistry::instance().registerAsset(asset));

        auto* layer = projects.createItem(
            nullptr, QStringLiteral("Layer"), harken::studio::ProjectItem::Type::Layer);
        sound = projects.createAudioItem(
            layer, QStringLiteral("SeekSound"), wavPath, asset.sourceID);
        action = projects.createItem(
            nullptr, QStringLiteral("SeekAction"),
            harken::studio::ProjectItem::Type::Action);
        ASSERT_NE(layer, nullptr);
        ASSERT_NE(sound, nullptr);
        ASSERT_NE(action, nullptr);
        harken::studio::VActionStep play;
        play.targetGuid = sound->guid();
        action->comp<harken::studio::VAction>()->steps = {play};

        harken::studio::ProjectManager::syncProjectToRuntime(project);
        ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
        harken::studio::registerAdvancedActions(
            harken::studio::ActionManager::instance(), &engine);
    }

    void TearDown() override
    {
        harken::studio::ActionManager::instance().clearAllForTesting();
        engine.shutdown();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        if (projects.currentProject() != nullptr)
            projects.closeProject();
        harken::studio::AssetRegistry::instance().clear();
    }

    harken::studio::AudioEngine& engine = harken::studio::AudioEngine::instance();
    harken::studio::ProjectManager& projects = harken::studio::ProjectManager::instance();
    QTemporaryDir directory;
    QString wavPath;
    harken::studio::ProjectItem* sound = nullptr;
    harken::studio::ProjectItem* action = nullptr;
};

TEST_F(StudioActionSeekTest, CommandDispatchRequiresCurrentWorldAndMatchingProjectSession)
{
    int executions = 0;
    harken::studio::ActionDef command;
    command.id = QStringLiteral("post_action");
    command.handler = [&](const QJsonObject&) -> harken::studio::ActionResult {
        ++executions;
        return {true, {}};
    };
    harken::studio::ActionManager::instance().registerAction(command);
    harken::studio::IPCServer dispatcher(&engine);
    dispatcher.setProjectManager(&projects);
    dispatcher.setAppState(harken::studio::IPCServer::AppState::Ready);
    auto& coordinator = engine.runtimeSyncCoordinator();
    coordinator.beginSubmissionBatch();
    coordinator.markCurrentWorldMutation();
    const QJsonObject args{{QStringLiteral("name"), action->name()}};
    const auto pending = dispatcher.dispatchCommand(QStringLiteral("post_action"), args);
    coordinator.endSubmissionBatch();
    EXPECT_EQ(pending.value(QStringLiteral("code")).toString(), QStringLiteral("RUNTIME_SYNC_PENDING"));
    EXPECT_EQ(executions, 0);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    harken::studio::IPCServer::IPCDispatchContext context;
    context.expectedProjectSession = QStringLiteral("different-session");
    const auto changed = dispatcher.dispatchCommand(QStringLiteral("post_action"), args, context);
    EXPECT_EQ(changed.value(QStringLiteral("code")).toString(), QStringLiteral("PROJECT_CHANGED"));
    EXPECT_EQ(executions, 0);
    context.expectedProjectSession = pending.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("project_session_id")).toString();
    const auto ready = dispatcher.dispatchCommand(QStringLiteral("post_action"), args, context);
    EXPECT_EQ(ready.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
    EXPECT_EQ(executions, 1);
}

TEST_F(StudioActionSeekTest, ObservesMetersAndDiagnosticsBeyondThirtyTwoBuses)
{
    auto* master = projects.getMasterBusItem();
    ASSERT_NE(master, nullptr);
    constexpr int kGroupCount = 6;
    constexpr int kChildrenPerGroup = 11;
    std::vector<harken::studio::ProjectItem*> authoredChildBuses;
    authoredChildBuses.reserve(kGroupCount * kChildrenPerGroup);
    for (int group = 0; group < kGroupCount; ++group)
    {
        auto* groupBus = projects.createItem(
            master,
            QStringLiteral("BusGroup_%1").arg(group),
            harken::studio::ProjectItem::Type::Bus);
        ASSERT_NE(groupBus, nullptr);
        for (int child = 0; child < kChildrenPerGroup; ++child)
        {
            auto* childBus = projects.createItem(
                groupBus,
                QStringLiteral("ExtraBus_%1_%2").arg(group).arg(child),
                harken::studio::ProjectItem::Type::Bus);
            ASSERT_NE(childBus, nullptr);
            authoredChildBuses.push_back(childBus);
        }
    }

    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    VnPreview_PumpNullMixer(2);
    engine.serviceRuntime();

    std::vector<VnBusState> busStates;
    ASSERT_EQ(harken::studio::bridge::Detail::runtimeCaptureBusStates(busStates), VN_OK);
    const size_t expectedLiveBusCount = 2u + static_cast<size_t>(kGroupCount * (1 + kChildrenPerGroup));
    ASSERT_EQ(busStates.size(), expectedLiveBusCount);

    harken::studio::ProjectItem* targetBus = nullptr;
    for (const auto& state : busStates)
    {
        if (state.busIndex < 64u)
            continue;
        const auto found = std::find_if(authoredChildBuses.begin(), authoredChildBuses.end(),
            [&](const harken::studio::ProjectItem* item) {
                return item->runtimeId() == state.busId;
            });
        if (found != authoredChildBuses.end())
        {
            targetBus = *found;
            break;
        }
    }
    ASSERT_NE(targetBus, nullptr);

    auto& layerOutput = sound->parent()->fieldGroups.output.shared;
    layerOutput.mode = harken::studio::FieldGroupMode::Local;
    layerOutput.localHistory.emplace();
    layerOutput.localHistory->outputBusRef = targetBus->runtimeId();

    harken::studio::ProjectManager::syncProjectToRuntime(projects.currentProject());
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    VnPreview_PumpNullMixer(2);
    engine.serviceRuntime();

    const auto targetBusId = targetBus->runtimeId();

    VnSnapshot snapshot{};
    ASSERT_TRUE(harken::studio::bridge::Detail::runtimeCaptureSnapshot(snapshot));
    for (uint32_t i = 0; i < VN_SNAPSHOT_MAX_BUSES; ++i)
        ASSERT_NE(targetBusId, snapshot.busIds[i]);

    std::vector<harken::studio::AudioEngine::DebugBusData> debugBuses;
    ASSERT_TRUE(engine.getDebugBuses(debugBuses));
    EXPECT_EQ(debugBuses.size(), expectedLiveBusCount);
    const auto debugIt = std::find_if(debugBuses.begin(), debugBuses.end(),
        [&](const auto& row) { return row.busId == targetBusId; });
    ASSERT_NE(debugIt, debugBuses.end());
    EXPECT_EQ(debugIt->busIdAvailable, harken::studio::bridge::DebugValueAvailability::Available);
    EXPECT_EQ(debugIt->peakAvailable, harken::studio::bridge::DebugValueAvailability::Available);

    harken::studio::AudioEngine::RenderPlanInfo renderPlan;
    ASSERT_TRUE(engine.getRenderPlan(renderPlan));
    EXPECT_EQ(renderPlan.busCount, expectedLiveBusCount);
    EXPECT_EQ(renderPlan.busCount, renderPlan.busOrder.size());
    EXPECT_NE(std::find(renderPlan.busOrder.begin(), renderPlan.busOrder.end(), targetBusId),
              renderPlan.busOrder.end());

    namespace Monitoring = harken::studio::bridge::Monitoring;
    uint64_t session = 0;
    harken::studio::Monitor::MonitorSessionDesc desc{};
    desc.requestedStreamKindMask =
        harken::studio::Monitor::kMonitorStreamOptionalAudio
        | harken::studio::Monitor::kMonitorStreamEvent;
    desc.requestedPermissionMask =
        harken::studio::Monitor::kMonitorPermObserveMeasurements
        | harken::studio::Monitor::kMonitorPermObserveEvents
        | harken::studio::Monitor::kMonitorPermCaptureControl;
    desc.consumerQueueBytes = 1048576;
    ASSERT_EQ(Monitoring::openSession(&desc, &session), harken::studio::Monitor::kOk);
    harken::studio::Monitor::MonitorCaptureControlStatus control{};
    ASSERT_EQ(Monitoring::acquireCaptureControl(session, &control), harken::studio::Monitor::kOk);
    const std::array<harken::studio::bridge::MeterCaptureRequest, 1> requests{{
        {targetBusId, harken::studio::bridge::MeterMeasurement::Rms, 1}
    }};
    harken::studio::Monitor::MonitorEffectiveCapturePlan accepted{};
    EXPECT_EQ(harken::studio::bridge::applyMeterCapture(
                  session, control.leaseGeneration, requests, accepted),
              harken::studio::Monitor::kOk);
    harken::studio::Monitor::MonitorEffectiveCapturePlan stopped{};
    Monitoring::stopCapture(session, control.leaseGeneration, &stopped);
    Monitoring::releaseCaptureControl(session, control.leaseGeneration);
    Monitoring::closeSession(session);

    harken::studio::AuditionManager audition{&engine};
    ASSERT_NE(audition.playItem(*action), 0u);
    ASSERT_TRUE(serviceUntilCurrentWorldReady(engine));
    float peakL = 0.0f;
    float peakR = 0.0f;
    bool observedAudible = false;
    for (int block = 0; block < 32; ++block)
    {
        VnPreview_PumpNullMixer(1);
        engine.serviceRuntime();
        if (engine.getBusMeterPeakById(targetBusId, peakL, peakR)
                == harken::studio::bridge::IpcQueryStatus::Ok
            && peakL > 0.0f && peakR > 0.0f)
        {
            observedAudible = true;
            break;
        }
    }
    EXPECT_TRUE(observedAudible);
}

}
