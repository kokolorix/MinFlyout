## New: Updates from GitHub

MinFlyout now notices a newer release by itself and installs it on request.

- A minute after the start and then every six hours, MinFlyout asks GitHub for the latest release. A newer one is announced once with a balloon at the tray icon; a click on it opens the update dialog.
- The tray menu has **Check for updates...**; once a newer release is out, the entry names it: **Update to ...**. The settings have **Check now** under *Advanced → Updates*.
- **Update and restart** downloads the ZIP for your platform (x64 or ARM64), checks it against the SHA-256 GitHub publishes, replaces `MinFlyout.exe`, `MinFlyout.pdb` and `MinFlyout.version.json` and starts the new version. Windows stashed in the notification area are restored first.
- **Release page** opens the release in the browser, for the notes or a download by hand, e.g. when MinFlyout runs from a folder it may not write to.
- The automatic check can be turned off with `checkForUpdates` or under *Advanced → Updates*.

## New settings

| Key | Default | Meaning |
|---|---|---|
| `checkForUpdates` | `true` | Ask GitHub for a newer release a minute after the start and every six hours |

## For developers

- New helper project **Release** in the solution: builds x64 and ARM64 in Release, packs both into ZIPs, creates the tag and the GitHub release with `release\ReleaseNotes.md` as its text.
