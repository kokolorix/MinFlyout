/**
 * \file Updater.h
 * \ingroup app
 * \brief Notices a newer MinFlyout release on GitHub and installs it on request.
 *
 * Taken over from WinAlign, with the latest GitHub release as its only source.
 * Reading GitHub's answer and comparing versions is in GitHubRelease.h, the ZIP
 * reader in Unzip.h; both are free of Windows dependencies and unit tested.
 *
 * \par Check
 * \c GET https://api.github.com/repos/kokolorix/MinFlyout/releases/latest
 * names the newest release that is neither a draft nor a pre-release. Its tag
 * (\c Version1.0.0.45) carries the version; a release is newer when that
 * version is larger than the running one, field by field. The release has
 * one ZIP per platform (\c MinFlyout.Version.1.0.0.45.x64.zip, \c ...ARM64.zip);
 * the one ending in the platform of the running build is the one offered.
 *
 * Unless \c checkForUpdates is off, the first check runs a minute after the
 * start and then every six hours; GitHub allows 60 unauthenticated requests
 * an hour. The dialog checks right away. Every check runs on a thread of its
 * own, so a slow network never blocks the UI. A newer release is announced
 * once per version with a balloon at the tray icon, and the tray menu entry
 * becomes "Update to ...". Nothing is installed without being asked.
 *
 * \par Update and restart
 * The ZIP is downloaded and checked against the SHA-256 GitHub publishes for
 * the asset. From its platform folder (\c x64/ or \c ARM64/, or the root of
 * the archive) every file is taken: \c MinFlyout.exe, \c MinFlyout.pdb and
 * \c MinFlyout.version.json. The executable must match the marker (size,
 * SHA-256, link time) and the processor of the running build. Each file is
 * written as \c <name>.new next to the running executable; the existing file
 * is renamed to \c <name>.old (Windows allows that for a running image, but
 * not overwriting or deleting it) and the new one takes its name.
 *
 * The restart starts the new executable with <tt>--updated <pid></tt> and
 * ends this process the regular way, so stashed windows come back first. The
 * new one waits for the old one to end before it takes
 * the single-instance mutex (HandleStartup()), then deletes the \c .old files.
 *
 * Where the folder of the executable is not writable (e.g. under Program
 * Files), the update says so; the button "Release page" opens the release in
 * the browser, where the ZIP can be downloaded by hand.
 */
#pragma once

#include <functional>
#include <string>

#include "Common.h"

namespace mfly::updater {

/// \brief Connection to the controller; the updater knows nothing else of the UI.
struct Host {
    HWND owner = nullptr;                    ///< Owner of message boxes.
    std::function<void()> found;             ///< A background check found a release not announced yet.
    std::function<void()> changed;           ///< State changed (tray menu text).
    std::function<void()> exit;              ///< End the program for the restart.
};

/**
 * \brief Completes an update; call first thing in \c wWinMain, before the single-instance mutex.
 *
 * Without \c --updated on the command line nothing happens. Otherwise: wait
 * for the old process to end and delete the \c .old files it left behind.
 */
void HandleStartup();

/// \return \c true if this process was started by an update.
bool JustUpdated();

/**
 * \brief Creates the helper window; checks automatically if \p automatic.
 * \param host      Callbacks of the controller.
 * \param automatic Value of \c checkForUpdates.
 */
void Start(Host host, bool automatic);

/**
 * \brief Turns the automatic checks on or off after a configuration change.
 * \param automatic Value of \c checkForUpdates.
 */
void SetAutomatic(bool automatic);

/// \brief No further checks; one that is running ends by itself.
void Stop() noexcept;

/// \return \c true if a check found a newer release.
bool UpdateAvailable();

/// \return Version of the newer release, e.g. \c "1.0.0.46"; empty if there is none.
std::wstring AvailableVersion();

/**
 * \brief The update dialog: state, "Check now", "Update and restart", "Release page".
 *
 * A second call while it is open brings it to the front.
 * \param instance Module instance holding the dialog template.
 * \param owner    Owner window.
 */
void ShowDialog(HINSTANCE instance, HWND owner);

}  // namespace mfly::updater
