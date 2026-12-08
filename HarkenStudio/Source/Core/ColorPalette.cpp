#include "ColorPalette.h"

#include "BuiltinTheme.h"
#include "ThemeColorResolver.h"
#include "ThemePackageLoader.h"

#include <QSet>

#include <array>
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

static ColorPalette createDarkTryPalette(const ThemeSnapshot& base, QString id, QString displayName, size_t variant)
{
    static constexpr struct {
        const char* role;
        std::array<const char*, 3> swatches;
    } colors[] = {
        {"global.foreground.title", {"#F7F8F9"}},
        {"global.foreground.primary", {"#F2F4F5"}},
        {"global.foreground.secondary", {"#8E949C", "#9BA1A7", "#9BA1A7"}},
        {"global.foreground.opposite", {"#060809"}},
        {"global.background.shell.header", {"#0C0D10", "#0B0C0E", "#090A0C"}},
        {"global.background.shell.footer", {"#0C0D10", "#0B0C0E", "#090A0C"}},
        {"global.background.workspace", {"#030405"}},
        {"global.background.dock", {"#101215", "#131518", "#0D0F12"}},
        {"global.background.panel", {"#0C0D10", "#111316", "#0D0F12"}},
        {"global.background.container.content", {"#08090B", "#0D0F12", "#0A0B0D"}},
        {"global.background.container.fields", {"#121417", "#181A1D", "#14161A"}},
        {"global.background.container.canvas", {"#060708", "#08090A", "#050607"}},
        {"global.background.raised", {"#1B1E23", "#212326", "#1B1D20"}},
        {"global.background.border.panel", {"#23262C", "#24262A", "#1B1D21"}},
        {"global.background.border.zone", {"#23262C", "#282A2D", "#222429"}},
        {"global.component.button.background", {"#1A1C20", "#242629", "#1E2023"}},
        {"global.component.button.border", {"#30343B", "#34373C", "#2D3035"}},
        {"global.component.input.background", {"#08090B", "#0A0B0D", "#070809"}},
        {"global.component.input.border", {"#30343B", "#34373C", "#292C31"}},
        {"global.component.dropdown.background", {"#0A0B0D", "#0D0E10", "#090A0C"}},
        {"global.component.dropdown.border", {"#30343B", "#34373C", "#2D3035"}},
        {"global.component.header.primary.background", {"#15171B", "#202225", "#191B1E"}},
        {"global.component.header.secondary.background", {"#101215", "#1A1C1F", "#131518"}},
        {"global.component.grid", {"#1C1F24", "#24262A", "#1D2023"}},
        {"global.component.table.background.shell", {"#15171B", "#1C1E21", "#16181B"}},
        {"global.component.table.background.content", {"#0C0D10", "#111316", "#0D0F12"}},
        {"global.component.table.border", {"#23262C", "#2A2D31", "#222429"}},
        {"global.component.scrollbar.thumb", {"#40454A", "#4B4F54", "#43484D"}},
        {"global.component.scrollbar.track", {"#00000000"}},
        {"global.component.slider.thumb", {"#C9CED4"}},
        {"global.component.slider.track.fill", {"#1F8C9E", "#1F8C9E", "#33B6E5"}},
        {"global.component.slider.track.unfill", {"#22252B", "#292B2F", "#232529"}},
        {"global.component.selected", {"#13314F", "#143553", "#112C45"}},
        {"global.overlay.hover", {"#16F2F4F5", "#1BF2F4F5", "#14F2F4F5"}},
        {"global.overlay.disabled", {"#9C0C0D10", "#9C111316", "#9C0D0F12"}},
        {"global.overlay.drop", {"#3733B6E5"}},
        {"global.state.activated", {"#33B6E5"}},
        {"global.state.marked", {"#124A5C"}},
        {"global.state.playing", {"#3DBA4E"}},
        {"global.state.stop", {"#F0524F"}},
        {"global.state.success", {"#3DBA4E"}},
        {"global.state.warning", {"#F0A030"}},
        {"global.state.error", {"#F0524F"}},
        {"global.series.first", {"#22B497"}},
        {"global.series.second", {"#9F98D5"}},
        {"global.series.third", {"#33B6E5"}},
        {"global.series.fourth", {"#E2AB55"}},
        {"global.series.fifth", {"#D88182"}},
        {"global.series.sixth", {"#6DC77A"}},
        {"global.series.seventh", {"#849DE0"}},
        {"local.toolbar.background", {"#101215", "#0D0E10", "#0D0F12"}},
        {"local.toolbar.control.background", {"#15171B", "#1A1C1F", "#181A1D"}},
        {"local.toolbar.control.border", {"#30343B", "#303236", "#292C31"}},
        {"local.toolbar.reset", {"#C9CED4"}},
        {"local.toolbar.remote", {"#22B497"}},
        {"local.toolbar.capture", {"#F0524F"}},
        {"local.waveform.level.quiet", {"#C822B497", "#C822B497", "#DC22B497"}},
        {"local.waveform.level.peak", {"#DF33B6E5", "#DF33B6E5", "#F033B6E5"}},
        {"local.waveform.trim", {"#2A7FD4"}},
        {"local.curve.volume", {"#33B6E5"}},
        {"local.curve.pitch", {"#3DBA4E"}},
        {"local.curve.fade", {"#22B497"}},
        {"local.meter.grid", {"#25282C", "#292C30", "#222529"}},
        {"local.meter.peak.gradient.normal", {"#22B497"}},
        {"local.meter.peak.holdline", {"#DBF2F4F5"}},
        {"local.meter.spectrum.peak", {"#EB33B6E5", "#EB33B6E5", "#FF33B6E5"}},
        {"local.meter.spectrum.holdline", {"#9EC9CED4"}},
        {"local.meter.spectrogram.gradient.low", {"#08090B"}},
        {"local.meter.spectrogram.gradient.lower.middle", {"#10314C"}},
        {"local.meter.spectrogram.gradient.middle", {"#1F6779"}},
        {"local.meter.spectrogram.gradient.upper.middle", {"#21A083"}},
        {"local.meter.spectrogram.gradient.high", {"#D4EAD9"}},
        {"local.timeline.track.background.header", {"#101215", "#15171A", "#111316"}},
        {"local.timeline.track.background.body", {"#0C0D10", "#101215", "#0C0E11"}},
        {"local.timeline.clip.background", {"#2A7FD4"}},
        {"local.timeline.marker.entry", {"#C9CED4"}},
        {"local.timeline.marker.exit", {"#F0524F"}},
        {"local.background.node.shell.background", {"#0B0D10", "#101215", "#0A0C0E"}},
        {"local.blueprint.node.header.background", {"#1B1E23", "#24262A", "#1B1D20"}},
        {"local.blueprint.node.body.background", {"#101215", "#15171A", "#101214"}},
        {"local.blueprint.node.border", {"#30343B", "#34373C", "#292C31"}},
        {"local.blueprint.grid", {"#24272B", "#292C30", "#202226"}},
        {"local.blueprint.connection", {"#62686F", "#6A7076", "#60656B"}},
        {"local.blueprint.selected", {"#2A7FD4", "#2A7FD4", "#33B6E5"}},
        {"local.blueprint.shadow", {"#76000000"}},
    };
    ColorPalette palette{std::move(id), std::move(displayName), {}, {}, studioDefaultColorSources()};
    for (const auto& entry : colors) {
        const auto role = QString::fromLatin1(entry.role);
        const auto* swatch = entry.swatches[variant] ? entry.swatches[variant] : entry.swatches.front();
        palette.colors.insert(role, QColor(QLatin1StringView(swatch)));
        palette.sources.remove(role);
    }

    const auto& roles = studioDefaultColorRoles();
    auto theme = base;
    auto resolved = resolvePaletteRoleColors(roles, palette, {}, {});
    if (!resolved || !resolveThemeColors(theme, roles, *resolved))
        qFatal("Could not resolve the built-in Dark Try palette.");

    const QColor green("#3DBA4E");
    const QColor teal("#22B497");
    const QColor cyan("#33B6E5");
    const QColor blue("#2A7FD4");
    auto& ui = theme.ui.colors;
    auto& spectrum = theme.domains.meter.spectrumMeter.colors;
    ui.startupWave = std::array{QColor("#030605"), QColor("#0D3F32"), teal, QColor("#F2F4F5")};
    if (variant == 1)
        ui.toolbarUnderline = std::array{green, teal, cyan, blue};
    if (variant == 2) {
        ui.sliderFillStart = green;
        spectrum.traceAccentStops = std::array{green, teal, blue};
    }

    const auto withAlpha = [](QColor color, int alpha) {
        color.setAlpha(alpha);
        return color;
    };
    spectrum.fillTop = withAlpha(teal, 151);
    spectrum.fillUpperMiddle = withAlpha(cyan, 104);
    spectrum.fillLowerMiddle = withAlpha(blue, 66);
    spectrum.fillBottom = withAlpha(blue, 18);
    spectrum.lineGlowWide = QColor();
    spectrum.lineGlowMedium = QColor();
    spectrum.lineGlowNarrow = QColor();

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
    const auto dark = palettes.front().snapshot;
    palettes.append(createDarkTryPalette(*dark, QStringLiteral("dark-try"), QStringLiteral("Dark Try"), 0));
    palettes.append(createDarkTryPalette(*dark, QStringLiteral("dark-try-2"), QStringLiteral("Dark Try 2"), 1));
    palettes.append(createDarkTryPalette(*dark, QStringLiteral("dark-try-3"), QStringLiteral("Dark Try 3"), 2));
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
