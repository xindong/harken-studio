#include "ThemeColorCatalog.h"

namespace harken::studio {

const QVector<ThemeColorRole>& studioDefaultColorRoles()
{
    static const QVector<ThemeColorRole> roles{
        {QStringLiteral("global.foreground.title"),
         QStringLiteral("Bold section headings in Inspector, Explorer and settings, and group titles within tables."),
         {
             {QStringLiteral("text.title"), std::nullopt},
         }},
        {QStringLiteral("global.foreground.primary"),
         QStringLiteral("Field labels and values, valid read-only values, body text, menu items, project names, Blueprint object names and normal interactive icons."),
         {
             {QStringLiteral("text.primary"), std::nullopt},
             {QStringLiteral("qtPalette.highlightedText"), std::nullopt},
             {QStringLiteral("qtPalette.windowText"), std::nullopt},
             {QStringLiteral("qtPalette.toolTipText"), std::nullopt},
             {QStringLiteral("qtPalette.text"), std::nullopt},
             {QStringLiteral("qtPalette.buttonText"), std::nullopt},
             {QStringLiteral("curve.pointSelectedBorder"), std::nullopt},
             {QStringLiteral("curve.readoutText"), std::nullopt},
             {QStringLiteral("meter.interaction.readoutText"), std::nullopt},
             {QStringLiteral("meter.peakMeter.label"), std::nullopt},
             {QStringLiteral("nodeGraph.node.contentLabel"), std::nullopt},
             {QStringLiteral("nodeGraph.node.contentValue"), std::nullopt},
             {QStringLiteral("nodeGraph.node.titleText"), std::nullopt},
         }},
        {QStringLiteral("global.foreground.secondary"),
         QStringLiteral("Descriptions, supporting icons, table column headers, input placeholders, axes, units, breadcrumbs and log categories."),
         {
             {QStringLiteral("text.secondary"), std::nullopt},
             {QStringLiteral("log.category"), std::nullopt},
             {QStringLiteral("qtPalette.placeholderText"), std::nullopt},
             {QStringLiteral("curve.axisText"), std::nullopt},
             {QStringLiteral("curve.handleLine"), 110},
             {QStringLiteral("curve.handleBorder"), std::nullopt},
             {QStringLiteral("waveform.dbScale.label"), std::nullopt},
             {QStringLiteral("waveform.splitStereo.label"), std::nullopt},
             {QStringLiteral("meter.peakMeter.tickText"), std::nullopt},
             {QStringLiteral("meter.spectrum.axisText"), std::nullopt},
             {QStringLiteral("meter.spectrogram.axisText"), std::nullopt},
             {QStringLiteral("blueprint.edgeLabelText"), std::nullopt},
         }},
        {QStringLiteral("global.foreground.opposite"),
         QStringLiteral("Text and icons on controls filled with the activated color."),
         {
             {QStringLiteral("state.activatedText"), std::nullopt},
         }},
        {QStringLiteral("global.background.shell.header"),
         QStringLiteral("Title bars of the main window, floating windows and dialogs, and the main menu bar."),
         {
             {QStringLiteral("shell.headerBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.shell.footer"),
         QStringLiteral("Log and status bar at the bottom of the main window."),
         {
             {QStringLiteral("shell.footerBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.workspace"),
         QStringLiteral("Dock workspace visible between panels and when all docks are closed."),
         {
             {QStringLiteral("workspace.background"), std::nullopt},
             {QStringLiteral("qtAds.chromeBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.dock"),
         QStringLiteral("Dock title bars, dock tab rows and auto-hide side bars."),
         {
             {QStringLiteral("dock.headerBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.panel"),
         QStringLiteral("Main surface of docked panels and dialogs, around their content areas."),
         {
             {QStringLiteral("panel.background"), std::nullopt},
             {QStringLiteral("qtPalette.window"), std::nullopt},
         }},
        {QStringLiteral("global.background.container.content"),
         QStringLiteral("Category pages, trees, lists, read-only output and Assistant conversation history."),
         {
             {QStringLiteral("content.background"), std::nullopt},
             {QStringLiteral("qtPalette.base"), std::nullopt},
             {QStringLiteral("qtPalette.alternateBase"), std::nullopt},
             {QStringLiteral("curve.crosshairContrast"), std::nullopt},
         }},
        {QStringLiteral("global.background.container.fields"),
         QStringLiteral("Forms and property editors inside Inspector and Settings pages."),
         {
             {QStringLiteral("container.fieldsBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.container.canvas"),
         QStringLiteral("Background of waveform and curve plots, meters, and empty space outside timeline track rows."),
         {
             {QStringLiteral("container.canvasBackground"), std::nullopt},
             {QStringLiteral("waveform.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.peakMeter.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.peakMeter.trackBackground"), std::nullopt},
             {QStringLiteral("meter.spectrum.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.spectrogram.canvasBackground"), std::nullopt},
             {QStringLiteral("curve.canvasBackground"), std::nullopt},
             {QStringLiteral("curve.plotBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.raised"),
         QStringLiteral("Popup menus, tooltips, floating scale readouts and platform comparison popups."),
         {
             {QStringLiteral("popup.background"), std::nullopt},
             {QStringLiteral("qtPalette.toolTipBase"), std::nullopt},
             {QStringLiteral("curve.readoutBackground"), std::nullopt},
             {QStringLiteral("meter.interaction.readoutBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.border.panel"),
         QStringLiteral("Outer boundaries of docked panels and main window chrome."),
         {
             {QStringLiteral("border.layout"), std::nullopt},
         }},
        {QStringLiteral("global.background.border.zone"),
         QStringLiteral("Frames and dividers of content zones within a panel, including trees, field areas and the blueprint with its embedded meter."),
         {
             {QStringLiteral("border.container"), std::nullopt},
         }},
        {QStringLiteral("global.component.button.background"),
         QStringLiteral("Background of push buttons, segmented buttons and split-button menu actions. Default background of toolbar controls."),
         {
             {QStringLiteral("button.background"), std::nullopt},
             {QStringLiteral("qtPalette.button"), std::nullopt},
         }},
        {QStringLiteral("global.component.button.border"),
         QStringLiteral("Outline of push buttons, segmented buttons and split-button menu actions. Default outline of toolbar controls."),
         {
             {QStringLiteral("button.border"), std::nullopt},
         }},
        {QStringLiteral("global.component.input.background"),
         QStringLiteral("Input fields, checkboxes, switches, draggable curve handles and task progress tracks."),
         {
             {QStringLiteral("input.background"), std::nullopt},
             {QStringLiteral("curve.handleFill"), std::nullopt},
         }},
        {QStringLiteral("global.component.input.border"),
         QStringLiteral("Outlines of text, numeric and reference fields, checkboxes and other input controls."),
         {
             {QStringLiteral("input.border"), std::nullopt},
             {QStringLiteral("qtPalette.mid"), std::nullopt},
             {QStringLiteral("qtPalette.dark"), std::nullopt},
         }},
        {QStringLiteral("global.component.dropdown.background"),
         QStringLiteral("Background of dropdown fields."),
         {
             {QStringLiteral("dropdown.background"), std::nullopt},
         }},
        {QStringLiteral("global.component.dropdown.border"),
         QStringLiteral("Outline of dropdown fields."),
         {
             {QStringLiteral("dropdown.border"), std::nullopt},
         }},
        {QStringLiteral("global.component.header.primary.background"),
         QStringLiteral("First-level section headers and page tabs."),
         {
             {QStringLiteral("header.primary"), std::nullopt},
         }},
        {QStringLiteral("global.component.header.secondary.background"),
         QStringLiteral("Nested section headers, tabs and group entries."),
         {
             {QStringLiteral("header.secondary"), std::nullopt},
         }},
        {QStringLiteral("global.component.grid"),
         QStringLiteral("Scale ticks and coordinate grids in meters, timelines, curves and waveform views."),
         {
             {QStringLiteral("border.tick"), std::nullopt},
             {QStringLiteral("curve.grid"), 100},
             {QStringLiteral("waveform.grid"), std::nullopt},
             {QStringLiteral("waveform.dbScale.grid"), 100},
             {QStringLiteral("meter.peakMeter.grid"), std::nullopt},
             {QStringLiteral("meter.spectrum.horizontalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrum.verticalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrogram.grid"), std::nullopt},
             {QStringLiteral("timeline.grid"), std::nullopt},
             {QStringLiteral("music.beatGridMajor"), 48},
             {QStringLiteral("music.beatGridMinor"), 18},
         }},
        {QStringLiteral("global.component.table.background.shell"),
         QStringLiteral("Table headers and footers, margins and rulers around chart plots, and the area beneath timeline and waveform scrollbars."),
         {
             {QStringLiteral("table.shellBackground"), std::nullopt},
             {QStringLiteral("waveform.rulerBackground"), std::nullopt},
             {QStringLiteral("timeline.rulerBackground"), std::nullopt},
             {QStringLiteral("meter.rulerBackground"), std::nullopt},
             {QStringLiteral("curve.rulerBackground"), std::nullopt},
         }},
        {QStringLiteral("global.component.table.background.content"),
         QStringLiteral("Data rows, cells and empty space in table bodies."),
         {
             {QStringLiteral("table.contentBackground"), std::nullopt},
         }},
        {QStringLiteral("global.component.table.border"),
         QStringLiteral("Table frames and separators, chart frames, waveform dividers, and timeline row and ruler borders."),
         {
             {QStringLiteral("table.border"), std::nullopt},
             {QStringLiteral("curve.canvasBorder"), std::nullopt},
             {QStringLiteral("curve.plotBorder"), std::nullopt},
             {QStringLiteral("timeline.border"), std::nullopt},
             {QStringLiteral("waveform.border"), std::nullopt},
             {QStringLiteral("waveform.splitStereo.divider"), std::nullopt},
         }},
        {QStringLiteral("global.component.scrollbar.thumb"),
         QStringLiteral("Draggable thumbs of all scrollbars, in panels, canvases and controls."),
         {
             {QStringLiteral("component.scrollbarThumb"), std::nullopt},
         }},
        {QStringLiteral("global.component.scrollbar.track"),
         QStringLiteral("Background of horizontal and vertical scrollbar tracks."),
         {
             {QStringLiteral("component.scrollbarTrack"), std::nullopt},
         }},
        {QStringLiteral("global.component.slider.thumb"),
         QStringLiteral("Draggable handles of sliders and faders."),
         {
             {QStringLiteral("component.sliderThumb"), std::nullopt},
         }},
        {QStringLiteral("global.component.slider.track.fill"),
         QStringLiteral("Filled part of slider and fader grooves, from zero to the current value."),
         {
             {QStringLiteral("component.sliderFill"), std::nullopt},
         }},
        {QStringLiteral("global.component.slider.track.unfill"),
         QStringLiteral("Unfilled grooves of all sliders and faders."),
         {
             {QStringLiteral("component.sliderTrack"), std::nullopt},
         }},
        {QStringLiteral("global.component.selected"),
         QStringLiteral("Selected segments, data rows, cells and text, open menu bar items, and the current command in popup menus and dropdown lists."),
         {
             {QStringLiteral("interaction.selected"), std::nullopt},
             {QStringLiteral("qtPalette.highlight"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.hover"),
         QStringLiteral("Tint over controls, including accent-filled buttons, menu bar items, section headers, tabs and rows on hover. Alpha controls the strength."),
         {
             {QStringLiteral("interaction.hover"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.disabled"),
         QStringLiteral("Overlay over unavailable controls; their text, borders, fills and icons keep their own colors seen through it. Alpha controls the strength."),
         {
             {QStringLiteral("state.disabledOverlay"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.drop"),
         QStringLiteral("Tint over tree rows, section headers and graph nodes that accept a drop."),
         {
             {QStringLiteral("interaction.dropTarget"), std::nullopt},
         }},
        {QStringLiteral("global.state.activated"),
         QStringLiteral("Active and focused states: focus and hover borders, curve editing handles, and the current dock tab."),
         {
             {QStringLiteral("state.activated"), std::nullopt},
             {QStringLiteral("qtPalette.link"), std::nullopt},
             {QStringLiteral("qtPalette.accent"), std::nullopt},
             {QStringLiteral("curve.handleActiveBorder"), std::nullopt},
             {QStringLiteral("curve.handleActiveFill"), std::nullopt},
             {QStringLiteral("curve.pointBorder"), std::nullopt},
             {QStringLiteral("curve.pointSelectedFill"), std::nullopt},
         }},
        {QStringLiteral("global.state.marked"),
         QStringLiteral("Customized settings and shortcuts, matching rows in the discrete grid preview, the current tab line in an unfocused dock group, and platform marks whose value is overridden only on other platforms."),
         {
             {QStringLiteral("state.marked"), std::nullopt},
             {QStringLiteral("qtAds.activeTabAccent"), std::nullopt},
         }, true},
        {QStringLiteral("global.state.playing"),
         QStringLiteral("Preview playheads, and Blueprint nodes, ports and connections that are currently playing."),
         {
             {QStringLiteral("status.play"), std::nullopt},
         }},
        {QStringLiteral("global.state.stop"),
         QStringLiteral("Color of the Assistant stop button and default color of playback stop controls."),
         {
             {QStringLiteral("state.stop"), std::nullopt},
         }},
        {QStringLiteral("global.state.success"),
         QStringLiteral("Success feedback and completed states."),
         {
             {QStringLiteral("status.success"), std::nullopt},
         }},
        {QStringLiteral("global.state.warning"),
         QStringLiteral("Warnings and attention states."),
         {
             {QStringLiteral("status.warning"), std::nullopt},
         }},
        {QStringLiteral("global.state.error"),
         QStringLiteral("Errors, invalid references and validation feedback."),
         {
             {QStringLiteral("status.error"), std::nullopt},
         }},
        {QStringLiteral("global.series.first"),
         QStringLiteral("First color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical0"), std::nullopt},
         }},
        {QStringLiteral("global.series.second"),
         QStringLiteral("Second color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical1"), std::nullopt},
         }},
        {QStringLiteral("global.series.third"),
         QStringLiteral("Third color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical2"), std::nullopt},
         }},
        {QStringLiteral("global.series.fourth"),
         QStringLiteral("Fourth color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical3"), std::nullopt},
         }},
        {QStringLiteral("global.series.fifth"),
         QStringLiteral("Fifth color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical4"), std::nullopt},
         }},
        {QStringLiteral("global.series.sixth"),
         QStringLiteral("Sixth color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical5"), std::nullopt},
         }},
        {QStringLiteral("global.series.seventh"),
         QStringLiteral("Seventh color for distinguishing multiple items."),
         {
             {QStringLiteral("palette.categorical6"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.background"),
         QStringLiteral("Surface of the main toolbar around its controls."),
         {
             {QStringLiteral("toolbar.background"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.control.background"),
         QStringLiteral("Background of buttons and selectors on the main toolbar."),
         {
             {QStringLiteral("toolbar.control.background"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.control.border"),
         QStringLiteral("Outline of buttons and selectors on the main toolbar."),
         {
             {QStringLiteral("toolbar.control.border"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.play"),
         QStringLiteral("Play controls."),
         {
             {QStringLiteral("tool.play"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.stop"),
         QStringLiteral("Stop playback controls."),
         {
             {QStringLiteral("tool.stop"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.reset"),
         QStringLiteral("Reset playback controls."),
         {
             {QStringLiteral("tool.reset"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.remote"),
         QStringLiteral("Toolbar button background while connected to an application."),
         {
             {QStringLiteral("tool.remote"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.capture"),
         QStringLiteral("Toolbar button background while capturing runtime data."),
         {
             {QStringLiteral("tool.capture"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.level.quiet"),
         QStringLiteral("Low-amplitude portions of level-colored waveforms."),
         {
             {QStringLiteral("waveform.static.quiet"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.level.peak"),
         QStringLiteral("High-amplitude portions of level-colored waveforms."),
         {
             {QStringLiteral("waveform.static.peak"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.trim"),
         QStringLiteral("Trim boundaries, handles and source range thumbnails."),
         {
             {QStringLiteral("waveform.trimHandle"), std::nullopt},
         }},
        {QStringLiteral("local.curve.volume"),
         QStringLiteral("Volume attenuation curves."),
         {
             {QStringLiteral("curve.attenuationVolume"), std::nullopt},
         }},
        {QStringLiteral("local.curve.pitch"),
         QStringLiteral("Pitch attenuation curves."),
         {
             {QStringLiteral("curve.attenuationPitch"), std::nullopt},
         }},
        {QStringLiteral("local.curve.fade"),
         QStringLiteral("Waveform fade curves and editing handles, and transition fade-out and fade-in curves in the rule table and editor popup."),
         {
             {QStringLiteral("waveform.fadeHandle"), std::nullopt},
             {QStringLiteral("curve.gridFade"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.gradient.normal"),
         QStringLiteral("The lower range of the peak meter gradient."),
         {
             {QStringLiteral("meter.peakMeter.gradientAccent"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.gradient.warning"),
         QStringLiteral("The warning range of the peak meter gradient."),
         {
             {QStringLiteral("meter.peakMeter.gradientWarning"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.gradient.overload"),
         QStringLiteral("The highest range of the peak meter gradient."),
         {
             {QStringLiteral("meter.peakMeter.gradientError"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.holdline"),
         QStringLiteral("Horizontal peak-hold marker on the Peak and Loudness bars, including RMS and LUFS."),
         {
             {QStringLiteral("meter.peakMeter.holdLine"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrum.peak"),
         QStringLiteral("The live level trace of the frequency spectrum."),
         {
             {QStringLiteral("meter.spectrum.lineHighlight"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrum.holdline"),
         QStringLiteral("Retained peak levels in the frequency spectrum."),
         {
             {QStringLiteral("meter.spectrum.peakLine"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrogram.gradient.low"),
         QStringLiteral("Low levels in the spectrogram heatmap."),
         {
             {QStringLiteral("meter.spectrogram.gradientLow"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrogram.gradient.lower.middle"),
         QStringLiteral("Lower-middle levels in the spectrogram heatmap."),
         {
             {QStringLiteral("meter.spectrogram.gradientLowerMiddle"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrogram.gradient.middle"),
         QStringLiteral("Middle levels in the spectrogram heatmap."),
         {
             {QStringLiteral("meter.spectrogram.gradientMiddle"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrogram.gradient.upper.middle"),
         QStringLiteral("Upper-middle levels in the spectrogram heatmap."),
         {
             {QStringLiteral("meter.spectrogram.gradientUpperMiddle"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrogram.gradient.high"),
         QStringLiteral("The high end of the spectrogram heatmap, reached at 0 dBFS."),
         {
             {QStringLiteral("meter.spectrogram.gradientHigh"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.track.background.header"),
         QStringLiteral("Timeline track header rows."),
         {
             {QStringLiteral("timeline.trackHeaderBackground"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.track.background.body"),
         QStringLiteral("Background of timeline track body rows."),
         {
             {QStringLiteral("timeline.trackBackground"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.clip.background"),
         QStringLiteral("Base color of timeline clips without an assigned object color."),
         {
             {QStringLiteral("timeline.clip"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.marker.entry"),
         QStringLiteral("Entry points and nominal span indicators."),
         {
             {QStringLiteral("timeline.entry"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.marker.exit"),
         QStringLiteral("Exit points in the timeline."),
         {
             {QStringLiteral("timeline.exit"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.cursor"),
         QStringLiteral("Playback and edit cursor in the timeline."),
         {
             {QStringLiteral("music.cursor"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.canvas.background"),
         QStringLiteral("The Blueprint editing canvas."),
         {
             {QStringLiteral("blueprint.canvasBackground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.header.background"),
         QStringLiteral("Title strip of a Blueprint node."),
         {
             {QStringLiteral("nodeGraph.node.headerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.body.background"),
         QStringLiteral("Body of a Blueprint node, including when selected."),
         {
             {QStringLiteral("nodeGraph.node.bodyNormal"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.grid.dot"),
         QStringLiteral("The Blueprint positioning grid."),
         {
             {QStringLiteral("blueprint.gridDot"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.port.audio"),
         QStringLiteral("Audio connection ports."),
         {
             {QStringLiteral("nodeGraph.pin.audio"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.port.control"),
         QStringLiteral("Control connection ports."),
         {
             {QStringLiteral("nodeGraph.pin.control"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.port.value"),
         QStringLiteral("Value connection ports."),
         {
             {QStringLiteral("nodeGraph.pin.value"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.connection.placement"),
         QStringLiteral("Connections representing placement relationships."),
         {
             {QStringLiteral("blueprint.placementChain"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.connection.organization"),
         QStringLiteral("Connections representing organization relationships."),
         {
             {QStringLiteral("blueprint.organizationChain"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.connection.containment"),
         QStringLiteral("Connections representing containment relationships."),
         {
             {QStringLiteral("blueprint.containment"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.waveform"),
         QStringLiteral("Waveform previews inside Blueprint nodes."),
         {
             {QStringLiteral("nodeGraph.node.blueprintWaveform"), std::nullopt},
         }},
    };
    return roles;
}

const ThemeColorRole* findThemeColorRole(const QVector<ThemeColorRole>& roles,
                                       const QString& key)
{
    for (const ThemeColorRole& role : roles)
        if (key == role.key)
            return &role;
    return nullptr;
}

}
