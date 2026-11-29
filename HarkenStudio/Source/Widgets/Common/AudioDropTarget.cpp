#include "AudioDropTarget.h"

#include "Core/AssetPipeline/AudioImportGate.h"

namespace harken::studio {

bool AudioDropTarget::canAcceptAudioDrop(const QMimeData* mimeData) const
{
    return AudioImportGate::mimeHasAudio(mimeData);
}

QStringList AudioDropTarget::extractAudioFiles(const QMimeData* mimeData) const
{
    return AudioImportGate::extractAudioFiles(mimeData);
}

}
