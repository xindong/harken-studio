#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringView>

#include <optional>

namespace harken::studio {

struct ProjectData;
struct ProjectItem;

std::optional<QJsonObject> buildObjectDocument(const ProjectData& project,
                                               const ProjectItem& item,
                                               QString* error = nullptr);

bool isValidJsonPointer(QStringView pointer);

QJsonValue resolveJsonPointer(const QJsonValue& root,
                              QStringView pointer,
                              bool* valid = nullptr);

}
