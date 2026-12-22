#pragma once

#include "Core/AssetPipeline/SourceWaveformView.h"
#include "Core/TransitionSemantics.h"

#include <QColor>
#include <QIcon>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <optional>

class QObject;

namespace harken::studio {

struct ProjectItem;

namespace TransitionRuleEditing {

const TransitionTableDef* table(const ProjectItem* container);
const TransitionRuleDef* find(const ProjectItem* container, const TransitionEndpoints& endpoints);
TransitionValidation validateEndpoints(const ProjectItem* container, const TransitionEndpoints& endpoints,
                                       const TransitionEndpoints& replacement);
bool commit(ProjectItem* container, const TransitionTableDef& candidate,
            const QString& undoText, QObject* source);
bool update(ProjectItem* container, const TransitionEndpoints& endpoints,
            const std::function<void(TransitionRuleDef&)>& edit,
            const QString& undoText, QObject* source);
bool affectsRules(const QString& property);
bool affectsPreview(const QString& property);

}

struct TransitionPreviewClip
{
    double start = 0.0;
    double end = 0.0;
    int row = 0;
};

struct TransitionPreviewLane
{
    enum class Content : uint8_t { None = 0, Open, Placed };

    Content content = Content::Open;
    QString name;
    QIcon icon;
    QColor color;
    double start = 0.0;
    double end = 0.0;
    double edge = 0.0;
    QVector<TransitionPreviewClip> clips;
    int clipRows = 0;
    QString waveformPath;
    std::optional<SourceWaveformView> waveformView;
};

struct TransitionPreview
{
    TransitionPreviewLane source;
    TransitionPreviewLane target;
    EffectiveTransitionRule rule;
};

TransitionPreview buildTransitionPreview(const ProjectItem& container, const TransitionRuleDef& rule);

}
