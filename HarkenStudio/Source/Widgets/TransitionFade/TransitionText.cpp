#include "TransitionText.h"

#include "Core/ItemTypeCatalog.h"
#include "Core/NumericFormat.h"
#include "Core/ProjectManager.h"
#include "Widgets/Shared/RefDomain.h"

#include <QObject>

namespace harken::studio::TransitionText {

QString name(TransitionExitAt value)
{
    switch (value) {
    case TransitionExitAt::Immediate: return QObject::tr("Immediate");
    case TransitionExitAt::NextBeat: return QObject::tr("Next Beat");
    case TransitionExitAt::NextMeasure: return QObject::tr("Next Measure");
    case TransitionExitAt::ExitPoint: return QObject::tr("Exit Point");
    }
    Q_UNREACHABLE_RETURN({});
}

QString name(TransitionEnterAt value)
{
    return value == TransitionEnterAt::EntryPoint ? QObject::tr("Entry Point") : QObject::tr("Same Position");
}

QString name(TransitionWhenLate value)
{
    return value == TransitionWhenLate::Postpone ? QObject::tr("Postpone") : QObject::tr("Stay on Time");
}

QString description(TransitionExitAt value)
{
    switch (value) {
    case TransitionExitAt::Immediate:
        return QObject::tr("Starts the change right away.\n"
                           "What the target plays before the sync point starts now, and the sync point follows it.");
    case TransitionExitAt::NextBeat:
        return QObject::tr("Changes on the next beat.\n"
                           "Needs a beat that is still to come. Otherwise acts as Immediate.");
    case TransitionExitAt::NextMeasure:
        return QObject::tr("Changes on the next bar line.\n"
                           "Needs a bar line that is still to come. Otherwise acts as Immediate.");
    case TransitionExitAt::ExitPoint:
        return QObject::tr("Changes when playback reaches the Exit Point.\n"
                           "Needs an Exit Point that has not passed. Otherwise acts as Immediate.");
    }
    Q_UNREACHABLE_RETURN({});
}

QString description(TransitionEnterAt value)
{
    return value == TransitionEnterAt::EntryPoint
        ? QObject::tr("The target's Entry Point falls on the sync point.")
        : QObject::tr("The target joins at the position the source has reached, counted from the Entry Point.\n"
                      "Needs a position before the target's Exit Point. Otherwise acts as Entry Point.");
}

QString description(TransitionWhenLate value)
{
    return value == TransitionWhenLate::Postpone
        ? QObject::tr("Moves the sync point later.\nEverything the target plays before it stays complete.")
        : QObject::tr("Keeps the sync point.\n"
                      "The part of the fade-in before it is compressed into the time left.\n"
                      "A Pre-Entry only plays its last part.");
}

QString description(TransitionFieldId field)
{
    switch (field) {
    case TransitionFieldId::ExitAt:
        return QObject::tr("Where the source leaves. This places the sync point.");
    case TransitionFieldId::EnterAt:
        return QObject::tr("Where in its own time the target is at the sync point.");
    case TransitionFieldId::PostExit:
        return QObject::tr("Whether what the source has after its Exit Point may sound.");
    case TransitionFieldId::PreEntry:
        return QObject::tr("Whether what the target has before its Entry Point may sound.");
    case TransitionFieldId::FadeOut:
        return QObject::tr("Fade-out of the source. Start is relative to the sync point.\nA Duration of 0 turns it off.");
    case TransitionFieldId::FadeIn:
        return QObject::tr("Fade-in of the target. Start is relative to the sync point.\nA Duration of 0 turns it off.");
    case TransitionFieldId::WhenLate:
        return QObject::tr("What to do when the change comes too late to play\n"
                           "everything the target has before the sync point.");
    }
    Q_UNREACHABLE_RETURN({});
}

QString reason(TransitionFieldId field, TransitionFieldReason reason)
{
    using Field = TransitionFieldId;
    switch (reason) {
    case TransitionFieldReason::None:
        return {};
    case TransitionFieldReason::Queue:
        return field == Field::ExitAt
            ? QObject::tr("A Queue changes when the current item ends, at its Exit Point.")
            : QObject::tr("Every item of a Queue enters at its Entry Point.");
    case TransitionFieldReason::Part:
        return QObject::tr("Inside a Segment the target joins at the position the Segment has reached.");
    case TransitionFieldReason::SourceNone:
        switch (field) {
        case Field::ExitAt: return QObject::tr("Source is None. There is nothing to wait for, so the change starts right away.");
        case Field::EnterAt: return QObject::tr("Source is None. There is no position to match, so the target enters at its Entry Point.");
        case Field::WhenLate: return QObject::tr("Source is None. The sync point waits for the target, so it is never late.");
        case Field::FadeOut: return QObject::tr("Source is None. There is nothing to fade out.");
        default: return QObject::tr("Source is None. Nothing is playing that could have a Post-Exit.");
        }
    case TransitionFieldReason::TargetNone:
        switch (field) {
        case Field::EnterAt: return QObject::tr("Target is None. Nothing enters.");
        case Field::WhenLate: return QObject::tr("Target is None. Nothing has to play before the sync point.");
        case Field::FadeIn: return QObject::tr("Target is None. There is nothing to fade in.");
        default: return QObject::tr("Target is None. Nothing enters that could have a Pre-Entry.");
        }
    case TransitionFieldReason::ExitImmediate:
        return QObject::tr("Exit At is Immediate. The sync point waits for the target, so it is never late.");
    }
    Q_UNREACHABLE_RETURN({});
}

QString endpoint(const TransitionEndpoint& endpoint)
{
    if (endpoint.isAny()) return QObject::tr("* (Any)");
    if (endpoint.isNone())
        return noneLabel(ItemTypeCatalog::displayName(ItemTypeCatalog::allowedChildTypesOf(ProjectItem::Type::Container)));
    const ProjectItem* item = ProjectManager::instance().findItemByGuid(endpoint.child);
    return item ? item->name() : QObject::tr("Missing");
}

QString endpointDescription(const TransitionEndpoint& endpoint, bool source)
{
    if (endpoint.isAny()) return QObject::tr("* (Any): every child, and None");
    if (endpoint.isNone()) return source ? QObject::tr("None: no child is playing") : QObject::tr("None: no child follows");
    return {};
}

QString endpointError(TransitionError error)
{
    switch (error) {
    case TransitionError::DuplicateEndpoints: return QObject::tr("Another rule already covers this Source and Target.");
    case TransitionError::SilentEndpoints: return QObject::tr("There is no transition from None to None.");
    case TransitionError::RuleNotFound: return QObject::tr("This rule no longer exists.");
    default: return QObject::tr("This Source and Target cannot be combined.");
    }
}

QString seconds(double value)
{
    return QObject::tr("%1 s").arg(formatDecimal(value, 3));
}

QString fadeSummary(const TransitionFadeDef& fade)
{
    if (fade.durationSeconds <= 0.0f) return QObject::tr("Off");
    return QObject::tr("%1 to %2").arg(seconds(fade.offsetSeconds),
                                       seconds(double(fade.offsetSeconds) + fade.durationSeconds));
}

}
