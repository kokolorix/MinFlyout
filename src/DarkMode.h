/**
 * \file DarkMode.h
 * \ingroup ui
 * \brief Lets the tray menu follow the Windows app theme (light or dark).
 *
 * Win32 popup menus have no documented dark mode. Explorer, Notepad, Task
 * Manager and practically every tray tool use the same undocumented uxtheme
 * exports for it, which are only reachable by ordinal:
 *
 * | Ordinal | Function                              | Since          |
 * |---------|---------------------------------------|----------------|
 * | 104     | \c RefreshImmersiveColorPolicyState   | 1809 (17763)   |
 * | 133     | \c AllowDarkModeForWindow             | 1809 (17763)   |
 * | 135     | \c AllowDarkModeForApp (bool)         | 1809 only      |
 * | 135     | \c SetPreferredAppMode (enum)         | 1903 (18362)+  |
 * | 136     | \c FlushMenuThemes                    | 1809 (17763)   |
 *
 * Ordinal 135 changed its signature between 1809 and 1903, so the build number
 * decides how it is called. Below 1809 nothing is called and menus stay as the
 * system draws them - the same as before this module existed.
 *
 * The app mode is \c AllowDark, not \c ForceDark: uxtheme then asks the
 * "Choose your default app mode" setting itself, menus are light when it is
 * light, and high contrast keeps winning over both.
 */
#pragma once

#include "Common.h"

namespace mfly::darkmode {

/**
 * \brief Opts the process and the menu owner window in to dark menus.
 *
 * Call once, after the window that owns the tray menu (the one passed to
 * \c TrackPopupMenu) exists. Safe on every Windows version: unknown builds and
 * missing exports are logged and ignored.
 *
 * \param menuOwner Window that owns the popup menus.
 */
void Init(HWND menuOwner);

/**
 * \brief Lets one more window own dark popup menus.
 *
 * For windows other than the one passed to \ref Init that call
 * \c TrackPopupMenu, such as the settings window with its drop-downs. A no-op
 * where \ref Init did not get the uxtheme exports.
 *
 * \param window The window.
 */
void AllowForWindow(HWND window);

/**
 * \brief Reacts to a theme switch at run time.
 *
 * To be called from \c WM_SETTINGCHANGE. Only the \c "ImmersiveColorSet"
 * broadcast - which Windows sends when the app mode is switched - triggers
 * anything; all other setting changes are ignored.
 *
 * \param lParam The \c lParam of \c WM_SETTINGCHANGE.
 * \return \c true if it was a theme change.
 */
bool OnSettingChange(LPARAM lParam);

/**
 * \brief Reports whether Windows apps are currently set to dark.
 *
 * Read from \c AppsUseLightTheme in the Personalize key, so it also works where
 * the uxtheme exports are not available. Used for logging.
 */
bool AppsUseDarkTheme();

}  // namespace mfly::darkmode
