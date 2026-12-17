
#include "ObjectReferencePicker.h"

#include "Core/ActionManager.h"
#include "Core/ItemTypeCatalog.h"
#include "Widgets/Selector/ObjectRefWidget.h"

#include <QHBoxLayout>
#include <QJsonObject>

namespace harken::studio {

ObjectReferencePicker::ObjectReferencePicker(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("objectReferencePicker"));

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    refWidget_ = new ObjectRefWidget(this);
    refWidget_->setFilterType(ProjectItem::Type::Sound);
    layout->addWidget(refWidget_, 1);

    connect(refWidget_, &ObjectRefWidget::refChanged, this,
            [this](const RefId& ref) { onObjectPicked(ref.guid); });
}

ObjectReferencePicker::~ObjectReferencePicker() = default;


void ObjectReferencePicker::setFilterType(ProjectItem::Type t)
{
    refWidget_->setFilterType(t);
}

ProjectItem::Type ObjectReferencePicker::filterType() const noexcept
{
    return refWidget_->filterType();
}

void ObjectReferencePicker::setCurrentGuid(const QUuid& guid)
{
    refWidget_->setCurrentGuid(guid);
}

QUuid ObjectReferencePicker::currentGuid() const noexcept
{
    return refWidget_->currentGuid();
}


void ObjectReferencePicker::bindProjectItem(ProjectItem* item)
{
    boundObjectGuid_ = item ? item->guid() : QUuid();
}


void ObjectReferencePicker::onObjectPicked(const QUuid& guid)
{
    emit objectChanged(guid);

    if (actionFieldName_.isEmpty() || actionId_.isEmpty()) return;
    if (boundObjectGuid_.isNull()) return;

    auto camelToSnake = [](const QString& camel) -> QString {
        QString out;
        out.reserve(camel.size() + 4);
        for (int i = 0; i < camel.size(); ++i) {
            const QChar c = camel[i];
            if (c.isUpper() && i > 0 && camel[i - 1].isLower())
                out.append(QChar('_'));
            out.append(c.toLower());
        }
        return out;
    };
    const QString argKey = camelToSnake(actionFieldName_);

    QJsonObject args;
    args.insert(QStringLiteral("guid"), boundObjectGuid_.toString(QUuid::WithoutBraces));
    args.insert(argKey, guid.isNull() ? QString() : guid.toString(QUuid::WithoutBraces));

    ActionManager::instance().execute(
        actionId_, args, ActionSource::Internal);
}


ProjectItem::Type ObjectReferencePicker::parseTypeString(const QString& s) noexcept
{
    return ItemTypeCatalog::parseTypeName(s, Qt::CaseSensitive, false)
        .value_or(ProjectItem::Type::Sound);
}
}
