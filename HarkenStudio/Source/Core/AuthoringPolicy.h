#pragma once

#include "Timeline/TimelineTypes.h"
#include "TransitionSemantics.h"
#include "Components/VSelection.h"

namespace harken::studio::AuthoringPolicy {

bool supportsObjectColorEditing();
TimelineValidation validateTemplate(const QJsonObject& templateData);
TimelineValidation validateNewSubtree(const ProjectItem& item,
                                      const TimelineItemResolver& resolve);

}
