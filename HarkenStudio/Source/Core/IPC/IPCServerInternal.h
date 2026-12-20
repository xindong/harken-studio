#pragma once

#include "IPCServer.h"
#include "ActionManager.h"
#include "AudioEngine.h"
#include "RuntimeBridge/IpcBridge.h"
#include "RuntimeBridge/DiagnosticsBridge.h"
#include "ProjectManager.h"
#include <cstring>
#include <QThread>
#include <QTimer>
#include <QPointer>
#include <QCoreApplication>
#include <QDir>
#include "Tooling/Harkenizer/Core/ProjectPackExporter.h"
#include "UndoCommands.h"
#include "AuditionManager.h"
#include "MigrationManager.h"
#include "HarkenMath.h"

#include "AssetPipeline/AssetTypes.h"
#include "AssetPipeline/AssetRegistry.h"
#include "AssetPipeline/AssetImporter.h"
#include "AssetPipeline/MediaPool.h"
#include "AssetPipeline/AssetGarbageCollector.h"
#include "AssetPipeline/ImportAssetsCommand.h"
#include "AssetPipeline/PathUtils.h"

#ifdef GetObject
#undef GetObject
#endif

#include "Components/VAudio.h"
#include "Components/VMixNode.h"
#include "Components/VAction.h"
#include "Components/VBus.h"

#include "../../ObjectQuery/ObjectQuery.h"
#include "../../ObjectQuery/ObjectSearchIndex.h"

#include <QDebug>
#include <QJsonArray>
#include <QBuffer>
#include <QHostAddress>
#include <QFileInfo>
#include <QDateTime>
#include <QSet>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace harken::studio {

ProjectItem* findItemByPath(ProjectItem* root, const QString& path);
ProjectItem* findItemByNameRecursive(ProjectItem* item, const QString& name);
QString itemTypeToString(ProjectItem::Type type);
std::optional<ProjectItem::Type> stringToItemType(const QString& typeStr);



}
