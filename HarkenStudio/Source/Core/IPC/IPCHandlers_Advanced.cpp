#include "IPCServerInternal.h"
#include "PackGenerationRecord.h"
#include "../CommandErrors.h"
#include <QDateTime>
#include <optional>
#include <climits>

namespace harken::studio {


void IPCServer::registerAdvancedHandlers()
{
    registerDesktopHandler("get_ui_operation");
    registerDesktopHandler("open_context_menu");
    registerDesktopHandler("list_ui_windows");

    commandHandlers_["compare_files"] = [this](const QJsonObject& args) {
        QString refPath = args["reference_path"].toString();
        QString repPath = args["candidate_path"].toString();
        if (args.size() != 2 || refPath.isEmpty() || repPath.isEmpty())
            return errorResponse(CommandError::kInvalidArguments, "reference_path and candidate_path are required file paths");

        bridge::FileCompareResult result;
        if (!bridge::compareFiles(refPath, repPath, result))
            return errorResponse(CommandError::kCompareFailed, "Cannot read the reference or candidate file");
        QJsonObject r;
        r["identical"] = result.identical;
        r["compared_bytes"] = static_cast<qint64>(result.comparedBytes);
        r["different_bytes"] = static_cast<qint64>(result.differentBytes);
        r["length_match"] = result.lengthMatch;
        return successResponse(r);
    };

    const auto execErrorDomain = [](const QJsonObject& args) -> std::optional<int> {
        if (!args.contains("domain")) return -1;
        const QStringList domains{"Music", "Stop", "Lifecycle", "Dispatch", "Gate"};
        const int index = domains.indexOf(args.value("domain").toString());
        if (index < 0) return std::nullopt;
        return index;
    };
    commandHandlers_["get_exec_errors"] = [this, execErrorDomain](const QJsonObject& args) {
        if (args.contains("clear"))
            return errorResponse(CommandError::kInvalidArguments, "Use clear_exec_errors to clear execution errors");
        if (!engine_) return errorResponse(CommandError::kNotInit, "Audio engine not initialized");
        const auto domain = execErrorDomain(args);
        if (!domain)
            return errorResponse(CommandError::kInvalidArguments, "domain must be Music, Stop, Lifecycle, Dispatch or Gate");
        const auto countValue = args.value("max_count");
        const qint64 count = args.contains("max_count") ? countValue.toInteger(-1) : 50;
        if (count < 0 || count > INT_MAX
            || (args.contains("max_count") && (!countValue.isDouble() || countValue.toDouble() != count)))
            return errorResponse(CommandError::kInvalidArguments, "max_count must be a non-negative integer");
        static const char* const names[] = {"Music", "Stop", "Lifecycle", "Dispatch", "Gate"};
        const auto errors = engine_->recentExecErrors(static_cast<int>(count), *domain);
        QJsonArray entries;
        for (const auto& error : errors) {
            entries.append(QJsonObject{
                {"domain", names[static_cast<int>(error.domain)]},
                {"severity", static_cast<int>(error.severity)},
                {"runtime_object_id", static_cast<qint64>(error.objectID)},
                {"playing_id", static_cast<qint64>(error.playingID)},
                {"object_name", error.objectName}, {"error_type", error.errorType},
                {"message", error.message}, {"timestamp_ms", static_cast<double>(error.timestampMs)}
            });
        }
        return successResponse(QJsonObject{{"errors", entries}, {"count", entries.size()}});
    };
    commandHandlers_["clear_exec_errors"] = [this, execErrorDomain](const QJsonObject& args) {
        if (!engine_) return errorResponse(CommandError::kNotInit, "Audio engine not initialized");
        if (args.size() != args.contains("domain"))
            return errorResponse(CommandError::kInvalidArguments, "Only the optional domain argument is supported");
        const auto domain = execErrorDomain(args);
        if (!domain)
            return errorResponse(CommandError::kInvalidArguments, "domain must be Music, Stop, Lifecycle, Dispatch or Gate");
        engine_->clearExecErrors(*domain);
        return successResponse(QJsonObject{{"cleared", true}});
    };

    commandHandlers_["get_format_version"] = [this](const QJsonObject&) {
        auto* project = ProjectManager::instance().currentProject();
        if (!project)
            return errorResponse(CommandError::kNoProjectOpen, "No project is open");
        QJsonObject r;
        r["schema_version"] = MigrationManager::CURRENT_PROJECT_SCHEMA_VERSION;
        r["current_schema_version"] = MigrationManager::CURRENT_PROJECT_SCHEMA_VERSION;
        return successResponse(r);
    };

    commandHandlers_["get_file_watch_status"] = [this](const QJsonObject&) {
        auto* fw = ProjectManager::instance().fileWatcher();
        QJsonObject r;
        r["watching"] = fw->isWatching();
        r["debounce_ms"] = fw->debounceInterval();
        return successResponse(r);
    };

    registerDesktopHandler("get_ui_tree");
    registerDesktopHandler("find_widget");
    registerDesktopHandler("grab_widget");
    registerDesktopHandler("get_focused_widget");
    registerDesktopHandler("get_last_interacted_widget");

    registerDesktopHandler("get_widget_value");
    registerDesktopHandler("get_widget_children");
    registerDesktopHandler("get_table_data");
    registerDesktopHandler("get_list_items");
    registerDesktopHandler("get_tree_data");

    registerDesktopHandler("click_widget");
    registerDesktopHandler("key_press");
    registerDesktopHandler("set_widget_value");
    registerDesktopHandler("select_table_row");
    registerDesktopHandler("trigger_menu_action");
    registerDesktopHandler("answer_dialog");

    registerDesktopHandler("flush_ui_events");
}


QJsonObject IPCServer::handleAIResponse(const QJsonObject& args)
{
    QString text = args["text"].toString();
    
    if (text.isEmpty())
    {
        return errorResponse(CommandError::kInvalidArguments, "Response text is required");
    }
    
    emit aiResponseReceived(text);

    qDebug() << "AI Response received:" << text.left(50) << "...";

    return successResponse(QJsonObject{{"received", true}});
}

QJsonObject IPCServer::handleAIEvent(const QJsonObject& args)
{
    const QString kind = args.value("kind").toString();
    if (kind.isEmpty())
        return errorResponse(CommandError::kInvalidArguments, "ai_event requires a 'kind' field");

    emit aiAgentEvent(args);
    qDebug() << "AI Event received:" << kind;

    return successResponse(QJsonObject{{"received", true}});
}


}
