/**
 * \file Updater.cpp
 * \ingroup app
 * \brief Update check against the latest GitHub release, download, verification, swap and restart.
 */
#include "Updater.h"

#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "AboutDialog.h"  // VersionString, CommitDescription
#include "GitHubRelease.h"
#include "Json.h"
#include "Log.h"
#include "Unzip.h"
#include "resource.h"

namespace mfly::updater {
namespace {

namespace fs = std::filesystem;
using github::CompareVersions;
using github::Release;

/// The newest release that is neither a draft nor a pre-release.
constexpr wchar_t kLatestReleaseUrl[] = L"https://api.github.com/repos/kokolorix/MinFlyout/releases/latest";
/// Shown when the release names no page of its own.
constexpr wchar_t kReleasesPage[] = L"https://github.com/kokolorix/MinFlyout/releases";
/// Only pages there are opened in the browser.
constexpr wchar_t kGitHubPrefix[] = L"https://github.com/";

constexpr wchar_t kWindowClass[] = L"MinFlyoutUpdater";
constexpr wchar_t kAppName[] = L"MinFlyout";
constexpr char kMarkerName[] = "MinFlyout.version.json";
constexpr char kDefaultExeName[] = "MinFlyout.exe";

/// Posted to the helper window; lParam is a CheckResult/InstallResult the receiver deletes.
constexpr UINT kMsgChecked = WM_APP + 70;
constexpr UINT kMsgInstalled = WM_APP + 71;
/// To the open dialog: state changed.
constexpr UINT kMsgChanged = WM_APP + 72;
/// To the helper window: restart now that the dialog is closed.
constexpr UINT kMsgRestart = WM_APP + 73;

constexpr UINT_PTR kCheckTimer = 1;
constexpr UINT kFirstCheckDelayMs = 60 * 1000;
constexpr UINT kCheckIntervalMs = 6 * 60 * 60 * 1000;

// Upper limits when downloading: the API answer has a few kilobytes, an asset a few megabytes
constexpr std::size_t kApiLimit = 4 * 1024 * 1024;
constexpr std::size_t kAssetLimit = 256 * 1024 * 1024;

/// Platform folder in the archive and end of the asset name, as $(Platform) names it.
constexpr wchar_t kPlatform[] =
#if defined(_M_ARM64)
    L"ARM64";
#elif defined(_M_X64)
    L"x64";
#else
    L"Win32";
#endif

struct CheckResult {
    bool interactive = false;   ///< Started in the dialog.
    bool ok = false;
    std::wstring error;
    Release release;
};

struct InstallResult {
    bool ok = false;
    std::wstring error;
    std::vector<std::wstring> installed;  ///< Files put in place, for the log.
    std::vector<std::wstring> warnings;   ///< Files beside the executable that could not be replaced.
};

enum class Status { Idle, Checking, UpToDate, Available, Failed, Installing };

struct State {
    Status status = Status::Idle;
    Release release;            ///< Of the last successful check.
    std::wstring message;       ///< Failed: why; Available: why the last update failed.
    std::wstring announced;     ///< Version the balloon was shown for.
};

HWND g_window = nullptr;
HWND g_dialog = nullptr;
Host g_host;
State g_state;
bool g_busy = false;            ///< A check or an update is running.
bool g_automatic = false;
bool g_justUpdated = false;

// --- Helpers ----------------------------------------------------------------

std::wstring Widen(std::string_view text) {
    if (text.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(n, 0)), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string Narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                        nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(n, 0)), '\0');
    if (n > 0)
        ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr,
                              nullptr);
    return out;
}

bool StartsWithNoCase(std::wstring_view text, std::wstring_view prefix) {
    return text.size() >= prefix.size() && ::_wcsnicmp(text.data(), prefix.data(), prefix.size()) == 0;
}

std::string LowerAscii(std::string text) {
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

std::wstring SystemErrorText(DWORD error) {
    wchar_t* buffer = nullptr;
    HMODULE winhttp = ::GetModuleHandleW(L"winhttp.dll");
    const DWORD length = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
            (winhttp ? FORMAT_MESSAGE_FROM_HMODULE : 0),
        winhttp, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
    std::wstring text = length > 0 ? std::wstring(buffer, length) : std::wstring();
    ::LocalFree(buffer);
    while (!text.empty() && std::iswspace(text.back())) text.pop_back();
    return text.empty() ? L"error " + std::to_wstring(error) : text + L" (" + std::to_wstring(error) + L")";
}

fs::path OwnExePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return {};
        if (length < path.size()) {
            path.resize(length);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

/// The COFF header of a PE image in \p data, if it is one.
std::optional<IMAGE_FILE_HEADER> ImageHeader(const void* data, std::size_t size) {
    const auto* bytes = static_cast<const BYTE*>(data);
    if (size < sizeof(IMAGE_DOS_HEADER)) return std::nullopt;
    IMAGE_DOS_HEADER dos;
    ::memcpy(&dos, bytes, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
        static_cast<std::size_t>(dos.e_lfanew) + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) > size)
        return std::nullopt;
    DWORD signature = 0;
    ::memcpy(&signature, bytes + dos.e_lfanew, sizeof(signature));
    if (signature != IMAGE_NT_SIGNATURE) return std::nullopt;
    IMAGE_FILE_HEADER header;
    ::memcpy(&header, bytes + dos.e_lfanew + sizeof(DWORD), sizeof(header));
    return header;
}

/// Header of the running image, from memory: what was loaded, whatever is on disk now.
std::optional<IMAGE_FILE_HEADER> OwnImageHeader() {
    const void* base = ::GetModuleHandleW(nullptr);
    return base ? ImageHeader(base, 4096) : std::nullopt;  // the headers of an image fit in one page
}

std::string Sha256Hex(std::string_view data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(::BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return {};
    BYTE digest[32]{};
    const NTSTATUS status =
        ::BCryptHash(alg, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                     static_cast<ULONG>(data.size()), digest, sizeof(digest));
    ::BCryptCloseAlgorithmProvider(alg, 0);
    if (!BCRYPT_SUCCESS(status)) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string text;
    for (BYTE b : digest) {
        text += kHex[b >> 4];
        text += kHex[b & 0x0F];
    }
    return text;
}

std::wstring FormatSize(std::uint64_t bytes) {
    wchar_t text[32];
    ::swprintf_s(text, L"%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    return text;
}

// --- HTTP -------------------------------------------------------------------

class HttpHandle {
public:
    explicit HttpHandle(HINTERNET h) : h_(h) {}
    ~HttpHandle() {
        if (h_) ::WinHttpCloseHandle(h_);
    }
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;
    HINTERNET get() const { return h_; }

private:
    HINTERNET h_;
};

/**
 * \brief GET of an https URL; WinHTTP follows the redirect of a release asset to its storage host.
 * \return \c false with \p error on failure; \p status holds the HTTP status if there was an answer.
 */
bool HttpGet(const std::wstring& url, const wchar_t* headers, std::string& body, std::size_t limit,
             DWORD& status, std::wstring& error) {
    status = 0;
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!::WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
        error = L"Not an https URL: " + url;
        return false;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    // GitHub's API refuses requests without a User-Agent
    const std::wstring agent = std::wstring(L"MinFlyout/") + VersionString();
    HINTERNET opened = ::WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                     WINHTTP_NO_PROXY_BYPASS, 0);
    if (!opened)  // before Windows 8.1 there is no automatic proxy
        opened = ::WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
    HttpHandle session(opened);
    if (!session.get()) {
        error = L"WinHTTP: " + SystemErrorText(::GetLastError());
        return false;
    }
    ::WinHttpSetTimeouts(session.get(), 15000, 15000, 15000, 60000);
    HttpHandle connection(::WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection.get()) {
        error = L"Connecting to " + host + L": " + SystemErrorText(::GetLastError());
        return false;
    }
    HttpHandle request(::WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.get() ||
        !::WinHttpSendRequest(request.get(), headers ? headers : WINHTTP_NO_ADDITIONAL_HEADERS,
                              headers ? static_cast<DWORD>(-1L) : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !::WinHttpReceiveResponse(request.get(), nullptr)) {
        error = host + L": " + SystemErrorText(::GetLastError());
        return false;
    }
    DWORD statusSize = sizeof(status);
    ::WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    body.clear();
    for (;;) {
        DWORD available = 0;
        if (!::WinHttpQueryDataAvailable(request.get(), &available)) {
            error = host + L": " + SystemErrorText(::GetLastError());
            return false;
        }
        if (available == 0) break;
        if (body.size() + available > limit) {
            error = host + L": the answer is larger than expected.";
            return false;
        }
        const std::size_t offset = body.size();
        body.resize(offset + available);
        DWORD read = 0;
        if (!::WinHttpReadData(request.get(), body.data() + offset, available, &read)) {
            error = host + L": " + SystemErrorText(::GetLastError());
            return false;
        }
        body.resize(offset + read);
    }
    if (status != 200) {
        error = host + L": HTTP " + std::to_wstring(status);
        return false;
    }
    return true;
}

// --- Check ------------------------------------------------------------------

/// One check; runs in the worker thread.
void Check(CheckResult& result) {
    std::string body;
    DWORD status = 0;
    if (!HttpGet(kLatestReleaseUrl, L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28",
                 body, kApiLimit, status, result.error)) {
        if (status == 404) result.error = L"No release of MinFlyout has been published on GitHub yet.";
        else if (status == 403 || status == 429)
            result.error = L"GitHub refuses more requests from this network for now (rate limit); try again later.";
        return;
    }
    result.ok = github::ParseLatestRelease(Widen(body), kPlatform, result.release, result.error);
}

// --- Update -----------------------------------------------------------------

/// What MinFlyout.version.json says about the executable next to it.
struct Marker {
    std::string file = kDefaultExeName;
    std::uint64_t size = 0;
    std::string sha256;
    std::uint32_t linkTime = 0;
};

Marker ParseMarker(const std::string& text) {
    Marker m;
    json::ParseResult parsed;
    const json::Value root = json::Parse(Widen(text), parsed);
    if (!parsed.ok || !root.is(json::Value::Type::Object)) return m;
    const std::string file = Narrow(root.text(L"file"));
    // Only a name: the marker must not direct the update elsewhere
    if (!file.empty() && file.find_first_of("\\/:") == std::string::npos) m.file = file;
    const double size = root.number(L"size", 0);
    m.size = size > 0 ? static_cast<std::uint64_t>(size) : 0;
    m.sha256 = LowerAscii(Narrow(root.text(L"sha256")));
    const double link = root.number(L"linkTime", 0);
    m.linkTime = link > 0 && link < 4294967296.0 ? static_cast<std::uint32_t>(link) : 0;
    return m;
}

/// A plain file name from the archive: no folder, no drive, no "." or "..".
bool IsPlainName(std::string_view name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string_view::npos;
}

bool WriteBytes(const fs::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.close();
    return static_cast<bool>(out);
}

fs::path WithSuffix(fs::path path, const wchar_t* suffix) {
    path += suffix;
    return path;
}

/// Puts \p target.new in place of \p target, which becomes \p target.old. Empty, or why it failed.
std::wstring Swap(const fs::path& target) {
    const fs::path fresh = WithSuffix(target, L".new");
    const fs::path old = WithSuffix(target, L".old");
    ::DeleteFileW(old.c_str());
    const bool existed = ::GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
    // A running image (or an open PDB) cannot be overwritten, but it can be renamed
    if (existed && !::MoveFileExW(target.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        return L"Cannot rename " + target.filename().wstring() + L": " + SystemErrorText(::GetLastError());
    }
    if (!::MoveFileExW(fresh.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        std::wstring why = L"Cannot put the new " + target.filename().wstring() + L" in place: " +
                           SystemErrorText(::GetLastError());
        if (existed) ::MoveFileExW(old.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING);
        return why;
    }
    return {};
}

/// Downloads the ZIP, checks it, unpacks the platform folder next to the running executable; worker thread.
void Install(const Release& release, InstallResult& result) {
    std::string zipData;
    DWORD status = 0;
    if (!HttpGet(release.assetUrl, L"Accept: application/octet-stream", zipData, kAssetLimit, status,
                 result.error))
        return;
    if (release.assetSize && zipData.size() != release.assetSize) {
        result.error = L"The download has " + std::to_wstring(zipData.size()) + L" bytes instead of " +
                       std::to_wstring(release.assetSize) + L".";
        return;
    }
    if (!release.assetSha256.empty() && Sha256Hex(zipData) != release.assetSha256) {
        result.error = L"The SHA-256 of the download does not match the one GitHub publishes.";
        return;
    }

    zip::Archive archive;
    if (!archive.Open(zipData, result.error)) return;

    // The platform folder, as in the release assets, or the root of the archive
    std::string folder;
    for (const std::string& candidate : {Narrow(kPlatform) + "/", std::string()}) {
        if (archive.Find(candidate + kMarkerName) || archive.Find(candidate + kDefaultExeName)) {
            folder = candidate;
            break;
        }
    }
    Marker marker;
    if (const zip::Entry* e = archive.Find(folder + kMarkerName)) {
        std::string text;
        if (!archive.Extract(*e, text, result.error)) return;
        marker = ParseMarker(text);
    }

    const fs::path ownExe = OwnExePath();
    const fs::path ownFolder = ownExe.parent_path();
    struct File {
        fs::path target;
        std::string data;
    };
    std::optional<File> exe;
    std::vector<File> others;
    for (const zip::Entry& e : archive.entries()) {
        if (e.isFolder() || e.name.size() <= folder.size() ||
            LowerAscii(e.name.substr(0, folder.size())) != LowerAscii(folder))
            continue;
        const std::string name = e.name.substr(folder.size());
        if (!IsPlainName(name)) continue;  // nested folders and odd names stay out
        File file;
        if (!archive.Extract(e, file.data, result.error)) return;
        if (LowerAscii(name) == LowerAscii(marker.file)) {
            file.target = ownExe;  // under the name it runs with, even if renamed
            exe = std::move(file);
        } else {
            file.target = ownFolder / Widen(name);
            others.push_back(std::move(file));
        }
    }
    if (!exe) {
        result.error = L"The download has no " + Widen(marker.file) + L" for " + kPlatform + L".";
        return;
    }

    // Only what the marker announces, built for this processor
    const auto header = ImageHeader(exe->data.data(), exe->data.size());
    const auto own = OwnImageHeader();
    if (!header) {
        result.error = L"The executable in the download is no Windows program.";
        return;
    }
    if (own && header->Machine != own->Machine) {
        result.error = std::wstring(L"The executable in the download is not built for ") + kPlatform + L".";
        return;
    }
    if (marker.size && exe->data.size() != marker.size) {
        result.error = L"The executable in the download does not have the size its marker names.";
        return;
    }
    if (!marker.sha256.empty() && Sha256Hex(exe->data) != marker.sha256) {
        result.error = L"The SHA-256 of the executable in the download does not match its marker.";
        return;
    }
    if (marker.linkTime && header->TimeDateStamp != marker.linkTime) {
        result.error = L"The executable in the download is not the build its marker describes.";
        return;
    }

    // Write everything first, so a full disk or a read-only folder changes nothing
    std::vector<fs::path> written;
    auto writeNew = [&](const File& f) {
        const fs::path fresh = WithSuffix(f.target, L".new");
        if (WriteBytes(fresh, f.data)) {
            written.push_back(fresh);
            return true;
        }
        result.error = L"Cannot write " + fresh.wstring() +
                       L". Without write access to this folder, download the ZIP from the release page and "
                       L"unpack it by hand.";
        for (const fs::path& p : written) ::DeleteFileW(p.c_str());
        ::DeleteFileW(fresh.c_str());
        return false;
    };
    if (!writeNew(*exe)) return;
    for (const File& f : others)
        if (!writeNew(f)) return;

    // The executable decides; a PDB held open by a debugger only costs symbols
    if (std::wstring why = Swap(exe->target); !why.empty()) {
        result.error = why;
        for (const fs::path& p : written) ::DeleteFileW(p.c_str());
        return;
    }
    result.installed.push_back(exe->target.filename().wstring());
    for (const File& f : others) {
        if (std::wstring why = Swap(f.target); !why.empty()) {
            result.warnings.push_back(why);
            ::DeleteFileW(WithSuffix(f.target, L".new").c_str());
        } else {
            result.installed.push_back(f.target.filename().wstring());
        }
    }
    result.ok = true;
}

std::wstring QuoteArgument(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring q = L"\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            q.append(backslashes * 2, L'\\');  // doubled before the closing quote
            break;
        }
        if (*it == L'"') {
            q.append(backslashes * 2 + 1, L'\\');
            q += L'"';
        } else {
            q.append(backslashes, L'\\');
            q += *it;
        }
    }
    return q + L"\"";
}

void NotifyChanged() {
    if (g_dialog) ::SendMessageW(g_dialog, kMsgChanged, 0, 0);
    if (g_host.changed) g_host.changed();
}

/// Starts the new executable with --updated and ends this process; the new one waits for it.
void Restart() {
    const fs::path exe = OwnExePath();
    std::wstring commandLine =
        QuoteArgument(exe.wstring()) + L" --updated " + std::to_wstring(::GetCurrentProcessId());
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(exe.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup,
                          &process)) {
        const std::wstring why = SystemErrorText(::GetLastError());
        WRITE_ERROR_LOG(L"The updated MinFlyout could not be started", why);
        g_state.status = Status::Failed;
        g_state.message = L"The new version is installed but could not be started: " + why +
                          L"\nIt runs from the next start of MinFlyout.";
        NotifyChanged();
        ::MessageBoxW(g_host.owner, g_state.message.c_str(), kAppName, MB_OK | MB_ICONWARNING);
        return;
    }
    ::CloseHandle(process.hThread);
    ::CloseHandle(process.hProcess);
    WRITE_INFO_LOG(L"Restarting for the update", commandLine);
    if (g_host.exit) g_host.exit();
}

// --- State and UI -----------------------------------------------------------

void ScheduleNext(UINT delayMs) {
    if (!g_window) return;
    if (g_automatic) ::SetTimer(g_window, kCheckTimer, delayMs, nullptr);
    else ::KillTimer(g_window, kCheckTimer);
}

/// Starts a check in a thread of its own, unless one is running already.
void StartCheck(bool interactive) {
    if (g_busy || !g_window) return;
    g_busy = true;
    if (interactive) g_state.status = Status::Checking;
    NotifyChanged();
    auto job = std::make_unique<CheckResult>();
    job->interactive = interactive;
    std::thread([window = g_window, task = std::move(job)]() mutable {
        Check(*task);
        CheckResult* raw = task.release();
        if (!::PostMessageW(window, kMsgChecked, 0, reinterpret_cast<LPARAM>(raw))) delete raw;
    }).detach();
}

void OnChecked(std::unique_ptr<CheckResult> result) {
    g_busy = false;
    ScheduleNext(kCheckIntervalMs);
    if (!result->ok) {
        WRITE_WARNING_LOG(L"Update check failed", result->error);
        // A failed background check (offline) keeps what was found before
        if (result->interactive || g_state.status != Status::Available) {
            g_state.status = Status::Failed;
            g_state.message = result->error;
        }
        NotifyChanged();
        return;
    }
    g_state.release = std::move(result->release);
    g_state.message.clear();
    if (CompareVersions(g_state.release.version, VersionString()) > 0) {
        g_state.status = Status::Available;
        WRITE_INFO_LOG(L"Update available: " + g_state.release.version, g_state.release.assetUrl);
        const bool announce = !result->interactive && g_state.announced != g_state.release.version;
        g_state.announced = g_state.release.version;
        NotifyChanged();
        if (announce && g_host.found) g_host.found();
        return;
    }
    g_state.status = Status::UpToDate;
    WRITE_DEBUG_LOG(L"Up to date, the latest release is " + g_state.release.version);
    NotifyChanged();
}

void StartInstall() {
    if (g_busy || g_state.status != Status::Available || g_state.release.assetUrl.empty()) return;
    g_busy = true;
    g_state.status = Status::Installing;
    g_state.message.clear();
    NotifyChanged();
    WRITE_INFO_LOG(L"Installing " + g_state.release.version, g_state.release.assetUrl);
    auto job = std::make_unique<InstallResult>();
    std::thread([window = g_window, release = g_state.release, task = std::move(job)]() mutable {
        Install(release, *task);
        InstallResult* raw = task.release();
        if (!::PostMessageW(window, kMsgInstalled, 0, reinterpret_cast<LPARAM>(raw))) delete raw;
    }).detach();
}

void OnInstalled(std::unique_ptr<InstallResult> result) {
    g_busy = false;
    if (!result->ok) {
        WRITE_WARNING_LOG(L"Update failed", result->error);
        // Still available: a new attempt may work
        g_state.status = Status::Available;
        g_state.message = result->error;
        NotifyChanged();
        if (!g_dialog)
            ::MessageBoxW(g_host.owner, (L"The update failed:\n\n" + result->error).c_str(), kAppName,
                          MB_OK | MB_ICONWARNING);
        return;
    }
    std::wstring files;
    for (const std::wstring& f : result->installed) files += (files.empty() ? L"" : L", ") + f;
    WRITE_INFO_LOG(L"Update installed: " + g_state.release.version, files);
    for (const std::wstring& w : result->warnings) WRITE_WARNING_LOG(L"Update: file not replaced", w);
    // Not from inside the dialog's message loop: ending the program would pull it away under it
    if (g_dialog) ::EndDialog(g_dialog, IDOK);
    ::PostMessageW(g_window, kMsgRestart, 0, 0);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_TIMER:
        if (wParam == kCheckTimer) {
            ::KillTimer(hwnd, kCheckTimer);
            StartCheck(false);
            return 0;
        }
        break;
    case kMsgChecked:
        OnChecked(std::unique_ptr<CheckResult>(reinterpret_cast<CheckResult*>(lParam)));
        return 0;
    case kMsgInstalled:
        OnInstalled(std::unique_ptr<InstallResult>(reinterpret_cast<InstallResult*>(lParam)));
        return 0;
    case kMsgRestart:
        Restart();
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowState(HWND dialog) {
    const Release& r = g_state.release;
    std::wstring text;
    switch (g_state.status) {
    case Status::Idle: text = L"Not checked yet."; break;
    case Status::Checking: text = L"Asking GitHub for the latest release..."; break;
    case Status::UpToDate:
        text = L"MinFlyout is up to date. The latest release is " + r.version +
               (r.published.empty() ? L"" : L", published " + r.published) + L".";
        break;
    case Status::Available:
        text = L"Version " + r.version + L" is available" +
               (r.published.empty() ? L"" : L", published " + r.published) + L".\r\n";
        if (r.assetUrl.empty()) {
            text += std::wstring(L"The release has no ZIP for ") + kPlatform + L"; see the release page.";
        } else {
            text += L"\"Update and restart\" downloads " + r.assetName +
                    (r.assetSize ? L" (" + FormatSize(r.assetSize) + L")" : L"") +
                    L", replaces MinFlyout.exe and starts it again.";
        }
        if (!g_state.message.empty()) text += L"\r\n\r\nThe last attempt failed: " + g_state.message;
        break;
    case Status::Failed: text = L"Failed: " + g_state.message; break;
    case Status::Installing: text = L"Downloading " + r.assetName + L" and installing it..."; break;
    }
    ::SetDlgItemTextW(dialog, IDC_UPDATE_STATUS, text.c_str());

    const bool canInstall = g_state.status == Status::Available && !r.assetUrl.empty() && !g_busy;
    ::EnableWindow(::GetDlgItem(dialog, IDC_UPDATE_INSTALL), canInstall);
    ::EnableWindow(::GetDlgItem(dialog, IDC_UPDATE_CHECK), !g_busy);
    // With a release to install, Enter installs it; otherwise it closes
    const int defaultId = canInstall ? IDC_UPDATE_INSTALL : IDCANCEL;
    ::SendMessageW(dialog, DM_SETDEFID, defaultId, 0);
    ::SendDlgItemMessageW(dialog, IDC_UPDATE_INSTALL, BM_SETSTYLE,
                          canInstall ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON, TRUE);
    ::SendDlgItemMessageW(dialog, IDCANCEL, BM_SETSTYLE, canInstall ? BS_PUSHBUTTON : BS_DEFPUSHBUTTON, TRUE);
}

void OpenReleasePage(HWND dialog) {
    const std::wstring& page = g_state.release.page;
    const std::wstring url = StartsWithNoCase(page, kGitHubPrefix) ? page : std::wstring(kReleasesPage);
    ::ShellExecuteW(dialog, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

INT_PTR CALLBACK DialogProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM) {
    switch (msg) {
    case WM_INITDIALOG: {
        g_dialog = dialog;
        ::SetDlgItemTextW(dialog, IDC_UPDATE_RUNNING,
                          (std::wstring(L"Running: MinFlyout ") + VersionString() + L" (" + CommitDescription() +
                           L"), " + kPlatform)
                              .c_str());
        ShowState(dialog);
        CentreOnPointerScreen(dialog);
        ::SetForegroundWindow(dialog);
        // Opened to check: check. Opened for a release found: the button is what is wanted
        if (g_state.status != Status::Available && !g_busy) StartCheck(true);
        const int focus = g_state.status == Status::Available ? IDC_UPDATE_INSTALL : IDCANCEL;
        ::SetFocus(::GetDlgItem(dialog, ::IsWindowEnabled(::GetDlgItem(dialog, focus)) ? focus : IDCANCEL));
        return FALSE;
    }
    case kMsgChanged:
        ShowState(dialog);
        return TRUE;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_UPDATE_CHECK: StartCheck(true); return TRUE;
        case IDC_UPDATE_INSTALL: StartInstall(); return TRUE;
        case IDC_UPDATE_PAGE: OpenReleasePage(dialog); return TRUE;
        case IDOK:  // Enter while the default button is disabled
        case IDCANCEL: ::EndDialog(dialog, IDCANCEL); return TRUE;
        default: break;
        }
        break;
    case WM_DESTROY:
        g_dialog = nullptr;
        break;
    default:
        break;
    }
    return FALSE;
}

}  // namespace

void HandleStartup() {
    int count = 0;
    LPWSTR* args = ::CommandLineToArgvW(::GetCommandLineW(), &count);
    if (!args) return;
    unsigned long pid = 0;
    for (int i = 1; i < count; ++i) {
        if (::lstrcmpiW(args[i], L"--updated") == 0) {
            g_justUpdated = true;
            if (i + 1 < count) pid = std::wcstoul(args[i + 1], nullptr, 10);
            break;
        }
    }
    ::LocalFree(args);
    if (!g_justUpdated) return;

    // The old process holds the single-instance mutex until it has ended
    if (pid != 0) {
        if (HANDLE process = ::OpenProcess(SYNCHRONIZE, FALSE, pid)) {
            if (::WaitForSingleObject(process, 30000) == WAIT_TIMEOUT)
                WRITE_WARNING_LOG(L"The old MinFlyout did not end", std::to_wstring(pid));
            ::CloseHandle(process);
        }
    }

    // What the update left behind: <name>.old next to each replaced file
    const fs::path folder = OwnExePath().parent_path();
    const fs::path oldExe = WithSuffix(OwnExePath(), L".old");
    WIN32_FIND_DATAW found{};
    const fs::path pattern = folder / L"*.old";
    if (HANDLE search = ::FindFirstFileW(pattern.c_str(), &found); search != INVALID_HANDLE_VALUE) {
        do {
            if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const fs::path old = folder / found.cFileName;
            fs::path current = old;
            current.replace_extension();
            if (::GetFileAttributesW(current.c_str()) == INVALID_FILE_ATTRIBUTES) continue;  // not ours
            // The old image may still be mapped for a moment after its process ended
            const int attempts = old == oldExe ? 20 : 1;
            for (int a = 0; a < attempts && !::DeleteFileW(old.c_str()); ++a) ::Sleep(250);
        } while (::FindNextFileW(search, &found));
        ::FindClose(search);
    }
}

bool JustUpdated() { return g_justUpdated; }

void Start(Host host, bool automatic) {
    g_host = std::move(host);
    g_automatic = automatic;
    HINSTANCE instance = ::GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    ::RegisterClassExW(&wc);
    g_window = ::CreateWindowExW(0, kWindowClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
    if (!g_window) {
        WRITE_WARNING_LOG(L"No update checks, the helper window could not be created",
                          std::to_wstring(::GetLastError()));
        return;
    }
    ScheduleNext(kFirstCheckDelayMs);
}

void SetAutomatic(bool automatic) {
    if (automatic == g_automatic) return;
    g_automatic = automatic;
    if (!g_busy) ScheduleNext(kFirstCheckDelayMs);  // a running check schedules the next one when it ends
}

void Stop() noexcept {
    g_host = {};
    if (g_window) {
        ::DestroyWindow(g_window);
        g_window = nullptr;
    }
}

bool UpdateAvailable() {
    return g_state.status == Status::Available || g_state.status == Status::Installing;
}

std::wstring AvailableVersion() { return UpdateAvailable() ? g_state.release.version : std::wstring(); }

void ShowDialog(HINSTANCE instance, HWND owner) {
    if (g_dialog) {
        ::SetForegroundWindow(g_dialog);
        return;
    }
    ::DialogBoxParamW(instance, MAKEINTRESOURCEW(IDD_UPDATE), owner, DialogProc, 0);
}

}  // namespace mfly::updater
