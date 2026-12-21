/**
 * \file Config.h
 * \ingroup config
 * \brief User configuration from \c %APPDATA%\\MinFlyout\\config.jsonc.
 */
#pragma once

#include "Common.h"
#include "Hotkey.h"

namespace mfly {

/**
 * \brief One target area of a monitor, in percent.
 *
 * The values are percentages of the work area (or of the full monitor area,
 * see Config::useWorkArea) of the monitor the zone is drawn on. A zone is what
 * the user finally clicks in the flyout.
 *
 * A zone may reach beyond its monitor: a negative \c left / \c top, or an
 * edge beyond 100, extends the window onto the neighbouring screen. Part of
 * it always stays on its own monitor; the limits are those of
 * \ref mfly::LimitZone.
 */
struct Zone {
    double left = 0.0;    ///< Left edge in percent (-400 - 99).
    double top = 0.0;     ///< Top edge in percent (-400 - 99).
    double width = 50.0;  ///< Width in percent (1 - 500).
    double height = 100.0;///< Height in percent (1 - 500).

    /// \return \c true if the zone has a usable size.
    bool valid() const { return width > 0.0 && height > 0.0; }
};

/**
 * \brief Which zone a pointer over overlapping zones means.
 *
 * Zones are drawn in the order of the file, so later ones lie in front.
 * Where two of them overlap - halves and thirds in one layout, say - a point
 * belongs to more than one, and this decides between them. Read from the
 * layout's \c "overlap" key: \c "smallest", \c "front" or \c "stack".
 */
enum class Overlap {
    Smallest,  ///< The smallest zone under the pointer wins (default).
    Front,     ///< The zone drawn last - the front one - wins.
    Stack,     ///< The covered zones can be chosen too: the wheel pages
               ///< through them in the flyout, a picker offers them by touch.
};

/**
 * \brief A named set of zones - one miniature in the flyout.
 *
 * A layout is drawn as a miniature of the monitor: every zone becomes a tile
 * at its relative position. Zones are meant to tile the screen without
 * overlapping, the way the Windows snap layouts do; where they do overlap,
 * \ref overlap decides.
 *
 * A layout can be restricted to certain monitors through \ref monitors - thirds
 * make sense on an ultrawide screen and not on a laptop panel. Which selectors
 * are understood is documented at \ref mfly::SelectorMatches.
 */
struct Layout {
    std::wstring name;         ///< Label, shown as a caption below the miniature.
    std::vector<Zone> zones;   ///< The zones, in drawing order.

    /**
     * \brief Monitors this layout is offered on.
     *
     * One or more selectors, see \ref mfly::SelectorMatches. An empty list
     * means "every monitor" - that is the default and what a missing
     * \c "monitors" key produces.
     */
    std::vector<std::wstring> monitors;

    /// What a point over overlapping zones picks; see \ref Overlap.
    Overlap overlap = Overlap::Smallest;

    /// \return \c true if the layout applies to every monitor.
    bool everywhere() const { return monitors.empty(); }
};

/**
 * \brief Everything about dragging a window into a zone by finger.
 *
 * Touch is not a mouse with a fat pointer, so it gets its own layouts rather
 * than a scaled version of the ones the flyout offers. Halves and quarters are
 * comfortable with a finger; the five-tile arrangements of a wide desktop are
 * not, and picking one of five miniatures while holding a window in mid-drag is
 * a different task from picking one with a mouse.
 *
 * Which layout appears is decided per monitor by Layout::monitors, exactly as
 * for the flyout - that is also how a Surface gets one arrangement in landscape
 * and another in portrait. The first matching layout wins; there is one drop
 * target, not a menu of them.
 */
struct TouchConfig {
    /// Drag-to-zone active at all.
    bool enabled = true;

    /**
     * \brief Also react to a window dragged with the mouse.
     *
     * Off by default - with a mouse the flyout is the better route. Worth
     * turning on to try the overlay out on a machine without a touchscreen.
     */
    bool alsoMouse = false;

    /// How long the finger must rest in the trigger field before the zones unfold.
    UINT dwellMs = kTouchDwellMs;

    /**
     * \brief Where the trigger field sits, in percent of the reference area.
     *
     * The default is a fifth of the screen in its middle. It only exists while
     * a window is actually being dragged, so it may be generous. Unlike the
     * zones of a layout it stays inside the reference area - the finger has to
     * reach it on this screen.
     */
    Zone trigger{40.0, 40.0, 20.0, 20.0};

    /// Layouts offered while dragging; empty falls back to Config::layouts.
    std::vector<Layout> layouts;
};

/**
 * \brief Resizing a window in steps, and the four ways to ask for it.
 *
 * Windows can move a window into half a screen and it can maximize one
 * vertically, and between those two there is nothing: no way to say "a bit
 * wider" without picking the window up by its border and aiming. These are the
 * four routes to that - a modifier and a click on the border, the wheel over
 * it, a hotkey, and a row of buttons at the top of the flyout - and they all
 * end in the same \ref mfly::ResizeWindow.
 *
 * Each can be switched off on its own, because they occupy different real
 * estate: the border routes take gestures away from the application under the
 * cursor, the hotkeys take key combinations away from the whole desktop, and
 * the toolbar only takes room in a window of ours.
 */
struct ResizeConfig {
    /// Step resizing offered at all; \c false disables all four routes.
    bool enabled = true;

    /// Pixels one step moves an edge. Range 1 to 200.
    int stepPx = 10;

    /**
     * \brief Ctrl or Shift plus a click on a window border resizes it.
     *
     * Ctrl grows, Shift shrinks; adding Alt moves only the edge that was
     * clicked instead of both edges of that axis. The click is not swallowed -
     * that would mean deciding inside the low-level hook whether the cursor is
     * over a border, and the hook does nothing but post (see \ref mfly::HookThread).
     * A press on a border starts the window's own sizing loop; without any
     * movement it ends where it began, and the step is applied afterwards.
     */
    bool borderModifiers = true;

    /// The wheel over a window border moves that edge, without any modifier.
    bool wheel = true;

    /**
     * \brief Let the pointer travel with the edge it just moved.
     *
     * Without this the two border routes work exactly once: the edge moves ten
     * pixels out from under the pointer, and the next click or notch lands on
     * the client area and does nothing. So the pointer follows - by however far
     * the edge really went, which is less than a step where the screen edge
     * stopped it, and not at all where the step ended in a maximize.
     *
     * It applies to the step gestures only. The full-width double click puts
     * the border at the edge of the screen, and dragging the pointer all the
     * way there would be a bigger surprise than the re-aiming it saves.
     */
    bool followEdge = true;

    /**
     * \brief Double clicking the left or right border stretches the window
     *        across the full screen width, and back.
     *
     * The counterpart of what Windows already does on the upper and lower
     * border. Off by default it is not - a double click on a vertical border
     * does nothing at all in Windows, so nothing is taken away.
     */
    bool doubleClickMaximizes = true;

    /**
     * \brief Register the Ctrl+Alt+arrow hotkeys.
     *
     * Left and right narrow and widen, up and down shorten and lengthen, and
     * Ctrl+Alt+Shift+Left or +Right toggles the full width. They act on the
     * foreground window. A combination somebody else already owns is reported
     * in the log and simply stays unavailable.
     */
    bool hotkeys = true;

    /// Draw the row of resize buttons at the top of the flyout.
    bool toolbar = true;
};

/**
 * \brief The complete user configuration.
 */
struct Config {
    UINT hoverDelayMs = kHoverDelayMs;   ///< Hover delay before the flyout opens.
    UINT closeGraceMs = kCloseGraceMs;   ///< Grace period before closing.
    bool showBuiltinItems = true;        ///< Show the built-in text items below the layouts.
    bool useWorkArea = true;             ///< Base percentages on the work area (instead of the full monitor).
    bool logToFile = false;              ///< Also write the debug log to \c %APPDATA%\\MinFlyout\\MinFlyout.exe-Debug.log.
    bool watchConfig = true;             ///< Reload automatically as soon as the file is saved.
    bool checkForUpdates = true;         ///< Ask GitHub for a newer release now and then, see Updater.h.
    bool showAllMonitors = true;         ///< Offer every monitor, not just the one the window is on.

    /**
     * \brief Size factor of the flyout, on top of the DPI scaling.
     *
     * Windows sizes the flyout for the resolution of the screen, which on a
     * small panel means small - correct in millimetres and awkward to hit. This
     * multiplies the DPI the flyout is laid out for, so fonts, paddings and
     * miniatures grow together (see \ref mfly::ScaledDpi). Clamped to
     * \ref mfly::kMinUiScale ... \ref mfly::kMaxUiScale, and reduced further
     * where the result would not fit on the screen.
     */
    double uiScale = 1.0;

    /**
     * \brief Key combination that opens the flyout for the foreground window.
     *
     * The keyboard route to everything the hover opens: the flyout appears
     * below the minimize button of the active window, as if the pointer had
     * rested there. Pressing the combination again, Esc, a click elsewhere or
     * switching to another window closes it. Spelled as \ref mfly::ParseHotkey
     * reads it; an empty string switches the hotkey off.
     */
    std::wstring openHotkey = L"Ctrl+Alt+Z";

    /// \ref openHotkey, parsed. Empty when the hotkey is switched off.
    HotkeyChord openChord{kHotkeyCtrl | kHotkeyAlt, 'Z'};

    std::vector<Layout> layouts;         ///< Configured layouts.
    TouchConfig touch;                   ///< Drag-to-zone by finger.
    ResizeConfig resize;                 ///< Resizing a window in steps.

    /**
     * \brief How the minimize button is located.
     *
     * \c "auto" asks the window first and computes the position when it says
     * nothing, \c "hittest" only asks, \c "computed" only computes. The names
     * are the ones \ref mfly::ParseProbeMode understands; an unknown value is
     * reported as a configuration error and leaves the default in place.
     */
    std::wstring buttonDetection = L"auto";

    /**
     * \brief Log every gate of the detection, not just the successful ones.
     *
     * Answers "where does the mouse movement die?" - at the window under the
     * cursor, at the ignore list, at the caption button region, or later. One
     * line per change, and only in a build with the logging macros compiled in.
     */
    bool traceDetection = false;

    std::wstring path;                   ///< Full path of the configuration file.
    std::wstring error;                  ///< Error text if the file could not be read.

    /// \return \c true if an error occurred during the last load.
    bool hasError() const { return !error.empty(); }
};

/**
 * \brief One value the settings window changes in the file.
 *
 * See \ref mfly::json::SetValue for how \ref path and \ref literal are read.
 */
struct ConfigEdit {
    std::vector<std::wstring> path;  ///< Keys from the root down, e.g. {"resize", "stepPx"}.
    std::wstring literal;            ///< New value as JSON text, e.g. \c true or \c 10.
};

/**
 * \brief Loads and holds the user configuration.
 *
 * On first start a commented template is created. If the file is malformed the
 * application stays usable with the default values and reports the error
 * through Config::error.
 */
class ConfigStore {
public:
    /// \return The process-wide instance.
    static ConfigStore& Instance();

    /**
     * \brief Re-reads the configuration file.
     *
     * Creates directory and template if they do not exist yet.
     *
     * \return \c true if the file was read without errors.
     */
    bool Reload();

    /// \return The most recently loaded configuration.
    const Config& current() const { return config_; }

    /**
     * \brief Determines the path of the configuration file.
     * \return \c %APPDATA%\\MinFlyout\\config.jsonc, or empty on error.
     */
    static std::wstring FilePath();

    /**
     * \brief Opens the configuration file in the default editor.
     *
     * Creates it beforehand if it is missing.
     */
    void OpenInEditor() const;

    /**
     * \brief Writes values into the configuration file.
     *
     * Only the characters of the changed values are touched; comments,
     * layout and every other value stay exactly as the user left them (see
     * \ref mfly::json::SetValue). A missing file is created from the template
     * first. A file that does not parse is left alone and the parse error is
     * returned instead.
     *
     * Does not reload: the caller does, or the ConfigWatcher sees the save.
     *
     * \param[in]  edits The changes, applied in order.
     * \param[out] error Reason on failure; may be \c nullptr.
     * \return \c true if the file was written.
     */
    bool Write(const std::vector<ConfigEdit>& edits, std::wstring* error) const;

private:
    /**
     * \brief Parses JSONC text that has already been read.
     * \param text Contents of the file.
     * \param[out] out Target structure; on errors the default values remain.
     * \return \c true if the text was error-free.
     */
    static bool ParseInto(const std::wstring& text, Config& out);

    Config config_;  ///< Currently effective configuration.
};

/**
 * \brief Returns the default layouts (also the contents of the template).
 *
 * None of them is restricted to a monitor, so they show up on every screen.
 *
 * \return Five layouts: halves, thirds, large plus two, quarters, full screen.
 */
std::vector<Layout> DefaultLayouts();

}  // namespace mfly
