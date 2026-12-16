#pragma once

#include <QString>
#include <QByteArray>
#include <cstdint>
#include <functional>
#include <optional>

class QIODevice;

namespace harken::studio {

struct CachedMediaProperties
{
    QString path;
    uint32_t sampleRate;
    uint16_t channels;
    uint64_t frames;
    uint64_t outputBytes;
};

QString mediaArtifactFileName(const QString& id);
bool writeCacheArtifact(const QString& path, const std::function<bool(QIODevice&)>& write);

}
