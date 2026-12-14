#pragma once

#include <QStringList>

class QMimeData;

namespace harken::studio {

class AudioDropTarget
{
public:
    virtual ~AudioDropTarget() = default;

    bool canAcceptAudioDrop(const QMimeData* mimeData) const;
    QStringList extractAudioFiles(const QMimeData* mimeData) const;
};

}
