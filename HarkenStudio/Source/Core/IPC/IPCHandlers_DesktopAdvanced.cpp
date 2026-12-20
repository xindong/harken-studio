#include "IPCDesktopInternal.h"
#include "PackGenerationRecord.h"
#include "DesktopWidgetTargets.h"
#include "../CommandErrors.h"
#include <QApplication>
#include <QPlainTextEdit>
#include <QDateTime>
#include <QMenu>
#include <QToolButton>
#include <QAction>
#include <QInputDialog>
#include <QFileDialog>
#include <QMessageBox>
#include <QDialogButtonBox>
#include <QDialog>
#include <QItemSelectionModel>
#include <QAbstractScrollArea>
#include <QContextMenuEvent>
#include <cmath>
#include <climits>

namespace harken::studio {


QJsonObject IPCServer::queueDesktopOperation(QWidget* widget,
    std::function<QJsonObject(QWidget*)> operation, QJsonObject details)
{
    const QPointer<IPCServer> server = this;
    return queueDesktopWidgetOperation(widget, std::move(operation), std::move(details), [server] {
        if (!server) return QJsonObject{{"status", "error"}, {"code", CommandError::kSessionClosed},
            {"message", "The desktop command session ended before the operation ran."}};
        if (!server->mainWindow_ || server->appState_ != AppState::Ready)
            return server->errorResponse(CommandError::kInvalidState, "The desktop is no longer ready for UI interaction.");
        if (PackGenerationRecordStore::instance().isExporting())
            return server->errorResponse(CommandError::kPackBuildInProgress, "Pack export started before the queued UI operation ran.");
        if (server->projectManager_ && server->projectManager_->isClosing())
            return server->errorResponse(CommandError::kProjectClosing, "The project started closing before the queued UI operation ran.");
        if (server->projectOpening_ && server->projectOpening_())
            return server->errorResponse(CommandError::kProjectOpening, "A project started opening before the queued UI operation ran.");
        return QJsonObject{};
    });
}

void IPCServer::registerDesktopAdvancedHandlers()
{
    registerDesktopHandler("list_ui_windows", [this](const QJsonObject&) {
        QJsonArray windows;
        for (auto* window : QApplication::topLevelWidgets())
            windows.append(serializeWidget(window, 0, 0));
        return successResponse({{"windows", windows}, {"count", windows.size()}});
    });
    registerDesktopHandler("get_ui_operation", [](const QJsonObject& args) {
        return desktopUiOperation(args.value("operation_id").toString());
    });
    registerDesktopHandler("open_context_menu", [this](const QJsonObject& args) {
        QJsonObject error;
        QWidget* target = resolveDesktopWidget(args, &error, true);
        if (!target) return error;
        if (target->contextMenuPolicy() == Qt::NoContextMenu
            || target->contextMenuPolicy() == Qt::PreventContextMenu)
            return errorResponse(CommandError::kContextMenuUnavailable, "The target widget disables context menus.");
        QWidget* receiver = target;
        if (auto* area = qobject_cast<QAbstractScrollArea*>(target)) receiver = area->viewport();
        QPoint position;
        if (args.contains("x") && args.contains("y"))
            position = QPoint(args.value("x").toInt(), args.value("y").toInt());
        else
            position = receiver->rect().center();
        if (!receiver->rect().contains(position))
            return errorResponse(CommandError::kInvalidArguments, "Context menu coordinates must be inside the widget.");
        const QPointer<QWidget> safeReceiver = receiver;
        return queueDesktopOperation(target, [position, safeReceiver](QWidget*) {
            if (!safeReceiver)
                return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleWidget},
                    {"message", "The context menu receiver no longer exists."}};
            QContextMenuEvent event(QContextMenuEvent::Other, position, safeReceiver->mapToGlobal(position));
            QCoreApplication::sendEvent(safeReceiver, &event);
            return QJsonObject{};
        }, {{"x", position.x()}, {"y", position.y()}});
    });
    registerDesktopHandler("get_ui_tree", [this](const QJsonObject& args) { return handleGetUiTree(args); });
    registerDesktopHandler("find_widget", [this](const QJsonObject& args) { return handleFindWidget(args); });
    registerDesktopHandler("grab_widget", [this](const QJsonObject& args) { return handleGrabWidget(args); });
    registerDesktopHandler("get_focused_widget", [this](const QJsonObject& args) { return handleGetFocusedWidget(args); });
    registerDesktopHandler("get_last_interacted_widget", [this](const QJsonObject& args) { return handleGetLastInteractedWidget(args); });
    registerDesktopHandler("get_widget_value", [this](const QJsonObject& args) { return handleGetWidgetValue(args); });
    registerDesktopHandler("get_widget_children", [this](const QJsonObject& args) { return handleGetWidgetChildren(args); });
    registerDesktopHandler("get_table_data", [this](const QJsonObject& args) { return handleGetTableData(args); });
    registerDesktopHandler("get_list_items", [this](const QJsonObject& args) { return handleGetListItems(args); });
    registerDesktopHandler("get_tree_data", [this](const QJsonObject& args) { return handleGetTreeData(args); });
    registerDesktopHandler("click_widget", [this](const QJsonObject& args) { return handleClickWidget(args); });
    registerDesktopHandler("key_press", [this](const QJsonObject& args) { return handleKeyPress(args); });
    registerDesktopHandler("set_widget_value", [this](const QJsonObject& args) { return handleSetWidgetValue(args); });
    registerDesktopHandler("select_table_row", [this](const QJsonObject& args) { return handleSelectTableRow(args); });
    registerDesktopHandler("trigger_menu_action", [this](const QJsonObject& args) { return handleTriggerMenuAction(args); });
    registerDesktopHandler("answer_dialog", [this](const QJsonObject& args) { return handleAnswerDialog(args); });
    registerDesktopHandler("flush_ui_events", [this](const QJsonObject& args) { return handleFlushUIEvents(args); });
}

QJsonObject IPCServer::handleGetFocusedWidget(const QJsonObject& )
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QWidget* focused = QApplication::focusWidget();
    if (!focused)
        return successResponse(QJsonObject{
            {"has_focus", false},
            {"hint", "Click on a widget first, then call get_focused_widget"}
        });

    QWidget* named = focused;
    while (named && named->objectName().isEmpty())
        named = named->parentWidget();

    const QString panel = ipcFocusedWidgetKnownPanelName(focused);

    QWidget* target = named ? named : focused;
    QJsonObject result = serializeWidget(target, 0, 0);
    result["has_focus"] = true;
    result["path"] = widgetPath(target);

    if (!panel.isEmpty())
        result["panel"] = panel;

    if (named && named != focused) {
        result["raw_focus_type"] = QString::fromLatin1(focused->metaObject()->className());
        result["focused_widget_id"] = desktopWidgetId(focused);
    }

    return successResponse(result);
}

QJsonObject IPCServer::handleGetLastInteractedWidget(const QJsonObject& )
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QWidget* widget = mainWindow_->lastInteractedWidget();
    if (!widget)
        return successResponse(QJsonObject{
            {"has_interaction", false},
            {"hint", "Interact with a widget (click/scroll) first, then call get_last_interacted_widget"}
        });

    const QString panel = ipcLastInteractedWidgetKnownPanelName(widget);

    QJsonObject result = serializeWidget(widget, 0, 0);
    result["has_interaction"] = true;
    result["path"] = widgetPath(widget);
    result["interaction_type"] = mainWindow_->lastInteractionType();
    result["interaction_time_ms"] = mainWindow_->lastInteractionTimeMs();

    qint64 age = QDateTime::currentMSecsSinceEpoch() - mainWindow_->lastInteractionTimeMs();
    result["age_ms"] = age;

    if (!panel.isEmpty())
        result["panel"] = panel;

    return successResponse(result);
}

QJsonObject IPCServer::handleGetUiTree(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    const int maxDepth = args.value("depth").toInt(3);
    QJsonObject error;
    QWidget* rootWidget = resolveDesktopWidget(args, &error, false, mainWindow_);
    if (!rootWidget) return error;

    QJsonObject tree = serializeWidget(rootWidget, 0, maxDepth);
    return successResponse(tree);
}

QJsonObject IPCServer::handleFindWidget(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QString nameFilter = args["name"].toString();
    QString textFilter = args["text"].toString();
    QString typeFilter = args["type"].toString();
    bool visibleOnly = !args.contains("visible_only") || args["visible_only"].toBool(true);

    if (nameFilter.isEmpty() && textFilter.isEmpty() && typeFilter.isEmpty())
        return errorResponse(CommandError::kMissingFilter,
                             "At least one of name, text, or type is required");

    QWidget* scope = nullptr;
    if (args.contains("scope_widget_id")) {
        QJsonObject error;
        scope = resolveDesktopWidget({{"widget_id", args.value("scope_widget_id")}}, &error);
        if (!scope) return error;
    }
    const auto allWidgets = desktopWidgets();
    QJsonArray matches;
    const int limit = args.value("limit").toInt(50);
    int total = 0;

    for (auto* w : allWidgets) {
        if (scope && scope != w && !scope->isAncestorOf(w)) continue;
        if (visibleOnly && !w->isVisible())
            continue;

        bool match = true;
        if (!nameFilter.isEmpty() && w->objectName() != nameFilter)
            match = false;
        if (match && !typeFilter.isEmpty()) {
            if (QString::fromLatin1(w->metaObject()->className()) != typeFilter)
                match = false;
        }
        if (match && !textFilter.isEmpty()) {
            QString txt = widgetText(w);
            if (!txt.contains(textFilter, Qt::CaseInsensitive))
                match = false;
        }

        if (match) {
            ++total;
            if (matches.size() >= limit) continue;
            QJsonObject item = serializeWidget(w, 0, 0);
            item["path"] = widgetPath(w);
            matches.append(item);

        }
    }

    QJsonObject result;
    result["count"] = matches.size();
    result["total"] = total;
    result["truncated"] = total > matches.size();
    result["widgets"] = matches;
    return successResponse(result);
}

QJsonObject IPCServer::handleGrabWidget(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error);
    if (!target) return error;
    const QString name = target->objectName();

    QPixmap pixmap = target->grab();
    if (pixmap.isNull())
        return errorResponse(CommandError::kGrabFailed, "QWidget::grab() returned null pixmap");

    int maxWidth = args.contains("max_width") ? args["max_width"].toInt() : 1920;
    if (pixmap.width() > maxWidth)
        pixmap = pixmap.scaledToWidth(maxWidth, Qt::SmoothTransformation);

    QByteArray pngData;
    QBuffer buffer(&pngData);
    buffer.open(QIODevice::WriteOnly);
    pixmap.save(&buffer, "PNG");
    buffer.close();

    QJsonObject result;
    result["image_base64"] = QString::fromLatin1(pngData.toBase64());
    result["format"] = QStringLiteral("png");
    result["width"] = pixmap.width();
    result["height"] = pixmap.height();
    result["widget_name"] = name;
    result["widget_id"] = desktopWidgetId(target);
    return successResponse(result);
}

QJsonObject IPCServer::handleClickWidget(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error, true);
    if (!target) return error;
    const QString name = target->objectName();
    QString buttonStr = args["button"].toString("left").toLower();
    if (buttonStr != "left" && buttonStr != "right" && buttonStr != "middle")
        return errorResponse(CommandError::kInvalidArguments, "button must be left, right or middle");
    Qt::MouseButton button = Qt::LeftButton;
    if (buttonStr == "right")
        button = Qt::RightButton;
    else if (buttonStr == "middle")
        button = Qt::MiddleButton;

    bool doubleClick = args["double_click"].toBool(false);
    QWidget* receiver = target;
    if (auto* area = qobject_cast<QAbstractScrollArea*>(target)) receiver = area->viewport();
    const QPoint position = args.contains("x") && args.contains("y")
        ? QPoint(args.value("x").toInt(), args.value("y").toInt()) : receiver->rect().center();
    if (!receiver->rect().contains(position))
        return errorResponse(CommandError::kInvalidArguments, "Click coordinates must be inside the widget or scroll area viewport.");
    const QPointer<QWidget> safeReceiver = receiver;
    return queueDesktopOperation(target, [button, doubleClick, position, safeReceiver](QWidget*) {
        const QPointer<QWidget> safe = safeReceiver;
        if (!safe)
            return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleWidget},
                {"message", "The click receiver no longer exists."}};
        if (!safe->rect().contains(position))
            return QJsonObject{{"status", "error"}, {"code", CommandError::kInvalidArguments},
                {"message", "Click coordinates are outside the current widget or scroll area viewport."}};
        const QPointF local(position);
        const QPointF global = safe->mapToGlobal(position);
        QMouseEvent press(QEvent::MouseButtonPress, local, global, button, button, Qt::NoModifier);
        QCoreApplication::sendEvent(safe, &press);
        if (!safe) return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleWidget},
            {"message", "The widget was destroyed before mouse release."}};
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(safe, &release);
        if (doubleClick) {
            if (!safe) return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleWidget},
                {"message", "The widget was destroyed before the double click."}};
            QMouseEvent second(QEvent::MouseButtonDblClick, local, global, button, button, Qt::NoModifier);
            QCoreApplication::sendEvent(safe, &second);
            if (safe) {
                QMouseEvent finalRelease(QEvent::MouseButtonRelease, local, global, button, Qt::NoButton, Qt::NoModifier);
                QCoreApplication::sendEvent(safe, &finalRelease);
            }
        }
        return QJsonObject{};
    }, {{"widget_name", name}, {"button", buttonStr}, {"double_click", doubleClick},
        {"x", position.x()}, {"y", position.y()}});
}

QJsonObject IPCServer::handleKeyPress(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    if (!args.contains("key"))
        return errorResponse(CommandError::kInvalidArguments, "key is required",
                             "Provide Qt::Key enum value (e.g. 32=Space, 16777220=Return)");

    const auto keyValue = args.value("key");
    const qint64 keyNumber = keyValue.toInteger(-1);
    if (!keyValue.isDouble() || keyNumber <= 0 || keyNumber > INT_MAX || keyValue.toDouble() != keyNumber)
        return errorResponse(CommandError::kInvalidArguments, "key must be a positive Qt key integer");
    const int key = static_cast<int>(keyNumber);
    Qt::KeyboardModifiers modifiers = Qt::NoModifier;
    if (args.contains("modifiers")) {
        const auto value = args.value("modifiers");
        const qint64 number = value.toInteger(-1);
        if (!value.isDouble() || number < 0 || number > INT_MAX || value.toDouble() != number
            || (number & ~static_cast<qint64>(Qt::KeyboardModifierMask)) != 0)
            return errorResponse(CommandError::kInvalidArguments, "modifiers must contain only Qt keyboard modifier flags");
        modifiers = static_cast<Qt::KeyboardModifiers>(static_cast<int>(number));
    }

    QString text;
    if (key >= 0x20 && key <= 0x7E)
        text = modifiers.testFlag(Qt::ShiftModifier) ? QChar(key) : QChar(key).toLower();

    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error, true,
        QApplication::focusWidget() ? QApplication::focusWidget() : mainWindow_);
    if (!target) return error;
    return queueDesktopOperation(target, [key, modifiers, text](QWidget* widget) {
        const QPointer<QWidget> safe = widget;
        QKeyEvent press(QEvent::KeyPress, key, modifiers, text);
        QCoreApplication::sendEvent(widget, &press);
        if (!safe) return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleWidget},
            {"message", "The widget was destroyed before key release."}};
        QKeyEvent release(QEvent::KeyRelease, key, modifiers, text);
        QCoreApplication::sendEvent(safe, &release);
        return QJsonObject{};
    }, {{"key", key}, {"modifiers", static_cast<int>(modifiers)}});
}

QJsonObject IPCServer::handleSetWidgetValue(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");
    if (PackGenerationRecordStore::instance().isExporting())
        return errorResponse("BUSY", "Wait for the current export to finish");
    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error, true);
    if (!target) return error;
    const QString name = target->objectName();
    if (!args.contains("value"))
        return errorResponse(CommandError::kInvalidArguments, "value is required");
    const QPointer<QWidget> safeTarget = target;
    const QString typeName = QString::fromLatin1(target->metaObject()->className());
    const QJsonValue value = args.value("value");
    const auto validNumber = [&](double minimum, double maximum, bool integer = false) {
        const double number = value.toDouble();
        return value.isDouble() && std::isfinite(number) && number >= minimum && number <= maximum
            && (!integer || std::trunc(number) == number);
    };
    const auto invalidValue = [&]() {
        return errorResponse(CommandError::kInvalidValue, "value must match the widget type and allowed range");
    };
    if (auto* slider = qobject_cast<QSlider*>(target)) {
        if (!validNumber(slider->minimum(), slider->maximum(), true)) return invalidValue();
        slider->setValue(value.toInt());
    } else if (auto* spin = qobject_cast<QSpinBox*>(target)) {
        if (spin->isReadOnly()) return errorResponse(CommandError::kWidgetReadOnly, "Widget is read-only");
        if (!validNumber(spin->minimum(), spin->maximum(), true)) return invalidValue();
        spin->setValue(value.toInt());
    } else if (auto* spin = qobject_cast<QDoubleSpinBox*>(target)) {
        if (spin->isReadOnly()) return errorResponse(CommandError::kWidgetReadOnly, "Widget is read-only");
        if (!validNumber(spin->minimum(), spin->maximum())) return invalidValue();
        spin->setValue(value.toDouble());
    } else if (auto* edit = qobject_cast<QLineEdit*>(target)) {
        if (edit->isReadOnly()) return errorResponse(CommandError::kWidgetReadOnly, "Widget is read-only");
        if (!value.isString() || value.toString().size() > edit->maxLength()) return invalidValue();
        edit->setText(value.toString());
    } else if (auto* edit = qobject_cast<QPlainTextEdit*>(target)) {
        if (edit->isReadOnly()) return errorResponse(CommandError::kWidgetReadOnly, "Widget is read-only");
        if (!value.isString()) return invalidValue();
        edit->setPlainText(value.toString());
    } else if (auto* combo = qobject_cast<QComboBox*>(target)) {
        if (value.isDouble()) {
            if (!validNumber(0, combo->count() - 1, true)) return invalidValue();
            combo->setCurrentIndex(value.toInt());
        } else {
            if (!value.isString()) return invalidValue();
            const int index = combo->findText(value.toString());
            if (index < 0 && !combo->isEditable()) return invalidValue();
            if (index >= 0) combo->setCurrentIndex(index);
            else combo->setEditText(value.toString());
        }
    } else if (auto* slider = qobject_cast<ParameterSlider*>(target)) {
        if (!validNumber(slider->minimum(), slider->maximum())) return invalidValue();
        slider->simulateValueChange(value.toDouble());
    } else if (auto* list = qobject_cast<QListWidget*>(target)) {
        if (!validNumber(-1, list->count() - 1, true)) return invalidValue();
        list->setCurrentRow(value.toInt());
    } else if (auto* button = qobject_cast<QAbstractButton*>(target); button && button->isCheckable()) {
        if (!value.isBool()) return invalidValue();
        button->setChecked(value.toBool());
    } else {
        return errorResponse(CommandError::kUnsupportedWidget, "Widget does not expose a supported editable value");
    }
    QJsonObject result{{"widget_name", name}, {"widget_type", typeName}};
    if (safeTarget)
        result.insert("state", serializeWidget(safeTarget.data(), 0, 0));
    return successResponse(result);
}

QJsonObject IPCServer::handleSelectTableRow(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* widget = resolveDesktopWidget(args, &error, true);
    if (!widget) return error;
    const QString name = widget->objectName();

    auto* table = qobject_cast<QTableWidget*>(widget);
    if (!table)
        return errorResponse(CommandError::kTypeMismatch,
                             QString("Widget '%1' is %2, not QTableWidget")
                                 .arg(name, QString::fromLatin1(widget->metaObject()->className())));

    const int rowCount = table->rowCount();
    if (rowCount == 0)
        return errorResponse(CommandError::kEmptyTable, QString("Table '%1' has no rows").arg(name));

    int targetRow = -1;
    if (args.contains("row")) {
        targetRow = args["row"].toInt();
        if (targetRow < 0 || targetRow >= rowCount)
            return errorResponse(CommandError::kRowOutOfRange,
                                 QString("row %1 out of range [0,%2)").arg(targetRow).arg(rowCount));
    } else if (args.contains("match_text")) {
        const QString matchText = args["match_text"].toString();
        const bool contains = args.value("match_contains").toBool(false);
        int matchCol = -1;
        if (args.contains("match_column")) {
            const QJsonValue mc = args["match_column"];
            if (mc.isDouble()) {
                matchCol = mc.toInt();
                if (matchCol < 0 || matchCol >= table->columnCount())
                    return errorResponse(CommandError::kColumnOutOfRange, "match_column is outside the table columns.");
            } else {
                const QString hdr = mc.toString();
                for (int c = 0; c < table->columnCount(); ++c) {
                    auto* hi = table->horizontalHeaderItem(c);
                    if (hi && hi->text().compare(hdr, Qt::CaseInsensitive) == 0) { matchCol = c; break; }
                }
                if (matchCol < 0)
                    return errorResponse(CommandError::kColumnNotFound, QString("No column header '%1'").arg(hdr));
            }
        }
        for (int r = 0; r < rowCount; ++r) {
            const int cStart = matchCol >= 0 ? matchCol : 0;
            const int cEnd   = matchCol >= 0 ? matchCol + 1 : table->columnCount();
            for (int c = cStart; c < cEnd; ++c) {
                auto* it = table->item(r, c);
                if (!it) continue;
                const bool hit = contains ? it->text().contains(matchText, Qt::CaseInsensitive)
                                          : it->text().compare(matchText, Qt::CaseInsensitive) == 0;
                if (hit) {
                    if (targetRow >= 0)
                        return errorResponse(CommandError::kAmbiguousRow, "Several rows match. Specify an exact row index.");
                    targetRow = r;
                    break;
                }
            }
        }
        if (targetRow < 0)
            return errorResponse(CommandError::kNoMatch, QString("No row matches '%1'").arg(matchText));
    } else {
        return errorResponse(CommandError::kInvalidArguments, "row or match_text is required");
    }

    QPointer<QTableWidget> safeTable = table;
    const int row = targetRow;
    QMetaObject::invokeMethod(mainWindow_, [safeTable, row]() {
        if (!safeTable) return;
        QTableWidget* t = safeTable.data();
        t->setCurrentCell(row, 0, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        if (safeTable)
            if (auto* it = safeTable->item(row, 0)) safeTable->scrollToItem(it);
    }, Qt::DirectConnection);

    QJsonObject result;
    result["name"] = name;
    result["selected_row"] = targetRow;
    result["row_count"] = rowCount;
    return successResponse(result);
}

QJsonObject IPCServer::handleTriggerMenuAction(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QString actionText = args["action_text"].toString();
    if (actionText.isEmpty())
        return errorResponse(CommandError::kInvalidArguments, "action_text is required",
                             "Provide the menu item text to trigger");

    auto stripAmp = [](QString s) { return s.remove(QChar('&')); };

    QMenu* menu = nullptr;
    QWidget* owner = nullptr;
    if (args.contains("name") || args.contains("widget_id")) {
        QJsonObject error;
        owner = resolveDesktopWidget(args, &error, true);
        if (!owner) return error;
        if (auto* tool = qobject_cast<QToolButton*>(owner)) menu = tool->menu();
        else if (auto* button = qobject_cast<QPushButton*>(owner)) menu = button->menu();
        else menu = qobject_cast<QMenu*>(owner);
        if (!menu) return errorResponse(CommandError::kNoMenu, "The target widget has no attached menu.");
    } else {
        menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        owner = menu;
        if (!menu) return errorResponse(CommandError::kNoActiveMenu, "No active popup menu. Provide a button target or call open_context_menu first.");
    }

    QAction* target = nullptr;
    QStringList available;
    for (QAction* a : menu->actions()) {
        if (a->isSeparator()) continue;
        QString t = stripAmp(a->text());
        available << t;
        if (t.compare(actionText, Qt::CaseInsensitive) == 0) {
            if (target) return errorResponse(CommandError::kAmbiguousAction, "Several menu actions have this text.");
            target = a;
        }
    }
    if (!target)
        return errorResponse(CommandError::kActionNotFound,
                             QString("No menu action '%1'").arg(actionText),
                             QString("Available: %1").arg(available.join(QStringLiteral(", "))));

    if (!target->isEnabled() || !target->isVisible())
        return errorResponse(CommandError::kActionUnavailable, "The menu action is disabled or hidden");
    const bool isPopup = (menu == QApplication::activePopupWidget());
    const QPointer<QMenu> safeMenu = menu;
    const QPointer<QAction> safeAction = target;
    return queueDesktopOperation(owner, [safeMenu, safeAction, isPopup](QWidget*) {
        if (!safeAction || !safeMenu)
            return QJsonObject{{"status", "error"}, {"code", CommandError::kStaleAction}, {"message", "The menu action no longer exists."}};
        if (!safeAction->isEnabled() || !safeAction->isVisible())
            return QJsonObject{{"status", "error"}, {"code", CommandError::kActionUnavailable}, {"message", "The menu action became disabled or hidden."}};
        if (isPopup) {
            if (safeMenu != QApplication::activePopupWidget())
                return QJsonObject{{"status", "error"}, {"code", CommandError::kNoActiveMenu}, {"message", "The popup menu closed before the action could run."}};
            safeMenu->setActiveAction(safeAction);
            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QCoreApplication::sendEvent(safeMenu, &press);
            if (safeMenu) {
                QKeyEvent release(QEvent::KeyRelease, Qt::Key_Return, Qt::NoModifier);
                QCoreApplication::sendEvent(safeMenu, &release);
            }
        } else {
            safeAction->trigger();
        }
        return QJsonObject{};
    }, {{"action_text", stripAmp(target->text())}, {"mode", isPopup ? "popup" : "button"}});
}

QJsonObject IPCServer::handleAnswerDialog(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");
    QWidget* modal = QApplication::activeModalWidget();
    if (!modal)
        return errorResponse(CommandError::kNoActiveDialog, "No active modal dialog");
    if (args.contains("response") && !args.value("response").isString())
        return errorResponse(CommandError::kInvalidArguments, "response must be a string");
    const QString response = args.value("response").toString(QStringLiteral("accept")).trimmed().toLower();
    const bool reject = response == "reject" || response == "cancel";
    const bool accept = response == "accept" || response == "ok";
    if (args.contains("text")) {
        auto* input = qobject_cast<QInputDialog*>(modal);
        if (reject || !input || input->inputMode() != QInputDialog::TextInput)
            return errorResponse(CommandError::kInvalidArguments, "text is only supported when accepting a text input dialog.");
    }
    if (args.contains("path") && (reject || !qobject_cast<QFileDialog*>(modal)))
        return errorResponse(CommandError::kInvalidArguments, "path is only supported when accepting a file dialog.");
    const QString dialogType = QString::fromLatin1(modal->metaObject()->className());
    const QPointer<QWidget> safe = modal;
    QString applied;
    if (auto* message = qobject_cast<QMessageBox*>(modal)) {
        QAbstractButton* button = nullptr;
        for (auto* candidate : message->buttons()) {
            QString text = candidate->text();
            text.remove(QChar('&'));
            if (text.compare(response, Qt::CaseInsensitive) == 0) {
                button = candidate;
                break;
            }
        }
        if (!button) {
            if (response == "yes") button = message->button(QMessageBox::Yes);
            else if (response == "no") button = message->button(QMessageBox::No);
            else if (response == "ok") button = message->button(QMessageBox::Ok);
            else if (reject) button = message->button(QMessageBox::Cancel);
            else if (response == "accept") button = message->defaultButton();
        }
        if (!button || !button->isEnabled())
            return errorResponse(CommandError::kInvalidResponse, "response must name an enabled button on the active message box");
        button->click();
        applied = "messagebox";
    } else {
        if (!accept && !reject)
            return errorResponse(CommandError::kInvalidResponse, "response must be accept, ok, reject or cancel");
        if (auto* input = qobject_cast<QInputDialog*>(modal)) {
            if (!reject && args.contains("text")) {
                if (!args.value("text").isString() || input->inputMode() != QInputDialog::TextInput)
                    return errorResponse(CommandError::kInvalidArguments, "text requires a text input dialog and a string value");
                input->setTextValue(args.value("text").toString());
            }
            reject ? input->reject() : input->accept();
            applied = "input";
        } else if (auto* file = qobject_cast<QFileDialog*>(modal)) {
            if (!reject && args.contains("path")) {
                if (!args.value("path").isString() || args.value("path").toString().isEmpty())
                    return errorResponse(CommandError::kInvalidArguments, "path must be a non-empty string");
                const QString path = args.value("path").toString();
                file->setDirectory(file->fileMode() == QFileDialog::Directory ? path : QFileInfo(path).absolutePath());
                file->selectFile(path);
            }
            QDialog* dialog = file;
            reject ? dialog->reject() : dialog->accept();
            applied = "file";
        } else if (auto* dialog = qobject_cast<QDialog*>(modal)) {
            reject ? dialog->reject() : dialog->accept();
            applied = "dialog";
        } else {
            return errorResponse(CommandError::kUnsupportedDialog, QString("Unsupported modal widget type: %1").arg(dialogType));
        }
    }
    if (safe && safe->isVisible())
        return errorResponse(CommandError::kDialogNotClosed, "The dialog did not accept the supplied response or value");
    return successResponse(QJsonObject{{"dialog_type", dialogType},
        {"handled_as", applied}, {"response", response}});
}

QJsonObject IPCServer::handleGetWidgetValue(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error, false);
    if (!target) return error;
    const QString name = target->objectName();

    QJsonObject widgetState = serializeWidget(target, 0, 0);
    widgetState["path"] = widgetPath(target);

    return successResponse(widgetState);
}

QJsonObject IPCServer::handleGetWidgetChildren(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* target = resolveDesktopWidget(args, &error, false);
    if (!target) return error;
    const QString name = target->objectName();
    bool namedOnly = args.value("named_only").toBool(false);
    int maxDepth = args.value("depth").toInt(1);

    QJsonArray children;
    for (auto* child : target->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (namedOnly && child->objectName().isEmpty())
            continue;
        children.append(serializeWidget(child, 0, maxDepth));
    }

    QJsonObject result;
    result["parent"] = name;
    result["parent_type"] = QString::fromLatin1(target->metaObject()->className());
    result["count"] = children.size();
    result["children"] = children;
    return successResponse(result);
}

QJsonObject IPCServer::handleGetTableData(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* widget = resolveDesktopWidget(args, &error, false);
    if (!widget) return error;
    const QString name = widget->objectName();

    auto* table = qobject_cast<QTableWidget*>(widget);
    if (!table)
        return errorResponse(CommandError::kTypeMismatch,
                             QString("Widget '%1' is %2, not QTableWidget")
                                 .arg(name, QString::fromLatin1(widget->metaObject()->className())),
                             "Use get_widget_value for non-table widgets");

    int maxRows = qBound(0, args.value("max_rows").toInt(500), 5000);

    QJsonArray headers;
    for (int c = 0; c < table->columnCount(); ++c) {
        auto* hdrItem = table->horizontalHeaderItem(c);
        headers.append(hdrItem ? hdrItem->text() : QString::number(c));
    }

    int rowCount = table->rowCount();
    int returnRows = qMin(rowCount, maxRows);
    QJsonArray rows;
    for (int r = 0; r < returnRows; ++r) {
        QJsonArray row;
        for (int c = 0; c < table->columnCount(); ++c) {
            auto* item = table->item(r, c);
            if (item) {
                QJsonObject cell;
                cell["text"] = item->text();
                if (item->checkState() != Qt::Unchecked)
                    cell["checked"] = (item->checkState() == Qt::Checked);
                if (item->flags() & Qt::ItemIsEditable)
                    cell["editable"] = true;
                row.append(cell);
            } else {
                row.append(QJsonValue());
            }
        }
        rows.append(row);
    }

    QSet<int> selectedRowSet;
    for (auto* selItem : table->selectedItems())
        selectedRowSet.insert(selItem->row());
    QJsonArray selectedRows;
    for (int r : selectedRowSet)
        selectedRows.append(r);

    QJsonObject result;
    result["name"] = name;
    result["headers"] = headers;
    result["rows"] = rows;
    result["row_count"] = rowCount;
    result["column_count"] = table->columnCount();
    result["returned_rows"] = returnRows;
    if (returnRows < rowCount)
        result["truncated"] = true;
    result["current_row"] = table->currentRow();
    result["current_column"] = table->currentColumn();
    result["selected_rows"] = selectedRows;

    return successResponse(result);
}

QJsonObject IPCServer::handleGetListItems(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* widget = resolveDesktopWidget(args, &error, false);
    if (!widget) return error;
    const QString name = widget->objectName();

    auto* list = qobject_cast<QListWidget*>(widget);
    if (!list)
        return errorResponse(CommandError::kTypeMismatch,
                             QString("Widget '%1' is %2, not QListWidget")
                                 .arg(name, QString::fromLatin1(widget->metaObject()->className())),
                             "Use get_widget_value for non-list widgets");

    int maxItems = qBound(0, args.value("max_items").toInt(500), 5000);
    int itemCount = list->count();
    int returnCount = qMin(itemCount, maxItems);

    QJsonArray items;
    for (int i = 0; i < returnCount; ++i) {
        auto* item = list->item(i);
        QJsonObject entry;
        entry["text"] = item->text();
        entry["selected"] = item->isSelected();
        if (item->checkState() != Qt::Unchecked)
            entry["checked"] = (item->checkState() == Qt::Checked);
        if (item->flags() & Qt::ItemIsEditable)
            entry["editable"] = true;
        items.append(entry);
    }

    QJsonObject result;
    result["name"] = name;
    result["items"] = items;
    result["count"] = itemCount;
    result["returned_count"] = returnCount;
    if (returnCount < itemCount)
        result["truncated"] = true;
    result["current_row"] = list->currentRow();

    return successResponse(result);
}

static QJsonObject serializeTreeItem(QTreeWidgetItem* item, int treeColumnCount, int depth, int maxDepth)
{
    QJsonObject obj;
    obj["text"] = item->text(0);

    if (treeColumnCount > 1) {
        QJsonArray cols;
        for (int c = 0; c < treeColumnCount; ++c)
            cols.append(item->text(c));
        obj["columns"] = cols;
    }

    obj["expanded"] = item->isExpanded();
    obj["selected"] = item->isSelected();
    const auto* tree = item->treeWidget();
    const QRect rect = tree->visualItemRect(item).intersected(tree->viewport()->rect());
    obj["visible"] = tree->isVisible() && !rect.isEmpty();
    if (obj["visible"].toBool())
        obj["rect"] = QJsonObject{{"x", rect.x()}, {"y", rect.y()},
            {"width", rect.width()}, {"height", rect.height()}};

    if (item->checkState(0) != Qt::Unchecked)
        obj["checked"] = (item->checkState(0) == Qt::Checked);

    if (item->childCount() > 0 && depth < maxDepth) {
        QJsonArray children;
        for (int i = 0; i < item->childCount(); ++i)
            children.append(serializeTreeItem(item->child(i), treeColumnCount, depth + 1, maxDepth));
        obj["children"] = children;
        obj["child_count"] = item->childCount();
    } else if (item->childCount() > 0) {
        obj["child_count"] = item->childCount();
    }

    return obj;
}

QJsonObject IPCServer::handleGetTreeData(const QJsonObject& args)
{
    if (!mainWindow_)
        return errorResponse(CommandError::kNoMainWindow, "MainWindow not available");

    QJsonObject error;
    QWidget* widget = resolveDesktopWidget(args, &error, false);
    if (!widget) return error;
    const QString name = widget->objectName();

    auto* tree = qobject_cast<QTreeWidget*>(widget);
    if (!tree)
        return errorResponse(CommandError::kTypeMismatch,
                             QString("Widget '%1' is %2, not QTreeWidget")
                                 .arg(name, QString::fromLatin1(widget->metaObject()->className())),
                             "Use get_widget_value for non-tree widgets");

    int maxDepth = qBound(1, args.value("max_depth").toInt(10), 50);

    QJsonArray headers;
    for (int c = 0; c < tree->columnCount(); ++c) {
        auto* hdrItem = tree->headerItem();
        headers.append(hdrItem ? hdrItem->text(c) : QString::number(c));
    }

    QJsonArray items;
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
        items.append(serializeTreeItem(tree->topLevelItem(i), tree->columnCount(), 0, maxDepth));

    QJsonObject result;
    result["name"] = name;
    result["headers"] = headers;
    result["column_count"] = tree->columnCount();
    result["top_level_item_count"] = tree->topLevelItemCount();
    result["items"] = items;

    return successResponse(result);
}

QJsonObject IPCServer::handleFlushUIEvents(const QJsonObject& args)
{
    int maxIterations = qBound(1, args.value("max_iterations").toInt(3), 50);

    int processed = 0;
    for (int i = 0; i < maxIterations; ++i) {
        if (!QCoreApplication::instance())
            break;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50 );
        ++processed;
    }

    QJsonObject result;
    result["iterations"] = processed;
    return successResponse(result);
}

}
