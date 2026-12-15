
#pragma once

#include "ColorPalette.h"
#include "ISettingsStorage.h"
#include "ThemeAssetResolver.h"
#include "ThemeColorCatalog.h"
#include "ThemePackageLoader.h"
#include "ThemeSnapshot.h"
#include "WidgetAppearance.h"

#include <QColor>
#include <QObject>
#include <QString>

#include <memory>
#include <functional>
#include <optional>

class QPainter;
class QRect;

namespace harken::studio {

struct ThemeManagerOperationResult
{
    bool published = false;
    QList<ThemePackageDiagnostic> diagnostics;

    bool ok() const { return diagnostics.isEmpty(); }
};

struct ThemeAppearance
{
    QString themeId;
    QString paletteId;
    QMap<QString, ColorPaletteCustomizations> colors;
    QMap<QString, QMap<QString, int>> metrics;
    QMap<QString, QMap<QString, ThemeFontOverride>> fonts;
    QMap<QString, QMap<QString, ThemeColorSources>> colorSources;
    QSet<QString> pendingBorderRoleMigrations;

    bool operator==(const ThemeAppearance&) const = default;
};

struct ColorPaletteLoadResult
{
    std::optional<ColorPalette> palette;
    QList<ThemePackageDiagnostic> diagnostics;

    bool ok() const { return palette.has_value() && diagnostics.isEmpty(); }
};

class ThemeManager : public QObject
{
    Q_OBJECT

public:
    static ThemeManager& instance();

    ThemeManager(QString userThemesRoot,
                 std::unique_ptr<ISettingsStorage> storage,
                 QObject* parent = nullptr);
    ~ThemeManager() override = default;

    ThemeManager(const ThemeManager&) = delete;
    ThemeManager& operator=(const ThemeManager&) = delete;

    ThemeSnapshotPtr snapshot() const { return snapshot_; }
    ThemeSnapshotPtr unscaledSnapshot() const { return publishedCandidate_.snapshot; }
    void setUIScale(qreal percent);
    QString currentThemeId() const { return committedAppearance_.themeId; }
    QString currentPaletteId() const { return committedAppearance_.paletteId; }
    QString userThemesRoot() const { return userThemesRoot_; }
    const QList<ThemePackageDescriptor>& availableThemes() const { return themes_; }
    QList<ColorPaletteDescriptor> availablePalettes() const;
    const QVector<ThemeColorRole>& colorRoles() const { return committedCandidate_.colorRoles; }
    const QVector<ThemeColorPreviewItem>& colorPreview() const { return committedCandidate_.colorPreview; }
    const QList<ThemePackageDiagnostic>& lastDiagnostics() const
    {
        return lastDiagnostics_;
    }
    ThemeAssetResolver& assetResolver() { return assetResolver_; }
    WidgetAppearance& widgetAppearance() { return widgetAppearance_; }
    const WidgetAppearance& widgetAppearance() const { return widgetAppearance_; }
    ThemeIconResolution resolveIcon(
        const QString& logicalId,
        const ThemeAssetVariant& variant = {})
    {
        return assetResolver_.resolveIcon(snapshot_, logicalId, variant);
    }
    ThemeIconResolution resolveToggleIcon(
        const QString& onLogicalId,
        const QString& offLogicalId,
        const ThemeAssetVariant& variant = {})
    {
        return assetResolver_.resolveToggleIcon(
            snapshot_, onLogicalId, offLogicalId, variant);
    }
    ThemeImageResolution resolveImage(
        const QString& logicalId,
        const ThemeAssetVariant& variant = {})
    {
        return assetResolver_.resolveImage(snapshot_, logicalId, variant);
    }

    ThemePackageDiscoveryResult refreshThemes();
    ThemeManagerOperationResult selectTheme(const QString& themeId);
    ThemeManagerOperationResult reloadTheme();
    ThemeAppearance appearance() const { return committedAppearance_; }
    ThemePackageLoadResult loadBaseTheme(const QString& themeId) const;
    ColorPaletteLoadResult loadPalette(const QString& paletteId) const;
    ThemeManagerOperationResult previewAppearance(const ThemeAppearance& appearance);
    ThemeManagerOperationResult applyAppearance(const ThemeAppearance& appearance);
    void cancelAppearancePreview();
    const ThemeColors& colors() const { return snapshot_->ui.colors; }
    const ThemeMetrics& metrics() const { return snapshot_->ui.metrics; }
    QMetaObject::Connection bindMetrics(QObject* context, std::function<void(const ThemeMetrics&)> apply);

    QString accent() const { return colors().activated.name(QColor::HexArgb); }
    QString workspaceBackground() const { return colors().workspaceBackground.name(QColor::HexArgb); }
    QString inputBackground() const { return colors().inputBackground.name(QColor::HexArgb); }
    QString popupBackground() const { return colors().popupBackground.name(QColor::HexArgb); }
    QString selectedBackground() const
    {
        const QColor& color = colors().selectedBackground;
        return QString("rgba(%1, %2, %3, %4)")
            .arg(color.red())
            .arg(color.green())
            .arg(color.blue())
            .arg(color.alpha());
    }
    QString borderZone() const { return colors().borderZone.name(QColor::HexArgb); }
    QString inputBorder() const { return colors().inputBorder.name(QColor::HexArgb); }
    QString textPrimary() const { return colors().textPrimary.name(QColor::HexArgb); }
    QString textSecondary() const { return colors().textSecondary.name(QColor::HexArgb); }
    enum class BindGlyph { StateLayers = 1 };
    void paintBindAffordance(QPainter& p, const QRect& rect, BindGlyph glyph,
                             bool active, bool hover, bool enabled) const;

signals:
    void themeChanged(harken::studio::ThemeSnapshotPtr snapshot);
    void appearanceChanged(harken::studio::ThemeSnapshotPtr snapshot);

private:
    explicit ThemeManager(QObject* parent = nullptr);

    void publishCandidate(const ThemePackageCandidate& candidate, bool notify,
                          bool reloadAssets = false);
    ThemeManagerOperationResult updateAppearance(const ThemeAppearance& appearance,
                                                  bool persist);
    ThemePackageLoadResult customizedCandidate(ThemeAppearance& appearance,
                                               bool reusePreviewBase = false,
                                               const ThemePackageCandidate* previous = nullptr);
    bool checkPublicationThread(ThemeManagerOperationResult& result) const;
    void applyApplicationTheme(bool structureChanged);
    bool persistAppearance(const ThemeAppearance& appearance,
                           QList<ThemePackageDiagnostic>& diagnostics);
    ThemeAppearance persistedAppearance() const;
    QVariantMap storedPaletteColors(const ThemeAppearance& appearance) const;

    QString userThemesRoot_;
    std::unique_ptr<ISettingsStorage> storage_;
    ThemePackageLoadOptions loadOptions_;
    ThemeAssetResolver assetResolver_;
    WidgetAppearance widgetAppearance_;
    ThemeSnapshotPtr snapshot_;
    ThemeAppearance committedAppearance_;
    ThemePackageCandidate committedCandidate_;
    ThemePackageCandidate publishedCandidate_;
    qreal uiScalePercent_ = 100.0;
    QString publishedThemeId_;
    ThemeAssetMapDto publishedAssets_;
    QMap<QString, QString> publishedAssetRoots_;
    std::optional<ThemePackageCandidate> previewBaseCandidate_;
    bool previewActive_ = false;
    QList<ThemePackageDescriptor> themes_;
    QList<ThemePackageDiagnostic> lastDiagnostics_;
    quint64 generation_ = 0;
};

}
