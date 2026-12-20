#include "ObjectRefNavigation.h"

#include <QWidget>

namespace harken::studio {

ObjectRefNavigation::ObjectRefNavigation(QWidget* owner)
    : QObject(owner)
{
}

ObjectRefNavigation* ObjectRefNavigation::forWidget(QWidget* source)
{
    for (auto* owner = source; owner; owner = owner->parentWidget()) {
        if (auto* navigation = owner->findChild<ObjectRefNavigation*>(QString(), Qt::FindDirectChildrenOnly))
            return navigation;
    }
    return nullptr;
}

void ObjectRefNavigation::locate(QWidget* source, const RefId& id)
{
    if (auto* navigation = forWidget(source))
        emit navigation->locateRequested(id);
}

void ObjectRefNavigation::navigate(QWidget* source, const RefId& id)
{
    if (auto* navigation = forWidget(source))
        emit navigation->navigateRequested(id);
}

}
