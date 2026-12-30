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
             {QStringLiteral("waveform.dbScale.label"), std::nullopt},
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
         QStringLiteral("Popup menus, tooltips, floating scale readouts, platform comparison popups and your messages in Assistant."),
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
         QStringLiteral("Frames and dividers of content zones within a panel, including trees, field areas and Blueprint with its embedded meter. Default source for Blueprint node borders."),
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
         QStringLiteral("Input fields, checkboxes, switches, Blueprint waveform previews and task progress tracks."),
         {
             {QStringLiteral("input.background"), std::nullopt},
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
         QStringLiteral("Scale ticks and coordinate grids in timelines, curves and waveform views."),
         {
             {QStringLiteral("border.tick"), std::nullopt},
             {QStringLiteral("curve.grid"), 36, 61},
             {QStringLiteral("waveform.rulerTick"), std::nullopt},
             {QStringLiteral("waveform.grid"), 93, 155},
             {QStringLiteral("waveform.dbScale.grid"), 36, 61},
             {QStringLiteral("timeline.grid"), std::nullopt},
             {QStringLiteral("music.beatGridMajor"), 48},
             {QStringLiteral("music.beatGridMinor"), 18},
         }},
        {QStringLiteral("global.component.crosshair"),
         QStringLiteral("Dashed crosshairs on curve and waveform plots. Meter crosshairs use this color unless overridden."),
         {
             {QStringLiteral("curve.crosshair"), std::nullopt},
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
        {QStringLiteral("global.component.slider.fill.start"),
         QStringLiteral("Start of the filled part of slider and fader grooves, at zero."),
         {
             {QStringLiteral("component.sliderFillStart"), std::nullopt},
         }},
        {QStringLiteral("global.component.slider.fill.end"),
         QStringLiteral("End of the filled part of slider and fader grooves, at the current value."),
         {
             {QStringLiteral("component.sliderFill"), std::nullopt},
         }},
        {QStringLiteral("global.component.slider.unfill"),
         QStringLiteral("Unfilled grooves of all sliders and faders."),
         {
             {QStringLiteral("component.sliderTrack"), std::nullopt},
         }},
        {QStringLiteral("global.component.selected"),
         QStringLiteral("Selected segments, data rows, cells and text, and current items in menus and dropdown lists. Default source for Blueprint selection."),
         {
             {QStringLiteral("interaction.selected"), std::nullopt},
             {QStringLiteral("qtPalette.highlight"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.hover"),
         QStringLiteral("Hover tint for controls, menu items, section headers, tabs and rows, and for draggable points, handles and markers in curves, waveforms and timelines. Alpha controls the strength."),
         {
             {QStringLiteral("interaction.hover"), std::nullopt},
             {QStringLiteral("curve.hoverOverlay"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.disabled"),
         QStringLiteral("Overlay over unavailable controls; their text, borders, fills and icons keep their own colors seen through it. Alpha controls the strength."),
         {
             {QStringLiteral("state.disabledOverlay"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.drop"),
         QStringLiteral("Tint over tree rows, section headers, timeline tracks, graph nodes and dock areas that accept a drop."),
         {
             {QStringLiteral("interaction.dropTarget"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.highlight.first"),
         QStringLiteral("First color of highlight gradients, such as the main toolbar overline, the live spectrum trace, hovered dock splitters and selected Blueprint nodes. Alpha controls the strength."),
         {
             {QStringLiteral("interaction.highlightFirst"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.highlight.second"),
         QStringLiteral("Second color of highlight gradients, such as the main toolbar overline, the live spectrum trace, hovered dock splitters and selected Blueprint nodes. Alpha controls the strength."),
         {
             {QStringLiteral("interaction.highlightSecond"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.bloom"),
         QStringLiteral("Ambient glow rising from the bottom of the main window and floating panels; data canvases stay neutral. Alpha controls the strength."),
         {
             {QStringLiteral("interaction.bloom"), std::nullopt},
         }},
        {QStringLiteral("global.overlay.lasso"),
         QStringLiteral("Dashed selection rectangle in the curve editor, timeline and Blueprint. Alpha controls the stroke strength; the fill multiplies that alpha again."),
         {
             {QStringLiteral("interaction.lasso"), std::nullopt},
         }},
        {QStringLiteral("global.state.activated"),
         QStringLiteral("Active and focused states, including focus borders, the current dock tab and audition target names and icons. The current tab line in an unfocused dock group uses it at reduced opacity."),
         {
             {QStringLiteral("state.activated"), std::nullopt},
             {QStringLiteral("qtAds.activeTabAccent"), 89},
             {QStringLiteral("qtPalette.link"), std::nullopt},
             {QStringLiteral("qtPalette.accent"), std::nullopt},
         }},
        {QStringLiteral("global.state.marked"),
         QStringLiteral("Customized settings and shortcuts, matching rows in the discrete grid preview, and platform marks whose value is overridden only on other platforms."),
         {
             {QStringLiteral("state.marked"), std::nullopt},
         }, true},
        {QStringLiteral("global.state.playing"),
         QStringLiteral("Preview playheads, and Blueprint node outlines and connections that are currently playing. The timeline cursor and curve playhead use this color unless overridden."),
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
         QStringLiteral("Background of buttons and selectors on the main toolbar, and the Blueprint mode selector."),
         {
             {QStringLiteral("toolbar.control.background"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.control.border"),
         QStringLiteral("Outline of buttons and selectors on the main toolbar, and the Blueprint mode selector."),
         {
             {QStringLiteral("toolbar.control.border"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.overline.first"),
         QStringLiteral("Left end of the highlight line over the top edge of the main toolbar."),
         {
             {QStringLiteral("toolbar.overlineFirst"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.overline.second"),
         QStringLiteral("Right end of the highlight line over the top edge of the main toolbar."),
         {
             {QStringLiteral("toolbar.overlineSecond"), std::nullopt},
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
        {QStringLiteral("local.toolbar.lockAudition"),
         QStringLiteral("Background of the locked audition target marker in object trees and Blueprint."),
         {
             {QStringLiteral("tool.lockAudition"), std::nullopt},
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
        {QStringLiteral("local.toolbar.original"),
         QStringLiteral("Background of the current row in the playback source switch while auditioning original media."),
         {
             {QStringLiteral("tool.original"), std::nullopt},
         }},
        {QStringLiteral("local.toolbar.converted"),
         QStringLiteral("Background of the current row in the playback source switch while auditioning converted media."),
         {
             {QStringLiteral("tool.converted"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.ruler"),
         QStringLiteral("Time ruler above the waveform in the source editor."),
         {
             {QStringLiteral("waveform.timeRulerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.level.quiet"),
         QStringLiteral("Low-amplitude portions of level-colored waveforms, including Blueprint node previews."),
         {
             {QStringLiteral("waveform.static.quiet"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.level.peak"),
         QStringLiteral("High-amplitude portions of level-colored waveforms, including Blueprint node previews."),
         {
             {QStringLiteral("waveform.static.peak"), std::nullopt},
         }},
        {QStringLiteral("local.waveform.trim"),
         QStringLiteral("Trim boundaries, handles, loop regions and source range thumbnails."),
         {
             {QStringLiteral("waveform.trimHandle"), std::nullopt},
         }},
        {QStringLiteral("local.curve.volume"),
         QStringLiteral("Volume attenuation curves, including their points and handles."),
         {
             {QStringLiteral("curve.attenuationVolume"), std::nullopt},
         }},
        {QStringLiteral("local.curve.pitch"),
         QStringLiteral("Pitch attenuation curves, including their points and handles."),
         {
             {QStringLiteral("curve.attenuationPitch"), std::nullopt},
         }},
        {QStringLiteral("local.curve.fade"),
         QStringLiteral("Fade curves, including their triangles and handles, in the source editor and the transition fade editor, and the fade previews in the transition table."),
         {
             {QStringLiteral("waveform.fadeHandle"), std::nullopt},
             {QStringLiteral("curve.gridFade"), std::nullopt},
         }},
        {QStringLiteral("local.curve.filter"),
         QStringLiteral("Combined filter response curve in the filter editor and its Inspector preview."),
         {
             {QStringLiteral("curve.filterResponse"), std::nullopt},
         }},
        {QStringLiteral("local.curve.playhead"),
         QStringLiteral("Vertical playhead in the curve editor."),
         {
             {QStringLiteral("curve.playhead"), std::nullopt},
         }},
        {QStringLiteral("local.meter.grid"),
         QStringLiteral("Grid and plot-edge lines in Peak, Loudness, Spectrum and Spectrogram."),
         {
             {QStringLiteral("meter.peakMeter.grid"), std::nullopt},
             {QStringLiteral("meter.spectrum.horizontalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrum.verticalGrid"), std::nullopt},
             {QStringLiteral("meter.spectrogram.grid"), std::nullopt},
         }},
        {QStringLiteral("local.meter.crosshair"),
         QStringLiteral("Dashed crosshairs in Peak, Loudness, Spectrum and Spectrogram."),
         {
             {QStringLiteral("meter.interaction.crosshair"), std::nullopt},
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
        {QStringLiteral("local.meter.spectrum.gradient.low"),
         QStringLiteral("Low-frequency end of the live spectrum trace, its glow and the fill beneath it."),
         {
             {QStringLiteral("meter.spectrum.gradientLow"), std::nullopt},
         }},
        {QStringLiteral("local.meter.spectrum.gradient.high"),
         QStringLiteral("High-frequency end of the live spectrum trace, its glow and the fill beneath it."),
         {
             {QStringLiteral("meter.spectrum.gradientHigh"), std::nullopt},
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
        {QStringLiteral("local.timeline.ruler.background.major"),
         QStringLiteral("Main scale of the timeline ruler, with its labels and marker handles, and the ruler of the Transition fade editor."),
         {
             {QStringLiteral("timeline.rulerMajorBackground"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.ruler.background.minor"),
         QStringLiteral("Second scale above it, when the timeline ruler shows both seconds and bars."),
         {
             {QStringLiteral("timeline.rulerMinorBackground"), std::nullopt},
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
        {QStringLiteral("local.timeline.track.selected"),
         QStringLiteral("Header and body rows of the selected timeline track."),
         {
             {QStringLiteral("timeline.trackSelected"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.clip.background"),
         QStringLiteral("Base color of timeline clips without an assigned object color."),
         {
             {QStringLiteral("timeline.clip"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.marker.entry"),
         QStringLiteral("Entry points in the timeline."),
         {
             {QStringLiteral("timeline.entry"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.marker.exit"),
         QStringLiteral("Exit points in the timeline."),
         {
             {QStringLiteral("timeline.exit"), std::nullopt},
         }},
        {QStringLiteral("local.timeline.offset"),
         QStringLiteral("Line inside a clip where its Sound starts playing after the Offset of Start."),
         {
             {QStringLiteral("timeline.emergenceMarker"), std::nullopt},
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
         QStringLiteral("Title strip of a Blueprint node and the fill of its zoomed-out representation."),
         {
             {QStringLiteral("nodeGraph.node.headerBackground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.body.background"),
         QStringLiteral("Body of a Blueprint node, including when selected."),
         {
             {QStringLiteral("nodeGraph.node.bodyNormal"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.shell.background"),
         QStringLiteral("Background of the docking area along node edges with Blueprint ports."),
         {
             {QStringLiteral("blueprint.nodeShellBackground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.border"),
         QStringLiteral("Thin border along the edge of a Blueprint node."),
         {
             {QStringLiteral("blueprint.nodeBorder"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.port.background"),
         QStringLiteral("Blueprint port outlines and the fill of expand and collapse controls."),
         {
             {QStringLiteral("blueprint.nodePortBackground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.port.foreground"),
         QStringLiteral("Symbols on Blueprint port expand and collapse controls."),
         {
             {QStringLiteral("blueprint.nodePortForeground"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.selected.gradient.first"),
         QStringLiteral("Lower-left corner of the outline around selected Blueprint nodes, where it is brightest."),
         {
             {QStringLiteral("blueprint.nodeSelectedFirst"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.node.selected.gradient.second"),
         QStringLiteral("Color toward both ends of the outline around selected Blueprint nodes as it fades along the edges."),
         {
             {QStringLiteral("blueprint.nodeSelectedSecond"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.grid"),
         QStringLiteral("The Blueprint positioning grid."),
         {
             {QStringLiteral("blueprint.gridDot"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.connection"),
         QStringLiteral("Default stroke for Blueprint connections."),
         {
             {QStringLiteral("blueprint.connection"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.connection.selected"),
         QStringLiteral("Strokes of selected Blueprint connections."),
         {
             {QStringLiteral("blueprint.selected"), std::nullopt},
         }},
        {QStringLiteral("local.blueprint.shadow"),
         QStringLiteral("Shadows behind Blueprint nodes and connection label text."),
         {
             {QStringLiteral("blueprint.shadow"), std::nullopt},
         }},
    };
    return roles;
}

const QVector<ThemeColorPreviewItem>& studioDefaultColorPreview()
{
    static const QVector<ThemeColorPreviewItem> preview{
        {QStringLiteral("global.background.shell.header"), 5},
        {QStringLiteral("global.background.dock"), 8},
        {QStringLiteral("global.background.panel"), 22},
        {QStringLiteral("global.background.container.content"), 14},
        {QStringLiteral("global.background.container.canvas"), 6},
        {QStringLiteral("global.component.button.background"), 7},
        {QStringLiteral("global.component.input.background"), 4},
        {QStringLiteral("global.foreground.primary"), 7},
        {QStringLiteral("global.foreground.secondary"), 5},
        {QStringLiteral("global.component.selected"), 6},
        {QStringLiteral("global.state.activated"), 7},
        {QStringLiteral("global.state.marked"), 3},
        {QStringLiteral("global.state.playing"), 2},
        {QStringLiteral("global.state.warning"), 2},
        {QStringLiteral("global.state.error"), 2},
    };
    return preview;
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
