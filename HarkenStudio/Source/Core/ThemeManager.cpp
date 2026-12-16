#include "ThemeManager.h"

#include "harken_buildinfo.h"
#include "BuiltinTheme.h"
#include "AppSettings.h"
#include "ThemeScale.h"
#include "ThemeMetricsDerivation.h"
#include "ThemeColorResolver.h"
#include "FontManager.h"
#include "ThemeFontAssets.h"
#include "HarkenStyle.h"
#include "QtAdsThemeAdapter.h"
#include "QtControlSkin.h"
#include "QSettingsStorage.h"

#include <QApplication>
#include <QDir>
#include <QJsonValue>
#include <QPainter>
#include <QRect>
#include <QSet>
#include <QStandardPaths>
#include <QStyleHints>
#include <QThread>
#include <QToolTip>
#include <QWidget>

#include <algorithm>
#include <utility>

namespace harken::studio {
namespace {

const QString markedRole = QStringLiteral("global.state.marked");
const QStringList retiredStudioDefaultColorRoles{
    QStringLiteral("track.backgroundAlternate"), QStringLiteral("timeline.trackBackgroundAlternate"),
    QStringLiteral("accent.hover"), QStringLiteral("background.hover"), QStringLiteral("slider.track"),
    QStringLiteral("knob.indicator"), QStringLiteral("meter.lufsMomentary"), QStringLiteral("meter.lufsShortTerm"),
    QStringLiteral("meter.lufsIntegrated"), QStringLiteral("bus.background"), QStringLiteral("timeline.clipBorder"),
    QStringLiteral("timeline.clipSelectedBorder"), QStringLiteral("component.switchTargetBackground"),
    QStringLiteral("timeline.clipSelected"), QStringLiteral("timeline.clipText"),
    QStringLiteral("timeline.transition"), QStringLiteral("waveform.loopHandle"),
    QStringLiteral("waveform.multiBand.color0"), QStringLiteral("waveform.multiBand.color1"),
    QStringLiteral("waveform.multiBand.color2"),
    QStringLiteral("curve.parameterBinding"),
    QStringLiteral("startup.wave.shadow"), QStringLiteral("startup.wave.low"),
    QStringLiteral("startup.wave.high"), QStringLiteral("startup.wave.highlight")};

const QList<std::pair<QString, QStringList>>& replacedStudioDefaultColorRoles()
{
    static const auto replacements = [] {
        QList<std::pair<QString, QStringList>> result;
        for (const auto& role : studioDefaultColorRoles())
        {
            QStringList keys{role.key};
            const QString& oldKey = role.bindings.first().target;
            if (oldKey == QStringLiteral("content.background"))
                keys.append(QStringLiteral("global.background.container.fields"));
            if (oldKey == QStringLiteral("border.layout"))
                keys.append(QStringLiteral("global.background.border.zone"));
            result.append({oldKey, keys});
        }
        result.append({
            {QStringLiteral("component.border"), {QStringLiteral("global.component.input.border"), QStringLiteral("global.component.dropdown.border"), QStringLiteral("global.component.table.border")}},
            {QStringLiteral("component.background"), {QStringLiteral("global.component.input.background"), QStringLiteral("global.component.dropdown.background"), QStringLiteral("global.component.button.background")}},
            {QStringLiteral("accent.secondary"), {markedRole}},
            {QStringLiteral("status.info"), {markedRole}},
            {QStringLiteral("text.muted"), {QStringLiteral("global.foreground.secondary")}},
            {QStringLiteral("border.view"), {QStringLiteral("global.component.grid")}},
            {QStringLiteral("tableHeader.background"), {QStringLiteral("global.component.table.background.shell")}},
            {QStringLiteral("header.tertiary"), {QStringLiteral("global.component.table.background.shell")}},
            {QStringLiteral("header.background"), {QStringLiteral("global.component.table.background.shell")}},
            {QStringLiteral("track.background"), {QStringLiteral("local.timeline.track.background.body")}},
            {QStringLiteral("ruler.background"), {}}
        });
        return result;
    }();
    return replacements;
}

void migrateBorderRoleEdits(ThemeAppearance& appearance, const QString& owner,
                            const ThemePackageCandidate& base)
{
    if (!appearance.pendingBorderRoleMigrations.remove(owner) || !base.usesStudioDefaultColorRoles)
        return;
    auto& colors = appearance.colors[owner];
    auto& sources = appearance.colorSources[owner];
    auto paletteIds = colors.keys() + sources.keys();
    paletteIds.removeDuplicates();
    for (const auto& id : paletteIds)
        migrateV7StudioBorders(colors[id], sources[id]);
}

bool migrateLocalRoleEdits(ThemeAppearance& appearance, const ThemePackageCandidate& base,
                          const QString& owner, const QString& paletteId,
                          const ThemeAppearance* saved = nullptr)
{
    auto colors = appearance.colors.value(owner).value(paletteId);
    auto sources = appearance.colorSources.value(owner).value(paletteId);
    const auto savedColors = saved ? saved->colors.value(owner).value(paletteId) : colors;
    const auto savedSources = saved ? saved->colorSources.value(owner).value(paletteId) : sources;
    bool changed = false;
    const auto migrate = [&](const QString& oldKey, const QStringList& keys) {
        const bool hasColor = colors.contains(oldKey) && colors.value(oldKey) == savedColors.value(oldKey);
        const bool hasSource = sources.contains(oldKey) && savedSources.contains(oldKey)
            && sources.value(oldKey) == savedSources.value(oldKey);
        if (!hasColor && !hasSource) return;
        const QColor color = hasColor ? colors.take(oldKey) : QColor();
        const QString source = hasSource ? sources.take(oldKey) : QString();
        for (const auto& key : keys)
        {
            if (colors.contains(key) || sources.contains(key)) continue;
            if (hasColor) colors.insert(key, color);
            if (hasSource) sources.insert(key, source);
        }
        changed = true;
    };
    const auto& replacements = legacyStudioColorRoles();
    if (base.usesStudioDefaultColorRoles)
        for (const auto& [oldKey, keys] : replacements)
            migrate(oldKey, keys);
    for (const auto& key : base.retiredColorRoles)
        migrate(key, {});
    for (auto it = sources.begin(); it != sources.end(); ) {
        const auto legacy = std::find_if(replacements.cbegin(), replacements.cend(),
            [&](const auto& replacement) { return replacement.first == it.value(); });
        const bool rename = base.usesStudioDefaultColorRoles && legacy != replacements.cend();
        if ((!rename && !base.retiredColorRoles.contains(it.value()))
            || (saved && savedSources.value(it.key()) != it.value())) {
            ++it;
            continue;
        }
        if (rename && !legacy->second.isEmpty()) {
            it.value() = legacy->second.first();
            ++it;
        } else {
            it = sources.erase(it);
        }
        changed = true;
    }
    if (changed)
    {
        if (appearance.colors.contains(owner) || !colors.isEmpty())
            appearance.colors[owner].insert(paletteId, colors);
        if (appearance.colorSources.contains(owner) || !sources.isEmpty())
            appearance.colorSources[owner].insert(paletteId, sources);
    }
    return changed;
}

bool migrateStoredColorRoles(ThemeColorOverrides& colors, const ThemeColorOverrides* saved = nullptr)
{
    bool changed = false;
    for (const auto& [oldKey, replacements] : replacedStudioDefaultColorRoles())
    {
        const auto prior = colors.constFind(oldKey);
        if (prior == colors.cend() || (saved && *prior != saved->value(oldKey)))
            continue;
        const QColor value = colors.take(oldKey);
        for (const QString& replacement : replacements)
            if (!colors.contains(replacement))
                colors.insert(replacement, value);
        changed = true;
    }
    return changed;
}

void migrateStoredLocalSources(ThemeAppearance& appearance, const ThemeAppearance* committed,
                               const ColorPalette& palette)
{
    auto owner = appearance.colorSources.find(appearance.themeId);
    if (owner == appearance.colorSources.end()) return;
    auto edits = owner->find(palette.id);
    if (edits == owner->end()) return;
    const auto stored = committed ? committed->colorSources.value(appearance.themeId).value(palette.id) : *edits;
    auto links = palette.sources;
    links.insert(*edits);
    const auto colors = appearance.colors.value(appearance.themeId).value(palette.id);
    for (const auto& [key, source] : stored.asKeyValueRange()) {
        if (source.isEmpty() || source.startsWith(QStringLiteral("global.")) || edits->value(key) != source)
            continue;
        edits->remove(key);
        if (!palette.colors.contains(key)) continue;
        QString target = source;
        QColor fixed = colors.value(key);
        QSet<QString> seen{key};
        while (palette.colors.contains(target) && !seen.contains(target)) {
            if (target.startsWith(QStringLiteral("global."))) {
                edits->insert(key, target);
                break;
            }
            seen.insert(target);
            const QString next = links.value(target);
            if (!fixed.isValid())
                fixed = next.isEmpty() ? colors.value(target, palette.colors.value(target)) : colors.value(target);
            target = next;
        }
        if (fixed.isValid())
            appearance.colors[appearance.themeId][palette.id].insert(key, fixed);
    }
}

QVariantMap storedPaletteSources(const ThemeAppearance& appearance)
{
    QVariantMap themes;
    for (const auto& [owner, palettes] : appearance.colorSources.asKeyValueRange())
    {
        QVariantMap sourcePalettes;
        for (const auto& [id, sources] : palettes.asKeyValueRange())
        {
            QVariantMap entries;
            for (const auto& [key, source] : sources.asKeyValueRange())
                entries.insert(key, source);
            if (!entries.isEmpty()) sourcePalettes.insert(id, entries);
        }
        if (!sourcePalettes.isEmpty()) themes.insert(owner, sourcePalettes);
    }
    return themes;
}

void writeStyleOverrides(ISettingsStorage& storage, const ThemeAppearance& appearance)
{
    QVariantMap metrics;
    for (const auto& [owner, values] : appearance.metrics.asKeyValueRange())
    {
        QVariantMap entries;
        for (const auto& [key, value] : values.asKeyValueRange())
            entries.insert(key, value);
        if (!entries.isEmpty()) metrics.insert(owner, entries);
    }
    QVariantMap fonts;
    for (const auto& [owner, values] : appearance.fonts.asKeyValueRange())
    {
        QVariantMap entries;
        for (const auto& [key, font] : values.asKeyValueRange())
        {
            QVariantMap fields;
            if (font.family) {
                fields.insert(QStringLiteral("family"), *font.family);
                fields.insert(QStringLiteral("source"), font.source == ThemeFontSource::Theme
                    ? QStringLiteral("theme") : QStringLiteral("system"));
            }
            if (font.pointSize) fields.insert(QStringLiteral("pointSize"), *font.pointSize);
            if (font.weight) fields.insert(QStringLiteral("weight"), *font.weight);
            if (!fields.isEmpty()) entries.insert(key, fields);
        }
        if (!entries.isEmpty()) fonts.insert(owner, entries);
    }
    storage.setValue(QStringLiteral("ThemeMetrics"), metrics);
    storage.setValue(QStringLiteral("ThemeFonts"), fonts);
}

void readStyleOverrides(ISettingsStorage& storage, ThemeAppearance& appearance)
{
    const auto metrics = storage.value(QStringLiteral("ThemeMetrics")).toMap();
    for (const auto& [owner, values] : metrics.asKeyValueRange())
    {
        const auto entries = values.toMap();
        for (const auto& [key, value] : entries.asKeyValueRange())
        {
            const auto* token = findThemeMetricToken(key);
            const int number = QJsonValue::fromVariant(value).toInt(-1);
            if (token && token->accepts(number))
                appearance.metrics[owner].insert(key, number);
        }
    }
    const auto fonts = storage.value(QStringLiteral("ThemeFonts")).toMap();
    for (const auto& [owner, values] : fonts.asKeyValueRange())
    {
        const auto entries = values.toMap();
        for (const auto& [key, value] : entries.asKeyValueRange())
        {
            if (!findThemeFontToken(key))
                continue;
            const auto fields = value.toMap();
            ThemeFontOverride font;
            const auto family = fields.value(QStringLiteral("family"));
            const auto source = fields.value(QStringLiteral("source"), QStringLiteral("system")).toString();
            const auto fontSource = source == QStringLiteral("theme") ? ThemeFontSource::Theme : ThemeFontSource::System;
            if (family.metaType().id() == QMetaType::QString
                && (source == QStringLiteral("system") || source == QStringLiteral("theme"))
                && ThemeFontOverride::acceptsFamily(family.toString(), fontSource)) {
                font.family = family.toString();
                font.source = fontSource;
            }
            const int size = QJsonValue::fromVariant(fields.value(QStringLiteral("pointSize"))).toInt(-1);
            if (size >= ThemeFontOverride::minimumPointSize && size <= ThemeFontOverride::maximumPointSize)
                font.pointSize = size;
            const int weight = QJsonValue::fromVariant(fields.value(QStringLiteral("weight"))).toInt(-1);
            if (weight >= ThemeFontOverride::minimumWeight && weight <= ThemeFontOverride::maximumWeight)
                font.weight = weight;
            if (!font.empty())
                appearance.fonts[owner].insert(key, std::move(font));
        }
    }
}

bool applyStyleOverrides(ThemeAppearance& appearance, ThemeSnapshot& snapshot,
                         QList<ThemePackageDiagnostic>& diagnostics)
{
    for (const auto& [owner, values] : std::as_const(appearance.metrics).asKeyValueRange())
    {
        for (const auto& [key, value] : values.asKeyValueRange())
        {
            const auto* token = findThemeMetricToken(key);
            if (!token || !token->accepts(value))
            {
                diagnostics.append({token ? ThemePackageErrorCode::MetricOutOfRange
                                          : ThemePackageErrorCode::UnknownSemanticKey,
                    QStringLiteral("settings"), QStringLiteral("Appearance.ThemeMetrics.%1.%2").arg(owner, key),
                    QStringLiteral("Invalid theme metric override.")});
                return false;
            }
            if (owner == appearance.themeId)
                token->setValue(snapshot.ui.metrics, value);
        }
    }
    for (auto& values : appearance.fonts) {
        values.removeIf([](auto it) { return it.value().empty(); });
        for (auto& fields : values) {
            if (fields.family && !fields.source)
                fields.source = ThemeFontSource::System;
        }
    }
    appearance.fonts.removeIf([](auto it) { return it.value().isEmpty(); });
    appearance.metrics.removeIf([](auto it) { return it.value().isEmpty(); });
    std::optional<QStringList> installedFamilies;
    for (const auto& [owner, values] : std::as_const(appearance.fonts).asKeyValueRange())
    {
        for (const auto& [key, font] : values.asKeyValueRange())
        {
            const auto* token = findThemeFontToken(key);
            const char* field = font.invalidField();
            if (!token || field)
            {
                QString path = QStringLiteral("Appearance.ThemeFonts.%1.%2").arg(owner, key);
                if (field) path += QLatin1Char('.') + QLatin1StringView(field);
                diagnostics.append({token ? ThemePackageErrorCode::InvalidValue
                                          : ThemePackageErrorCode::UnknownSemanticKey,
                    QStringLiteral("settings"), path, QStringLiteral("Invalid font override.")});
                return false;
            }
            if (owner == appearance.themeId) {
                auto effective = font;
                if (font.family && !font.family->isEmpty()) {
                    bool available;
                    if (font.source == ThemeFontSource::Theme) {
                        available = std::any_of(snapshot.fontAssets.cbegin(), snapshot.fontAssets.cend(),
                            [&](const auto& asset) { return asset->name.compare(*font.family, Qt::CaseInsensitive) == 0; });
                    } else {
                        if (!installedFamilies) installedFamilies = installedSystemFontFamilies();
                        available = installedFamilies->contains(*font.family, Qt::CaseInsensitive);
                    }
                    if (!available) effective.family.reset();
                }
                effective.applyTo(snapshot.ui.typography.*token->member);
            }
        }
    }
    if (appearance.metrics.contains(appearance.themeId))
        deriveThemeMetrics(snapshot);
    return true;
}

}

ThemeManager& ThemeManager::instance()
{
    static ThemeManager instance;
    return instance;
}

ThemeManager::ThemeManager(QObject* parent)
    : ThemeManager(
          QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
              .filePath(QStringLiteral("themes")),
          SettingsStorageFactory::create(
              SettingsStorageFactory::StorageType::QSettings,
              QStringLiteral("HarkenSound"), QStringLiteral("HarkenStudio")),
          parent)
{
}

ThemeManager::ThemeManager(QString userThemesRoot,
                           std::unique_ptr<ISettingsStorage> storage,
                           QObject* parent)
    : QObject(parent)
    , userThemesRoot_(std::move(userThemesRoot))
    , storage_(std::move(storage))
{
    loadOptions_.harkenVersion = QString::fromUtf8(
        Harken::BuildInfo::Version.data(),
        static_cast<int>(Harken::BuildInfo::Version.size()));
    qRegisterMetaType<ThemeSnapshotPtr>();
    committedAppearance_.themeId = builtinThemeId();
    auto initial = loadBaseTheme(committedAppearance_.themeId);
    Q_ASSERT(initial.ok());
    committedCandidate_ = *initial.candidate;
    committedAppearance_.paletteId = committedCandidate_.defaultPaletteId;
    snapshot_ = committedCandidate_.snapshot;
    refreshThemes();

    ThemeAppearance restored = persistedAppearance();
    auto loaded = customizedCandidate(restored);
    if (!loaded.ok())
    {
        lastDiagnostics_ = loaded.diagnostics;
        if (loaded.candidate && restored.paletteId != loaded.candidate->defaultPaletteId)
        {
            restored.paletteId.clear();
            loaded = customizedCandidate(restored);
        }
        if (!loaded.ok() && restored.themeId != builtinThemeId())
        {
            restored.themeId = builtinThemeId();
            restored.paletteId.clear();
            loaded = customizedCandidate(restored);
        }
    }
    if (loaded.ok())
        committedCandidate_ = *loaded.candidate;
    else
    {
        restored.themeId = committedAppearance_.themeId;
        restored.paletteId = committedAppearance_.paletteId;
    }
    committedAppearance_ = std::move(restored);
    uiScalePercent_ = AppSettings::instance().globalUIScale();
    publishCandidate(committedCandidate_, false);
    connect(&AppSettings::instance(), &AppSettings::globalUIScaleChanged,
            this, &ThemeManager::setUIScale);
}

void ThemeManager::setUIScale(qreal percent)
{
    Q_ASSERT(QThread::currentThread() == thread());
    percent = qBound(AppSettings::uiScaleForZoomLevel(AppSettings::MIN_GLOBAL_ZOOM_LEVEL),
        percent, AppSettings::uiScaleForZoomLevel(AppSettings::MAX_GLOBAL_ZOOM_LEVEL));
    if (uiScalePercent_ == percent)
        return;
    uiScalePercent_ = percent;
    publishCandidate(publishedCandidate_, true);
}

ThemePackageDiscoveryResult ThemeManager::refreshThemes()
{
    ThemePackageDiscoveryResult result = discoverThemePackages(
        userThemesRoot_, loadOptions_);
    themes_ = result.themes;
    lastDiagnostics_ = result.diagnostics;
    return result;
}

QMetaObject::Connection ThemeManager::bindMetrics(QObject* context, std::function<void(const ThemeMetrics&)> apply)
{
    apply(metrics());
    return connect(this, &ThemeManager::themeChanged, context,
            [apply = std::move(apply)](const ThemeSnapshotPtr& snapshot) {
                apply(snapshot->ui.metrics);
            });
}

ThemeManagerOperationResult ThemeManager::selectTheme(const QString& themeId)
{
    auto desired = appearance();
    desired.themeId = themeId;
    desired.paletteId.clear();
    return updateAppearance(desired, true);
}

ThemeManagerOperationResult ThemeManager::reloadTheme()
{
    ThemeManagerOperationResult result;
    if (!checkPublicationThread(result))
        return result;
    auto desired = appearance();
    auto loaded = customizedCandidate(desired);
    if (!loaded.ok())
    {
        result.diagnostics = std::move(loaded.diagnostics);
        lastDiagnostics_ = result.diagnostics;
        return result;
    }
    committedCandidate_ = *loaded.candidate;
    previewActive_ = false;
    previewBaseCandidate_.reset();
    publishCandidate(committedCandidate_, true, true);
    result.published = true;
    lastDiagnostics_.clear();
    return result;
}

ThemePackageLoadResult ThemeManager::loadBaseTheme(const QString& themeId) const
{
    return loadThemePackageCandidate(userThemesRoot_, themeId, loadOptions_);
}

QList<ColorPaletteDescriptor> ThemeManager::availablePalettes() const
{
    QList<ColorPaletteDescriptor> palettes;
    for (const auto& palette : committedCandidate_.palettes)
        palettes.append({palette.id, palette.displayName});
    return palettes;
}

ColorPaletteLoadResult ThemeManager::loadPalette(const QString& paletteId) const
{
    ColorPaletteLoadResult result;
    for (const auto& palette : committedCandidate_.palettes)
    {
        if (palette.id == paletteId)
        {
            result.palette = palette;
            return result;
        }
    }
    result.diagnostics.append({ThemePackageErrorCode::InvalidValue,
        QStringLiteral("settings"), QStringLiteral("Appearance.PaletteId"),
        QStringLiteral("The selected palette does not belong to this theme.")});
    return result;
}

bool ThemeManager::checkPublicationThread(ThemeManagerOperationResult& result) const
{
    if (QThread::currentThread() == thread())
        return true;
    result.diagnostics.append(ThemePackageDiagnostic{
        ThemePackageErrorCode::RuntimeThreadViolation,
        QStringLiteral("ThemeManager"), QStringLiteral("$"),
        QStringLiteral("Theme publication must run on the manager thread.")});
    return false;
}

ThemePackageLoadResult ThemeManager::customizedCandidate(
    ThemeAppearance& appearance, bool reusePreviewBase, const ThemePackageCandidate* previous)
{
    ThemePackageLoadResult result;
    if (reusePreviewBase && previewBaseCandidate_
        && previewBaseCandidate_->manifest.id == appearance.themeId)
        result.candidate = previewBaseCandidate_;
    else
        result = loadBaseTheme(appearance.themeId);
    if (!result.ok())
        return result;

    if (!prepareThemeFonts(*result.candidate, result.diagnostics, previous))
        return result;

    if (appearance.paletteId.isEmpty())
        appearance.paletteId = result.candidate->defaultPaletteId;
    const ColorPalette* selected = nullptr;
    for (const auto& palette : result.candidate->palettes)
        if (palette.id == appearance.paletteId)
            selected = &palette;
    if (!selected)
    {
        result.diagnostics.append({ThemePackageErrorCode::InvalidValue,
            QStringLiteral("settings"), QStringLiteral("Appearance.PaletteId"),
            QStringLiteral("The selected palette does not belong to this theme.")});
        return result;
    }
    migrateBorderRoleEdits(appearance, appearance.themeId, *result.candidate);
    auto themeColors = appearance.colors.find(appearance.themeId);
    if (themeColors != appearance.colors.end() && themeColors->contains(QString()))
    {
        auto colors = themeColors->take(QString());
        const auto existing = themeColors->value(result.candidate->defaultPaletteId);
        for (auto color = existing.cbegin(); color != existing.cend(); ++color)
            colors.insert(color.key(), color.value());
        themeColors->insert(result.candidate->defaultPaletteId, colors);
    }
    for (const auto& palette : result.candidate->palettes)
        migrateLocalRoleEdits(appearance, *result.candidate, appearance.themeId, palette.id, &committedAppearance_);
    for (auto [owner, palettes] : appearance.colors.asKeyValueRange())
    {
        const ThemePackageCandidate* base = &*result.candidate;
        ThemePackageLoadResult other;
        if (owner != appearance.themeId)
        {
            if (palettes == committedAppearance_.colors.value(owner) ||
                std::none_of(palettes.cbegin(), palettes.cend(), [](const auto& colors) {
                    const auto color = colors.constFind(markedRole);
                    return color != colors.cend() && color->alphaF() != 1.0f;
                }))
                continue;
            other = loadBaseTheme(owner);
            if (!other.ok())
                continue;
            base = &*other.candidate;
        }
        for (const auto& palette : base->palettes)
        {
            auto overrides = palettes.find(palette.id);
            if (overrides == palettes.end())
                continue;
            if (base->usesStudioDefaultColorRoles && owner == appearance.themeId)
            {
                const auto committed = committedAppearance_.colors.value(owner);
                auto saved = palette.id == base->defaultPaletteId ? committed.value(QString())
                                                                 : ThemeColorOverrides{};
                saved.insert(committed.value(palette.id));
                for (const auto& key : retiredStudioDefaultColorRoles)
                    if (saved.contains(key) && overrides->value(key) == saved.value(key))
                        overrides->remove(key);
                migrateStoredColorRoles(*overrides, &saved);
                migrateStoredColorRoles(saved);
                const auto prior = saved.value(markedRole);
                if (prior.isValid() && prior.alphaF() != 1.0f && overrides->value(markedRole) == prior)
                    normalizeOpaqueThemeColors(base->colorRoles, *overrides, palette.snapshot->ui.colors.workspaceBackground);
            }
            normalizeOpaqueThemeColors(base->colorRoles, *overrides);
        }
    }
    QSet<QString> roleKeys;
    for (const auto& role : result.candidate->colorRoles)
        roleKeys.insert(role.key);
    if (auto themeEdits = appearance.colors.find(appearance.themeId); themeEdits != appearance.colors.end())
        for (auto& edits : *themeEdits)
            edits.removeIf([&](auto it) { return !roleKeys.contains(it.key()); });
    for (auto theme = appearance.colors.cbegin(); theme != appearance.colors.cend(); ++theme)
    {
        for (auto palette = theme->cbegin(); palette != theme->cend(); ++palette)
        {
            for (auto color = palette->cbegin(); color != palette->cend(); ++color)
            {
                if (color->isValid())
                    continue;
                result.diagnostics.append({ThemePackageErrorCode::InvalidColor,
                    QStringLiteral("settings"),
                    QStringLiteral("Appearance.ThemePaletteColors.%1.%2.%3")
                        .arg(theme.key(), palette.key(), color.key()),
                    QStringLiteral("The custom color is invalid.")});
            }
        }
    }
    if (!result.diagnostics.isEmpty())
        return result;
    for (const auto& palette : result.candidate->palettes)
        migrateStoredLocalSources(appearance, previous ? &committedAppearance_ : nullptr, palette);
    if (auto themeSources = appearance.colorSources.find(appearance.themeId); themeSources != appearance.colorSources.end())
        for (auto& links : *themeSources)
            links.removeIf([&](auto it) {
                return !roleKeys.contains(it.key()) || (!it.value().isEmpty() && !roleKeys.contains(it.value()));
            });
    for (auto& palettes : appearance.colorSources)
        palettes.removeIf([](auto it) { return it.value().isEmpty(); });
    appearance.colorSources.removeIf([](auto it) { return it.value().isEmpty(); });
    ThemeSnapshot customized = *selected->snapshot;
    if (!applyStyleOverrides(appearance, customized, result.diagnostics))
        return result;
    const auto overrides = appearance.colors.value(appearance.themeId).value(appearance.paletteId);
    const auto sources = appearance.colorSources.value(appearance.themeId).value(appearance.paletteId);
    const auto invalidSources = [&](const QString& owner, const QString& paletteId) {
        result.diagnostics.append({ThemePackageErrorCode::InvalidValue,
            QStringLiteral("settings"), QStringLiteral("Appearance.ThemePaletteColorSources.%1.%2")
                .arg(owner, paletteId),
            QStringLiteral("Local color roles can inherit only declared global color roles.")});
    };
    const auto colors = resolvePaletteRoleColors(result.candidate->colorRoles, *selected, sources, overrides);
    if (!colors)
    {
        invalidSources(appearance.themeId, appearance.paletteId);
        return result;
    }
    if (previous && appearance.colorSources != committedAppearance_.colorSources)
    {
        for (const auto& [owner, palettes] : std::as_const(appearance.colorSources).asKeyValueRange())
        {
            const auto committed = committedAppearance_.colorSources.value(owner);
            if (palettes == committed) continue;
            const ThemePackageCandidate* base = &*result.candidate;
            ThemePackageLoadResult other;
            if (owner != appearance.themeId) {
                other = loadBaseTheme(owner);
                if (!other.ok()) continue;
                base = &*other.candidate;
            }
            for (const auto& palette : base->palettes)
            {
                if (owner == appearance.themeId && palette.id == appearance.paletteId) continue;
                const auto links = palettes.value(palette.id);
                if (links.isEmpty() || links == committed.value(palette.id)) continue;
                if (!resolvePaletteRoleColors(base->colorRoles, palette, links, {})) {
                    invalidSources(owner, palette.id);
                    return result;
                }
            }
        }
    }
    if (!resolveThemeColors(customized, result.candidate->colorRoles, *colors))
    {
        result.diagnostics.append({ThemePackageErrorCode::UnknownSemanticKey,
            QStringLiteral("settings"), QStringLiteral("Appearance.ThemePaletteColors"),
            QStringLiteral("The theme color bindings could not be resolved.")});
        return result;
    }
    if (reusePreviewBase)
        previewBaseCandidate_ = result.candidate;
    result.candidate->snapshot = std::make_shared<const ThemeSnapshot>(std::move(customized));
    return result;
}

ThemeManagerOperationResult ThemeManager::previewAppearance(const ThemeAppearance& appearance)
{
    return updateAppearance(appearance, false);
}

ThemeManagerOperationResult ThemeManager::applyAppearance(const ThemeAppearance& appearance)
{
    return updateAppearance(appearance, true);
}

ThemeManagerOperationResult ThemeManager::updateAppearance(
    const ThemeAppearance& appearance, bool persist)
{
    ThemeManagerOperationResult result;
    if (!checkPublicationThread(result))
        return result;
    auto desired = appearance;
    if (desired.themeId == committedAppearance_.themeId && desired.paletteId.isEmpty())
        desired.paletteId = committedCandidate_.defaultPaletteId;
    if (persist && desired == this->appearance())
    {
        cancelAppearancePreview();
        lastDiagnostics_.clear();
        return result;
    }
    auto loaded = customizedCandidate(desired, !persist, &publishedCandidate_);
    if (!loaded.ok())
    {
        result.diagnostics = loaded.diagnostics;
        lastDiagnostics_ = result.diagnostics;
        return result;
    }
    if (persist && !persistAppearance(desired, result.diagnostics))
    {
        lastDiagnostics_ = result.diagnostics;
        return result;
    }
    if (persist)
    {
        committedAppearance_ = desired;
        committedCandidate_ = *loaded.candidate;
        previewBaseCandidate_.reset();
    }
    previewActive_ = !persist;
    publishCandidate(*loaded.candidate, true);
    result.published = true;
    lastDiagnostics_.clear();
    return result;
}

void ThemeManager::cancelAppearancePreview()
{
    if (!previewActive_ || QThread::currentThread() != thread())
        return;
    previewActive_ = false;
    previewBaseCandidate_.reset();
    publishCandidate(committedCandidate_, true);
    lastDiagnostics_.clear();
}

void ThemeManager::publishCandidate(const ThemePackageCandidate& candidate,
                                    bool notify, bool reloadAssets)
{
    const auto previous = snapshot_;
    const bool assetsChanged = reloadAssets || publishedThemeId_ != candidate.manifest.id
        || publishedCandidate_.preparedFonts != candidate.preparedFonts
        || publishedAssets_ != candidate.assets || publishedAssetRoots_ != candidate.assetRoots;
    ThemeSnapshot published = scaledThemeSnapshot(*candidate.snapshot, uiScalePercent_ / 100.0);
    ThemeSnapshot structure = published;
    copyThemeColors(structure, *previous);
    structure.generation = previous->generation;
    const bool structureChanged = assetsChanged || structure != *previous;
    published.generation = ++generation_;
    snapshot_ = std::make_shared<const ThemeSnapshot>(std::move(published));
    publishedCandidate_ = candidate;
    assetResolver_.registerSnapshot(snapshot_, candidate.assets,
                                    candidate.assetRoots, assetsChanged ? ThemeSnapshotPtr{} : previous);
    publishedThemeId_ = candidate.manifest.id;
    publishedAssets_ = candidate.assets;
    publishedAssetRoots_ = candidate.assetRoots;
    applyApplicationTheme(structureChanged);
    if (notify) {
        if (structureChanged) emit themeChanged(snapshot_);
        emit appearanceChanged(snapshot_);
    }
}

void ThemeManager::applyApplicationTheme(bool structureChanged)
{
    auto* application = qobject_cast<QApplication*>(QCoreApplication::instance());
    if (!application)
        return;
    auto& fontManager = FontManager::instance();
    const QtControlSkin skin(snapshot_, &assetResolver_);
    const auto font = fontManager.getFont(snapshot_, FontRole::Body);
    if (application->font() != font) application->setFont(font);
    application->styleHints()->setColorScheme(
        snapshot_->colorScheme == ThemeColorScheme::Light
            ? Qt::ColorScheme::Light
            : Qt::ColorScheme::Dark);
    bool refreshWidgetPalettes = structureChanged;
    const QString baseStyleSheet = skin.applicationStyleSheet();
    if (!baseStyleSheet.isNull())
    {
        const auto styleSheet = QtAdsThemeAdapter(snapshot_).composeApplicationStyleSheet(baseStyleSheet);
        refreshWidgetPalettes |= widgetAppearance_.updateStyleSheet(styleSheet);
        const auto& nativeStyleSheet = widgetAppearance_.nativeStyleSheet();
        if (application->styleSheet() != nativeStyleSheet) {
            application->setStyleSheet(nativeStyleSheet);
            refreshWidgetPalettes = true;
        }
    }
    const auto palette = skin.applicationPalette();
    if (application->palette() != palette) {
        application->setPalette(palette);
        refreshWidgetPalettes = true;
    }
    application->setFont(font);
    QToolTip::setFont(fontManager.getFont(snapshot_, FontRole::Caption));
    if (structureChanged) QtAdsThemeAdapter::applyIcons(assetResolver_, snapshot_);
    fontManager.applyTheme(snapshot_);
    for (auto* widget : application->allWidgets()) {
        if (refreshWidgetPalettes)
            HarkenStyle::refreshWidgetAppearance(widget, *this);
        widget->update();
    }
}

bool ThemeManager::persistAppearance(
    const ThemeAppearance& appearance,
    QList<ThemePackageDiagnostic>& diagnostics)
{
    if (!storage_ || !storage_->isWritable())
    {
        diagnostics.append(ThemePackageDiagnostic{
            ThemePackageErrorCode::PersistenceUnavailable,
            QStringLiteral("settings"), QStringLiteral("Appearance"),
            QStringLiteral("Appearance settings storage is not writable.")});
        return false;
    }
    storage_->beginGroup(QStringLiteral("Appearance"));
    storage_->setValue(QStringLiteral("ThemeId"), appearance.themeId);
    storage_->setValue(QStringLiteral("PaletteId"), appearance.paletteId);
    storage_->setValue(QStringLiteral("ThemePaletteColors"), storedPaletteColors(appearance));
    storage_->setValue(QStringLiteral("ThemePaletteColorSources"), storedPaletteSources(appearance));
    storage_->setValue(QStringLiteral("PendingBorderRoleMigrations"), appearance.pendingBorderRoleMigrations.values());
    writeStyleOverrides(*storage_, appearance);
    storage_->remove(QStringLiteral("Colors"));
    storage_->remove(QStringLiteral("PaletteColors"));
    storage_->endGroup();
    storage_->sync();
    return true;
}

QVariantMap ThemeManager::storedPaletteColors(const ThemeAppearance& appearance) const
{
    QVariantMap customizations;
    for (auto theme = appearance.colors.cbegin(); theme != appearance.colors.cend(); ++theme)
    {
        bool inherited = theme.key() == builtinThemeId();
        if (!inherited && std::any_of(theme->cbegin(), theme->cend(), [&](const auto& entries) {
                return entries.contains(markedRole);
            }))
        {
            const auto loaded = loadBaseTheme(theme.key());
            inherited = loaded.ok() && loaded.candidate->usesStudioDefaultColorRoles;
        }
        QVariantMap palettes;
        for (auto palette = theme->cbegin(); palette != theme->cend(); ++palette)
        {
            QVariantMap overrides;
            for (auto color = palette->cbegin(); color != palette->cend(); ++color)
                overrides.insert(color.key(), color->name(inherited && color.key() == markedRole
                    && color->alphaF() == 1.0f ? QColor::HexRgb : QColor::HexArgb));
            if (!overrides.isEmpty())
                palettes.insert(palette.key(), overrides);
        }
        if (!palettes.isEmpty())
            customizations.insert(theme.key(), palettes);
    }
    return customizations;
}

ThemeAppearance ThemeManager::persistedAppearance() const
{
    ThemeAppearance appearance;
    appearance.themeId = builtinThemeId();
    if (!storage_)
        return appearance;
    const QString oldDefault = QStringLiteral("harken.builtin.dark");
    const QString oldAmber = QStringLiteral("harken.builtin.amber");
    const auto themeId = [&](const QString& id) {
        return id == oldDefault ? builtinThemeId() : id;
    };
    const auto readColors = [](const QVariantMap& values) {
        ThemeColorOverrides colors;
        for (auto color = values.cbegin(); color != values.cend(); ++color)
        {
            const QColor parsed(color->toString());
            if (parsed.isValid())
                colors.insert(color.key(), parsed);
        }
        return colors;
    };
    storage_->beginGroup(QStringLiteral("Appearance"));
    const QString id = storage_->value(QStringLiteral("ThemeId")).toString();
    if (!id.isEmpty() && id != oldAmber)
        appearance.themeId = themeId(id);
    appearance.paletteId = storage_->value(QStringLiteral("PaletteId")).toString();
    readStyleOverrides(*storage_, appearance);
    const auto sourceThemes = storage_->value(QStringLiteral("ThemePaletteColorSources")).toMap();
    for (const auto& [owner, palettes] : sourceThemes.asKeyValueRange())
    {
        const auto sourcePalettes = palettes.toMap();
        for (const auto& [paletteId, entries] : sourcePalettes.asKeyValueRange())
        {
            const auto sources = entries.toMap();
            for (const auto& [key, source] : sources.asKeyValueRange())
                if (source.metaType().id() == QMetaType::QString)
                    appearance.colorSources[owner][paletteId].insert(key, source.toString());
        }
    }
    const bool currentFormat = storage_->contains(QStringLiteral("ThemePaletteColors"));
    const auto storedThemes = storage_->value(QStringLiteral("ThemePaletteColors")).toMap();
    if (currentFormat)
    {
        for (auto theme = storedThemes.cbegin(); theme != storedThemes.cend(); ++theme)
        {
            const auto palettes = theme->toMap();
            for (auto palette = palettes.cbegin(); palette != palettes.cend(); ++palette)
                appearance.colors[theme.key()].insert(palette.key(), readColors(palette->toMap()));
        }
    }
    else
    {
        const bool global = storage_->contains(QStringLiteral("PaletteColors"));
        const auto values = storage_->value(global ? QStringLiteral("PaletteColors")
                                                   : QStringLiteral("Colors")).toMap();
        for (auto item = values.cbegin(); item != values.cend(); ++item)
        {
            if (global && !item.key().startsWith(QStringLiteral("theme:")))
                continue;
            const QString owner = global ? item.key().mid(6) : item.key();
            if (owner == oldAmber)
                continue;
            const QString ownerId = themeId(owner);
            const auto loaded = loadBaseTheme(ownerId);
            const QString paletteId = loaded.ok() ? loaded.candidate->defaultPaletteId : QString();
            appearance.colors[ownerId].insert(paletteId, readColors(item->toMap()));
        }
        appearance.paletteId.clear();
    }
    const auto pendingBorders = storage_->value(QStringLiteral("PendingBorderRoleMigrations"));
    storage_->endGroup();
    bool normalized = false;
    QSet<QString> owners;
    for (const auto& [owner, palettes] : std::as_const(appearance.colors).asKeyValueRange())
        owners.insert(owner);
    for (const auto& [owner, palettes] : std::as_const(appearance.colorSources).asKeyValueRange())
        owners.insert(owner);
    const auto pendingOwners = pendingBorders.toStringList();
    appearance.pendingBorderRoleMigrations = pendingBorders.isValid()
        ? QSet<QString>(pendingOwners.cbegin(), pendingOwners.cend()) : owners;
    for (const auto& owner : owners)
    {
        const auto base = loadBaseTheme(owner);
        if (!base.ok()) continue;
        if (appearance.pendingBorderRoleMigrations.contains(owner)) {
            migrateBorderRoleEdits(appearance, owner, *base.candidate);
            normalized = true;
        }
        const auto colors = appearance.colors.value(owner);
        const auto sources = appearance.colorSources.value(owner);
        auto paletteIds = colors.keys() + sources.keys();
        paletteIds.removeDuplicates();
        for (const auto& paletteId : paletteIds)
            if (migrateLocalRoleEdits(appearance, *base.candidate, owner, paletteId))
                normalized = true;
        if (!base.candidate->usesStudioDefaultColorRoles || !appearance.colors.contains(owner))
            continue;
        auto& palettes = appearance.colors[owner];
        for (auto& colors : palettes)
        {
            for (const auto& key : retiredStudioDefaultColorRoles)
                if (colors.remove(key))
                    normalized = true;
            if (migrateStoredColorRoles(colors))
                normalized = true;
        }
        for (const auto& palette : base.candidate->palettes)
        {
            auto overrides = palettes.find(palette.id);
            if (overrides == palettes.end() || !overrides->contains(markedRole))
                continue;
            normalizeOpaqueThemeColors(base.candidate->colorRoles, *overrides, palette.snapshot->ui.colors.workspaceBackground);
            const auto stored = storedThemes.value(owner).toMap().value(palette.id).toMap();
            if (stored.value(markedRole).toString() != overrides->value(markedRole).name(QColor::HexRgb))
                normalized = true;
        }
    }
    if (normalized && storage_->isWritable())
    {
        storage_->setValue(QStringLiteral("Appearance/ThemePaletteColors"), storedPaletteColors(appearance));
        storage_->setValue(QStringLiteral("Appearance/ThemePaletteColorSources"), storedPaletteSources(appearance));
        storage_->setValue(QStringLiteral("Appearance/PendingBorderRoleMigrations"), appearance.pendingBorderRoleMigrations.values());
        if (!currentFormat)
            storage_->remove(QStringLiteral("Appearance/PaletteId"));
        storage_->remove(QStringLiteral("Appearance/Colors"));
        storage_->remove(QStringLiteral("Appearance/PaletteColors"));
        storage_->sync();
    }
    return appearance;
}

void ThemeManager::paintBindAffordance(QPainter& p, const QRect& rect, BindGlyph,
                                       bool active, bool hover, bool enabled) const
{
    p.setRenderHint(QPainter::Antialiasing, true);

    const auto& themeColors = colors();
    const auto& geometry = metrics();
    const QColor normal = active ? themeColors.activated : themeColors.textPrimary;
    const QColor fg = enabled ? normal : themeColors.disabled(normal);

    if (hover && enabled) {
        p.setPen(Qt::NoPen);
        p.setBrush(themeColors.hoverOverlay);
        const qreal inset = geometry.borderWidth;
        p.drawRoundedRect(QRectF(rect).adjusted(inset, inset, -inset, -inset),
                          geometry.radiusSmall, geometry.radiusSmall);
    }

    const QRectF r(rect);
    const double s = geometry.control.smallIconExtent * 7.0 / 16.0;
    const double off = geometry.control.smallIconExtent / 8.0;
    const double radius = geometry.control.smallIconExtent / 10.0;
    const QPointF c = r.center();
    const QRectF back (c.x() - s / 2 - off, c.y() - s / 2 - off, s, s);
    const QRectF front(c.x() - s / 2 + off, c.y() - s / 2 + off, s, s);
    QPen pen(fg, 1.3 * snapshot_->uiScale);
    pen.setJoinStyle(Qt::RoundJoin);

    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(back, radius, radius);

    p.setPen(Qt::NoPen);
    p.setBrush(themeColors.inputBackground);
    p.drawRoundedRect(front, radius, radius);
    if (active) {
        QColor fill = themeColors.activated;
        fill.setAlphaF(fill.alphaF() * 200 / 255.0);
        p.setBrush(fill);
        p.drawRoundedRect(front, radius, radius);
    }
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(front, radius, radius);
}

}
