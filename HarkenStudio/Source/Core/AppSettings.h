
#pragma once

#include <QObject>
#include <QString>
#include <array>
#include <functional>
#include <memory>

#include "ISettingsStorage.h"

namespace harken::studio {

// PanelId ordinals are not a stable persisted ABI. Inserting or deleting
// enumerators shifts later values; persist PanelRegistry::key instead.
enum class PanelId {
    Assistant,
    Explorer,
    Inspector,
    Log,
    NodeGraph,
    Hierarchy,
    Information,

    Count
};

struct PanelInfo {
    PanelId id;
    const char* key;
    const char* displayName;
};

class PanelRegistry {
public:
    static constexpr size_t PANEL_COUNT = static_cast<size_t>(PanelId::Count);
    
    static constexpr std::array<PanelInfo, PANEL_COUNT> panels = {{
        { PanelId::Assistant,       "assistant",         "Assistant" },
        { PanelId::Explorer,        "explorer",          "Explorer" },
        { PanelId::Inspector,       "inspector",         "Inspector" },
        { PanelId::Log,             "log",               "Log Panel" },
        { PanelId::NodeGraph,       "node_graph",        "Node Graph" },
        { PanelId::Hierarchy,       "hierarchy",         "Hierarchy" },
        { PanelId::Information,     "information",       "Information" },
    }};
    
    static const PanelInfo& get(PanelId id) {
        return panels[static_cast<size_t>(id)];
    }
    
    static const char* key(PanelId id) {
        return get(id).key;
    }
    
    static const char* displayName(PanelId id) {
        return get(id).displayName;
    }
};

class AppSettings : public QObject
{
    Q_OBJECT

public:
    static AppSettings& instance();

    AppSettings(const AppSettings&) = delete;
    AppSettings& operator=(const AppSettings&) = delete;

    qreal globalUIScale() const;
    void setGlobalUIScale(qreal percent);
    int globalUIZoomLevel() const;
    void setGlobalUIZoomLevel(int level);
    void increaseGlobalUIScale();
    void decreaseGlobalUIScale();
    bool canIncreaseGlobalUIScale() const;
    bool canDecreaseGlobalUIScale() const;
    static qreal uiScaleForZoomLevel(int level);

    bool developerMode() const;
    void setDeveloperMode(bool enabled);

    QString language() const;
    void setLanguage(const QString& code);


    static constexpr int DEFAULT_GLOBAL_SCALE = 100;
    static constexpr std::array<int, 11> GLOBAL_SCALE_PRESETS{
        50, 60, 70, 80, 100, 125, 150, 175, 200, 250, 300};
    static constexpr int MIN_GLOBAL_ZOOM_LEVEL = -4;
    static constexpr int MAX_GLOBAL_ZOOM_LEVEL = MIN_GLOBAL_ZOOM_LEVEL + int(GLOBAL_SCALE_PRESETS.size()) - 1;

    void resetToDefaults();
    void save();

signals:
    void settingsChanged();
    void globalUIScaleChanged(qreal percent);
    void developerModeChanged(bool enabled);
    void languageChanged(const QString& code);

private:
    explicit AppSettings(QObject* parent = nullptr);
    ~AppSettings() override = default;

    void load();
    
    void setStorage(std::unique_ptr<ISettingsStorage> storage);

private:
    std::unique_ptr<ISettingsStorage> storage_;
    int globalUIZoomLevel_ = 0;
    bool developerMode_ = false;
    QString language_ = QStringLiteral("en");
    
    friend class AppSettingsTest;
    friend class AppSettingsLanguageTest;
    friend class SettingsApplyContractTest;
    friend class ThemeSettingsDialogTest;
    friend class AISettingsTest;
};

}
