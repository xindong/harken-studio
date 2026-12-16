#pragma once

#include "Core/AssetPipeline/SourceWaveformView.h"
#include "Core/TransitionFieldGating.h"
#include "Core/TransitionSemantics.h"

#include <QColor>
#include <QIcon>
#include <QString>
#include <QUuid>
#include <QVector>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

class QObject;

namespace harken::studio {

struct ProjectItem;

using TransitionEndpoints = std::pair<std::optional<QUuid>, std::optional<QUuid>>;

namespace TransitionRuleEditing {

const TransitionTableDef* table(const ProjectItem* container);
const TransitionRuleDef* find(const ProjectItem* container, const TransitionEndpoints& endpoints);
bool commit(ProjectItem* container, const TransitionTableDef& candidate,
            const QString& undoText, QObject* source);
bool update(ProjectItem* container, const TransitionEndpoints& endpoints,
            const std::function<void(TransitionRuleDef&)>& edit,
            const QString& undoText, QObject* source);

}

struct TransitionPreviewPart
{
    double start = 0.0;
    double end = 0.0;
    int row = 0;
};

struct TransitionPreviewClip
{
    enum class Kind { Object, Varies, None };

    Kind kind = Kind::Varies;
    QString name;
    QIcon icon;
    QColor color;
    double start = 0.0;
    double end = 0.0;
    double playedStart = 0.0;
    double playedEnd = 0.0;
    double edgeStart = 0.0;
    double edgeEnd = 0.0;
    bool midBody = false;
    int partRows = 0;
    QVector<TransitionPreviewPart> parts;
    QString waveformPath;
    std::optional<SourceWaveformView> waveformView;

    bool hasEdge() const { return edgeEnd > edgeStart; }
};

struct TransitionPreview
{
    TransitionPreviewClip source;
    TransitionPreviewClip target;
    TransitionFadeDef fadeOut;
    TransitionFadeDef fadeIn;
    EffectiveTransition effective;
    TransitionLateStart lateStart = TransitionLateStart::Postpone;

    double leadSeconds() const { return std::max(0.0, -target.playedStart); }
};

void refreshPlayedRange(TransitionPreview* preview, const TransitionRuleDef& rule);
TransitionPreview buildTransitionPreview(const ProjectItem& container, const TransitionRuleDef& rule);

}
