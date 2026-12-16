#pragma once

#include <QList>
#include <QString>
#include <QUuid>

#include <optional>
#include <utility>

namespace harken::studio {

struct MusicTrialCase
{
    QString title;
    QString steps;
    QUuid selectionItem;
    QUuid timelineItem;
    std::optional<std::pair<std::optional<QUuid>, std::optional<QUuid>>> fadeRule;
};

QList<MusicTrialCase> buildMusicTrialCases(const QString& audioDirectory);

}
