/**
 * \file FlyoutWindow.h
 * \ingroup ui
 * \brief The GDI-drawn popup below the minimize button.
 */
#pragma once

#include "Common.h"
#include "Config.h"
#include "Monitors.h"
#include "WindowSizer.h"

namespace mfly {

/**
 * \brief One monitor together with the layouts offered on it.
 *
 * Layouts can be restricted to certain screens (Layout::monitors), so every
 * row carries its own list instead of a single global one. A monitor without a
 * single matching layout does not become a row at all.
 */
struct MonitorRow {
    MonitorEntry        monitor;  ///< The screen this row stands for.
    std::vector<Layout> layouts;  ///< Layouts offered on it, in file order.
};

/**
 * \brief What the flyout shows and what a click means.
 *
 * Assembled by the controller before every open: one row per offered monitor
 * and the text items below them.
 */
struct FlyoutContent {
    std::vector<MonitorRow> rows;   ///< Monitor rows to draw, in order.
    std::vector<Item>       items;  ///< Text items below the miniatures.

    /**
     * \brief Resize buttons drawn in a row above everything else.
     *
     * Empty leaves the toolbar out entirely. They sit at the top rather than
     * among the text items because they are the one part of the flyout that
     * does not close it: a window is nudged wider a step at a time, and a row
     * of buttons that stays under the pointer is what that needs.
     */
    std::vector<ResizeCommand> tools;

    bool useWorkArea = true;        ///< Miniatures show the work area.

    /**
     * \brief Row of the monitor the target window is on.
     *
     * Equal to \c rows.size() when that monitor is not among the rows - then no
     * row is marked as the current one.
     */
    size_t currentRow = 0;

    /// \return \c true if at least one row has a layout to draw.
    bool hasLayouts() const {
        for (const MonitorRow& row : rows) {
            if (!row.layouts.empty()) return true;
        }
        return false;
    }
};

/**
 * \brief One clickable zone inside a monitor miniature.
 */
struct ZoneHotspot {
    RECT     rect{};             ///< Position in client coordinates.
    HMONITOR monitor = nullptr;  ///< Monitor the zone belongs to.
    Zone     zone;               ///< The zone itself, in percent.
    size_t   mini = 0;           ///< Miniature the zone is drawn in.
};

/**
 * \brief Popup that previews the monitors and their configured zones.
 *
 * The upper part draws one row per monitor: a miniature per layout, in the
 * aspect ratio of that monitor, with the zones as tiles inside it. Clicking a
 * tile means "put the window on this monitor, into this zone" - monitor and
 * position in a single click. Below that, separated by a line, the text items
 * (minimize, notification area, ...) follow.
 *
 * The window never activates itself: it carries \c WS_EX_NOACTIVATE and answers
 * \c WM_MOUSEACTIVATE with \c MA_NOACTIVATE, so the target window keeps focus.
 * Drawing is done with GDI into a memory DC (double buffering), colors follow
 * \ref SystemUsesDarkTheme and the system accent color, all metrics go through
 * \ref Scale.
 *
 * Clicks are not handled here: the window posts \ref WM_MFLY_ZONE or
 * \ref WM_MFLY_INVOKE with the index to the controller.
 *
 * The keyboard reaches it the same way, through the controller: the window
 * never has the focus, so the low-level hook reports the keys and
 * \ref HandleKey moves the highlight. Keyboard focus and mouse hover are one
 * and the same highlight, the way a menu does it - whichever moved last wins.
 */
class FlyoutWindow {
public:
    /// Window class name; excluded by \ref IsIgnoredWindow.
    static constexpr const wchar_t* kClassName = L"MinFlyout.Flyout";

    /**
     * \brief Registers the window class and creates the (hidden) window.
     * \param instance     Module instance.
     * \param notifyTarget Window that receives \ref WM_MFLY_ZONE, \ref WM_MFLY_INVOKE
     *                     and \ref WM_MFLY_CLOSED.
     * \return \c true on success.
     */
    bool Create(HINSTANCE instance, HWND notifyTarget);

    /// Destroys window and fonts.
    void Destroy();

    /**
     * \brief Lays the content out and shows the flyout.
     *
     * Positioned centered below \p anchor; if there is not enough room below,
     * it flips above the button. The extent is clamped to the work area of the
     * monitor involved.
     *
     * \p scale is folded into \p dpi (see \ref mfly::ScaledDpi), so one number
     * enlarges fonts, paddings and miniatures together. Where the result would
     * not fit on the screen the factor is reduced until it does - but never
     * below 1.0, so asking for a larger flyout can never produce a smaller one
     * than the same screen would have shown anyway.
     *
     * \param content Monitors, layouts and items (taken over).
     * \param anchor  Button rectangle in screen coordinates.
     * \param dpi     DPI of the target monitor.
     * \param scale   Config::uiScale.
     */
    void Show(FlyoutContent content, const RECT& anchor, UINT dpi, double scale);

    /// Hides the flyout; the content stays around.
    void Hide();

    /// \return \c true if the flyout is currently visible.
    bool IsVisible() const { return hwnd_ && ::IsWindowVisible(hwnd_); }

    /// \return Window handle of the flyout.
    HWND hwnd() const { return hwnd_; }

    /// \return Window rectangle in screen coordinates (empty if not created).
    RECT ScreenRect() const;

    /**
     * \brief Pages through a stack of overlapping zones with the wheel.
     *
     * Only for a layout with Overlap::Stack, and only while the pointer rests
     * on a spot that more than one of its zones covers: each notch makes the
     * next zone of that stack the highlighted one, which a click then takes.
     *
     * \param screenPt  Pointer position in screen coordinates.
     * \param direction +1 for a notch away from the user, -1 towards.
     * \return \c true if the notch was used for that.
     */
    bool CycleStack(POINT screenPt, int direction);

    /// \return The text items most recently passed to \ref Show.
    const std::vector<Item>& items() const { return content_.items; }

    /// \return The clickable zones of the current layout.
    const std::vector<ZoneHotspot>& hotspots() const { return hotspots_; }

    /// \return The resize buttons most recently passed to \ref Show.
    const std::vector<ResizeCommand>& tools() const { return content_.tools; }

    /**
     * \brief Puts the keyboard focus on its starting point.
     *
     * The first zone of the monitor the window is on; without one, the first
     * zone of any monitor; without layouts at all, the first element there is.
     * Called when the flyout was opened from the keyboard, and by the first
     * navigation key of a flyout the hover opened.
     */
    void FocusFirst();

    /**
     * \brief Moves the keyboard focus or acts on it.
     *
     * The flyout is a sequence of groups: the resize toolbar, one group per
     * monitor row, the text items.
     *
     * | Key | Effect |
     * |---|---|
     * | Tab / Shift+Tab | next / previous group, wrapping around |
     * | Right, Down / Left, Up | next / previous element of the group, wrapping |
     * | Home / End | first / last element of the group |
     * | Enter, Space | as a click on the focused element |
     *
     * Moving from one monitor row to the next keeps the position - the second
     * zone of the first layout stays the second zone of the first layout - so
     * "same place, other screen" is a single Tab. Any other group is entered
     * where it was left, or at its first element.
     *
     * \param vk    Virtual key code, as \ref WM_MFLY_KEY carries it.
     * \param shift \c true if Shift was held.
     */
    void HandleKey(UINT vk, bool shift);

private:
    /**
     * \brief Static window procedure; forwards to \ref HandleMessage.
     * \param hwnd   Window.
     * \param msg    Message.
     * \param wParam First parameter.
     * \param lParam Second parameter.
     * \return Result of the message handling.
     */
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * \brief Per-instance message handling.
     * \param msg    Message.
     * \param wParam First parameter.
     * \param lParam Second parameter.
     * \return Result of the message handling.
     */
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    /**
     * \brief Computes miniatures, hotspots and item rows.
     * \param[in]  dpi  Target DPI.
     * \param[out] size Required window size.
     */
    void Measure(UINT dpi, SIZE& size);

    /// Recreates the three fonts for \ref dpi_; the old ones are freed first.
    void CreateFonts();

    /**
     * \brief Draws the whole content (through a memory DC).
     * \param hdc Target device context.
     */
    void Paint(HDC hdc);

    /**
     * \brief Draws one monitor row: caption plus one miniature per layout.
     * \param dc       Target device context.
     * \param rowIndex Index into FlyoutContent::rows.
     */
    void PaintMonitorRow(HDC dc, size_t rowIndex);

    /**
     * \brief Finds the item under a point.
     * \param clientPt Point in client coordinates.
     * \return Index, or -1 if no clickable item is there.
     */
    int HitTestItem(POINT clientPt) const;

    /**
     * \brief Finds the zone under a point.
     * \param clientPt Point in client coordinates.
     * \return Index into \ref hotspots_, or -1.
     */
    int HitTestZone(POINT clientPt) const;

    /**
     * \brief Sets the highlighted item and repaints only the rows involved.
     * \param index New index, or -1 for none.
     */
    void SetHotItem(int index);

    /**
     * \brief Sets the highlighted zone and repaints only the tiles involved.
     * \param index New index into \ref hotspots_, or -1 for none.
     */
    void SetHotZone(int index);

    /**
     * \brief Finds the resize button under a point.
     * \param clientPt Point in client coordinates.
     * \return Index into \ref toolRects_, or -1.
     */
    int HitTestTool(POINT clientPt) const;

    /**
     * \brief Sets the highlighted resize button.
     *
     * Repaints the two buttons involved and the caption line below them, which
     * spells out what the hovered button does - there are no tooltips in a
     * window that must never take the focus.
     *
     * \param index New index into \ref toolRects_, or -1 for none.
     */
    void SetHotTool(int index);

    /// Draws the resize toolbar and the caption line below it.
    void PaintToolbar(HDC dc);

    /// What kind of element a navigation group holds.
    enum class NavKind { Tool, Zone, Item };

    /// One stop of the Tab key.
    struct NavGroup {
        NavKind kind = NavKind::Item;  ///< Which highlight the elements use.
        std::vector<int> elements;     ///< Indices into toolRects_, hotspots_ or the items.
        bool monitor = false;          ///< A monitor row.
        size_t row = 0;                ///< FlyoutContent::rows index, for a monitor row.
    };

    /// \return The groups in Tab order; empty groups are left out.
    std::vector<NavGroup> NavGroups() const;

    /**
     * \brief Locates the highlighted element among the groups.
     * \param[in]  groups Result of \ref NavGroups.
     * \param[out] group  Index into \p groups.
     * \param[out] offset Index into that group's elements.
     * \return \c false if nothing is highlighted.
     */
    bool FindFocus(const std::vector<NavGroup>& groups, size_t& group, size_t& offset) const;

    /**
     * \brief Highlights one element and clears the other two kinds.
     * \param groups Result of \ref NavGroups.
     * \param group  Index into \p groups.
     * \param offset Index into that group's elements.
     */
    void FocusAt(const std::vector<NavGroup>& groups, size_t group, size_t offset);

    /// Posts the notification a click on the highlighted element would post.
    void ActivateFocus();

    HWND   hwnd_ = nullptr;      ///< Own window.
    HWND   notify_ = nullptr;    ///< Recipient of the notifications (controller).
    HFONT  font_ = nullptr;      ///< Normal UI font.
    HFONT  fontBold_ = nullptr;  ///< Semibold variant for \ref kItemDefault.
    HFONT  fontSmall_ = nullptr; ///< Small font for captions below the miniatures.
    UINT   dpi_ = 96;            ///< DPI the current layout was computed with.
    int    hotItem_ = -1;        ///< Index of the highlighted item, or -1.
    int    hotZone_ = -1;        ///< Index of the highlighted zone, or -1.
    int    hotTool_ = -1;        ///< Index of the highlighted resize button, or -1.
    bool   tracking_ = false;    ///< \c TrackMouseEvent is running.
    POINT  lastMousePt_{-32000, -32000}; ///< Client position of the last real mouse move.

    /**
     * \brief Where each navigation group was left, by group index.
     *
     * Valid for one \ref Show: the groups do not change while the flyout is up.
     */
    std::vector<size_t> navMemory_;
    bool   dark_ = false;        ///< Dark mode active.

    FlyoutContent content_;              ///< Current content.
    std::vector<ZoneHotspot> hotspots_;  ///< Clickable zones in client coordinates.
    std::vector<RECT> itemRects_;        ///< Item rows in client coordinates.
    std::vector<RECT> monitorRects_;     ///< Row rectangle per monitor row.
    std::vector<RECT> miniRects_;        ///< Miniature rectangles, row-major.
    std::vector<Overlap> miniOverlap_;   ///< Overlap mode of each miniature's layout.
    mutable std::vector<int> stackSet_;  ///< Zones under the pointer, front first (stack mode).
    mutable size_t stackOffset_ = 0;     ///< Which of \ref stackSet_ is the highlighted one.
    std::vector<size_t> miniFirst_;      ///< First index in \ref miniRects_ per row.
    std::vector<size_t> zoneFirst_;      ///< First index in \ref hotspots_ per miniature.
    std::vector<RECT> toolRects_;        ///< Resize buttons in client coordinates.
    RECT   toolCaption_{};               ///< Line below the toolbar naming the hovered button.
    int    panelBottom_ = 0;             ///< Lower edge of the miniature area.
};

}  // namespace mfly
