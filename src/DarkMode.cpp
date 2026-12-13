/**
 * \file DarkMode.cpp
 * \ingroup ui
 * \brief Dark tray menu through the undocumented uxtheme ordinals.
 */
#include "DarkMode.h"

#include "Log.h"

namespace mfly::darkmode {
namespace {

/// \c PreferredAppMode from uxtheme (1903+).
enum class PreferredAppMode : int { Default = 0, AllowDark = 1, ForceDark = 2, ForceLight = 3 };

using PFN_AllowDarkModeForApp              = bool(WINAPI*)(bool);                  // 135, 1809
using PFN_SetPreferredAppMode              = PreferredAppMode(WINAPI*)(PreferredAppMode);  // 135, 1903+
using PFN_AllowDarkModeForWindow           = bool(WINAPI*)(HWND, bool);            // 133
using PFN_RefreshImmersiveColorPolicyState = void(WINAPI*)();                      // 104
using PFN_FlushMenuThemes                  = void(WINAPI*)();                      // 136

constexpr DWORD kBuild1809 = 17763;
constexpr DWORD kBuild1903 = 18362;

struct Api {
    PFN_AllowDarkModeForWindow           allowForWindow = nullptr;
    PFN_RefreshImmersiveColorPolicyState refreshPolicy  = nullptr;
    PFN_FlushMenuThemes                  flushMenus     = nullptr;
    bool                                 ready          = false;
};

Api g_api;

/// The real build number. \c GetVersionEx lies without a matching manifest
/// entry, \c RtlGetNtVersionNumbers does not.
DWORD WindowsBuild() {
    using PFN_RtlGetNtVersionNumbers = void(WINAPI*)(DWORD*, DWORD*, DWORD*);
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0;
    auto fn = reinterpret_cast<PFN_RtlGetNtVersionNumbers>(
        reinterpret_cast<void*>(::GetProcAddress(ntdll, "RtlGetNtVersionNumbers")));
    if (!fn) return 0;
    DWORD major = 0, minor = 0, build = 0;
    fn(&major, &minor, &build);
    if (major < 10) return 0;
    return build & 0x0FFFFFFF;  // the upper bits mark free/checked builds
}

template <typename Fn>
Fn Ordinal(HMODULE module, WORD ordinal) {
    return reinterpret_cast<Fn>(
        reinterpret_cast<void*>(::GetProcAddress(module, MAKEINTRESOURCEA(ordinal))));
}

/// Makes uxtheme re-read the app mode and drop the cached menu theme, so that
/// the next \c TrackPopupMenu draws in the current one.
void Refresh() {
    if (!g_api.ready) return;
    if (g_api.refreshPolicy) g_api.refreshPolicy();
    if (g_api.flushMenus) g_api.flushMenus();
}

}  // namespace

bool AppsUseDarkTheme() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LSTATUS status = ::RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
    return status == ERROR_SUCCESS && value == 0;
}

void Init(HWND menuOwner) {
    const DWORD build = WindowsBuild();
    if (build < kBuild1809) {
        WRITE_INFO_LOG(L"Dark menus not supported on this Windows version",
                       log::dformat(L"build {}", build));
        return;
    }

    // Already loaded by every themed process; the extra reference is never
    // released, the module stays for the lifetime of the process anyway.
    HMODULE uxtheme = ::LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) {
        WRITE_WARNING_LOG(L"uxtheme.dll could not be loaded, menus stay light",
                          log::dformat(L"error {}", ::GetLastError()));
        return;
    }

    g_api.refreshPolicy  = Ordinal<PFN_RefreshImmersiveColorPolicyState>(uxtheme, 104);
    g_api.allowForWindow = Ordinal<PFN_AllowDarkModeForWindow>(uxtheme, 133);
    g_api.flushMenus     = Ordinal<PFN_FlushMenuThemes>(uxtheme, 136);

    bool appModeSet = false;
    if (build >= kBuild1903) {
        if (auto setMode = Ordinal<PFN_SetPreferredAppMode>(uxtheme, 135)) {
            setMode(PreferredAppMode::AllowDark);
            appModeSet = true;
        }
    } else if (auto allowApp = Ordinal<PFN_AllowDarkModeForApp>(uxtheme, 135)) {
        allowApp(true);
        appModeSet = true;
    }

    if (!appModeSet) {
        WRITE_WARNING_LOG(L"uxtheme ordinal 135 missing, menus stay light",
                          log::dformat(L"build {}", build));
        return;
    }

    if (g_api.allowForWindow && menuOwner) g_api.allowForWindow(menuOwner, true);
    g_api.ready = true;
    Refresh();

    WRITE_INFO_LOG(L"Tray menu follows the app theme",
                   log::dformat(L"build {}, currently {}", build,
                                AppsUseDarkTheme() ? L"dark" : L"light"));
}

void AllowForWindow(HWND window) {
    if (g_api.ready && g_api.allowForWindow && window) g_api.allowForWindow(window, true);
}

bool OnSettingChange(LPARAM lParam) {
    const auto* area = reinterpret_cast<const wchar_t*>(lParam);
    if (!area || ::lstrcmpiW(area, L"ImmersiveColorSet") != 0) return false;
    Refresh();
    WRITE_INFO_LOG(L"App theme changed",
                   AppsUseDarkTheme() ? L"now dark" : L"now light");
    return true;
}

}  // namespace mfly::darkmode
