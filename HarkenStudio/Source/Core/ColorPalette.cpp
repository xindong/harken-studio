#include "ColorPalette.h"

#include "BuiltinTheme.h"
#include "ThemeColorResolver.h"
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
        {QStringLiteral("local.toolbar.overline.first"), QStringLiteral("global.overlay.highlight.first")},
        {QStringLiteral("local.toolbar.overline.second"), QStringLiteral("global.overlay.highlight.second")},
        {QStringLiteral("local.toolbar.play"), QStringLiteral("global.state.playing")},
        {QStringLiteral("local.toolbar.stop"), QStringLiteral("global.state.stop")},
        {QStringLiteral("local.toolbar.lockAudition"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.timeline.track.background.header"), QStringLiteral("global.background.container.fields")},
        {QStringLiteral("local.timeline.track.background.body"), QStringLiteral("global.background.container.canvas")},
        {QStringLiteral("local.meter.grid"), QStringLiteral("global.component.grid")},
        {QStringLiteral("local.meter.peak.gradient.normal"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.meter.peak.gradient.warning"), QStringLiteral("global.state.warning")},
        {QStringLiteral("local.meter.peak.gradient.overload"), QStringLiteral("global.state.error")},
        {QStringLiteral("local.meter.spectrum.gradient.low"), QStringLiteral("global.overlay.highlight.first")},
        {QStringLiteral("local.meter.spectrum.gradient.high"), QStringLiteral("global.overlay.highlight.second")},
        {QStringLiteral("local.timeline.cursor"), QStringLiteral("global.state.playing")},
        {QStringLiteral("local.blueprint.canvas.background"), QStringLiteral("global.background.container.canvas")},
        {QStringLiteral("local.blueprint.node.border"), QStringLiteral("global.background.border.zone")},
        {QStringLiteral("local.blueprint.node.port.background"), QStringLiteral("global.state.activated")},
        {QStringLiteral("local.blueprint.node.port.foreground"), QStringLiteral("global.foreground.opposite")},
        {QStringLiteral("local.blueprint.node.selected.gradient.first"), QStringLiteral("global.overlay.highlight.first")},
        {QStringLiteral("local.blueprint.node.selected.gradient.second"), QStringLiteral("global.overlay.highlight.second")},
        {QStringLiteral("local.blueprint.grid"), QStringLiteral("global.component.grid")},
        {QStringLiteral("local.blueprint.connection.selected"), QStringLiteral("global.component.selected")},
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

static ColorPalette createDarkTryPalette(const ThemeSnapshot& base)
{
    static constexpr struct {
        const char* role;
        const char* swatch;
    } colors[] = {
        {"global.foreground.title", "#F7F8F9"},
        {"global.foreground.primary", "#F2F4F5"},
        {"global.foreground.secondary", "#9BA1A7"},
        {"global.foreground.opposite", "#060809"},
        {"global.background.shell.header", "#0B0C0E"},
        {"global.background.shell.footer", "#0B0C0E"},
        {"global.background.workspace", "#030405"},
        {"global.background.dock", "#131518"},
        {"global.background.panel", "#111316"},
        {"global.background.container.content", "#0D0F12"},
        {"global.background.container.fields", "#181A1D"},
        {"global.background.container.canvas", "#08090A"},
        {"global.background.raised", "#212326"},
        {"global.background.border.panel", "#24262A"},
        {"global.background.border.zone", "#282A2D"},
        {"global.component.button.background", "#242629"},
        {"global.component.button.border", "#34373C"},
        {"global.component.input.background", "#0A0B0D"},
        {"global.component.input.border", "#34373C"},
        {"global.component.dropdown.background", "#0D0E10"},
        {"global.component.dropdown.border", "#34373C"},
        {"global.component.header.primary.background", "#202225"},
        {"global.component.header.secondary.background", "#1A1C1F"},
        {"global.component.grid", "#24262A"},
        {"global.component.table.background.shell", "#1C1E21"},
        {"global.component.table.background.content", "#111316"},
        {"global.component.table.border", "#2A2D31"},
        {"global.component.scrollbar.thumb", "#4B4F54"},
        {"global.component.scrollbar.track", "#00000000"},
        {"global.component.slider.thumb", "#C9CED4"},
        {"global.component.slider.fill.start", "#3DBA4E"},
        {"global.component.slider.fill.end", "#2A7FD4"},
        {"global.component.slider.unfill", "#292B2F"},
        {"global.component.selected", "#143553"},
        {"global.overlay.hover", "#1BF2F4F5"},
        {"global.overlay.disabled", "#9C111316"},
        {"global.overlay.drop", "#3733B6E5"},
        {"global.overlay.highlight.first", "#E63DBA4E"},
        {"global.overlay.highlight.second", "#E62A7FD4"},
        {"global.overlay.bloom", "#3333B6E5"},
        {"global.state.activated", "#33B6E5"},
        {"global.state.marked", "#124A5C"},
        {"global.state.playing", "#3DBA4E"},
        {"global.state.stop", "#F0524F"},
        {"global.state.success", "#3DBA4E"},
        {"global.state.warning", "#F0A030"},
        {"global.state.error", "#F0524F"},
        {"global.series.first", "#22B497"},
        {"global.series.second", "#9F98D5"},
        {"global.series.third", "#33B6E5"},
        {"global.series.fourth", "#E2AB55"},
        {"global.series.fifth", "#D88182"},
        {"global.series.sixth", "#6DC77A"},
        {"global.series.seventh", "#849DE0"},
        {"local.toolbar.background", "#0D0E10"},
        {"local.toolbar.control.background", "#1A1C1F"},
        {"local.toolbar.control.border", "#303236"},
        {"local.toolbar.reset", "#C9CED4"},
        {"local.toolbar.remote", "#22B497"},
        {"local.toolbar.capture", "#F0524F"},
        {"local.waveform.level.quiet", "#C822B497"},
        {"local.waveform.level.peak", "#DF33B6E5"},
        {"local.waveform.trim", "#2A7FD4"},
        {"local.curve.volume", "#33B6E5"},
        {"local.curve.pitch", "#3DBA4E"},
        {"local.curve.fade", "#22B497"},
        {"local.meter.grid", "#292C30"},
        {"local.meter.peak.gradient.normal", "#22B497"},
        {"local.meter.peak.holdline", "#DBF2F4F5"},
        {"local.meter.spectrum.holdline", "#9EC9CED4"},
        {"local.meter.spectrogram.gradient.low", "#08090B"},
        {"local.meter.spectrogram.gradient.lower.middle", "#10314C"},
        {"local.meter.spectrogram.gradient.middle", "#1F6779"},
        {"local.meter.spectrogram.gradient.upper.middle", "#21A083"},
        {"local.meter.spectrogram.gradient.high", "#D4EAD9"},
        {"local.timeline.track.background.header", "#15171A"},
        {"local.timeline.track.background.body", "#101215"},
        {"local.timeline.clip.background", "#2A7FD4"},
        {"local.timeline.marker.entry", "#C9CED4"},
        {"local.timeline.marker.exit", "#F0524F"},
        {"local.blueprint.node.header.background", "#24262A"},
        {"local.blueprint.node.body.background", "#15171A"},
        {"local.blueprint.node.shell.background", "#17191D"},
        {"local.blueprint.node.border", "#34373C"},
        {"local.blueprint.grid", "#292C30"},
        {"local.blueprint.connection", "#6A7076"},
        {"local.blueprint.connection.selected", "#2A7FD4"},
        {"local.blueprint.shadow", "#76000000"},
    };
    ColorPalette palette{QStringLiteral("dark-try-2"), QStringLiteral("Dark Try 2"), {}, {}, studioDefaultColorSources()};
    for (const auto& entry : colors) {
        const auto role = QString::fromLatin1(entry.role);
        palette.colors.insert(role, QColor(QLatin1StringView(entry.swatch)));
        palette.sources.remove(role);
    }

    const auto& roles = studioDefaultColorRoles();
    auto theme = base;
    auto resolved = resolvePaletteRoleColors(roles, palette, {}, {});
    if (!resolved || !resolveThemeColors(theme, roles, *resolved))
        qFatal("Could not resolve the built-in Dark Try 2 palette.");

    palette.colors = std::move(*resolved);
    palette.snapshot = std::make_shared<const ThemeSnapshot>(std::move(theme));
    return palette;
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
    palettes.append(createDarkTryPalette(*palettes.front().snapshot));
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
