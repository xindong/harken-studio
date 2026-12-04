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
         QStringLiteral("Framed content, read-only output, plots, empty canvas space and unlit meter tracks."),
         {
             {QStringLiteral("content.background"), std::nullopt},
             {QStringLiteral("qtPalette.base"), std::nullopt},
             {QStringLiteral("qtPalette.alternateBase"), std::nullopt},
             {QStringLiteral("curve.canvasBackground"), std::nullopt},
             {QStringLiteral("curve.plotBackground"), std::nullopt},
             {QStringLiteral("curve.crosshairContrast"), std::nullopt},
             {QStringLiteral("meter.peakMeter.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.peakMeter.trackBackground"), std::nullopt},
             {QStringLiteral("meter.spectrum.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.spectrogram.canvasBackground"), std::nullopt},
             {QStringLiteral("meter.spectrogram.emptyHistory"), std::nullopt},
         }},
        {QStringLiteral("global.background.container.fields"),
         QStringLiteral("Background of field containers in forms and inspectors."),
         {
             {QStringLiteral("container.fieldsBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.raised"),
         QStringLiteral("Popup menus, tooltips, floating scale readouts and platform comparison popups."),
         {
             {QStringLiteral("popup.background"), std::nullopt},
             {QStringLiteral("qtPalette.toolTipBase"), std::nullopt},
             {QStringLiteral("curve.readoutBackground"), std::nullopt},
             {QStringLiteral("meter.interaction.readoutBackground"), std::nullopt},
         }},
        {QStringLiteral("global.background.border.zone"),
         QStringLiteral("Dividers between layout zones and docked panels."),
         {
             {QStringLiteral("border.layout"), std::nullopt},
         }},
        {QStringLiteral("global.background.border.container"),
         QStringLiteral("Borders around framed content, canvases and other containers."),
         {
             {QStringLiteral("border.container"), std::nullopt},
             {QStringLiteral("curve.canvasBorder"), std::nullopt},
             {QStringLiteral("curve.plotBorder"), std::nullopt},
             {QStringLiteral("waveform.splitStereo.divider"), std::nullopt},
         }},
        {QStringLiteral("global.component.control.background"),
         QStringLiteral("Buttons, input fields, switches, draggable curve handles and task progress tracks."),
         {
             {QStringLiteral("component.background"), std::nullopt},
             {QStringLiteral("qtPalette.button"), std::nullopt},
             {QStringLiteral("curve.handleFill"), std::nullopt},
         }},
        {QStringLiteral("global.component.control.border"),
         QStringLiteral("Outlines of buttons, fields and other controls."),
         {
             {QStringLiteral("component.border"), std::nullopt},
             {QStringLiteral("qtPalette.mid"), std::nullopt},
             {QStringLiteral("qtPalette.dark"), std::nullopt},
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
             {QStringLiteral("waveform.dbScale.grid"), 100},
             {QStringLiteral("meter.peakMeter.grid"), std::nullopt},
             {QStringLiteral("meter.spectrum.horizontalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrum.verticalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrogram.grid"), std::nullopt},
             {QStringLiteral("music.beatGridMajor"), 48},
             {QStringLiteral("music.beatGridMinor"), 18},
         }},
        {QStringLiteral("global.component.table.background.shell"),
         QStringLiteral("Table column headers and footer action bars, including group footers."),
         {
             {QStringLiteral("table.shellBackground"), std::nullopt},
         }},
        {QStringLiteral("global.component.table.background.content"),
         QStringLiteral("Data rows, cells and empty space in table bodies."),
         {
             {QStringLiteral("table.contentBackground"), std::nullopt},
         }},
        {QStringLiteral("global.component.table.border"),
         QStringLiteral("Table frames, header and footer dividers, and row and column separators."),
         {
             {QStringLiteral("table.border"), std::nullopt},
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
        {QStringLiteral("local.tools.toolbar.background"),
         QStringLiteral("Main application toolbar."),
         {
             {QStringLiteral("toolbar.background"), std::nullopt},
         }},
        {QStringLiteral("local.tools.play"),
         QStringLiteral("Play controls."),
         {
             {QStringLiteral("tool.play"), std::nullopt},
         }},
        {QStringLiteral("local.tools.stop"),
         QStringLiteral("Stop playback controls and the stop button while the Assistant is generating a reply."),
         {
             {QStringLiteral("tool.stop"), std::nullopt},
             {QStringLiteral("status.stop"), std::nullopt},
         }},
        {QStringLiteral("local.tools.reset"),
         QStringLiteral("Reset playback controls."),
         {
             {QStringLiteral("tool.reset"), std::nullopt},
         }},
        {QStringLiteral("local.tools.remote"),
         QStringLiteral("Toolbar button background while connected to an application."),
         {
             {QStringLiteral("tool.remote"), std::nullopt},
         }},
        {QStringLiteral("local.tools.capture"),
         QStringLiteral("Toolbar button background while capturing runtime data."),
         {
             {QStringLiteral("tool.capture"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.static.quiet"),
         QStringLiteral("Low-amplitude portions of waveforms in static color mode."),
         {
             {QStringLiteral("waveform.static.quiet"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.static.peak"),
         QStringLiteral("High-amplitude portions of waveforms in static color mode."),
         {
             {QStringLiteral("waveform.static.peak"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.multiband.low"),
         QStringLiteral("Low-frequency contribution in multiband waveforms."),
         {
             {QStringLiteral("waveform.multiBand.color0"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.multiband.mid"),
         QStringLiteral("Mid-frequency contribution in multiband waveforms."),
         {
             {QStringLiteral("waveform.multiBand.color1"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.multiband.high"),
         QStringLiteral("High-frequency contribution in multiband waveforms."),
         {
             {QStringLiteral("waveform.multiBand.color2"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.ruler.background"),
         QStringLiteral("Fixed time and amplitude rulers in the source waveform editor."),
         {
             {QStringLiteral("waveform.rulerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.handle.trim"),
         QStringLiteral("Trim boundaries, handles and source range thumbnails."),
         {
             {QStringLiteral("waveform.trimHandle"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.handle.loop"),
         QStringLiteral("Loop boundaries, handles and loop regions in waveform previews."),
         {
             {QStringLiteral("waveform.loopHandle"), std::nullopt},
         }},
        {QStringLiteral("local.curve.ruler.background"),
         QStringLiteral("Fixed axes in curve editors, filter response plots and mixing curves."),
         {
             {QStringLiteral("curve.rulerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.curve.attenuation.volume"),
         QStringLiteral("Volume attenuation curves."),
         {
             {QStringLiteral("curve.attenuationVolume"), std::nullopt},
         }},
        {QStringLiteral("local.curve.attenuation.pitch"),
         QStringLiteral("Pitch attenuation curves."),
         {
             {QStringLiteral("curve.attenuationPitch"), std::nullopt},
         }},
        {QStringLiteral("local.curve.parameter.binding"),
         QStringLiteral("Parameter modulation and binding curves."),
         {
             {QStringLiteral("curve.parameterBinding"), std::nullopt},
         }},
        {QStringLiteral("local.curve.grid.fade"),
         QStringLiteral("Fade curves in the grid editor."),
         {
             {QStringLiteral("curve.gridFade"), std::nullopt},
         }},
        {QStringLiteral("local.meter.ruler.background"),
         QStringLiteral("Dedicated scale bands beside level meters, spectrum plots and spectrograms."),
         {
             {QStringLiteral("meter.rulerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.gradient.normal"),
         QStringLiteral("The lower range of the peak meter gradient."),
         {
             {QStringLiteral("meter.peakMeter.gradientAccent"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.gradient.upper"),
         QStringLiteral("The upper range of the peak meter gradient."),
         {
             {QStringLiteral("meter.peakMeter.gradientYellow"), std::nullopt},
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
        {QStringLiteral("local.meter.peak.rms.overlay"),
         QStringLiteral("RMS level displayed over peak meters."),
         {
             {QStringLiteral("meter.peakMeter.rmsOverlay"), std::nullopt},
         }},
        {QStringLiteral("local.meter.peak.hold.line"),
         QStringLiteral("The retained peak level indicator."),
         {
             {QStringLiteral("meter.peakMeter.holdLine"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrum.line"),
         QStringLiteral("The foreground line of the frequency spectrum."),
         {
             {QStringLiteral("meter.spectrum.lineHighlight"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrum.peak.line"),
         QStringLiteral("Retained peak levels in the frequency spectrum."),
         {
             {QStringLiteral("meter.spectrum.peakLine"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.track.background"),
         QStringLiteral("Single tracks and the first of each pair of lanes in a segment, including track names."),
         {
             {QStringLiteral("timeline.trackBackground"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.track.background.alternate"),
         QStringLiteral("The second of each pair of lanes in a segment, including track names."),
         {
             {QStringLiteral("timeline.trackBackgroundAlternate"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.ruler.background"),
         QStringLiteral("Time and marker strips and the track amplitude ruler in the timeline."),
         {
             {QStringLiteral("timeline.rulerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.clip.background"),
         QStringLiteral("The default fill of timeline clip bodies and unselected title tabs, unless an object color is assigned."),
         {
             {QStringLiteral("timeline.clip"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.clip.selected"),
         QStringLiteral("Selected title tabs without an object color, and the nominal range tint of timeline context bands."),
         {
             {QStringLiteral("timeline.clipSelected"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.clip.text"),
         QStringLiteral("Names and labels drawn on timeline clips."),
         {
             {QStringLiteral("timeline.clipText"), std::nullopt},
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
        {QStringLiteral("local.timeline.marker.transition"),
         QStringLiteral("Transition markers and regions."),
         {
             {QStringLiteral("timeline.transition"), std::nullopt},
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
        {QStringLiteral("local.startup.wave.shadow"),
         QStringLiteral("The darkest shade of the startup wave animation. Applies on next startup."),
         {
             {QStringLiteral("startup.wave.shadow"), std::nullopt},
         }},
        {QStringLiteral("local.startup.wave.low"),
         QStringLiteral("The lower middle shade of the startup wave animation. Applies on next startup."),
         {
             {QStringLiteral("startup.wave.low"), std::nullopt},
         }},
        {QStringLiteral("local.startup.wave.high"),
         QStringLiteral("The upper middle shade of the startup wave animation. Applies on next startup."),
         {
             {QStringLiteral("startup.wave.high"), std::nullopt},
         }},
        {QStringLiteral("local.startup.wave.highlight"),
         QStringLiteral("The brightest shade of the startup wave animation. Applies on next startup."),
         {
             {QStringLiteral("startup.wave.highlight"), std::nullopt},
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
