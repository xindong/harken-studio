#include "BuiltinTheme.h"
#include "ThemeColorResolver.h"
#include "ThemeMetricsDerivation.h"
#include "ThemePackageLoader.h"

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
    colors.componentBackground = QColor("#171C28");
    colors.popupBackground = QColor("#222836");
    colors.panelBackground = QColor("#10151F");
    colors.contentBackground = QColor("#0D111A");
    colors.shellHeaderBackground = QColor("#171C28");
    colors.toolbarBackground = QColor("#0D111A");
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

    colors.borderLayout = QColor("#313848");
    colors.componentBorder = QColor("#3D4554");
    colors.borderTick = QColor("#272E3C");
    colors.scrollbarThumb = colors.borderLayout;
    colors.sliderTrack = QColor("#2A3140");
    colors.sliderFill = QColor("#378191");
    colors.sliderThumb = QColor("#A9B4C2");
    colors.switchTargetBackground = QColor("#4DAED6");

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

    colors.toolPlay = colors.success;
    colors.toolStop = colors.error;
    colors.toolReset = colors.warning;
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
    const QColor rulerBackground("#171C28");
    domains.timeline.trackBackground = QColor("#0F1318");
    domains.timeline.trackBackgroundAlternate = QColor("#131820");
    domains.waveform.rulerBackground = rulerBackground;
    domains.curve.colors.rulerBackground = rulerBackground;
    domains.meter.rulerBackground = rulerBackground;
    domains.timeline.rulerBackground = rulerBackground;

    domains.startup.wavePalette = {{
        QColor("#06121F"),
        QColor("#173D5C"),
        QColor("#5F9EC7"),
        QColor("#E4F3FF"),
    }};
    domains.startup.logoPalette = {{
        QColor(181, 181, 181), QColor(211, 211, 213), QColor(255, 255, 255),
    }};

    auto& meterInteractionColors = domains.meter.interaction.colors;
    meterInteractionColors.accentGuide = QColor(0xFF, 0x88, 0x00);

    auto& peakColors = domains.meter.peakMeter.colors;
    peakColors.gradientError = colors.error;
    peakColors.gradientWarning = QColor(0xFF, 0xD6, 0x00);
    peakColors.gradientYellow = QColor(0xFF, 0xD6, 0x00);
    peakColors.gradientAccent = colors.activated;
    peakColors.rmsOverlay = QColor(0xFF, 0xFF, 0xFF, 0x3C);
    peakColors.holdHalo = QColor(0xE0, 0xE0, 0xE0, 0x19);
    peakColors.holdLine = QColor(0xE0, 0xE0, 0xE0, 0xEA);
    peakColors.clipText = QColor(0xFF, 0xFF, 0xFF);

    auto& peakMetrics = domains.meter.peakMeter.metrics;
    peakMetrics.gradientErrorStop = 6.0 / 102.0;
    peakMetrics.gradientWarningStop = 12.0 / 102.0;
    peakMetrics.gradientYellowStop = 18.0 / 102.0;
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

    domains.waveform.trimHandle = QColor(0x3E, 0x8E, 0xF7);
    domains.waveform.loopHandle = QColor(0x4A, 0xBD, 0x80);
    domains.waveform.staticMode.quiet = QColor(60, 140, 255, 180);
    domains.waveform.staticMode.peak = QColor(60, 255, 255, 180);
    domains.waveform.staticMode.accentQuietAlpha = 100;
    domains.waveform.staticMode.accentPeakAlpha = 255;
    domains.waveform.multiBandMode.colors = {
        QColor(0xFF, 0x00, 0x00),
        QColor(0x00, 0xFF, 0x00),
        QColor(0x00, 0x00, 0xFF),
    };
    domains.waveform.multiBandMode.gains = {1.7f, 0.8f, 2.0f};
    domains.waveform.multiBandMode.alpha = 0.85f;
    domains.waveform.colorMapMode.offset = {0.4f, 0.0f, 0.67f, 0.10f};
    domains.waveform.colorMapMode.slope = {0.6f, 0.27f, -0.34f, 0.75f};
    domains.waveform.rawPeaks.background = QColor(11, 14, 20, 120);
    domains.waveform.rawPeaks.centerLine = QColor(60, 60, 60, 100);

    auto& curveColors = domains.curve.colors;
    curveColors.attenuationVolume = colors.activated;
    curveColors.attenuationPitch = QColor(0x4A, 0x9D, 0xE0);
    curveColors.parameterBinding = colors.activated;
    curveColors.gridFade = colors.activated;
    curveColors.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;
    curveColors.ghost = QColor(0xFF, 0xFF, 0xFF, 90);
    curveColors.lassoBorder = QColor(0xFF, 0xFF, 0xFF, 150);
    curveColors.lassoFill = QColor(0xFF, 0xFF, 0xFF, 28);
    curveColors.playhead = QColor(0xC8, 0xD2, 0xDC, 90);

    auto& curveMetrics = domains.curve.metrics;
    curveMetrics.discreteGuideAlpha = 75;

    domains.pinDomain.audio = QColor(0x00, 0xF0, 0xFF);
    domains.pinDomain.control = QColor(0x9B, 0x6E, 0xFF);
    domains.pinDomain.value = QColor(0xFF, 0xB8, 0x00);
    domains.pinDomain.ring = QColor(0x0B, 0x0E, 0x14);
    domains.pinDomain.targetOk = QColor(0x3D, 0xBA, 0x6E);
    domains.pinDomain.targetBad = QColor(0xDC, 0x3C, 0x3C);

    domains.nodeGraphNode.bodyNormal = QColor("#222836");
    domains.nodeGraphNode.headerBackground = QColor("#1B2130");
    domains.nodeGraphNode.bodySelected = colors.legacyBgHover;
    domains.nodeGraphNode.borderNormal = QColor(0x10, 0x11, 0x14);
    domains.nodeGraphNode.borderHoverMix = QColor(0xFF, 0xFF, 0xFF);
    domains.nodeGraphNode.shadow = QColor(0x00, 0x00, 0x00, 0x3C);
    domains.nodeGraphNode.sandboxBadgeBg = QColor(0xDC, 0x3C, 0x3C, 0xC8);
    domains.nodeGraphNode.sandboxBadgeText = QColor(0xFF, 0xFF, 0xFF);
    domains.nodeGraphNode.badgeOverride = QColor(0xFF, 0x98, 0x00);
    domains.nodeGraphNode.badgeReceive = QColor(0xFF, 0x4D, 0x8F);
    domains.nodeGraphNode.waveformBg = QColor(0x16, 0x17, 0x1B);
    domains.nodeGraphNode.waveformCenter = QColor(0x3C, 0x3C, 0x3C, 0x64);
    domains.nodeGraphNode.blueprintWaveform = QColor(0x0F, 0xB5, 0xA8, 0xCC);

    domains.blueprint.canvasBackground = QColor(0x0B, 0x0E, 0x14);
    domains.blueprint.gridDot = QColor(0x33, 0x3C, 0x4D);
    domains.blueprint.edgeLabelBg = QColor(0x0B, 0x0E, 0x14, 0xE6);
    domains.blueprint.placementChain = QColor(0x00, 0xF0, 0xFF);
    domains.blueprint.organizationChain = QColor(0x9B, 0x6E, 0xFF);
    domains.blueprint.containment = QColor(0x64, 0x64, 0x64);
    domains.blueprint.send = QColor(0xFF, 0x4D, 0x8F);

    domains.timeline.entry = QColor(0xFF, 0xCA, 0x28);
    domains.timeline.exit = colors.error;
    domains.timeline.transition = QColor(232, 184, 74);
    domains.timeline.clip = QColor(54, 105, 168);
    domains.timeline.clipSelected = QColor(62, 142, 247);
    domains.timeline.clipText = QColor(230, 240, 255);
    domains.timeline.emergenceMarker = QColor(255, 190, 64);
    domains.timeline.unavailableOverlay = QColor(128, 128, 128, 28);
    domains.timeline.unavailableText = QColor(255, 255, 255, 70);
    domains.timeline.outOfSpanVeil = QColor(0x0B, 0x0E, 0x14, 0x66);

    domains.music.beatGridMajor = QColor(0xFF, 0xFF, 0xFF, 0x30);
    domains.music.beatGridMinor = QColor(0xFF, 0xFF, 0xFF, 0x12);
    domains.music.cursor = colors.play;

    domains.log.debug = QColor(0x80, 0x80, 0x80);
    domains.log.info = QColor(0xBB, 0xBB, 0xBB);
    domains.log.warning = QColor(0xFF, 0xB7, 0x4D);
    domains.log.error = QColor(0xFF, 0x44, 0x44);
    domains.log.critical = QColor(0xFF, 0x00, 0x00);

    domains.ai.brandAccent = QColor(0x00, 0xF0, 0xFF);

    deriveThemeMetrics(theme);

    ThemeColorOverrides roleColors;
    for (const auto& role : studioDefaultColorRoles())
        roleColors.insert(role.key, readThemeColor(theme, role.key));
    resolveThemeColors(theme, studioDefaultColorRoles(), roleColors);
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
    colors.componentBackground = QColor("#E8EDF3");
    colors.popupBackground = QColor("#FAFCFE");
    colors.panelBackground = QColor("#EEF2F6");
    colors.contentBackground = QColor("#FFFFFF");
    colors.shellHeaderBackground = QColor("#DCE4EC");
    colors.toolbarBackground = QColor("#F4F6F9");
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
    colors.borderLayout = QColor("#BCC7D3");
    colors.componentBorder = QColor("#8D9EAF");
    colors.borderTick = QColor("#B9C5D1");
    colors.scrollbarThumb = colors.borderLayout;
    colors.sliderTrack = QColor("#D3DBE4");
    colors.sliderFill = QColor("#4A95A6");
    colors.sliderThumb = QColor("#5C6B7D");
    colors.switchTargetBackground = QColor("#2A7A99");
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

    colors.toolPlay = colors.success;
    colors.toolStop = colors.error;
    colors.toolReset = colors.warning;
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
    const QColor rulerBackground("#E8EDF3");
    domains.timeline.trackBackground = QColor("#F8FAFC");
    domains.timeline.trackBackgroundAlternate = QColor("#EEF3F7");
    domains.waveform.rulerBackground = rulerBackground;
    domains.curve.colors.rulerBackground = rulerBackground;
    domains.meter.rulerBackground = rulerBackground;
    domains.timeline.rulerBackground = rulerBackground;
    domains.startup.wavePalette = {{
        QColor("#BACFDF"), QColor("#92B6CD"), QColor("#578BAA"), QColor("#256585"),
    }};
    domains.startup.logoPalette = {{
        QColor("#344B60"), QColor("#286B83"), QColor("#007B8B"),
    }};

    auto& meter = domains.meter;
    meter.interaction.colors.accentGuide = QColor("#A76400");

    auto& peak = meter.peakMeter.colors;
    peak.gradientAccent = QColor("#008E94");
    peak.gradientYellow = QColor("#A99216");
    peak.gradientWarning = QColor("#C17B13");
    peak.gradientError = colors.error;
    peak.rmsOverlay = QColor("#60203040");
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
    waveform.staticMode.quiet = QColor("#B43078AD");
    waveform.staticMode.peak = QColor("#C0007E8A");
    waveform.multiBandMode.colors = {
        QColor("#C64B4B"), QColor("#388C4F"), QColor("#3B64B7"),
    };
    waveform.colorMapMode.offset = {0.05f, 0.25f, 0.50f, 0.18f};
    waveform.colorMapMode.slope = {0.0f, 0.35f, 0.15f, 0.75f};
    waveform.splitStereo.divider = QColor("#AEBCCA");
    waveform.rawPeaks.background = QColor("#90E1E8F0");
    waveform.rawPeaks.centerLine = QColor("#60607488");

    auto& curve = domains.curve.colors;
    curve.attenuationVolume = colors.activated;
    curve.attenuationPitch = QColor("#326EB4");
    curve.parameterBinding = QColor("#7753B8");
    curve.gridFade = colors.activated;
    curve.crosshair = colors.borderTick;
    meter.interaction.colors.crosshair = colors.borderTick;
    curve.ghost = QColor("#70506174");
    curve.lassoBorder = QColor("#A0326EB4");
    curve.lassoFill = QColor("#20326EB4");
    curve.playhead = QColor("#80202B38");

    domains.pinDomain.audio = colors.activated;
    domains.pinDomain.control = QColor("#7753B8");
    domains.pinDomain.value = QColor("#A87312");
    domains.pinDomain.ring = QColor("#F8FAFC");
    domains.pinDomain.targetOk = colors.success;
    domains.pinDomain.targetBad = colors.error;

    auto& node = domains.nodeGraphNode;
    node.bodyNormal = QColor("#E8EDF3");
    node.headerBackground = QColor("#E2E8EF");
    node.bodySelected = colors.legacyBgHover;
    node.borderNormal = QColor("#A9B7C6");
    node.borderHoverMix = QColor("#34485C");
    node.shadow = QColor("#22304458");
    node.sandboxBadgeBg = QColor("#E0C53642");
    node.sandboxBadgeText = QColor("#FFFFFF");
    node.badgeOverride = QColor("#B36C00");
    node.badgeReceive = QColor("#B54C80");
    node.waveformBg = QColor("#F8FAFC");
    node.waveformCenter = QColor("#60A0AFBE");
    node.blueprintWaveform = QColor("#D0007B80");

    auto& blueprint = domains.blueprint;
    blueprint.canvasBackground = QColor("#F5F8FB");
    blueprint.gridDot = QColor("#C1CEDA");
    blueprint.edgeLabelBg = QColor("#EBF5F8FB");
    blueprint.placementChain = colors.activated;
    blueprint.organizationChain = QColor("#7753B8");
    blueprint.containment = QColor("#74859A");
    blueprint.send = QColor("#B54C80");

    auto& timeline = domains.timeline;
    timeline.entry = QColor("#A88214");
    timeline.exit = colors.error;
    timeline.transition = QColor("#A87312");
    timeline.clip = QColor("#C6DDF0");
    timeline.clipSelected = QColor("#77AED8");
    timeline.clipText = QColor("#24425F");
    timeline.emergenceMarker = QColor("#AF7915");
    timeline.unavailableOverlay = QColor("#30758595");
    timeline.unavailableText = QColor("#90607080");
    timeline.outOfSpanVeil = QColor("#80EDF2F7");

    domains.music.beatGridMajor = QColor("#40506174");
    domains.music.beatGridMinor = QColor("#20506174");
    domains.music.cursor = colors.play;

    domains.log.debug = colors.textSecondary;
    domains.log.info = colors.textPrimary;
    domains.log.warning = colors.warning;
    domains.log.error = colors.error;
    domains.log.critical = QColor("#A91930");

    domains.ai.brandAccent = colors.activated;

    ThemeColorOverrides roleColors;
    for (const auto& role : studioDefaultColorRoles())
        roleColors.insert(role.key, readThemeColor(theme, role.key));
    resolveThemeColors(theme, studioDefaultColorRoles(), roleColors);
    return theme;
}

ThemeSnapshot createBuiltinHarkenTheme()
{
    ThemeSnapshot theme = createBuiltinDarkTheme();
    auto& colors = theme.ui.colors;
    const QColor brandGreen("#3DBA4E");
    const QColor brandTeal("#22B497");
    const QColor brandCyan("#33B6E5");
    const QColor brandBlue("#2A7FD4");

    colors.activated = brandCyan;
    colors.marked = QColor("#124A5C");
    colors.legacyAccentHover = QColor("#5CC8EE");
    colors.activatedText = QColor("#02080B");
    colors.categoricalPalette = {{
        colors.activated, brandGreen, brandBlue, brandTeal,
        QColor("#B69CFF"), QColor("#F4C66A"), QColor("#FF8A78"),
    }};
    colors.workspaceBackground = QColor("#030405");
    colors.componentBackground = QColor("#15171B");
    colors.popupBackground = QColor("#1B1E23");
    colors.panelBackground = QColor("#0C0D10");
    colors.contentBackground = QColor("#08090B");
    colors.shellHeaderBackground = QColor("#0F1114");
    colors.toolbarBackground = QColor("#08090B");
    colors.shellFooterBackground = QColor("#08090B");
    colors.primaryHeaderBackground = QColor("#14161A");
    colors.dockHeaderBackground = colors.primaryHeaderBackground;
    colors.secondaryHeaderBackground = QColor("#101215");
    colors.tableShellBackground = QColor("#14161A");
    colors.tableContentBackground = colors.contentBackground;
    colors.legacyBgHover = QColor("#1A1D22");
    colors.hoverOverlay = QColor("#14FFFFFF");
    colors.selectedBackground = QColor("#13314F");
    colors.dropTargetOverlay = QColor("#2433B6E5");
    colors.borderLayout = QColor("#23262C");
    colors.componentBorder = QColor("#30343B");
    colors.borderTick = QColor("#1C1F24");
    colors.scrollbarThumb = QColor("#2B2F36");
    colors.sliderTrack = QColor("#22252B");
    colors.sliderFill = QColor("#1F8C9E");
    colors.sliderThumb = QColor("#C9CED4");
    colors.switchTargetBackground = brandTeal;
    colors.textPrimary = QColor("#F2F4F5");
    colors.textSecondary = QColor("#8E949C");
    colors.textTitle = colors.textPrimary;
    colors.disabledOverlay = QColor("#B40C0D10");
    colors.success = brandGreen;
    colors.warning = QColor("#F0A030");
    colors.error = QColor("#F0524F");
    colors.info = brandBlue;
    colors.play = colors.success;
    colors.stop = colors.error;

    colors.toolPlay = colors.success;
    colors.toolStop = colors.error;
    colors.toolReset = colors.warning;
    colors.toolRemote = colors.warning;
    colors.toolCapture = colors.error;

    theme.qtPalette.mid = QColor("#202328");

    auto& domains = theme.domains;
    const QColor rulerBackground("#111317");
    domains.timeline.trackBackground = QColor("#0A0B0D");
    domains.timeline.trackBackgroundAlternate = QColor("#0E1013");
    domains.waveform.rulerBackground = rulerBackground;
    domains.curve.colors.rulerBackground = rulerBackground;
    domains.meter.rulerBackground = rulerBackground;
    domains.timeline.rulerBackground = rulerBackground;
    domains.startup.wavePalette = {{
        QColor("#020A0C"), QColor("#0C4B5A"), brandTeal, QColor("#E6FBFF"),
    }};

    auto& peak = domains.meter.peakMeter.colors;
    peak.gradientError = colors.error;
    peak.gradientAccent = brandTeal;

    const auto withAlpha = [](QColor color, int alpha) {
        color.setAlpha(alpha);
        return color;
    };
    auto& spectrum = domains.meter.spectrumMeter.colors;
    spectrum.fillTop = withAlpha(brandTeal, 160);
    spectrum.fillUpperMiddle = withAlpha(brandCyan, 120);
    spectrum.fillLowerMiddle = withAlpha(brandBlue, 80);
    spectrum.fillBottom = withAlpha(brandBlue, 24);
    spectrum.lineGlowWide = withAlpha(colors.activated, 15);
    spectrum.lineGlowMedium = withAlpha(colors.activated, 40);
    spectrum.lineGlowNarrow = withAlpha(colors.activated, 120);
    spectrum.lineHighlight = QColor("#DC7FD6F5");

    domains.waveform.trimHandle = brandBlue;
    domains.waveform.loopHandle = brandGreen;
    domains.waveform.staticMode.quiet = withAlpha(brandBlue, 180);
    domains.waveform.staticMode.peak = withAlpha(brandTeal, 180);

    auto& curve = domains.curve.colors;
    curve.attenuationVolume = colors.activated;
    curve.attenuationPitch = brandGreen;
    curve.parameterBinding = brandTeal;
    curve.gridFade = colors.activated;
    curve.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;

    domains.pinDomain.audio = colors.activated;
    domains.pinDomain.ring = QColor("#050608");
    domains.pinDomain.targetOk = colors.success;
    domains.pinDomain.targetBad = colors.error;

    auto& node = domains.nodeGraphNode;
    node.bodyNormal = colors.popupBackground;
    node.headerBackground = colors.primaryHeaderBackground;
    node.bodySelected = colors.legacyBgHover;
    node.borderNormal = QColor("#050607");
    node.waveformBg = QColor("#0E1013");
    node.blueprintWaveform = withAlpha(brandTeal, 204);

    auto& blueprint = domains.blueprint;
    blueprint.canvasBackground = QColor("#050608");
    blueprint.gridDot = QColor("#262A31");
    blueprint.edgeLabelBg = QColor("#E6050608");
    blueprint.placementChain = colors.activated;

    auto& timeline = domains.timeline;
    timeline.exit = colors.error;
    timeline.clip = QColor("#1B4F7A");
    timeline.clipSelected = brandBlue;
    timeline.outOfSpanVeil = QColor("#66050608");

    domains.music.cursor = colors.play;
    domains.ai.brandAccent = colors.activated;

    ThemeColorOverrides roleColors;
    for (const auto& role : studioDefaultColorRoles())
        roleColors.insert(role.key, readThemeColor(theme, role.key));
    resolveThemeColors(theme, studioDefaultColorRoles(), roleColors);
    return theme;
}

ThemeSnapshot createBuiltinHarken2Theme()
{
    ThemeSnapshot theme = createBuiltinHarkenTheme();
    auto& colors = theme.ui.colors;
    const QColor brandGreen("#46C25A");
    const QColor brandTeal("#22B497");
    const QColor brandCyan("#38BDEB");
    const QColor brandBlue("#2F86DB");

    colors.activated = brandCyan;
    colors.marked = QColor("#1F6B4F");
    colors.legacyAccentHover = QColor("#62CDF0");
    colors.activatedText = QColor("#031014");
    colors.categoricalPalette = {{
        colors.activated, brandGreen, brandBlue, brandTeal,
        QColor("#B69CFF"), QColor("#F4C66A"), QColor("#FF8A78"),
    }};
    colors.workspaceBackground = QColor("#06181B");
    colors.shellHeaderBackground = QColor("#0B2126");
    colors.toolbarBackground = QColor("#0E252A");
    colors.shellFooterBackground = QColor("#0B2126");
    colors.dockHeaderBackground = QColor("#1D2125");
    colors.panelBackground = QColor("#262A2F");
    colors.contentBackground = QColor("#22262A");
    colors.primaryHeaderBackground = QColor("#31363C");
    colors.secondaryHeaderBackground = QColor("#2B3035");
    colors.tableShellBackground = QColor("#2E3237");
    colors.tableContentBackground = colors.contentBackground;
    colors.componentBackground = QColor("#181B1F");
    colors.popupBackground = QColor("#2F3439");
    colors.legacyBgHover = QColor("#30353B");
    colors.hoverOverlay = QColor("#12FFFFFF");
    colors.selectedBackground = QColor("#1E5468");
    colors.dropTargetOverlay = QColor("#2838BDEB");
    colors.borderLayout = QColor("#1B1E22");
    colors.componentBorder = QColor("#363B42");
    colors.borderTick = QColor("#33383E");
    colors.scrollbarThumb = QColor("#464C54");
    colors.sliderTrack = QColor("#101215");
    colors.sliderFill = QColor("#26A6A8");
    colors.sliderThumb = QColor("#D5DADF");
    colors.switchTargetBackground = brandTeal;
    colors.textPrimary = QColor("#E6E8EA");
    colors.textSecondary = QColor("#9BA1A8");
    colors.textTitle = QColor("#F2F4F5");
    colors.disabledOverlay = QColor("#B4262A2F");
    colors.success = brandGreen;
    colors.warning = QColor("#F2A93B");
    colors.error = QColor("#F05A55");
    colors.info = brandBlue;
    colors.play = colors.success;
    colors.stop = colors.error;

    colors.toolPlay = colors.success;
    colors.toolStop = colors.error;
    colors.toolReset = colors.warning;
    colors.toolRemote = colors.warning;
    colors.toolCapture = colors.error;

    theme.qtPalette.mid = QColor("#3A4047");

    auto& domains = theme.domains;
    const QColor rulerBackground("#1E2226");
    domains.timeline.trackBackground = QColor("#202428");
    domains.timeline.trackBackgroundAlternate = QColor("#24282D");
    domains.waveform.rulerBackground = rulerBackground;
    domains.curve.colors.rulerBackground = rulerBackground;
    domains.meter.rulerBackground = rulerBackground;
    domains.timeline.rulerBackground = rulerBackground;
    domains.startup.wavePalette = {{
        QColor("#041A16"), QColor("#0F5A55"), QColor("#2FB0C8"), QColor("#E6FBFF"),
    }};

    auto& peak = domains.meter.peakMeter.colors;
    peak.gradientError = colors.error;
    peak.gradientAccent = brandGreen;

    const auto withAlpha = [](QColor color, int alpha) {
        color.setAlpha(alpha);
        return color;
    };
    auto& spectrum = domains.meter.spectrumMeter.colors;
    spectrum.fillTop = withAlpha(brandTeal, 160);
    spectrum.fillUpperMiddle = withAlpha(brandCyan, 120);
    spectrum.fillLowerMiddle = withAlpha(brandBlue, 80);
    spectrum.fillBottom = withAlpha(brandBlue, 24);
    spectrum.lineGlowWide = withAlpha(colors.activated, 15);
    spectrum.lineGlowMedium = withAlpha(colors.activated, 40);
    spectrum.lineGlowNarrow = withAlpha(colors.activated, 120);

    domains.waveform.trimHandle = brandBlue;
    domains.waveform.loopHandle = brandGreen;
    domains.waveform.staticMode.quiet = withAlpha(brandBlue, 180);
    domains.waveform.staticMode.peak = withAlpha(brandTeal, 180);

    auto& curve = domains.curve.colors;
    curve.attenuationVolume = colors.activated;
    curve.attenuationPitch = brandGreen;
    curve.parameterBinding = brandTeal;
    curve.gridFade = colors.activated;
    curve.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;

    domains.pinDomain.audio = colors.activated;
    domains.pinDomain.ring = QColor("#15181B");
    domains.pinDomain.targetOk = colors.success;
    domains.pinDomain.targetBad = colors.error;

    auto& node = domains.nodeGraphNode;
    node.bodyNormal = colors.popupBackground;
    node.headerBackground = QColor("#363B42");
    node.bodySelected = colors.legacyBgHover;
    node.borderNormal = QColor("#15181B");
    node.waveformBg = QColor("#1B1E22");
    node.blueprintWaveform = withAlpha(brandTeal, 204);

    auto& blueprint = domains.blueprint;
    blueprint.canvasBackground = QColor("#1C1F23");
    blueprint.gridDot = QColor("#30353B");
    blueprint.edgeLabelBg = QColor("#E61C1F23");
    blueprint.placementChain = colors.activated;

    auto& timeline = domains.timeline;
    timeline.exit = colors.error;
    timeline.clip = QColor("#1F5A80");
    timeline.clipSelected = brandBlue;
    timeline.outOfSpanVeil = QColor("#661C1F23");

    domains.music.cursor = colors.play;
    domains.ai.brandAccent = colors.activated;

    ThemeColorOverrides roleColors;
    for (const auto& role : studioDefaultColorRoles())
        roleColors.insert(role.key, readThemeColor(theme, role.key));
    resolveThemeColors(theme, studioDefaultColorRoles(), roleColors);
    return theme;
}

ThemeSnapshot createBuiltinHarken3Theme()
{
    ThemeSnapshot theme = createBuiltinDarkTheme();
    auto& colors = theme.ui.colors;
    colors.marked = QColor("#0A626E");
    colors.workspaceBackground = QColor("#07090E");
    colors.shellHeaderBackground = QColor("#10141D");
    colors.toolbarBackground = QColor("#131823");
    colors.shellFooterBackground = QColor("#10141D");
    colors.dockHeaderBackground = QColor("#10141D");
    colors.panelBackground = QColor("#171D29");
    colors.contentBackground = QColor("#141924");
    colors.primaryHeaderBackground = QColor("#212836");
    colors.secondaryHeaderBackground = QColor("#1C2230");
    colors.tableShellBackground = QColor("#1F2634");
    colors.tableContentBackground = colors.contentBackground;
    colors.componentBackground = QColor("#0D1119");
    colors.popupBackground = QColor("#222A38");
    colors.legacyBgHover = QColor("#232B3A");
    colors.selectedBackground = QColor("#253F64");
    colors.borderLayout = QColor("#0E121A");
    colors.componentBorder = QColor("#2A3242");
    colors.borderTick = QColor("#252D3B");
    colors.scrollbarThumb = QColor("#364052");
    colors.sliderTrack = QColor("#080B11");
    colors.sliderFill = QColor("#26A6A8");
    colors.sliderThumb = QColor("#A9B4C2");
    colors.disabledOverlay = QColor("#B4171D29");

    theme.qtPalette.mid = QColor("#2A3242");

    auto& domains = theme.domains;
    const QColor rulerBackground("#121722");
    domains.timeline.trackBackground = QColor("#131823");
    domains.timeline.trackBackgroundAlternate = QColor("#161C27");
    domains.waveform.rulerBackground = rulerBackground;
    domains.curve.colors.rulerBackground = rulerBackground;
    domains.meter.rulerBackground = rulerBackground;
    domains.timeline.rulerBackground = rulerBackground;
    domains.curve.colors.crosshair = colors.borderTick;
    domains.meter.interaction.colors.crosshair = colors.borderTick;

    domains.pinDomain.ring = QColor("#0A0D13");

    auto& node = domains.nodeGraphNode;
    node.bodyNormal = colors.popupBackground;
    node.headerBackground = QColor("#283041");
    node.bodySelected = colors.legacyBgHover;
    node.borderNormal = QColor("#0A0D13");
    node.waveformBg = QColor("#10141C");

    auto& blueprint = domains.blueprint;
    blueprint.canvasBackground = QColor("#0F131B");
    blueprint.gridDot = QColor("#273041");
    blueprint.edgeLabelBg = QColor("#E60F131B");

    domains.timeline.outOfSpanVeil = QColor("#660F131B");

    ThemeColorOverrides roleColors;
    for (const auto& role : studioDefaultColorRoles())
        roleColors.insert(role.key, readThemeColor(theme, role.key));
    resolveThemeColors(theme, studioDefaultColorRoles(), roleColors);
    return theme;
}

}
