#pragma once

#include "Widgets/Shared/RefDomain.h"

#include <QObject>

class QWidget;

namespace harken::studio {

class ObjectRefNavigation final : public QObject
{
    Q_OBJECT

public:
    explicit ObjectRefNavigation(QWidget* owner);

    static void locate(QWidget* source, const RefId& id);
    static void navigate(QWidget* source, const RefId& id);

signals:
    void locateRequested(const harken::studio::RefId& id);
    void navigateRequested(const harken::studio::RefId& id);

private:
    static ObjectRefNavigation* forWidget(QWidget* source);
};

}
