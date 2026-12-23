#include "PartArrivalText.h"

#include "Core/PartLayer.h"
#include "Core/StructureSettlement.h"

#include <QCoreApplication>

namespace harken::studio::PartArrivalText {
namespace {

constexpr qsizetype kMaximumNames = 3;

QString text(const char* source)
{
    return QCoreApplication::translate("PartArrivalText", source);
}

QString list(const QStringList& names)
{
    const QString shown = names.mid(0, kMaximumNames).join(QStringLiteral(", "));
    const qsizetype hidden = names.size() - kMaximumNames;
    return hidden > 0 ? text("%1 and %2 more").arg(shown).arg(hidden) : shown;
}

}

QString wrapped(const QStringList& names)
{
    return (names.size() == 1 ? text("New Track around %1") : text("New Tracks around %1")).arg(list(names));
}

QString detached(const QStringList& names)
{
    return (names.size() == 1 ? text("%1 keeps the Entry and Exit of its Segment")
                              : text("%1 keep the Entry and Exit of their Segment")).arg(list(names));
}

QString preview(const QList<ProjectItem*>& items, const ProjectItem* destination)
{
    QStringList entering;
    QStringList leaving;
    QStringList wrappedNames;
    QStringList detachedNames;
    const ProjectItem* source = nullptr;
    for (const ProjectItem* item : items) {
        if (!item) continue;
        const PartArrival arrival = PartArrival::plan(*item, destination);
        if (arrival.entersPart) entering.append(item->name());
        for (const ProjectItem* child : arrival.wrapped) wrappedNames.append(child->name());
        if (!arrival.leavesPart) continue;
        source = PartLayer::owningSegment(*item);
        leaving.append(item->name());
        if (item->type == ProjectItem::Type::Track) detachedNames.append(item->name());
        else PartLayer::visitPartTracks(*item, [&](const ProjectItem& track) { detachedNames.append(track.name()); });
    }
    QStringList lines;
    if (!entering.isEmpty())
        lines.append((entering.size() == 1 ? text("%1 becomes a part of %2") : text("%1 become parts of %2"))
                         .arg(list(entering), PartLayer::owningSegmentUnder(destination)->name()));
    if (!wrappedNames.isEmpty()) lines.append(wrapped(wrappedNames));
    if (!leaving.isEmpty())
        lines.append((leaving.size() == 1 ? text("%1 leaves %2") : text("%1 leave %2"))
                         .arg(list(leaving), source->name()));
    if (!detachedNames.isEmpty()) lines.append(detached(detachedNames));
    return lines.join(QLatin1Char('\n'));
}

QString importPreview(int files, const ProjectItem* destination)
{
    if (files <= 0 || !PartLayer::owningSegmentUnder(destination)) return {};
    return files == 1 ? text("New Track around the Sound") : text("New Track around each Sound");
}

}
