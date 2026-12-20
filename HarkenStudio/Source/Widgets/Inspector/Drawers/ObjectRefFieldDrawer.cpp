
#include "ObjectRefFieldDrawer.h"

#include "Selector/ObjectRefWidget.h"
#include "Core/Components/VBus.h"
#include "Core/ProjectManager.h"
#include "Core/ProjectTypes.h"

#include <QMetaType>
#include <QUuid>

namespace harken::studio {

QWidget* ObjectRefFieldDrawer::build(const PropertyDescriptor& d, QWidget* parent)
{
    auto* w = new ObjectRefWidget(parent);
    w->setFilterType(static_cast<ProjectItem::Type>(d.refFilter));
    w->setSelectorTitle(QObject::tr("Select %1").arg(d.label.isEmpty() ? d.field : d.label));
    w->setObjectName(QStringLiteral("prop_") + d.field);
    w->setRequired(d.refFilter != static_cast<int>(ProjectItem::Type::Attenuation)
        && d.refFilter != static_cast<int>(ProjectItem::Type::Conversion)
        && d.field != QLatin1String("outputBusId")
        && d.field != QLatin1String("outputBusRef"));
    w->setClearSupport(d.refFilter == static_cast<int>(ProjectItem::Type::Attenuation)
        || d.refFilter == static_cast<int>(ProjectItem::Type::Conversion)
        || d.field == QLatin1String("outputBusRef"));
    if (d.flags.readOnly)
        w->setReadOnly(true);
    if (d.refSelectable)
        w->setIsSelectable([w, pred = d.refSelectable](const RefId& candidate) {
            const QUuid host = w->property("hostObjectGuid").toUuid();
            return !host.isNull() && candidate.domain == RefDomain::ProjectObject
                && !candidate.guid.isNull() && pred(host, candidate.guid);
        });
    return w;
}

void ObjectRefFieldDrawer::bind(QWidget* widget, const QVariant& value, ProjectItem* item)
{
    auto* w = qobject_cast<ObjectRefWidget*>(widget);
    if (!w) return;

    w->setProperty("hostObjectGuid", item ? QVariant::fromValue(item->guid()) : QVariant());

    const bool busHost = item && item->comp<VBus>();
    const bool busRef = w->filterType() == ProjectItem::Type::Bus;
    w->setInheritSupport(false);
    w->setInherited(false);
    w->setSelectorEnabled(!busHost || !busRef);
    const bool uuidValue = value.metaType().id() == QMetaType::QUuid;
    const QString text = uuidValue ? QString() : value.toString();
    const QUuid guid = uuidValue ? value.toUuid() : QUuid::fromString(text);
    if (guid.isNull()) {
        const bool nilText = text.isEmpty() || text == QLatin1String("0")
            || QString(text).remove(QLatin1Char('{')).remove(QLatin1Char('}'))
                == QUuid().toString(QUuid::WithoutBraces);
        if (!nilText)
            w->setUnresolvedReference(text);
        else
            w->setCurrentGuid(QUuid());
    } else {
        w->setCurrentGuid(guid);
    }
}

void ObjectRefFieldDrawer::connectChanged(QWidget* widget, std::function<void(const QVariant&)> onChange)
{
    if (auto* w = qobject_cast<ObjectRefWidget*>(widget))
    {
        QObject::connect(w, &ObjectRefWidget::refChanged, w,
            [onChange = std::move(onChange)](const RefId& newRef) {
                onChange(QVariant(newRef.isNull() ? QString() : newRef.guid.toString(QUuid::WithoutBraces)));
            });
    }
}

}
