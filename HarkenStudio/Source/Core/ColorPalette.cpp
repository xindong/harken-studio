#include "ColorPalette.h"

#include "BuiltinTheme.h"
#include "ThemePackageLoader.h"

#include <QSet>

#include <utility>

namespace harken::studio {

std::optional<ThemeColorOverrides> resolvePaletteRoleColors(const QVector<ThemeColorRole>& roles,
    const ColorPalette& palette, const ThemeColorSources& sourceOverrides,
    const ThemeColorOverrides& colorOverrides)
{
    ThemeColorSources sources = palette.sources;
    sources.insert(sourceOverrides);
    QSet<QString> keys;
    for (const auto& role : roles)
        keys.insert(role.key);
    for (const auto& [key, source] : sources.asKeyValueRange())
        if (!key.startsWith(QStringLiteral("local.")) || !keys.contains(key)
            || (!source.isEmpty() && (!source.startsWith(QStringLiteral("global.")) || !keys.contains(source))))
            return std::nullopt;
    for (const auto& [key, color] : colorOverrides.asKeyValueRange())
        if (!keys.contains(key) || !color.isValid())
            return std::nullopt;

    ThemeColorOverrides resolved;
    for (const auto& role : roles) {
        const QString source = sources.value(role.key);
        const QString& baseKey = source.isEmpty() ? role.key : source;
        const QColor value = colorOverrides.value(role.key, colorOverrides.value(baseKey, palette.colors.value(baseKey)));
        if (!value.isValid())
            return std::nullopt;
        resolved.insert(role.key, value);
    }
    return resolved;
}

static const ThemeColorSources& studioDefaultColorSources()
{
    static const ThemeColorSources sources{
        {QStringLiteral("local.toolbar.background"), QStringLiteral("global.background.panel")},
        {QStringLiteral("local.toolbar.control.background"), QStringLiteral("global.component.button.background")},
        {QStringLiteral("local.toolbar.control.border"), QStringLiteral("global.component.button.border")},
        {QStringLiteral("local.toolbar.play"), QStringLiteral("global.state.playing")},
        {QStringLiteral("local.toolbar.stop"), QStringLiteral("global.state.stop")},
        {QStringLiteral("local.toolbar.lockAudition"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.timeline.track.background.header"), QStringLiteral("global.background.container.fields")},
        {QStringLiteral("local.timeline.track.background.body"), QStringLiteral("global.background.container.canvas")},
        {QStringLiteral("local.meter.grid"), QStringLiteral("global.component.grid")},
        {QStringLiteral("local.meter.peak.gradient.normal"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.meter.peak.gradient.warning"), QStringLiteral("global.state.warning")},
        {QStringLiteral("local.meter.peak.gradient.overload"), QStringLiteral("global.state.error")},
        {QStringLiteral("local.timeline.cursor"), QStringLiteral("global.state.playing")},
        {QStringLiteral("local.blueprint.canvas.background"), QStringLiteral("global.background.container.canvas")},
        {QStringLiteral("local.blueprint.node.border"), QStringLiteral("global.background.border.zone")},
        {QStringLiteral("local.blueprint.node.port.background"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.blueprint.node.port.foreground"), QStringLiteral("global.foreground.opposite")},
        {QStringLiteral("local.blueprint.grid"), QStringLiteral("global.component.grid")},
        {QStringLiteral("local.blueprint.selected"), QStringLiteral("global.component.selected")},
    };
    return sources;
}

ThemeColorOverrides studioDefaultRoleColors(const ThemeSnapshot& theme)
{
    ColorPalette palette;
    palette.sources = studioDefaultColorSources();
    const auto& roles = studioDefaultColorRoles();
    for (const auto& role : roles)
        if (!palette.sources.contains(role.key))
            palette.colors.insert(role.key, readThemeColor(theme, role.bindings.first().target));
    return resolvePaletteRoleColors(roles, palette, {}, {}).value();
}

QList<ColorPalette> createStudioDefaultPalettes()
{
    QList<ColorPalette> palettes;
    const auto add = [&](const QString& id, const QString& name, ThemeSnapshot theme) {
        ColorPalette palette{id, name, {}, std::make_shared<const ThemeSnapshot>(std::move(theme)), studioDefaultColorSources()};
        palette.colors = studioDefaultRoleColors(*palette.snapshot);
        palettes.append(std::move(palette));
    };
    add(QStringLiteral("dark"), QStringLiteral("Dark"), createBuiltinDarkTheme());
    add(QStringLiteral("light"), QStringLiteral("Light"), createBuiltinLightTheme());
    for (const int variant : {4, 5})
        add(QStringLiteral("dark-try-%1").arg(variant), QStringLiteral("Dark Try %1").arg(variant),
            createBuiltinDarkTryTheme(variant));
    return palettes;
}

void copyThemeColors(ThemeSnapshot& target, const ThemeSnapshot& source)
{
    target.colorScheme = source.colorScheme;
    target.ui.colors = source.ui.colors;
    target.qtPalette = source.qtPalette;
    target.thirdParty.qtAds.chromeBackground = source.thirdParty.qtAds.chromeBackground;
    target.thirdParty.qtAds.activeTabAccent = source.thirdParty.qtAds.activeTabAccent;
    target.thirdParty.qtAds.activeTabAccentOpacity = source.thirdParty.qtAds.activeTabAccentOpacity;
    target.thirdParty.qtAds.dropOverlayOpacity = source.thirdParty.qtAds.dropOverlayOpacity;

    auto& waveform = target.domains.waveform;
    const auto& sourceWaveform = source.domains.waveform;
    waveform.rulerBackground = sourceWaveform.rulerBackground;
    waveform.canvasBackground = sourceWaveform.canvasBackground;
    waveform.border = sourceWaveform.border;
    waveform.grid = sourceWaveform.grid;
    waveform.trimHandle = sourceWaveform.trimHandle;
    waveform.loopHandle = sourceWaveform.loopHandle;
    waveform.fadeHandle = sourceWaveform.fadeHandle;
    waveform.staticMode = sourceWaveform.staticMode;
    waveform.colorMapMode = sourceWaveform.colorMapMode;
    waveform.splitStereo.divider = sourceWaveform.splitStereo.divider;
    waveform.splitStereo.label = sourceWaveform.splitStereo.label;
    waveform.dbScale.grid = sourceWaveform.dbScale.grid;
    waveform.dbScale.label = sourceWaveform.dbScale.label;

    auto& meter = target.domains.meter;
    const auto& sourceMeter = source.domains.meter;
    meter.rulerBackground = sourceMeter.rulerBackground;
    meter.interaction.colors = sourceMeter.interaction.colors;
    meter.peakMeter.colors = sourceMeter.peakMeter.colors;
    meter.spectrumMeter.colors = sourceMeter.spectrumMeter.colors;
    meter.spectrogramMeter.colors = sourceMeter.spectrogramMeter.colors;
    meter.peakMeter.metrics.gradientErrorStop = sourceMeter.peakMeter.metrics.gradientErrorStop;
    meter.peakMeter.metrics.gradientWarningStop = sourceMeter.peakMeter.metrics.gradientWarningStop;
    meter.peakMeter.metrics.gradientAccentStop = sourceMeter.peakMeter.metrics.gradientAccentStop;
    meter.spectrumMeter.metrics.fillTopStop = sourceMeter.spectrumMeter.metrics.fillTopStop;
    meter.spectrumMeter.metrics.fillUpperMiddleStop = sourceMeter.spectrumMeter.metrics.fillUpperMiddleStop;
    meter.spectrumMeter.metrics.fillLowerMiddleStop = sourceMeter.spectrumMeter.metrics.fillLowerMiddleStop;
    meter.spectrumMeter.metrics.fillBottomStop = sourceMeter.spectrumMeter.metrics.fillBottomStop;

    target.domains.curve.colors = source.domains.curve.colors;
    target.domains.curve.metrics.discreteGuideAlpha = source.domains.curve.metrics.discreteGuideAlpha;
    target.domains.nodeGraphNode = source.domains.nodeGraphNode;
    target.domains.blueprint = source.domains.blueprint;
    target.domains.timeline = source.domains.timeline;
    target.domains.music = source.domains.music;
    target.domains.log = source.domains.log;
    target.inheritedColorSources = source.inheritedColorSources;
    target.domains.ai = source.domains.ai;
}

}
