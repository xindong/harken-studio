#include "PartConditions.h"

#include "Components/VSelection.h"
#include "Components/VVariable.h"
#include "GridSemantics.h"
#include "ProjectManager.h"
#include "VariableSemantics.h"

#include <QObject>
#include <QStringList>

#include <algorithm>
#include <vector>

namespace harken::studio::PartConditions {
namespace {

QString variableName(const QUuid& guid)
{
    const ProjectItem* variable = ProjectManager::instance().findItemByGuid(guid);
    return variable ? variable->name() : QObject::tr("(missing)");
}

QString valueText(const DiscreteGridCell& cell, const QUuid& axis)
{
    const ProjectItem* item = ProjectManager::instance().findItemByGuid(axis);
    const auto* variable = item ? item->comp<VVariable>() : nullptr;
    const auto value = GridSemantics::discreteCellValue(cell, variable);
    if (!value) return QObject::tr("(missing)");
    const auto label = variable
        ? VariableSemantics::labelTextForValue(static_cast<float>(*value), variable->labels) : std::nullopt;
    return label.value_or(QString::number(*value));
}

struct Term
{
    QString variable;
    QString value;
};

struct Alternatives
{
    std::vector<std::vector<Term>> exact;
    bool wildcard = false;
};

Alternatives alternativesFor(const DiscreteGridDef& grid, const QUuid& target)
{
    Alternatives alternatives;
    for (int row = 0; row < static_cast<int>(grid.rows.size()); ++row) {
        if (grid.rows[row].target != target) continue;
        std::vector<Term> terms;
        for (int axis = 0; axis < static_cast<int>(grid.axes.size()); ++axis)
            if (const auto cell = grid.cellAt(row, axis))
                terms.push_back({variableName(grid.axes[axis]), valueText(*cell, grid.axes[axis])});
        if (terms.empty()) alternatives.wildcard = true;
        else alternatives.exact.push_back(std::move(terms));
    }
    return alternatives;
}

QString exactText(const Alternatives& alternatives)
{
    const QString& variable = alternatives.exact.front().front().variable;
    const bool sameVariable = std::all_of(alternatives.exact.begin(), alternatives.exact.end(),
        [&variable](const auto& terms) { return terms.size() == 1 && terms.front().variable == variable; });
    QStringList texts;
    for (const auto& terms : alternatives.exact) {
        QStringList parts;
        for (const Term& term : terms)
            parts.append(sameVariable && !texts.isEmpty() ? term.value
                                                          : QObject::tr("%1 = %2").arg(term.variable, term.value));
        texts.append(parts.join(QObject::tr(", ")));
    }
    if (alternatives.wildcard) texts.append(QObject::tr("any other value"));
    return texts.join(QObject::tr(" or "));
}

PartCondition matchCondition(const VSelection& selection, const QUuid& child, PlatformScope scope)
{
    const DiscreteGridDef grid = selection.matchGrid(scope);
    const Alternatives alternatives = alternativesFor(grid, child);
    if (!alternatives.exact.empty()) return {exactText(alternatives)};
    if (!alternatives.wildcard) return {QObject::tr("Not used"), false};
    return {grid.axes.empty() ? QObject::tr("No condition yet") : QObject::tr("Any other value")};
}

QString matchSummary(const VSelection& selection, PlatformScope scope)
{
    const bool live = selection.variableResponse() == VariableResponse::Live;
    const DiscreteGridDef grid = selection.matchGrid(scope);
    if (grid.axes.empty())
        return live ? QObject::tr("Match Live, no Variable yet") : QObject::tr("Match Fixed, no Variable yet");
    QStringList variables;
    for (const QUuid& axis : grid.axes) variables.append(variableName(axis));
    const QString names = variables.join(QObject::tr(", "));
    const QString summary = live ? QObject::tr("Match Live by %1").arg(names)
                                 : QObject::tr("Match Fixed by %1").arg(names);
    const Alternatives silent = alternativesFor(grid, {});
    if (!silent.exact.empty()) return QObject::tr("%1, silent when %2").arg(summary, exactText(silent));
    return silent.wildcard ? QObject::tr("%1, silent at any other value").arg(summary) : summary;
}

}

PartCondition conditionOf(const ProjectItem& child, PlatformScope scope)
{
    const auto* selection = child.parent() ? child.parent()->comp<VSelection>() : nullptr;
    if (!selection) return {};
    if (selection->mode == SelectionMode::Match) return matchCondition(*selection, child.guid(), scope);
    const auto rows = selection->activeRows(scope);
    QStringList places;
    for (size_t row = 0; row < rows.size(); ++row)
        if (rows[row].childGuid == child.guid()) places.append(QString::number(row + 1));
    if (places.isEmpty()) return {QObject::tr("Not used"), false};
    if (selection->mode == SelectionMode::Blend) return {QObject::tr("Always")};
    return {QObject::tr("Item %1 of %2").arg(places.join(QObject::tr(", "))).arg(rows.size())};
}

QString summaryOf(const ProjectItem& container, PlatformScope scope)
{
    const auto* selection = container.comp<VSelection>();
    if (!selection) return {};
    switch (selection->mode) {
    case SelectionMode::Random: return QObject::tr("Random, one part per pass");
    case SelectionMode::Sequence: return QObject::tr("Sequence, one part per pass");
    case SelectionMode::Match: return matchSummary(*selection, scope);
    case SelectionMode::Blend: return QObject::tr("Blend, all parts together");
    }
    Q_UNREACHABLE();
}

}
