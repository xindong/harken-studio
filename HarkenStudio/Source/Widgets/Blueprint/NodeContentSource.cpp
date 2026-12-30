#include "NodeContentSource.h"

#include "NodeContentEditor.h"
#include "Core/AssetPipeline/AssetRegistry.h"
#include "Core/AssetPipeline/MediaPool.h"
#include "Core/Components/VSound.h"
#include "Core/ContainerBehaviorSemantics.h"
#include "Core/LanguageContextService.h"
#include "Core/PlatformContextService.h"
#include "Core/PlatformLocalState.h"
#include "Core/PlayablePropertyAuthoringV1.h"
#include "Core/ProjectManager.h"
#include "Core/PropertyEditSession.h"
#include "Core/SoundSourceEditing.h"
#include "Core/ThemeManager.h"

#include <QDir>
#include <QFileInfo>

namespace harken::studio {

NodeContentInfo readNodeContent(ProjectItem& item, PlatformScope scope)
{
    NodeContentInfo content;
    const auto locator = PlayablePropertyAuthoringV1::definitionLocator(item);
    const auto property = [&](const char* name) -> std::optional<double> {
        const auto* field = PlayablePropertyAuthoringV1::fieldByName(QLatin1String(name));
        if (!locator || !field) return {};
        const auto state = PlayablePropertyAuthoringV1::readProperty(item, *locator, field->id, scope);
        return state ? std::optional<double>{state->value.toDouble()} : std::nullopt;
    };
    content.volume = property("volume");
    content.pitch = property("pitch");
    if (const auto loop = property("loopCount"); loop && ContainerBehaviorSemantics::hasLoop(item))
        content.loopCount = static_cast<uint32_t>(*loop);
    if (const auto* sound = item.comp<VSound>())
        content.offsetOfStart = sound->scheduleOffsetSec;
    return content;
}

NodeWaveform nodeWaveform(const ProjectData& project, const ProjectItem& sound, ProjectPlatformId platform)
{
    NodeWaveform waveform;
    if (sound.type != ProjectItemType::Sound || project.projectPath.isEmpty()) return waveform;
    const auto language = SoundSourceEditing::previewLanguage(sound, LanguageContextService::instance().language());
    auto path = SoundSourceEditing::activeRelativePath(sound, platform, language);
    if (const auto* source = SoundSourceEditing::activeSource(sound, platform, language)) {
        const auto* asset = AssetRegistry::instance().getAsset(source->sourceId);
        if (asset && !asset->absolutePath.isEmpty() && asset->metadata.totalSamples > 0)
            waveform.view.emplace(*source, asset->metadata.totalSamples);
        if (!waveform.view || waveform.view->endFrame() <= waveform.view->startFrame())
            path.clear();
    }
    if (!path.isEmpty())
        waveform.path = QDir(QFileInfo(project.projectPath).absolutePath())
            .filePath(QStringLiteral("AudioSources/") + path);
    return waveform;
}

QColor nodeMediaColor(const ProjectItem& item)
{
    if (item.type != ProjectItemType::Sound) return {};
    const auto source = SoundSourceEditing::activeSourceId(item,
        PlatformContextService::instance().context().primary,
        SoundSourceEditing::previewLanguage(item, LanguageContextService::instance().language()));
    if (source == 0) return {};
    switch (MediaPool::instance().cachedStatus(source)) {
    case MediaStatus::Missing:
    case MediaStatus::Error: return ThemeManager::instance().colors().error;
    case MediaStatus::Orphaned: return ThemeManager::instance().colors().textSecondary;
    default: return {};
    }
}

std::unique_ptr<PropertyEditSession> beginNodeFieldEdit(ProjectItem& item, NodeContentField field,
                                                        const NodeContentInfo& info, QObject* parent)
{
    QVariant value;
    switch (field) {
    case NodeContentField::Volume: value = info.volume.value_or(0.0f); break;
    case NodeContentField::Pitch: value = info.pitch.value_or(0.0f); break;
    case NodeContentField::OffsetOfStart: value = info.offsetOfStart.value_or(0.0); break;
    case NodeContentField::Loop: value = info.loopCount.value_or(1); break;
    default: return {};
    }
    const auto property = nodeContentProperty(field).field;
    return std::make_unique<PropertyEditSession>(&item, property, value, parent,
        PlatformLocalState::editScope(*ProjectManager::instance().currentProject(), item,
            {PlatformLocalAddress::Kind::Property, property}, PlatformContextService::instance().context()));
}

ContextTopic nodeContentTopic(NodeContentField field, const ProjectItem* item)
{
    const QUuid guid = item ? item->guid() : QUuid();
    const auto type = item ? item->type : ProjectItem::Type::Sound;
    const QString name = item ? item->name() : QString();
    switch (field) {
    case NodeContentField::Volume:
        return ContextTopic::forField(ComponentType::MixNode, QStringLiteral("volume"),
                                       QStringLiteral("Volume"), guid, type, name);
    case NodeContentField::Pitch:
        return ContextTopic::forField(ComponentType::MixNode, QStringLiteral("pitch"),
                                       QStringLiteral("Pitch"), guid, type, name);
    case NodeContentField::OffsetOfStart:
        return ContextTopic::forField(ComponentType::Sound, QStringLiteral("scheduleOffsetSec"),
                                       QStringLiteral("Offset of Start"), guid, type, name);
    case NodeContentField::Loop:
        return ContextTopic::forField(ComponentType::Audio, QStringLiteral("loopCount"),
                                       QStringLiteral("Loop"), guid, type, name);
    case NodeContentField::OutputVolume:
        return ContextTopic::forField(ComponentType::MixNode, QStringLiteral("outputBusVolume"),
                                       QStringLiteral("Output Volume"), guid, type, name);
    case NodeContentField::SendVolume:
        return ContextTopic::forField(ComponentType::MixNode, QStringLiteral("sends"),
                                       QStringLiteral("Sends"), guid, type, name);
    case NodeContentField::Waveform:
        break;
    }
    return item ? ContextTopic::forObject(guid, type, name) : ContextTopic::forPanel(QStringLiteral("Blueprint"));
}

void tagNodeContentEditor(NodeContentEditor& editor, const ProjectItem* item)
{
    const NodeContentField fields[] = {
        NodeContentField::Volume,
        NodeContentField::Pitch,
        NodeContentField::OffsetOfStart,
        NodeContentField::Loop,
        NodeContentField::OutputVolume,
        NodeContentField::SendVolume,
    };
    for (const NodeContentField field : fields)
        editor.setFieldTopic(field, nodeContentTopic(field, item));
}

}
