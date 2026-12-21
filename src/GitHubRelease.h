/**
 * \file GitHubRelease.h
 * \ingroup app
 * \brief The latest GitHub release: versions, tags and the asset for a platform.
 *
 * The part of the update check (Updater.h) that only reads text, as in
 * LogViewer: free of Windows dependencies, so it can be tested in isolation.
 */
#pragma once

#include <cstdint>
#include <string>

namespace mfly::github {

/// What the latest release offers one platform.
struct Release {
    std::wstring version;         ///< From the tag, e.g. "1.0.0.46".
    std::wstring tag;             ///< E.g. "Version1.0.0.46".
    std::wstring page;            ///< html_url of the release.
    std::wstring published;       ///< Date part of published_at, e.g. "2026-12-19".
    std::wstring assetName;       ///< The ZIP for the platform; empty if the release has none.
    std::wstring assetUrl;        ///< browser_download_url of that ZIP.
    std::uint64_t assetSize = 0;  ///< Size of the ZIP in bytes; 0 = unknown.
    std::string assetSha256;      ///< From the asset's digest, lower-case hex; empty = not published.
};

/**
 * \brief Compares two versions field by field ("1.0.0.45" < "1.0.0.100").
 * \param a First version.
 * \param b Second version.
 * \return Negative, 0 or positive like \c strcmp; missing fields count as 0.
 */
int CompareVersions(const std::wstring& a, const std::wstring& b);

/**
 * \brief Takes the version out of a tag or release name.
 * \param tag E.g. \c "Version1.0.0.45", \c "v1.2.3" or \c "Version 1.0.0.45".
 * \return E.g. \c "1.0.0.45"; empty if there are no digits.
 */
std::wstring VersionFromTag(const std::wstring& tag);

/**
 * \brief Reads the answer of \c releases/latest.
 * \param[in]  text     The answer.
 * \param[in]  platform "x64", "ARM64" or "Win32": the asset ending in
 *                      \c .\<platform\>.zip is chosen, failing that any ZIP that
 *                      names the platform.
 * \param[out] release  The result.
 * \param[out] error    Why it failed.
 * \return \c false if the answer is no release with a version in its tag.
 */
bool ParseLatestRelease(const std::wstring& text, const std::wstring& platform, Release& release,
                        std::wstring& error);

}  // namespace mfly::github
