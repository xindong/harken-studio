#pragma once

#include "NodeContentInfo.h"
#include "Core/ContextInfo.h"
#include "Core/ProjectTypes.h"
#include "../Common/WaveformRenderer.h"

#include <QColor>
#include <QString>

#include <memory>
#include <optional>

namespace harken::studio {

class NodeContentEditor;
class PropertyEditSession;

struct NodeWaveform
{
    QString path;
    std::optional<SourceWaveformView> view;
};

NodeContentInfo readNodeContent(ProjectItem& item, PlatformScope scope);
NodeWaveform nodeWaveform(const ProjectData& project, const ProjectItem& sound, ProjectPlatformId platform);

// Invalid unless the object's audio is missing, broken or orphaned.
QColor nodeMediaColor(const ProjectItem& item);

std::unique_ptr<PropertyEditSession> beginNodeFieldEdit(ProjectItem& item, NodeContentField field,
                                                        const NodeContentInfo& info, QObject* parent);

ContextTopic nodeContentTopic(NodeContentField field, const ProjectItem* item);
void tagNodeContentEditor(NodeContentEditor& editor, const ProjectItem* item);

}
