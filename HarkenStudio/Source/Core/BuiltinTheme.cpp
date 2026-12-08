#include "BuiltinTheme.h"
#include "ColorPalette.h"
#include "ThemeColorResolver.h"
#include "ThemeMetricsDerivation.h"

#include <QFont>

namespace harken::studio {

const ThemeTypography& builtinThemeTypography()
{
    static const auto typography = [] {
        ThemeTypography roles;
        roles.body.source = ThemeFontSource::System;
        roles.body.family = QStringLiteral("Inter");
        roles.body.fallbackFamilies = {QStringLiteral("Segoe UI")};
        roles.mono.source = ThemeFontSource::System;
#ifdef Q_OS_WIN
        roles.mono.family = QStringLiteral("Consolas");
#endif
        return roles;
    }();
    return typography;
}

ThemeSnapshot createBuiltinDarkTheme()
{
    ThemeSnapshot theme;
    theme.ui.typography = builtinThemeTypography();
    auto& colors = theme.ui.colors;

    colors.activated = QColor("#00F0FF");
    colors.marked = QColor("#085F6A");
    colors.legacyAccentHover = QColor("#33F5FF");
    colors.activatedText = QColor("#000000");

    colors.categoricalPalette = {{
        colors.activated,
        QColor("#B69CFF"),
        QColor("#F4C66A"),
        QColor("#6AAEFF"),
        QColor("#FF8A78"),
        QColor("#72D6A0"),
        QColor("#EE8FCB"),
    }};

    colors.workspaceBackground = QColor("#06080D");
    colors.inputBackground = QColor("#171C28");
    colors.dropdownBackground = colors.inputBackground;
    colors.popupBackground = QColor("#222836");
    colors.panelBackground = QColor("#10151F");
    colors.contentBackground = QColor("#0D111A");
    colors.fieldsBackground = colors.contentBackground;
    colors.canvasBackground = colors.contentBackground;
    colors.shellHeaderBackground = QColor("#171C28");
    colors.shellFooterBackground = QColor("#0D111A");
    colors.primaryHeaderBackground = QColor("#1B2130");
    colors.dockHeaderBackground = colors.primaryHeaderBackground;
    colors.secondaryHeaderBackground = QColor("#171C28");
    colors.tableShellBackground = QColor("#1B2130");
    colors.tableContentBackground = colors.contentBackground;
    colors.legacyBgHover = QColor("#212838");
    colors.hoverOverlay = QColor("#14E0E0E0");
    colors.selectedBackground = QColor("#233C5F");
    colors.dropTargetOverlay = QColor("#2400F0FF");

    colors.borderPanel = QColor("#313848");
    colors.borderZone = colors.borderPanel;
    colors.inputBorder = QColor("#3D4554");
    colors.dropdownBorder = colors.inputBorder;
    colors.tableBorder = colors.inputBorder;
    colors.borderTick = QColor("#272E3C");
    colors.scrollbarThumb = colors.borderPanel;
    colors.scrollbarTrack = Qt::transparent;
    colors.sliderTrack = QColor("#2A3140");
    colors.sliderFill = QColor("#378191");
    colors.sliderThumb = QColor("#A9B4C2");
    colors.buttonBackground = QColor("#242A3A");
    colors.buttonBorder = QColor("#3D4554");
    colors.toolbarBackground = colors.panelBackground;
    colors.toolbarControlBackground = colors.buttonBackground;
    colors.toolbarControlBorder = colors.buttonBorder;

    colors.textPrimary = QColor("#E0E0E0");
    colors.textSecondary = QColor("#AAAAAA");
    colors.textTitle = colors.textPrimary;
    colors.disabledOverlay = QColor("#B410151F");

    colors.success = QColor("#4CAF50");
    colors.warning = QColor("#FF9800");
    colors.error = QColor("#F44336");
    colors.info = QColor("#2196F3");
    colors.play = colors.success;
    colors.stop = colors.error;

    colors.toolStop = colors.stop;
    colors.toolReset = colors.warning;
    colors.toolLockAudition = colors.activated;
    colors.toolRemote = colors.warning;
    colors.toolCapture = colors.error;

    colors.shellCloseHover = QColor("#E81123");
    colors.shellClosePressed = QColor("#F1707A");

    auto& metrics = theme.ui.metrics;
    metrics.radiusSmall = 4;
    metrics.radiusMedium = 6;
    metrics.radiusLarge = 8;
    metrics.spacingXSmall = 4;
    metrics.spacingSmall = 8;
    metrics.spacingMedium = 12;
    metrics.spacingLarge = 16;
    metrics.spacingCompact = 2;
    metrics.spacingXLarge = 24;
    metrics.borderWidth = 1;
    metrics.accentBorderWidth = 2;
    metrics.radiusCompact = 2;
    metrics.controlHeight = 20;
    metrics.iconExtent = 20;
    metrics.control.compactHeight = 20;
    metrics.control.largeHeight = 32;
    metrics.control.smallIconExtent = 16;
    metrics.control.largeIconExtent = 24;

    auto& recipes = theme.ui.recipes.entries;
    const auto makeTrackHeader = [](ComponentRecipeBreakpoint breakpoint) {
        ComponentRecipe track;
        track.host = ComponentRecipeHostId::TrackHeader;
        track.breakpoint = breakpoint;
        track.variant = ComponentRecipeVariant::TrackExpanded;
        const bool compact = breakpoint == ComponentRecipeBreakpoint::Compact;
        const auto add = [&](ComponentRecipeSlotId id,
                             ComponentRecipeAlignment alignment,
                             int minimum,
                             int preferred,
                             int maximum,
                             bool visible = true) {
            ComponentRecipeSlot item;
            item.id = id;
            item.alignment = alignment;
            item.minimum = minimum;
            item.preferred = preferred;
            item.maximum = maximum;
            item.visible = visible;
            track.items.append(item);
        };
        add(ComponentRecipeSlotId::Color, ComponentRecipeAlignment::Fill, 4, 4, 4);
        add(ComponentRecipeSlotId::Identity, ComponentRecipeAlignment::Fill, 48, -1, -1);
        add(ComponentRecipeSlotId::Controls, ComponentRecipeAlignment::Start, 48, 48, 48);
        add(ComponentRecipeSlotId::Routing, ComponentRecipeAlignment::Fill, 48, -1, -1, !compact);
        add(ComponentRecipeSlotId::Params, ComponentRecipeAlignment::Start, 104, 104, 104, !compact);
        add(ComponentRecipeSlotId::Meter, ComponentRecipeAlignment::Fill, -1, -1, -1);
        return track;
    };
    recipes.insert(componentRecipeKey(ComponentRecipeHostId::TrackHeader,
                                      ComponentRecipeBreakpoint::Default),
                   makeTrackHeader(ComponentRecipeBreakpoint::Default));
    recipes.insert(componentRecipeKey(ComponentRecipeHostId::TrackHeader,
                                      ComponentRecipeBreakpoint::Compact),
                   makeTrackHeader(ComponentRecipeBreakpoint::Compact));

    auto& palette = theme.qtPalette;
    palette.brightText = QColor(0xFF, 0xFF, 0xFF);
    palette.light = QColor(0xE0, 0xE0, 0xE0);
    palette.dark = QColor(0x88, 0x88, 0x88);
    palette.mid = QColor(0x2A, 0x2E, 0x35);

    auto& qtAds = theme.thirdParty.qtAds;
    qtAds.activeTabAccentOpacity = 0.35;
    qtAds.dropOverlayOpacity = 0.08;

    auto& domains = theme.domains;
    domains.timeline.border = colors.tableBorder;


    auto& meterInteractionColors = domains.meter.interaction.colors;
    meterInteractionColors.accentGuide = QColor(0xFF, 0x88, 0x00);

    auto& peakColors = domains.meter.peakMeter.colors;
    peakColors.holdHalo = QColor(0xE0, 0xE0, 0xE0, 0x19);
    peakColors.holdLine = QColor(0xE0, 0xE0, 0xE0, 0xEA);
    peakColors.clipText = QColor(0xFF, 0xFF, 0xFF);

    auto& peakMetrics = domains.meter.peakMeter.metrics;
    peakMetrics.gradientErrorStop = 6.0 / 102.0;
    peakMetrics.gradientWarningStop = 12.0 / 102.0;
    peakMetrics.gradientAccentStop = 30.0 / 102.0;

    auto& spectrumColors = domains.meter.spectrumMeter.colors;
    spectrumColors.fillTop = colors.activated;
    spectrumColors.fillTop.setAlpha(160);
    spectrumColors.fillUpperMiddle = QColor("#782196F3");
    spectrumColors.fillLowerMiddle = colors.activated;
    spectrumColors.fillLowerMiddle.setAlpha(80);
    spectrumColors.fillBottom = colors.activated;
    spectrumColors.fillBottom.setAlpha(24);
    spectrumColors.lineGlowWide = colors.activated;
    spectrumColors.lineGlowWide.setAlpha(15);
    spectrumColors.lineGlowMedium = colors.activated;
    spectrumColors.lineGlowMedium.setAlpha(40);
    spectrumColors.lineGlowNarrow = colors.activated;
    spectrumColors.lineGlowNarrow.setAlpha(120);
    spectrumColors.lineHighlight = QColor("#DC33F5FF");
    spectrumColors.peakLine = QColor(0xFF, 0xFF, 0xFF);
    spectrumColors.peakLine.setAlpha(128);

    auto& spectrumMetrics = domains.meter.spectrumMeter.metrics;
    spectrumMetrics.fillTopStop = 0.0;
    spectrumMetrics.fillUpperMiddleStop = 0.3;
    spectrumMetrics.fillLowerMiddleStop = 0.6;
    spectrumMetrics.fillBottomStop = 1.0;

    auto& spectrogramColors = domains.meter.spectrogramMeter.colors;
    spectrogramColors.gradientLow = QColor("#1A0A2E");
    spectrogramColors.gradientLowerMiddle = QColor("#4A1A6E");
    spectrogramColors.gradientMiddle = QColor("#CC4422");
    spectrogramColors.gradientUpperMiddle = QColor("#EE8833");
    spectrogramColors.gradientHigh = QColor("#FFCC44");

    domains.waveform.trimHandle = QColor(0x3E, 0x8E, 0xF7);
    domains.waveform.loopHandle = QColor(0x4A, 0xBD, 0x80);
    domains.waveform.fadeHandle = QColor(0x4A, 0xBD, 0x80);
    domains.waveform.staticMode.quiet = QColor(60, 140, 255, 180);
    domains.waveform.staticMode.peak = QColor(60, 255, 255, 180);
    domains.waveform.staticMode.accentQuietAlpha = 100;
    domains.waveform.staticMode.accentPeakAlpha = 255;
    domains.waveform.colorMapMode.offset = {0.4f, 0.0f, 0.67f, 0.10f};
    domains.waveform.colorMapMode.slope = {0.6f, 0.27f, -0.34f, 0.75f};

    auto& curveColors = domains.curve.colors;
    curveColors.attenuationVolume = QColor("#E8B568");
    curveColors.attenuationPitch = QColor(0x4A, 0x9D, 0xE0);
    curveColors.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;
    curveColors.ghost = QColor(0xFF, 0xFF, 0xFF, 90);
    curveColors.lassoBorder = QColor(0xFF, 0xFF, 0xFF, 150);
    curveColors.lassoFill = QColor(0xFF, 0xFF, 0xFF, 28);
    curveColors.playhead = QColor(0xC8, 0xD2, 0xDC, 90);

    auto& curveMetrics = domains.curve.metrics;
    curveMetrics.discreteGuideAlpha = 75;


    domains.nodeGraphNode.headerBackground = QColor("#1B2130");
    domains.nodeGraphNode.bodyNormal = QColor("#222836");

    domains.blueprint.nodeBorder = colors.borderZone;
    domains.blueprint.nodeShellBackground = QColor("#151B27");
    domains.blueprint.nodePortBackground = colors.activated;
    domains.blueprint.nodePortForeground = colors.activatedText;
    domains.blueprint.connection = QColor("#646464");
    domains.blueprint.selected = colors.selectedBackground;
    domains.blueprint.shadow = QColor("#3C000000");

    domains.timeline.entry = QColor(0xFF, 0xCA, 0x28);
    domains.timeline.exit = colors.error;
    domains.timeline.clip = QColor(54, 105, 168);
    domains.timeline.emergenceMarker = QColor(255, 190, 64);
    domains.timeline.unavailableOverlay = QColor(128, 128, 128, 28);
    domains.timeline.unavailableText = QColor(255, 255, 255, 70);
    domains.timeline.outOfSpanVeil = QColor(0x0B, 0x0E, 0x14, 0x66);

    domains.music.beatGridMajor = QColor(0xFF, 0xFF, 0xFF, 0x30);
    domains.music.beatGridMinor = QColor(0xFF, 0xFF, 0xFF, 0x12);

    domains.log.debug = QColor(0x80, 0x80, 0x80);
    domains.log.info = QColor(0xBB, 0xBB, 0xBB);
    domains.log.warning = QColor(0xFF, 0xB7, 0x4D);
    domains.log.error = QColor(0xFF, 0x44, 0x44);
    domains.log.critical = QColor(0xFF, 0x00, 0x00);

    domains.ai.brandAccent = QColor(0x00, 0xF0, 0xFF);

    deriveThemeMetrics(theme);

    resolveThemeColors(theme, studioDefaultColorRoles(), studioDefaultRoleColors(theme));
    return theme;
}

ThemeSnapshot createBuiltinLightTheme()
{
    ThemeSnapshot theme = createBuiltinDarkTheme();
    theme.colorScheme = ThemeColorScheme::Light;
    auto& colors = theme.ui.colors;
    colors.activated = QColor("#007B8B");
    colors.marked = QColor("#CEE2E8");
    colors.legacyAccentHover = QColor("#006674");
    colors.activatedText = QColor("#FFFFFF");
    colors.categoricalPalette = {{
        colors.activated, QColor("#7753B8"), QColor("#A87312"), QColor("#326EB4"),
        QColor("#C05A48"), QColor("#2B8352"), QColor("#AD4D86"),
    }};
    colors.workspaceBackground = QColor("#BCC7D3");
    colors.inputBackground = QColor("#E8EDF3");
    colors.dropdownBackground = colors.inputBackground;
    colors.popupBackground = QColor("#FAFCFE");
    colors.panelBackground = QColor("#EEF2F6");
    colors.contentBackground = QColor("#FFFFFF");
    colors.fieldsBackground = colors.contentBackground;
    colors.canvasBackground = colors.contentBackground;
    colors.shellHeaderBackground = QColor("#DCE4EC");
    colors.shellFooterBackground = QColor("#E2E8EF");
    colors.primaryHeaderBackground = QColor("#DCE4EC");
    colors.dockHeaderBackground = colors.primaryHeaderBackground;
    colors.secondaryHeaderBackground = QColor("#EEF3F7");
    colors.tableShellBackground = QColor("#E2E8EF");
    colors.tableContentBackground = colors.contentBackground;
    colors.legacyBgHover = QColor("#DCE5EE");
    colors.hoverOverlay = QColor("#14202B38");
    colors.selectedBackground = QColor("#C2D4EC");
    colors.dropTargetOverlay = QColor("#24007B8B");
    colors.borderPanel = QColor("#BCC7D3");
    colors.borderZone = colors.borderPanel;
    colors.inputBorder = QColor("#8D9EAF");
    colors.dropdownBorder = colors.inputBorder;
    colors.tableBorder = colors.inputBorder;
    colors.borderTick = QColor("#B9C5D1");
    colors.scrollbarThumb = colors.borderPanel;
    colors.scrollbarTrack = Qt::transparent;
    colors.sliderTrack = QColor("#D3DBE4");
    colors.sliderFill = QColor("#4A95A6");
    colors.sliderThumb = QColor("#5C6B7D");
    colors.buttonBackground = colors.inputBackground;
    colors.buttonBorder = Qt::transparent;
    colors.toolbarBackground = colors.panelBackground;
    colors.toolbarControlBackground = colors.buttonBackground;
    colors.toolbarControlBorder = colors.buttonBorder;
    colors.textPrimary = QColor("#202B38");
    colors.textSecondary = QColor("#506174");
    colors.textTitle = colors.textPrimary;
    colors.disabledOverlay = QColor("#B4EEF2F6");
    colors.success = QColor("#217A45");
    colors.warning = QColor("#A76400");
    colors.error = QColor("#C53642");
    colors.info = QColor("#176DB0");
    colors.play = colors.success;
    colors.stop = colors.error;

    colors.toolStop = colors.stop;
    colors.toolReset = colors.warning;
    colors.toolLockAudition = colors.activated;
    colors.toolRemote = colors.warning;
    colors.toolCapture = colors.error;
    colors.shellCloseHover = QColor("#C93042");
    colors.shellClosePressed = QColor("#A92234");

    auto& palette = theme.qtPalette;
    palette.brightText = QColor("#FFFFFF");
    palette.light = QColor("#FFFFFF");
    palette.dark = QColor("#8696A7");
    palette.mid = QColor("#B6C2D0");

    auto& qtAds = theme.thirdParty.qtAds;
    qtAds.activeTabAccentOpacity = 0.16;
    qtAds.dropOverlayOpacity = 0.10;

    auto& domains = theme.domains;
    domains.timeline.border = colors.tableBorder;

    auto& meter = domains.meter;
    meter.interaction.colors.accentGuide = QColor("#A76400");

    auto& peak = meter.peakMeter.colors;
    peak.holdHalo = QColor("#30334557");
    peak.holdLine = QColor("#E0334557");
    peak.clipText = QColor("#FFFFFF");

    auto& spectrum = meter.spectrumMeter.colors;
    spectrum.fillTop = QColor("#80007B8B");
    spectrum.fillUpperMiddle = QColor("#60326EB4");
    spectrum.fillLowerMiddle = QColor("#40007B8B");
    spectrum.fillBottom = QColor("#12007B8B");
    spectrum.lineGlowWide = QColor("#18007B8B");
    spectrum.lineGlowMedium = QColor("#30007B8B");
    spectrum.lineGlowNarrow = QColor("#70007B8B");
    spectrum.lineHighlight = QColor("#E0006374");
    spectrum.peakLine = QColor("#A0506174");

    auto& waveform = domains.waveform;
    waveform.trimHandle = QColor("#326EB4");
    waveform.loopHandle = QColor("#278250");
    waveform.fadeHandle = QColor("#278250");
    waveform.staticMode.quiet = QColor("#B43078AD");
    waveform.staticMode.peak = QColor("#C0007E8A");
    waveform.colorMapMode.offset = {0.05f, 0.25f, 0.50f, 0.18f};
    waveform.colorMapMode.slope = {0.0f, 0.35f, 0.15f, 0.75f};
    waveform.splitStereo.divider = QColor("#AEBCCA");

    auto& curve = domains.curve.colors;
    curve.attenuationVolume = QColor("#915A18");
    curve.attenuationPitch = QColor("#326EB4");
    curve.crosshair = colors.borderTick;
    meter.interaction.colors.crosshair = colors.borderTick;
    curve.ghost = QColor("#70506174");
    curve.lassoBorder = QColor("#A0326EB4");
    curve.lassoFill = QColor("#20326EB4");
    curve.playhead = QColor("#80202B38");


    auto& node = domains.nodeGraphNode;
    node.headerBackground = QColor("#DCE4EC");
    node.bodyNormal = QColor("#E8EDF3");

    auto& blueprint = domains.blueprint;
    blueprint.nodeBorder = colors.borderZone;
    blueprint.nodeShellBackground = QColor("#C8D3E1");
    blueprint.nodePortBackground = colors.activated;
    blueprint.nodePortForeground = colors.activatedText;
    blueprint.connection = QColor("#74859A");
    blueprint.selected = colors.selectedBackground;
    blueprint.shadow = QColor("#22304458");

    auto& timeline = domains.timeline;
    timeline.entry = QColor("#A88214");
    timeline.exit = colors.error;
    timeline.clip = QColor("#C6DDF0");
    timeline.emergenceMarker = QColor("#AF7915");
    timeline.unavailableOverlay = QColor("#30758595");
    timeline.unavailableText = QColor("#90607080");
    timeline.outOfSpanVeil = QColor("#80EDF2F7");

    domains.music.beatGridMajor = QColor("#40506174");
    domains.music.beatGridMinor = QColor("#20506174");

    domains.log.debug = colors.textSecondary;
    domains.log.info = colors.textPrimary;
    domains.log.warning = colors.warning;
    domains.log.error = colors.error;
    domains.log.critical = QColor("#A91930");

    domains.ai.brandAccent = colors.activated;

    resolveThemeColors(theme, studioDefaultColorRoles(), studioDefaultRoleColors(theme));
    return theme;
}

namespace {

struct DarkTrySurfaces
{
    const char* panel;
    const char* fields;
    const char* content;
    const char* popup;
    const char* headerPrimary;
    const char* headerSecondary;
    const char* borderPanel;
    const char* borderZone;
    const char* tableBorder;
    const char* button;
    const char* input;
    const char* inputBorder;
    const char* scrollbarThumb;
    const char* nodeShell;
    const char* nodeHeader;
    const char* nodeBody;
};

constexpr DarkTrySurfaces darkTrySurfaces[] = {
    {"#0C0D10", "#0C0D10", "#08090B", "#1B1E23", "#15171B", "#101215", "#23262C", "#23262C",
     "#30343B", "#15171B", "#15171B", "#30343B", "#30343B", "#101215", "#1B1E23", "#15171B"},
    {"#0E0F12", "#111316", "#0A0B0D", "#1E2126", "#1A1C20", "#15171B", "#030405", "#050607",
     "#24272C", "#22252A", "#050607", "#23262C", "#33373E", "#0C0D10", "#1E2126", "#17191C"},
};

}

ThemeSnapshot createBuiltinDarkTryTheme(int variant)
{
    const DarkTrySurfaces& s = darkTrySurfaces[variant - 4];
    const QColor cyan("#33B6E5");
    const QColor teal("#22B497");
    const QColor green("#3DBA4E");
    const QColor blue("#2A7FD4");

    ThemeSnapshot theme = createBuiltinDarkTheme();
    auto& colors = theme.ui.colors;

    colors.activated = cyan;
    colors.activatedText = QColor("#04080A");
    colors.marked = QColor("#124A5C");
    colors.categoricalPalette = {{
        teal, QColor("#A792E8"), QColor("#E0B25C"), QColor("#5C9EE8"),
        QColor("#E57D6B"), QColor("#5CC08A"), QColor("#D987C0"),
    }};

    colors.workspaceBackground = QColor("#030405");
    colors.shellHeaderBackground = QColor("#08090B");
    colors.shellFooterBackground = colors.shellHeaderBackground;
    colors.dockHeaderBackground = colors.shellHeaderBackground;
    colors.panelBackground = QColor(s.panel);
    colors.fieldsBackground = QColor(s.fields);
    colors.contentBackground = QColor(s.content);
    colors.canvasBackground = QColor("#08090B");
    colors.popupBackground = QColor(s.popup);
    colors.primaryHeaderBackground = QColor(s.headerPrimary);
    colors.secondaryHeaderBackground = QColor(s.headerSecondary);
    colors.tableShellBackground = colors.secondaryHeaderBackground;
    colors.tableContentBackground = colors.contentBackground;
    colors.hoverOverlay = QColor("#10FFFFFF");
    colors.selectedBackground = QColor("#13314F");
    colors.dropTargetOverlay = QColor("#2C33B6E5");

    colors.borderPanel = QColor(s.borderPanel);
    colors.borderZone = QColor(s.borderZone);
    colors.tableBorder = QColor(s.tableBorder);
    colors.borderTick = QColor("#1C1F24");
    colors.inputBackground = QColor(s.input);
    colors.inputBorder = QColor(s.inputBorder);
    colors.dropdownBackground = colors.inputBackground;
    colors.dropdownBorder = colors.inputBorder;
    colors.buttonBackground = QColor(s.button);
    colors.buttonBorder = QColor("#30343B");
    colors.toolbarBackground = colors.panelBackground;
    colors.toolbarControlBackground = colors.buttonBackground;
    colors.toolbarControlBorder = colors.buttonBorder;
    colors.scrollbarThumb = QColor(s.scrollbarThumb);
    colors.scrollbarTrack = Qt::transparent;
    colors.sliderTrack = QColor("#22252B");
    colors.sliderFill = QColor("#1F8C9E");
    colors.sliderThumb = QColor("#C9CED4");

    colors.textPrimary = QColor("#F2F4F5");
    colors.textTitle = colors.textPrimary;
    colors.textSecondary = QColor("#8E949C");
    colors.disabledOverlay = colors.panelBackground;
    colors.disabledOverlay.setAlpha(0xB0);

    colors.success = green;
    colors.warning = QColor("#F0A030");
    colors.error = QColor("#F0524F");
    colors.play = colors.success;
    colors.stop = colors.error;
    colors.toolStop = colors.stop;
    colors.toolReset = colors.warning;
    colors.toolLockAudition = colors.activated;
    colors.toolRemote = colors.warning;
    colors.toolCapture = colors.error;

    theme.qtPalette.brightText = QColor("#FFFFFF");
    theme.qtPalette.light = colors.textPrimary;

    auto& domains = theme.domains;
    domains.timeline.border = colors.tableBorder;
    domains.timeline.clip = QColor("#1F4E7A");
    domains.timeline.entry = QColor("#E0B03F");
    domains.timeline.exit = colors.error;
    domains.timeline.emergenceMarker = QColor("#E0A040");
    domains.timeline.outOfSpanVeil = QColor("#66030405");

    auto& spectrum = domains.meter.spectrumMeter.colors;
    spectrum.fillTop = QColor("#A022B497");
    spectrum.fillUpperMiddle = QColor("#7833B6E5");
    spectrum.fillLowerMiddle = QColor("#502A7FD4");
    spectrum.fillBottom = QColor("#182A7FD4");
    spectrum.lineGlowWide = QColor("#0F33B6E5");
    spectrum.lineGlowMedium = QColor("#2833B6E5");
    spectrum.lineGlowNarrow = QColor("#7833B6E5");
    spectrum.lineHighlight = QColor("#DC5CC6EC");

    auto& spectrogram = domains.meter.spectrogramMeter.colors;
    spectrogram.gradientLow = QColor("#050709");
    spectrogram.gradientLowerMiddle = QColor("#173F6E");
    spectrogram.gradientMiddle = QColor("#1E86C8");
    spectrogram.gradientUpperMiddle = QColor("#2BC1A0");
    spectrogram.gradientHigh = QColor("#E6F6EE");

    auto& waveform = domains.waveform;
    waveform.trimHandle = blue;
    waveform.fadeHandle = green;
    waveform.staticMode.quiet = QColor("#B4168A73");
    waveform.staticMode.peak = QColor("#E04FD1B4");

    auto& curve = domains.curve.colors;
    curve.attenuationVolume = QColor("#E0B25C");
    curve.attenuationPitch = green;
    curve.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;

    domains.nodeGraphNode.headerBackground = QColor(s.nodeHeader);
    domains.nodeGraphNode.bodyNormal = QColor(s.nodeBody);
    domains.blueprint.nodeShellBackground = QColor(s.nodeShell);
    domains.blueprint.connection = QColor("#4A4F57");
    domains.blueprint.shadow = QColor("#80000000");

    domains.log.debug = QColor("#6E747C");
    domains.log.info = QColor("#B8BEC6");
    domains.log.warning = colors.warning;
    domains.log.error = colors.error;
    domains.log.critical = QColor("#FF3B3B");

    domains.ai.brandAccent = colors.activated;

    resolveThemeColors(theme, studioDefaultColorRoles(), studioDefaultRoleColors(theme));
    return theme;
}

}
