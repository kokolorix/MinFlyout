/**
 * \file SettingsWindow.h
 * \ingroup ui
 * \brief The settings window, built after the Windows 11 Settings app.
 *
 * Navigation on the left, the settings of the chosen page as cards on the
 * right: toggle switches, drop-downs and a field that records a key
 * combination. The window sits on the Mica backdrop where Windows offers it
 * (Windows 11 22H2 and later), has rounded corners, takes the accent colour
 * and follows the light or dark app mode, also when it is switched while the
 * window is open.
 *
 * Everything is drawn with Direct2D and DirectWrite, both part of Windows, so
 * there is no dependency on WinUI or the Windows App SDK and MinGW builds it
 * like the rest.
 *
 * The configuration file stays the only place the settings live. Every change
 * is written into it at once - the way Windows Settings has no OK button - and
 * only the characters of that one value change; comments and layout stay (see
 * \ref mfly::ConfigStore::Write). The Layouts page is the exception: it
 * edits the layouts with their screens and zones and writes each of the two
 * layout arrays as a whole (see \ref mfly::layoutedit).
 */
#pragma once

#include "Common.h"

namespace mfly {

/**
 * \brief Opens the settings window, or brings it to the front if it is open.
 *
 * \param instance   Module instance (window class, icon).
 * \param controller Window that receives \ref WM_MFLY_SETTINGS after every
 *                   change written to the file, so it reloads.
 */
void ShowSettingsWindow(HINSTANCE instance, HWND controller);

/**
 * \brief Tells an open settings window that the configuration was reloaded.
 *
 * It then shows the values as they are now in effect - after a change from
 * the window itself as well as after the user edited the file by hand. A no-op
 * when the window is not open.
 */
void SettingsWindowConfigReloaded();

/**
 * \brief Tells whether a window is one of the settings windows.
 *
 * Everything else MinFlyout owns - the flyout, the overlay, the hidden
 * controller - is left out of detection and step resizing. The settings
 * window and the zone placement window are ordinary application windows and
 * get the flyout like any other; the placement window even benefits from it,
 * since the existing zones are one hover away.
 *
 * \param window A top-level window.
 * \return \c true for the settings window and the zone placement window.
 */
bool IsSettingsWindow(HWND window);

}  // namespace mfly
